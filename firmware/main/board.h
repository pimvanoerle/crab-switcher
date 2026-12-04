#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define BOARD_LCD_W 480
#define BOARD_LCD_H 480

/* Brings up I2C, the PMIC, the panel and touch. ESP_ERR_NOT_FOUND: not this board. */
esp_err_t board_init(void);

/* Blocking blit of big-endian RGB565 pixels. x, y, w and h must be even. */
void board_draw(int x, int y, int w, int h, const uint16_t *pixels);

void board_set_brightness(uint8_t level);

bool board_has_touch(void);

/* True while a finger is down; x/y in screen coordinates, raw_* as reported (may be NULL). */
bool board_touch_read(int *x, int *y, int *raw_x, int *raw_y);

typedef enum { BOARD_KEY_BOOT, BOARD_KEY_IO10, BOARD_KEY_PWR } board_key_t;

/* BOOT and IO10: true while held. PWR: true once per short press (the PMIC debounces it;
 * a long press is the PMIC's own power-off). */
bool board_key_down(board_key_t key);

typedef struct {
    bool present;   /* a battery is connected */
    bool charging;
    bool usb;       /* USB power is in */
    int percent;    /* 0-100, -1 when unknown */
    int millivolts;
} board_battery_t;

bool board_battery(board_battery_t *out);
