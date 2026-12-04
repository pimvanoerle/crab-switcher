/*
 * crab-switcher: a desk display with one crab per Claude Code session.
 *
 * Protocol: one JSON object per line, over the native USB serial port or over
 * Bluetooth LE (see ble.c). Every connection is a link; each link is one host
 * (laptop), and the screen shows one host at a time.
 * Host -> device:
 *   {"cmd":"hello","host":"<stable id>","name":"WORK MBP"}   who this host is
 *   {"cmd":"tiles","tiles":[{"slot":0,"state":"working","name":"my-repo","note":"","agent":"claude"}, ...]}
 *       state: "working" | "idle" | "attention". Slots not listed are empty.
 *       agent: "claude" (default) | "codex" | "devin".
 *       The host resends this every few seconds; it doubles as a heartbeat.
 *       It may carry "host" and "name" too, as in hello.
 *   {"cmd":"brightness","level":0-255}   upper limit for automatic brightness
 *   {"cmd":"info"}
 *   An "id" in a command is echoed in the reply: {"id":1,"ok":true,...}
 * Device -> host:
 *   {"ev":"hello","firmware":"crab-switcher","version":"..."}   at boot (USB)
 *   {"ev":"tap","slot":2}       tile tapped: bring its terminal forward
 *   {"ev":"hold","slot":2}      tile held: dismiss its alert
 *   {"ev":"battery","percent":80,"charging":false,"usb":false}   when it changes
 *   {"ev":"touch","x":..,"y":..,"raw_x":..,"raw_y":..}   for calibrating touch
 *   Taps and touches go only to the host on screen; battery goes to all.
 * Lines that do not start with '{' are log output and can be ignored.
 *
 * Buttons: IO10 shows the next laptop, BOOT the previous one, PWR turns the
 * screen off and on (a long press on PWR powers the board off).
 */
#include <stdio.h>
#include <string.h>

#include <stdlib.h>

#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

#include "ble.h"
#include "board.h"
#include "hosts.h"
#include "ui.h"

#define FW_VERSION "0.2.2"
#define LINE_MAX_LEN 2048
#define LOW_BATTERY 15   /* badge at or below this percentage... */
#define BATTERY_OK 20    /* ...until it is back above this, or charging */

typedef struct {
    int link;
    char *line;
} line_msg_t;

static SemaphoreHandle_t s_out_lock;
static QueueHandle_t s_lines;
static bool s_has_screen;
static board_battery_t s_battery;

/* ---- sending ---- */

static void send_text(int link, const char *text)
{
    if (link == LINK_USB) {
        if (!usb_serial_jtag_is_connected()) {
            return; /* on battery: nobody listening, don't block */
        }
        xSemaphoreTake(s_out_lock, portMAX_DELAY);
        usb_serial_jtag_write_bytes(text, strlen(text), pdMS_TO_TICKS(50));
        usb_serial_jtag_write_bytes("\n", 1, pdMS_TO_TICKS(50));
        xSemaphoreGive(s_out_lock);
    } else {
        ble_send(link, text, strlen(text));
    }
}

/* Takes ownership of msg. link -1 sends to every link. */
static void send_json(int link, cJSON *msg)
{
    char *text = cJSON_PrintUnformatted(msg);
    if (text) {
        for (int l = 0; l < LINK_COUNT; l++) {
            if (link < 0 || l == link) {
                send_text(l, text);
            }
        }
        cJSON_free(text);
    }
    cJSON_Delete(msg);
}

static void on_gesture(ui_gesture_t gesture, int slot)
{
    int link = hosts_active_link();
    if (link < 0) {
        return;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ev", gesture == UI_HOLD ? "hold" : "tap");
    cJSON_AddNumberToObject(o, "slot", slot);
    send_json(link, o);
}

static void on_touch(int x, int y, int raw_x, int raw_y)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ev", "touch");
    cJSON_AddNumberToObject(o, "x", x);
    cJSON_AddNumberToObject(o, "y", y);
    cJSON_AddNumberToObject(o, "raw_x", raw_x);
    cJSON_AddNumberToObject(o, "raw_y", raw_y);
    int link = hosts_active_link();
    if (link >= 0) {
        send_json(link, o);
    } else {
        cJSON_Delete(o);
    }
}

static cJSON *battery_json(void)
{
    cJSON *o = cJSON_CreateObject();
    if (s_battery.present) {
        cJSON_AddNumberToObject(o, "percent", s_battery.percent);
        cJSON_AddNumberToObject(o, "millivolts", s_battery.millivolts);
    } else {
        cJSON_AddNullToObject(o, "percent");
    }
    cJSON_AddBoolToObject(o, "charging", s_battery.charging);
    cJSON_AddBoolToObject(o, "usb", s_battery.usb);
    return o;
}

static tile_state_t parse_state(const char *s)
{
    if (!s) {
        return TILE_EMPTY;
    }
    if (strcmp(s, "working") == 0) {
        return TILE_WORKING;
    }
    if (strcmp(s, "idle") == 0) {
        return TILE_IDLE;
    }
    if (strcmp(s, "attention") == 0) {
        return TILE_ATTENTION;
    }
    return TILE_EMPTY;
}

static tile_agent_t parse_agent(const char *s)
{
    if (s && strcmp(s, "codex") == 0) {
        return AGENT_CODEX;
    }
    if (s && strcmp(s, "devin") == 0) {
        return AGENT_DEVIN;
    }
    return AGENT_CLAUDE; /* also for hosts that predate the field */
}

static void copy_text(char *dst, const cJSON *src)
{
    if (cJSON_IsString(src)) {
        strncpy(dst, src->valuestring, UI_TEXT_LEN - 1);
    }
}

static void cmd_hello(int link, const cJSON *req)
{
    hosts_hello(link, cJSON_GetStringValue(cJSON_GetObjectItem(req, "host")),
                cJSON_GetStringValue(cJSON_GetObjectItem(req, "name")));
}

static const char *cmd_tiles(int link, const cJSON *req)
{
    const cJSON *list = cJSON_GetObjectItem(req, "tiles");
    if (!cJSON_IsArray(list)) {
        return "missing \"tiles\"";
    }
    tile_t tiles[UI_MAX_TILES];
    memset(tiles, 0, sizeof(tiles));
    const cJSON *t;
    cJSON_ArrayForEach(t, list)
    {
        const cJSON *slot = cJSON_GetObjectItem(t, "slot");
        if (!cJSON_IsNumber(slot) || slot->valueint < 0 || slot->valueint >= UI_MAX_TILES) {
            continue;
        }
        tile_t *dst = &tiles[slot->valueint];
        dst->state = parse_state(cJSON_GetStringValue(cJSON_GetObjectItem(t, "state")));
        dst->agent = parse_agent(cJSON_GetStringValue(cJSON_GetObjectItem(t, "agent")));
        copy_text(dst->name, cJSON_GetObjectItem(t, "name"));
        copy_text(dst->note, cJSON_GetObjectItem(t, "note"));
    }
    if (cJSON_GetObjectItem(req, "host")) {
        cmd_hello(link, req);
    }
    hosts_set_tiles(link, tiles);
    return NULL;
}

static void handle_line(int link, const char *line)
{
    cJSON *req = cJSON_Parse(line);
    const cJSON *cmd = cJSON_GetObjectItem(req, "cmd");
    const cJSON *id = cJSON_GetObjectItem(req, "id");
    const char *err = NULL;
    cJSON *data = NULL;

    /* A laptop's standby Bluetooth link (it is on USB) only sends pings: no host for that. */
    bool about_a_host = cJSON_IsString(cmd) &&
                        (strcmp(cmd->valuestring, "hello") == 0 || strcmp(cmd->valuestring, "tiles") == 0);
    hosts_seen(link, about_a_host);
    if (!req) {
        err = "invalid JSON";
    } else if (!cJSON_IsString(cmd)) {
        err = "missing \"cmd\"";
    } else if (strcmp(cmd->valuestring, "hello") == 0) {
        cmd_hello(link, req);
    } else if (strcmp(cmd->valuestring, "tiles") == 0) {
        err = cmd_tiles(link, req);
    } else if (strcmp(cmd->valuestring, "brightness") == 0) {
        const cJSON *level = cJSON_GetObjectItem(req, "level");
        if (cJSON_IsNumber(level)) {
            int v = level->valueint;
            ui_set_max_brightness((uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)));
        } else {
            err = "missing \"level\"";
        }
    } else if (strcmp(cmd->valuestring, "ping") == 0) {
        /* heartbeat only */
    } else if (strcmp(cmd->valuestring, "info") == 0) {
        data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "firmware", "crab-switcher");
        cJSON_AddStringToObject(data, "version", FW_VERSION);
        cJSON_AddBoolToObject(data, "screen", s_has_screen);
        cJSON_AddBoolToObject(data, "touch", board_has_touch());
        cJSON_AddNumberToObject(data, "max_tiles", UI_MAX_TILES);
        cJSON_AddNumberToObject(data, "free_heap", esp_get_free_heap_size());
        cJSON_AddStringToObject(data, "link", link == LINK_USB ? "usb" : "ble");
        cJSON_AddStringToObject(data, "ble_name", ble_name());
        cJSON_AddNumberToObject(data, "hosts", hosts_count());
        cJSON_AddItemToObject(data, "battery", battery_json());
    } else {
        err = "unknown command";
    }

    /* Replies only when asked (an "id") or on errors, to keep the line quiet. */
    if (id || err) {
        cJSON *resp = cJSON_CreateObject();
        if (id) {
            cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id, true));
        }
        cJSON_AddBoolToObject(resp, "ok", err == NULL);
        if (err) {
            cJSON_AddStringToObject(resp, "error", err);
        }
        if (data) {
            cJSON_AddItemToObject(resp, "data", data);
            data = NULL;
        }
        send_json(link, resp);
    }
    cJSON_Delete(data);
    cJSON_Delete(req);
}

/* ---- lines from every link are handled on one task, in order ---- */

static void submit_line(int link, const char *line, size_t len)
{
    line_msg_t msg = {.link = link, .line = malloc(len + 1)};
    if (!msg.line) {
        return;
    }
    memcpy(msg.line, line, len);
    msg.line[len] = '\0';
    if (xQueueSend(s_lines, &msg, pdMS_TO_TICKS(100)) != pdTRUE) {
        free(msg.line);
    }
}

static void proto_task(void *arg)
{
    (void)arg;
    line_msg_t msg;
    for (;;) {
        if (xQueueReceive(s_lines, &msg, portMAX_DELAY) == pdTRUE) {
            handle_line(msg.link, msg.line);
            free(msg.line);
        }
    }
}

static void usb_task(void *arg)
{
    (void)arg;
    static char line[LINE_MAX_LEN];
    size_t len = 0;
    bool overflow = false;
    for (;;) {
        char c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (overflow) {
                submit_line(LINK_USB, "", 0);
            } else if (len > 0) {
                submit_line(LINK_USB, line, len);
            }
            len = 0;
            overflow = false;
        } else if (len < LINE_MAX_LEN - 1) {
            line[len++] = c;
        } else {
            overflow = true;
        }
    }
}

/* ---- Bluetooth pairing shows up on screen ---- */

static void on_ble_closed(int link)
{
    hosts_link_closed(link);
}

static void on_passkey(uint32_t passkey)
{
    char code[8];
    snprintf(code, sizeof(code), "%06lu", (unsigned long)passkey);
    ui_show_card("PAIRING CODE", code, "TYPE IT ON YOUR MAC", 60 * 1000);
}

static void on_paired(bool ok)
{
    if (ok) {
        ui_show_card("PAIRED", NULL, "", 2000);
    } else {
        ui_show_card("PAIRING FAILED", NULL, "TRY AGAIN", 4000);
    }
}

/* ---- buttons, battery, USB plug ---- */

static void update_battery(void)
{
    board_battery_t b;
    if (!board_battery(&b)) {
        return;
    }
    static bool low;
    if (!b.present || b.charging || b.usb || b.percent < 0 || b.percent > BATTERY_OK) {
        low = false;
    } else if (b.percent <= LOW_BATTERY) {
        low = true;
    }
    ui_set_battery(low ? b.percent : -1);
    ui_set_on_battery(b.present && !b.usb);
    bool changed = b.present != s_battery.present || b.charging != s_battery.charging || b.usb != s_battery.usb ||
                   b.percent != s_battery.percent;
    s_battery = b;
    if (changed) {
        cJSON *o = battery_json();
        cJSON_AddStringToObject(o, "ev", "battery");
        send_json(-1, o);
    }
}

static void controls_task(void *arg)
{
    (void)arg;
    bool boot_was = false, io10_was = false, usb_was = false;
    unsigned tick = 0;
    for (;;) {
        bool boot = board_key_down(BOARD_KEY_BOOT);
        bool io10 = board_key_down(BOARD_KEY_IO10);
        /* On press; a press on a dark screen only wakes it. */
        if (io10 && !io10_was && !ui_wake()) {
            hosts_cycle(+1);
        }
        if (boot && !boot_was && !ui_wake()) {
            hosts_cycle(-1);
        }
        boot_was = boot;
        io10_was = io10;

        if (tick % 4 == 0 && board_key_down(BOARD_KEY_PWR)) { /* every 200 ms */
            ui_toggle_screen();
        }
        if (tick % 20 == 0) { /* every second */
            hosts_tick();
            bool usb = usb_serial_jtag_is_connected();
            if (usb_was && !usb) {
                hosts_link_closed(LINK_USB);
            }
            usb_was = usb;
        }
        if (tick % 200 == 0) { /* every 10 s */
            update_battery();
        }
        tick++;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void)
{
    s_out_lock = xSemaphoreCreateMutex();
    s_lines = xQueueCreate(16, sizeof(line_msg_t));
    hosts_init();

    usb_serial_jtag_driver_config_t usb_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_cfg.rx_buffer_size = 4096;
    usb_cfg.tx_buffer_size = 2048;
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb_cfg));
    usb_serial_jtag_vfs_use_driver();

    esp_err_t err = nvs_flash_init(); /* Bluetooth bonds live here */
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    s_has_screen = board_init() == ESP_OK;
    if (s_has_screen) {
        ui_start(on_gesture, on_touch);
    }

    xTaskCreate(proto_task, "proto", 6144, NULL, 5, NULL);
    xTaskCreate(usb_task, "usb", 3072, NULL, 5, NULL);
    if (s_has_screen) {
        xTaskCreate(controls_task, "controls", 4096, NULL, 3, NULL);
    }

    static const ble_callbacks_t ble_cb = {
        .on_line = submit_line,
        .on_closed = on_ble_closed,
        .on_passkey = on_passkey,
        .on_paired = on_paired,
    };
    ble_start(&ble_cb);

    cJSON *hello = cJSON_CreateObject();
    cJSON_AddStringToObject(hello, "ev", "hello");
    cJSON_AddStringToObject(hello, "firmware", "crab-switcher");
    cJSON_AddStringToObject(hello, "version", FW_VERSION);
    send_json(LINK_USB, hello);
}
