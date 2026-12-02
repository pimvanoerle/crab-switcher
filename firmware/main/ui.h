#pragma once

#include <stdint.h>

#define UI_MAX_TILES 9
#define UI_TEXT_LEN 32

typedef enum {
    TILE_EMPTY = 0,
    TILE_WORKING,   /* Claude is busy */
    TILE_IDLE,      /* finished its turn, waiting for a new prompt */
    TILE_ATTENTION, /* asking for permission or input: needs you */
} tile_state_t;

/* Which coding agent the session runs: picks the crab's shell colour and headgear. */
typedef enum {
    AGENT_CLAUDE = 0, /* coral, bare-headed */
    AGENT_CODEX,      /* periwinkle, wears a `>_` prompt */
    AGENT_DEVIN,      /* green, wears a yellow hard hat */
} tile_agent_t;

typedef struct {
    tile_state_t state;
    tile_agent_t agent;
    char name[UI_TEXT_LEN]; /* bottom line, usually the project folder */
    char note[UI_TEXT_LEN]; /* top line; empty means a default per state */
} tile_t;

typedef enum { UI_TAP, UI_HOLD } ui_gesture_t;

typedef void (*ui_gesture_cb)(ui_gesture_t gesture, int slot);
typedef void (*ui_touch_debug_cb)(int x, int y, int raw_x, int raw_y);

void ui_start(ui_gesture_cb on_gesture, ui_touch_debug_cb on_touch);

/* Replace all tiles; `tiles` has UI_MAX_TILES entries, indexed by slot. */
void ui_set_tiles(const tile_t *tiles);

/* Call on every message from the host; without them the screen says so. */
void ui_host_seen(void);

/* Upper limit for the automatic brightness, 0-255. */
void ui_set_max_brightness(uint8_t level);
