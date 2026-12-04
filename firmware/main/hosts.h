#pragma once

#include <stdbool.h>

#include "ui.h"

/* Links: how a host reaches the display. 0 is USB, 1.. are BLE connections. */
#define LINK_USB 0
#define LINK_COUNT 4

void hosts_init(void);

/* Every message from a link keeps its host alive. Only messages that are about a
 * laptop (hello, tiles) may create one: a standby link that only pings is not a laptop. */
void hosts_seen(int link, bool create);

/* The host tells us who it is (a stable id and a name to show). The same id on a
 * new link is the same laptop, e.g. moving from USB to Bluetooth. */
void hosts_hello(int link, const char *id, const char *name);

void hosts_set_tiles(int link, const tile_t *tiles);

/* The link went away (unplugged, disconnected): forget its host. */
void hosts_link_closed(int link);

/* Show the next (+1) or previous (-1) laptop, with a card naming it. */
void hosts_cycle(int step);

/* The link of the host on screen, or -1. Taps go there. */
int hosts_active_link(void);

int hosts_count(void);

/* About once a second: moves off a host that went quiet when another is around. */
void hosts_tick(void);
