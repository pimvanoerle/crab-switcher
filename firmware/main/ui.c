/*
 * The tiled crab view: one tile per Claude session, a 2x2 grid for up to four
 * sessions and 3x3 beyond that. Tap a tile to bring its terminal forward; hold
 * it to dismiss an alert.
 *
 * AMOLED panels burn in, so the view shifts by a few pixels every minute and
 * dims itself when nothing needs attention.
 */
#include "ui.h"

#include <ctype.h>
#include <stdbool.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "board.h"
#include "crab_sprites.h"
#include "font5x7.h"

#define TAG "ui"

#define MAX_TILE_PX 240
#define TICK_MS 300
#define HOST_TIMEOUT_US (20LL * 1000 * 1000)
#define HOLD_US (800LL * 1000)
#define FLASH_US (400LL * 1000)
#define SLEEPY_AFTER_US (15LL * 60 * 1000 * 1000)

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define BLACK 0
#define WHITE RGB(255, 255, 255)
#define GREY RGB(140, 140, 150)
#define SHELL RGB(217, 119, 87)
#define SHELL_DARK RGB(160, 75, 50)
#define SHELL_CODEX RGB(120, 130, 240)
#define SHELL_CODEX_DARK RGB(70, 76, 165)
#define SHELL_DEVIN RGB(52, 178, 116)
#define SHELL_DEVIN_DARK RGB(30, 115, 74)
#define HAT_YELLOW RGB(255, 205, 40)
#define PUPIL RGB(20, 20, 20)
#define BG_IDLE RGB(26, 28, 34)
#define BG_WORK RGB(16, 38, 70)
#define BG_ALERT_A RGB(110, 24, 18)
#define BG_ALERT_B RGB(150, 40, 16)
#define ALERT_EDGE RGB(255, 190, 40)
#define WORK_TEXT RGB(110, 190, 255)
#define IDLE_TEXT RGB(90, 210, 120)

static SemaphoreHandle_t s_lock;
static tile_t s_tiles[UI_MAX_TILES];
static bool s_dirty[UI_MAX_TILES];
static int64_t s_flash_until[UI_MAX_TILES];
static int64_t s_last_host_us = -1;
static int64_t s_quiet_since_us;
static uint8_t s_max_brightness = 255;
static uint16_t *s_buf;
static int s_tile_px; /* edge of the tile s_buf currently holds */
static ui_gesture_cb s_on_gesture;
static ui_touch_debug_cb s_on_touch;
static QueueHandle_t s_gestures;

typedef struct {
    ui_gesture_t gesture;
    int x, y;
} gesture_evt_t;

/* ---- drawing into s_buf (big-endian RGB565, s_tile_px square) ---- */

static inline uint16_t be(uint16_t c)
{
    return (uint16_t)((c << 8) | (c >> 8));
}

static void fill(int x, int y, int w, int h, uint16_t colour)
{
    uint16_t c = be(colour);
    int x1 = x + w > s_tile_px ? s_tile_px : x + w;
    int y1 = y + h > s_tile_px ? s_tile_px : y + h;
    for (int yy = y < 0 ? 0 : y; yy < y1; yy++) {
        uint16_t *row = s_buf + yy * s_tile_px;
        for (int xx = x < 0 ? 0 : x; xx < x1; xx++) {
            row[xx] = c;
        }
    }
}

static void frame_rect(int x, int y, int w, int h, int t, uint16_t colour)
{
    fill(x, y, w, t, colour);
    fill(x, y + h - t, w, t, colour);
    fill(x, y, t, h, colour);
    fill(x + w - t, y, t, h, colour);
}

static const glyph_t *glyph_for(char c)
{
    c = (char)toupper((unsigned char)c);
    for (size_t i = 0; i < sizeof(FONT) / sizeof(FONT[0]); i++) {
        if (FONT[i].ch == c) {
            return &FONT[i];
        }
    }
    return c == ' ' ? NULL : &FONT[sizeof(FONT) / sizeof(FONT[0]) - 1];
}

/* Centred text at font scale `s`, cut to fit inside `max_w`. */
static void text_centred(int cx, int y, int max_w, int s, const char *text, uint16_t colour)
{
    int cell = 6 * s;
    int n = (int)strlen(text);
    int fit = max_w / cell;
    if (n > fit) {
        n = fit;
    }
    int x = cx - (n * cell - s) / 2;
    for (int i = 0; i < n; i++, x += cell) {
        const glyph_t *g = glyph_for(text[i]);
        for (int row = 0; g && row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (g->rows[row][col] == '#') {
                    fill(x + col * s, y + row * s, s, s, colour);
                }
            }
        }
    }
}

static void sprite(const char *const *rows, int n_rows, int x, int y, int s, uint16_t shell, uint16_t shell_dark)
{
    for (int r = 0; r < n_rows; r++) {
        for (int c = 0; c < CRAB_W; c++) {
            uint16_t colour;
            switch (rows[r][c]) {
            case 'o': colour = shell; break;
            case 'd': colour = shell_dark; break;
            case 'w': colour = WHITE; break;
            case 'k': colour = PUPIL; break;
            case 'y': colour = HAT_YELLOW; break;
            case 'a': colour = WHITE; break;
            default: continue;
            }
            fill(x + c * s, y + r * s, s, s, colour);
        }
    }
}

static void draw_crab(const char *const *rows, tile_agent_t agent, int x, int y, int s)
{
    uint16_t shell = SHELL, dark = SHELL_DARK;
    const char *const *acc = NULL;
    if (agent == AGENT_CODEX) {
        shell = SHELL_CODEX, dark = SHELL_CODEX_DARK, acc = ACC_CODEX;
    } else if (agent == AGENT_DEVIN) {
        shell = SHELL_DEVIN, dark = SHELL_DEVIN_DARK, acc = ACC_DEVIN;
    }
    sprite(rows, CRAB_H, x, y, s, shell, dark);
    if (acc) {
        /* The Codex prompt floats two cells above the head instead of sitting on the eye stalks. */
        int lift = (agent == AGENT_CODEX) ? 2 * s : 0;
        sprite(acc, ACC_H, x, y - lift, s, shell, dark);
    }
}

/* ---- one tile ---- */

/* A working crab snips once per WORK_PERIOD ticks: enough to show life, too
 * little to compete with an alert. */
#define WORK_PERIOD 4

static bool working_snip(unsigned frame)
{
    return frame % WORK_PERIOD == 0;
}

static void render_tile(const tile_t *t, int px, unsigned frame, bool flash, int shift)
{
    s_tile_px = px;
    memset(s_buf, 0, (size_t)px * px * sizeof(uint16_t));
    if (t->state == TILE_EMPTY) {
        return;
    }

    const int m = 6;
    const int s = px >= 240 ? 8 : 5;
    const int text_s = 2, text_h = 7 * text_s;
    bool alert = t->state == TILE_ATTENTION;

    uint16_t bg = t->state == TILE_WORKING ? BG_WORK : BG_IDLE;
    if (alert) {
        bg = (frame & 1) ? BG_ALERT_B : BG_ALERT_A;
    }
    fill(m, m, px - 2 * m, px - 2 * m, bg);
    if (alert) {
        frame_rect(m, m, px - 2 * m, px - 2 * m, 4, ALERT_EDGE);
    }
    if (flash) {
        frame_rect(m, m, px - 2 * m, px - 2 * m, 6, WHITE);
    }

    const char *const *rows = CRAB_REST;
    int bounce = 0;
    if (t->state == TILE_WORKING) {
        rows = working_snip(frame) ? CRAB_SNIP : CRAB_REST;
    } else if (alert) {
        rows = CRAB_UP;
        bounce = (frame & 1) ? -s : 0;
    }

    int top_y = m + 8 + shift;
    int crab_x = (px - CRAB_W * s) / 2 + shift;
    int crab_y = top_y + text_h + 6 + bounce;
    draw_crab(rows, t->agent, crab_x, crab_y, s);

    const char *note = t->note;
    uint16_t note_colour = alert ? WHITE : (t->state == TILE_WORKING ? WORK_TEXT : IDLE_TEXT);
    if (!note[0]) {
        note = alert ? "NEEDS YOU" : (t->state == TILE_WORKING ? "WORKING" : "DONE");
    }
    int inner = px - 2 * m - 8;
    text_centred(px / 2 + shift, top_y, inner, text_s, note, note_colour);
    text_centred(px / 2 + shift, px - m - 8 - text_h + shift, inner, text_s, t->name, alert ? WHITE : GREY);
}

static void draw_black_screen(void)
{
    s_tile_px = MAX_TILE_PX;
    memset(s_buf, 0, MAX_TILE_PX * MAX_TILE_PX * sizeof(uint16_t));
    for (int y = 0; y < BOARD_LCD_H; y += MAX_TILE_PX) {
        for (int x = 0; x < BOARD_LCD_W; x += MAX_TILE_PX) {
            board_draw(x, y, MAX_TILE_PX, MAX_TILE_PX, s_buf);
        }
    }
}

/* ---- touch ---- */

static void touch_task(void *arg)
{
    (void)arg;
    bool down = false;
    int64_t down_at = 0;
    int sx = 0, sy = 0, rx = 0, ry = 0;
    bool held_sent = false;
    for (;;) {
        int x, y, rawx, rawy;
        bool now = board_touch_read(&x, &y, &rawx, &rawy);
        int64_t t = esp_timer_get_time();
        if (now && !down) {
            down = true;
            held_sent = false;
            down_at = t;
            sx = x, sy = y, rx = rawx, ry = rawy;
        } else if (now && down && !held_sent && t - down_at >= HOLD_US) {
            held_sent = true;
            gesture_evt_t e = {UI_HOLD, sx, sy};
            xQueueSend(s_gestures, &e, 0);
        } else if (!now && down) {
            down = false;
            if (!held_sent) {
                gesture_evt_t e = {UI_TAP, sx, sy};
                xQueueSend(s_gestures, &e, 0);
            }
            if (s_on_touch) {
                s_on_touch(sx, sy, rx, ry);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

/* ---- the view ---- */

static int grid_for(const tile_t *tiles)
{
    for (int i = 4; i < UI_MAX_TILES; i++) {
        if (tiles[i].state != TILE_EMPTY) {
            return 3;
        }
    }
    return 2;
}

static uint8_t brightness_for(const tile_t *tiles, bool host, int64_t now)
{
    if (!host) {
        return 30;
    }
    bool working = false, alert = false;
    for (int i = 0; i < UI_MAX_TILES; i++) {
        working |= tiles[i].state == TILE_WORKING;
        alert |= tiles[i].state == TILE_ATTENTION;
    }
    if (alert) {
        s_quiet_since_us = now;
        return 255;
    }
    if (working) {
        s_quiet_since_us = now;
        return 170;
    }
    return now - s_quiet_since_us > SLEEPY_AFTER_US ? 40 : 100;
}

static void ui_task(void *arg)
{
    (void)arg;
    unsigned frame = 0;
    int grid = 0;          /* 0: not showing tiles (no-host screen or boot) */
    int shift = -1;
    int64_t last_tick = 0;
    int brightness = -1;
    tile_t snap[UI_MAX_TILES];
    bool dirty[UI_MAX_TILES];

    draw_black_screen();
    for (;;) {
        /* Gestures first, so a tap feels instant. */
        gesture_evt_t e;
        TickType_t wait = pdMS_TO_TICKS(TICK_MS) / 3;
        while (xQueueReceive(s_gestures, &e, wait) == pdTRUE) {
            wait = 0;
            if (grid == 0) {
                continue;
            }
            int px = BOARD_LCD_W / grid;
            int slot = (e.y / px) * grid + e.x / px;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            bool used = slot < UI_MAX_TILES && s_tiles[slot].state != TILE_EMPTY;
            if (used) {
                s_flash_until[slot] = esp_timer_get_time() + FLASH_US;
                s_dirty[slot] = true;
            }
            xSemaphoreGive(s_lock);
            if (used && s_on_gesture) {
                s_on_gesture(e.gesture, slot);
            }
        }

        int64_t now = esp_timer_get_time();
        bool tick = now - last_tick >= TICK_MS * 1000LL;
        if (tick) {
            last_tick = now;
            frame++;
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        memcpy(snap, s_tiles, sizeof(snap));
        memcpy(dirty, s_dirty, sizeof(dirty));
        memset(s_dirty, 0, sizeof(s_dirty));
        bool host = s_last_host_us >= 0 && now - s_last_host_us < HOST_TIMEOUT_US;
        int64_t flash_until[UI_MAX_TILES];
        memcpy(flash_until, s_flash_until, sizeof(flash_until));
        uint8_t cap = s_max_brightness;
        xSemaphoreGive(s_lock);

        int b = brightness_for(snap, host, now);
        b = b > cap ? cap : b;
        if (b != brightness) {
            brightness = b;
            board_set_brightness((uint8_t)b);
        }

        int new_shift = (int)((now / (60LL * 1000 * 1000)) % 5) - 2; /* -2..2 px, once a minute */
        bool shifted = new_shift != shift;
        shift = new_shift;

        if (!host) {
            if (grid != 0 || shifted) {
                grid = 0;
                draw_black_screen();
                tile_t t = {.state = TILE_IDLE};
                strcpy(t.note, s_last_host_us < 0 ? "HELLO" : "NO HOST");
                strcpy(t.name, "CRAB-SWITCHER");
                render_tile(&t, MAX_TILE_PX, 0, false, 0);
                int off = 120 + shift * 20; /* wander further: this screen can sit for hours */
                board_draw(off & ~1, off & ~1, MAX_TILE_PX, MAX_TILE_PX, s_buf);
            }
            continue;
        }

        int g = grid_for(snap);
        bool full = g != grid || shifted;
        if (g != grid) {
            draw_black_screen();
            grid = g;
        }
        int px = BOARD_LCD_W / grid;
        for (int i = 0; i < grid * grid; i++) {
            bool flash = flash_until[i] > now;
            bool flash_ended = flash_until[i] != 0 && !flash;
            /* Redraw only on ticks where the picture changes. */
            bool animated = snap[i].state == TILE_ATTENTION ||
                            (snap[i].state == TILE_WORKING && working_snip(frame) != working_snip(frame - 1));
            if (!(full || dirty[i] || flash || flash_ended || (tick && animated))) {
                continue;
            }
            if (flash_ended) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                if (s_flash_until[i] == flash_until[i]) {
                    s_flash_until[i] = 0;
                }
                xSemaphoreGive(s_lock);
            }
            render_tile(&snap[i], px, frame, flash, shift);
            board_draw((i % grid) * px, (i / grid) * px, px, px, s_buf);
        }
    }
}

void ui_start(ui_gesture_cb on_gesture, ui_touch_debug_cb on_touch)
{
    s_on_gesture = on_gesture;
    s_on_touch = on_touch;
    s_lock = xSemaphoreCreateMutex();
    s_gestures = xQueueCreate(8, sizeof(gesture_evt_t));
    s_buf = heap_caps_malloc(MAX_TILE_PX * MAX_TILE_PX * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!s_buf) {
        ESP_LOGE(TAG, "no memory for the tile buffer");
        return;
    }
    s_quiet_since_us = esp_timer_get_time();
    xTaskCreate(ui_task, "ui", 6144, NULL, 4, NULL);
    if (board_has_touch()) {
        xTaskCreate(touch_task, "touch", 4096, NULL, 5, NULL);
    }
}

void ui_set_tiles(const tile_t *tiles)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < UI_MAX_TILES; i++) {
        if (memcmp(&s_tiles[i], &tiles[i], sizeof(tile_t)) != 0) {
            s_tiles[i] = tiles[i];
            s_dirty[i] = true;
        }
    }
    xSemaphoreGive(s_lock);
}

void ui_host_seen(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_last_host_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
}

void ui_set_max_brightness(uint8_t level)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_max_brightness = level;
    xSemaphoreGive(s_lock);
}
