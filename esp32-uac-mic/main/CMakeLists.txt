idf_component_register(SRCS "main.c" "es7210.c" "st7305.c" "ui.c"
                        INCLUDE_DIRS "."
                        REQUIRES esp_ringbuf esp_driver_i2c esp_driver_i2s esp_driver_spi esp_driver_gpio esp_lcd esp_timer usb_device_uac espressif__tinyusb app_update)
