idf_component_register(
    SRCS "main.c" "board.c" "ui.c" "hosts.c" "ble.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES json esp_timer esp_lcd esp_driver_i2c esp_driver_spi esp_driver_gpio
                  esp_driver_usb_serial_jtag vfs bt nvs_flash)
