#pragma once

#include <stdbool.h>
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

/* A card over the tiles: a title, big text (or a crab when NULL) and a footer.
 * ms < 0 keeps it up until ui_clear_card(). Showing a card wakes the screen. */
void ui_show_card(const char *title, const char *big, const char *footer, int ms);
void ui_clear_card(void);

/* Another host (laptop) not on screen has a session that needs you. */
void ui_set_elsewhere(bool alert);

/* Battery badge: 0-100 shows it, -1 hides it. */
void ui_set_battery(int percent);

/* Running on battery: the screen turns itself off when no host is around. */
void ui_set_on_battery(bool on_battery);

/* Screen on/off by hand (the PWR key). A tap or key press while off only wakes it. */
void ui_toggle_screen(void);
bool ui_wake(void); /* true if it was off */
bool ui_off_by_hand(void); /* switched off with PWR (not the idle timeout) */
