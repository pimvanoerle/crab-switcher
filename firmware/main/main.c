/*
 * crab-switcher: a desk display with one crab per Claude Code session.
 *
 * Protocol: one JSON object per line over the native USB serial port.
 * Host -> device:
 *   {"cmd":"tiles","tiles":[{"slot":0,"state":"working","name":"my-repo","note":"","agent":"claude"}, ...]}
 *       state: "working" | "idle" | "attention". Slots not listed are empty.
 *       agent: "claude" (default) | "codex" | "devin".
 *       The host resends this every few seconds; it doubles as a heartbeat.
 *   {"cmd":"brightness","level":0-255}   upper limit for automatic brightness
 *   {"cmd":"info"}
 *   An "id" in a command is echoed in the reply: {"id":1,"ok":true,...}
 * Device -> host:
 *   {"ev":"hello","firmware":"crab-switcher","version":"..."}   at boot
 *   {"ev":"tap","slot":2}       tile tapped: bring its terminal forward
 *   {"ev":"hold","slot":2}      tile held: dismiss its alert
 *   {"ev":"touch","x":..,"y":..,"raw_x":..,"raw_y":..}   for calibrating touch
 * Lines that do not start with '{' are log output and can be ignored.
 */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "board.h"
#include "ui.h"

#define FW_VERSION "0.1.1"
#define LINE_MAX_LEN 2048

static SemaphoreHandle_t s_out_lock;
static bool s_has_screen;

static void send_json(cJSON *msg)
{
    char *text = cJSON_PrintUnformatted(msg);
    if (text) {
        xSemaphoreTake(s_out_lock, portMAX_DELAY);
        fputs(text, stdout);
        fputc('\n', stdout);
        fflush(stdout);
        xSemaphoreGive(s_out_lock);
        cJSON_free(text);
    }
    cJSON_Delete(msg);
}

static void on_gesture(ui_gesture_t gesture, int slot)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ev", gesture == UI_HOLD ? "hold" : "tap");
    cJSON_AddNumberToObject(o, "slot", slot);
    send_json(o);
}

static void on_touch(int x, int y, int raw_x, int raw_y)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ev", "touch");
    cJSON_AddNumberToObject(o, "x", x);
    cJSON_AddNumberToObject(o, "y", y);
    cJSON_AddNumberToObject(o, "raw_x", raw_x);
    cJSON_AddNumberToObject(o, "raw_y", raw_y);
    send_json(o);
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

static const char *cmd_tiles(const cJSON *req)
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
    ui_set_tiles(tiles);
    return NULL;
}

static void handle_line(const char *line)
{
    cJSON *req = cJSON_Parse(line);
    const cJSON *cmd = cJSON_GetObjectItem(req, "cmd");
    const cJSON *id = cJSON_GetObjectItem(req, "id");
    const char *err = NULL;
    cJSON *data = NULL;

    ui_host_seen();
    if (!req) {
        err = "invalid JSON";
    } else if (!cJSON_IsString(cmd)) {
        err = "missing \"cmd\"";
    } else if (strcmp(cmd->valuestring, "tiles") == 0) {
        err = cmd_tiles(req);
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
        send_json(resp);
    }
    cJSON_Delete(data);
    cJSON_Delete(req);
}

void app_main(void)
{
    s_out_lock = xSemaphoreCreateMutex();

    usb_serial_jtag_driver_config_t usb_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_cfg.rx_buffer_size = 4096;
    usb_cfg.tx_buffer_size = 2048;
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb_cfg));
    usb_serial_jtag_vfs_use_driver();

    s_has_screen = board_init() == ESP_OK;
    if (s_has_screen) {
        ui_start(on_gesture, on_touch);
    }

    cJSON *hello = cJSON_CreateObject();
    cJSON_AddStringToObject(hello, "ev", "hello");
    cJSON_AddStringToObject(hello, "firmware", "crab-switcher");
    cJSON_AddStringToObject(hello, "version", FW_VERSION);
    send_json(hello);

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
                handle_line("");
            } else if (len > 0) {
                line[len] = '\0';
                handle_line(line);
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
