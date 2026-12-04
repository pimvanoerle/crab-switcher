#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The Bluetooth LE link: the same JSON lines as USB, over one GATT service.
 * Each connection is its own link (1..LINK_COUNT-1), so several laptops can be
 * connected at once.
 */

typedef struct {
    void (*on_line)(int link, const char *line, size_t len); /* one complete line, no newline */
    void (*on_closed)(int link);
    void (*on_passkey)(uint32_t passkey);                    /* show this code on screen */
    void (*on_paired)(bool ok);
} ble_callbacks_t;

void ble_start(const ble_callbacks_t *callbacks);

/* Send one line (a newline is added). False if the link is not connected and subscribed. */
bool ble_send(int link, const char *text, size_t len);

/* The name it advertises, e.g. "crab-switcher-1A2B". */
const char *ble_name(void);
