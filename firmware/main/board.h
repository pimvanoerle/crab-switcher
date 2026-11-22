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

bool board_boot_pressed(void);
