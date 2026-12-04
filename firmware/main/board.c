/*
 * Board support for the Waveshare ESP32-C6-Touch-AMOLED-2.16:
 * 480x480 CO5300 AMOLED over QSPI, CST9220 touch (CST9217 protocol) and an
 * AXP2101 PMIC, both on one I2C bus.
 *
 * Buttons (from the schematic): BOOT is GPIO9, the side key marked IO10 is
 * GPIO10, and PWR goes to the PMIC, which reports short presses over I2C (its
 * IRQ line is not wired to the ESP32, so it is polled).
 *
 * Panel bring-up comes from matter-debugger, where it runs on this board.
 */
#include "board.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_sh8601.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define TAG "board"

#define PIN_I2C_SCL 7
#define PIN_I2C_SDA 8
#define PIN_LCD_CLK 0
#define PIN_LCD_D0 1
#define PIN_LCD_D1 2
#define PIN_LCD_D2 3
#define PIN_LCD_D3 4
#define PIN_LCD_CS 15 /* Waveshare's user_config.h says 5: wrong on this board */
#define PIN_TOUCH_RST 11
#define PIN_BOOT_BUTTON 9
#define PIN_IO10_BUTTON 10

#define PMIC_ADDR 0x34
#define PMIC_REG_STATUS1 0x00   /* bit5: VBUS good, bit3: battery present */
#define PMIC_REG_STATUS2 0x01   /* bits 6:5: 01 charging, 10 discharging */
#define PMIC_REG_GAUGE_CTRL 0x18 /* bit3: fuel gauge on */
#define PMIC_REG_ADC_ENABLE 0x30 /* bit0: battery voltage */
#define PMIC_REG_VBAT_H 0x34
#define PMIC_REG_VBAT_L 0x35
#define PMIC_REG_IRQ_EN2 0x41
#define PMIC_REG_IRQ_STATUS2 0x49 /* bit3: PWR short press, bit2: long press; write 1 to clear */
#define PMIC_IRQ_PKEY_SHORT 0x08
#define PMIC_REG_CHG_CURRENT 0x62 /* 0-8: 25 mA steps, 9-16: 300-1000 mA */
#define PMIC_REG_CHG_VOLTAGE 0x64 /* bits 2:0, 3 = 4.2 V */
#define PMIC_REG_BAT_PERCENT 0xA4
#define PMIC_REG_LDO_ONOFF 0x90
#define PMIC_REG_ALDO3_VOLT 0x94 /* 0.5 V + 0.1 V per step */
#define PMIC_ALDO3_BIT 0x04

/* The battery's capacity is unknown (whatever came with the board), so charge
 * gently: 200 mA is within 1C for any cell from 200 mAh up. */
#define PMIC_CHARGE_CODE 8 /* 200 mA */
#define PMIC_CHARGE_4V2 3

#define TOUCH_ADDR 0x5A
#define TOUCH_ACK 0xAB

/* Touch axes relative to the screen: swap, then mirror x (checked with real taps; Waveshare's example says mirror y). */
#define TOUCH_SWAP_XY 1
#define TOUCH_MIRROR_X 1
#define TOUCH_MIRROR_Y 0

#define CHUNK_ROWS 40
#define LCD_OPCODE_WRITE_CMD 0x02

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_touch;
static i2c_master_dev_handle_t s_pmic;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_flushed;

static bool on_flush_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *data, void *ctx)
{
    (void)io;
    (void)data;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flushed, &woken);
    return woken == pdTRUE;
}

static esp_err_t pmic_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(dev, buf, sizeof(buf), 200);
}

static esp_err_t pmic_read(uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(s_pmic, &reg, 1, value, 1, 200);
}

/* Battery sensing, the PWR key and a charge current that suits a small cell. */
static void pmic_setup(void)
{
    uint8_t v;
    if (pmic_read(PMIC_REG_GAUGE_CTRL, &v) == ESP_OK) {
        pmic_write(s_pmic, PMIC_REG_GAUGE_CTRL, v | 0x08);
    }
    if (pmic_read(PMIC_REG_ADC_ENABLE, &v) == ESP_OK) {
        pmic_write(s_pmic, PMIC_REG_ADC_ENABLE, v | 0x01);
    }
    if (pmic_read(PMIC_REG_IRQ_EN2, &v) == ESP_OK) {
        pmic_write(s_pmic, PMIC_REG_IRQ_EN2, v | PMIC_IRQ_PKEY_SHORT);
    }
    pmic_write(s_pmic, PMIC_REG_IRQ_STATUS2, 0xFF); /* forget presses from before boot */
    if (pmic_read(PMIC_REG_CHG_CURRENT, &v) == ESP_OK) {
        ESP_LOGI(TAG, "charge current code was %d, setting %d", v & 0x1F, PMIC_CHARGE_CODE);
        pmic_write(s_pmic, PMIC_REG_CHG_CURRENT, (v & ~0x1F) | PMIC_CHARGE_CODE);
    }
    if (pmic_read(PMIC_REG_CHG_VOLTAGE, &v) == ESP_OK) {
        pmic_write(s_pmic, PMIC_REG_CHG_VOLTAGE, (v & ~0x07) | PMIC_CHARGE_4V2);
    }
}

/* The panel's supply (ALDO3) doubles as its reset: switch it off and on. */
static esp_err_t panel_power_cycle(void)
{
    i2c_master_dev_handle_t pmic = s_pmic;
    uint8_t reg = PMIC_REG_LDO_ONOFF, onoff = 0;
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(pmic, &reg, 1, &onoff, 1, 200), TAG, "pmic read");
    ESP_RETURN_ON_ERROR(pmic_write(pmic, PMIC_REG_ALDO3_VOLT, (3300 - 500) / 100), TAG, "aldo3 volt");
    ESP_RETURN_ON_ERROR(pmic_write(pmic, PMIC_REG_LDO_ONOFF, onoff & ~PMIC_ALDO3_BIT), TAG, "aldo3 off");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(pmic_write(pmic, PMIC_REG_LDO_ONOFF, onoff | PMIC_ALDO3_BIT), TAG, "aldo3 on");
    vTaskDelay(pdMS_TO_TICKS(100));
    return ESP_OK;
}

static const sh8601_lcd_init_cmd_t s_init_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 600},
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x36, (uint8_t[]){0x30}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x29, (uint8_t[]){0x00}, 0, 100},
};

static esp_err_t panel_init(void)
{
    spi_bus_config_t spi_cfg = {
        .sclk_io_num = PIN_LCD_CLK,
        .data0_io_num = PIN_LCD_D0,
        .data1_io_num = PIN_LCD_D1,
        .data2_io_num = PIN_LCD_D2,
        .data3_io_num = PIN_LCD_D3,
        .max_transfer_sz = BOARD_LCD_W * CHUNK_ROWS * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &spi_cfg, SPI_DMA_CH_AUTO), TAG, "spi");

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 1,
        .on_color_trans_done = on_flush_done,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags.quad_mode = true,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &s_io), TAG, "panel io");

    sh8601_vendor_config_t vendor = {
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
        .flags.use_qspi_interface = 1,
    };
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_sh8601(s_io, &panel_cfg, &s_panel), TAG, "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    return ESP_OK;
}

static esp_err_t touch_init(void)
{
    gpio_config_t rst = {.pin_bit_mask = 1ULL << PIN_TOUCH_RST, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&rst), TAG, "touch rst");
    gpio_set_level(PIN_TOUCH_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_TOUCH_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(80));

    if (i2c_master_probe(s_bus, TOUCH_ADDR, 100) != ESP_OK) {
        ESP_LOGW(TAG, "no touch controller at 0x%02x", TOUCH_ADDR);
        return ESP_ERR_NOT_FOUND;
    }
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = TOUCH_ADDR, .scl_speed_hz = 400000};
    return i2c_master_bus_add_device(s_bus, &cfg, &s_touch);
}

esp_err_t board_init(void)
{
    s_flushed = xSemaphoreCreateBinary();

    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .scl_io_num = PIN_I2C_SCL,
        .sda_io_num = PIN_I2C_SDA,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &s_bus), TAG, "i2c");
    if (i2c_master_probe(s_bus, PMIC_ADDR, 100) != ESP_OK) {
        return ESP_ERR_NOT_FOUND; /* not this board */
    }
    i2c_device_config_t pmic_cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = PMIC_ADDR, .scl_speed_hz = 100000};
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &pmic_cfg, &s_pmic), TAG, "pmic");
    ESP_RETURN_ON_ERROR(panel_power_cycle(), TAG, "panel power");
    pmic_setup();
    ESP_RETURN_ON_ERROR(panel_init(), TAG, "panel");
    touch_init(); /* the screen is still useful without touch */

    gpio_config_t keys = {
        .pin_bit_mask = (1ULL << PIN_BOOT_BUTTON) | (1ULL << PIN_IO10_BUTTON),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&keys);
    return ESP_OK;
}

void board_draw(int x, int y, int w, int h, const uint16_t *pixels)
{
    for (int row = 0; row < h; row += CHUNK_ROWS) {
        int rows = h - row < CHUNK_ROWS ? h - row : CHUNK_ROWS;
        if (esp_lcd_panel_draw_bitmap(s_panel, x, y + row, x + w, y + row + rows, pixels + row * w) == ESP_OK) {
            xSemaphoreTake(s_flushed, pdMS_TO_TICKS(500));
        }
    }
}

void board_set_brightness(uint8_t level)
{
    if (s_io) {
        esp_lcd_panel_io_tx_param(s_io, (LCD_OPCODE_WRITE_CMD << 24) | (0x51 << 8), &level, 1);
    }
}

bool board_has_touch(void)
{
    return s_touch != NULL;
}

bool board_touch_read(int *x, int *y, int *raw_x, int *raw_y)
{
    if (!s_touch) {
        return false;
    }
    uint8_t reg[2] = {0xD0, 0x00};
    uint8_t d[10] = {0};
    if (i2c_master_transmit(s_touch, reg, sizeof(reg), 50) != ESP_OK) {
        return false;
    }
    if (i2c_master_receive(s_touch, d, sizeof(d), 50) != ESP_OK) {
        return false;
    }
    /* Hand the frame back to the controller (Hynitron's reference does this). */
    uint8_t ack[3] = {0xD0, 0x00, TOUCH_ACK};
    i2c_master_transmit(s_touch, ack, sizeof(ack), 50);

    if (d[6] != TOUCH_ACK || (d[5] & 0x7F) == 0 || (d[0] & 0x0F) != 0x06) {
        return false;
    }
    int rx = (d[1] << 4) | (d[3] >> 4);
    int ry = (d[2] << 4) | (d[3] & 0x0F);
    if (raw_x) {
        *raw_x = rx;
    }
    if (raw_y) {
        *raw_y = ry;
    }
    int tx = TOUCH_SWAP_XY ? ry : rx;
    int ty = TOUCH_SWAP_XY ? rx : ry;
    if (TOUCH_MIRROR_X) {
        tx = BOARD_LCD_W - 1 - tx;
    }
    if (TOUCH_MIRROR_Y) {
        ty = BOARD_LCD_H - 1 - ty;
    }
    *x = tx < 0 ? 0 : (tx >= BOARD_LCD_W ? BOARD_LCD_W - 1 : tx);
    *y = ty < 0 ? 0 : (ty >= BOARD_LCD_H ? BOARD_LCD_H - 1 : ty);
    return true;
}

bool board_key_down(board_key_t key)
{
    switch (key) {
    case BOARD_KEY_BOOT: return gpio_get_level(PIN_BOOT_BUTTON) == 0;
    case BOARD_KEY_IO10: return gpio_get_level(PIN_IO10_BUTTON) == 0;
    case BOARD_KEY_PWR: {
        /* The PMIC latches a short press; reading clears it. */
        uint8_t v = 0;
        if (!s_pmic || pmic_read(PMIC_REG_IRQ_STATUS2, &v) != ESP_OK || !(v & PMIC_IRQ_PKEY_SHORT)) {
            return false;
        }
        pmic_write(s_pmic, PMIC_REG_IRQ_STATUS2, PMIC_IRQ_PKEY_SHORT);
        return true;
    }
    }
    return false;
}

bool board_battery(board_battery_t *out)
{
    memset(out, 0, sizeof(*out));
    out->percent = -1;
    uint8_t s1, s2, hi, lo, pct;
    if (!s_pmic || pmic_read(PMIC_REG_STATUS1, &s1) != ESP_OK || pmic_read(PMIC_REG_STATUS2, &s2) != ESP_OK) {
        return false;
    }
    out->usb = (s1 & 0x20) != 0;
    out->present = (s1 & 0x08) != 0;
    out->charging = ((s2 >> 5) & 0x03) == 0x01;
    if (!out->present) {
        return true;
    }
    if (pmic_read(PMIC_REG_VBAT_H, &hi) == ESP_OK && pmic_read(PMIC_REG_VBAT_L, &lo) == ESP_OK) {
        out->millivolts = ((hi & 0x3F) << 8) | lo;
    }
    if (pmic_read(PMIC_REG_BAT_PERCENT, &pct) == ESP_OK && pct <= 100) {
        out->percent = pct;
    } else if (out->millivolts > 0) {
        /* Rough LiPo curve if the gauge has nothing: 3.4 V empty, 4.1 V full. */
        int p = (out->millivolts - 3400) * 100 / 700;
        out->percent = p < 0 ? 0 : (p > 100 ? 100 : p);
    }
    return true;
}
