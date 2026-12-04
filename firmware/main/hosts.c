/*
 * Several laptops can talk to one display at once (USB and Bluetooth). Each is
 * a host with its own set of tiles; the screen shows one host at a time and
 * the buttons cycle through them. A host that is not on screen but has a
 * session needing you lights up the gutters between tiles.
 */
#include "hosts.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define HOST_TIMEOUT_US (20LL * 1000 * 1000) /* same as the screen's "no host" timeout */
#define MANUAL_HOLD_US (60LL * 1000 * 1000)  /* after a button press, don't switch by itself */
#define CARD_MS 1500

typedef struct {
    bool used;
    char id[40];
    char name[UI_TEXT_LEN];
    int link;
    int64_t seen_us;
    tile_t tiles[UI_MAX_TILES];
} host_t;

static SemaphoreHandle_t s_lock;
static host_t s_hosts[LINK_COUNT];
static int s_active = -1;
static int64_t s_manual_us = -MANUAL_HOLD_US;

static int by_link(int link)
{
    for (int i = 0; i < LINK_COUNT; i++) {
        if (s_hosts[i].used && s_hosts[i].link == link) {
            return i;
        }
    }
    return -1;
}

static bool live(int i, int64_t now)
{
    return i >= 0 && s_hosts[i].used && now - s_hosts[i].seen_us < HOST_TIMEOUT_US;
}

static bool has_state(int i, tile_state_t state)
{
    for (int t = 0; t < UI_MAX_TILES; t++) {
        if (s_hosts[i].tiles[t].state == state) {
            return true;
        }
    }
    return false;
}

static bool has_tiles(int i)
{
    for (int t = 0; t < UI_MAX_TILES; t++) {
        if (s_hosts[i].tiles[t].state != TILE_EMPTY) {
            return true;
        }
    }
    return false;
}

/* Live hosts in a stable order (by slot in the table); returns how many. */
static int live_list(int *out, int64_t now)
{
    int n = 0;
    for (int i = 0; i < LINK_COUNT; i++) {
        if (live(i, now)) {
            out[n++] = i;
        }
    }
    return n;
}

static void announce_locked(int64_t now)
{
    int list[LINK_COUNT];
    int n = live_list(list, now);
    int pos = 0;
    for (int k = 0; k < n; k++) {
        if (list[k] == s_active) {
            pos = k + 1;
        }
    }
    char footer[UI_TEXT_LEN];
    snprintf(footer, sizeof(footer), "%d OF %d", pos, n);
    ui_show_card(s_hosts[s_active].name, NULL, footer, CARD_MS);
}

/* Push the active host's tiles and the elsewhere flag to the screen. */
static void show_locked(int64_t now)
{
    static const tile_t empty[UI_MAX_TILES];
    if (s_active >= 0) {
        ui_set_tiles(s_hosts[s_active].tiles);
    } else {
        ui_set_tiles(empty);
    }
    bool elsewhere = false;
    for (int i = 0; i < LINK_COUNT; i++) {
        if (i != s_active && live(i, now) && has_state(i, TILE_ATTENTION)) {
            elsewhere = true;
        }
    }
    ui_set_elsewhere(elsewhere);
}

static void switch_to_locked(int i, int64_t now, bool announce)
{
    if (i == s_active) {
        return;
    }
    s_active = i;
    show_locked(now);
    if (live(i, now)) {
        ui_host_seen();
    }
    if (announce && i >= 0) {
        announce_locked(now);
    }
}

void hosts_init(void)
{
    s_lock = xSemaphoreCreateMutex();
}

void hosts_seen(int link, bool create)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = by_link(link);
    if (i < 0 && !create) {
        xSemaphoreGive(s_lock);
        return;
    }
    if (i < 0) {
        for (int k = 0; k < LINK_COUNT && i < 0; k++) {
            if (!s_hosts[k].used) {
                i = k;
            }
        }
        if (i < 0) {
            xSemaphoreGive(s_lock);
            return; /* cannot happen: one host per link at most */
        }
        memset(&s_hosts[i], 0, sizeof(host_t));
        s_hosts[i].used = true;
        s_hosts[i].link = link;
        snprintf(s_hosts[i].id, sizeof(s_hosts[i].id), "link-%d", link);
        snprintf(s_hosts[i].name, sizeof(s_hosts[i].name), link == LINK_USB ? "USB" : "BLUETOOTH %d", link);
    }
    bool was_live = live(i, now);
    s_hosts[i].seen_us = now;
    if (s_active < 0 || !live(s_active, now)) {
        switch_to_locked(i, now, false);
    }
    if (i == s_active) {
        ui_host_seen();
    }
    if (!was_live) {
        show_locked(now); /* it may bring an alert back with it */
    }
    xSemaphoreGive(s_lock);
}

void hosts_hello(int link, const char *id, const char *name)
{
    if (!id || !id[0]) {
        return;
    }
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = by_link(link);
    if (i < 0) {
        xSemaphoreGive(s_lock);
        return;
    }
    bool arrived = false; /* first hello on this link, and not just a USB/Bluetooth handover */
    if (strncmp(s_hosts[i].id, id, sizeof(s_hosts[i].id) - 1) != 0) {
        arrived = true;
        /* The same laptop on another link already? Then this link takes it over. */
        for (int j = 0; j < LINK_COUNT; j++) {
            if (j != i && s_hosts[j].used && strncmp(s_hosts[j].id, id, sizeof(s_hosts[j].id) - 1) == 0) {
                arrived = !live(j, now);
                s_hosts[j].link = link;
                s_hosts[j].seen_us = now;
                s_hosts[i].used = false;
                if (s_active == i) {
                    s_active = j;
                }
                i = j;
                break;
            }
        }
        strncpy(s_hosts[i].id, id, sizeof(s_hosts[i].id) - 1);
    }
    if (name && name[0]) {
        strncpy(s_hosts[i].name, name, sizeof(s_hosts[i].name) - 1);
    }
    show_locked(now);
    /* Say so when a laptop (re)connects, e.g. after waking up; but leave a screen
     * that was switched off by hand alone. */
    if (arrived && !ui_off_by_hand()) {
        ui_show_card(s_hosts[i].name, NULL, "CONNECTED", CARD_MS);
    }
    xSemaphoreGive(s_lock);
}

void hosts_set_tiles(int link, const tile_t *tiles)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = by_link(link);
    if (i >= 0) {
        memcpy(s_hosts[i].tiles, tiles, sizeof(s_hosts[i].tiles));
        /* Nothing on the current screen and you haven't picked it by hand:
         * follow the laptop that has something going on. */
        bool idle_screen = s_active < 0 || !has_tiles(s_active);
        if (i != s_active && idle_screen && has_tiles(i) && now - s_manual_us > MANUAL_HOLD_US) {
            switch_to_locked(i, now, true);
        } else {
            show_locked(now);
        }
    }
    xSemaphoreGive(s_lock);
}

void hosts_link_closed(int link)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = by_link(link);
    if (i >= 0) {
        s_hosts[i].used = false;
        if (s_active == i) {
            int list[LINK_COUNT];
            int n = live_list(list, now);
            s_active = -1;
            show_locked(now);
            if (n > 0) {
                switch_to_locked(list[0], now, true);
            }
        } else {
            show_locked(now);
        }
    }
    xSemaphoreGive(s_lock);
}

void hosts_cycle(int step)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_manual_us = now;
    int list[LINK_COUNT];
    int n = live_list(list, now);
    if (n == 0) {
        xSemaphoreGive(s_lock);
        ui_show_card("NO LAPTOPS", NULL, "CONNECTED", CARD_MS);
        return;
    }
    int pos = -1;
    for (int k = 0; k < n; k++) {
        if (list[k] == s_active) {
            pos = k;
        }
    }
    int next = pos < 0 ? 0 : ((pos + step) % n + n) % n;
    if (list[next] == s_active) {
        announce_locked(now); /* only one: still say which it is */
    } else {
        switch_to_locked(list[next], now, true);
    }
    xSemaphoreGive(s_lock);
}

int hosts_active_link(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int link = s_active >= 0 ? s_hosts[s_active].link : -1;
    xSemaphoreGive(s_lock);
    return link;
}

int hosts_count(void)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int list[LINK_COUNT];
    int n = live_list(list, now);
    xSemaphoreGive(s_lock);
    return n;
}

void hosts_tick(void)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_active >= 0 && !live(s_active, now)) {
        int list[LINK_COUNT];
        if (live_list(list, now) > 0) {
            switch_to_locked(list[0], now, true);
        }
    }
    show_locked(now); /* hosts that went quiet stop counting for the gutters */
    xSemaphoreGive(s_lock);
}
