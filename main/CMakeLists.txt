idf_component_register(
    SRCS "main.c" "musedive_host.c" "musedive_board.c" "musedive_console.c" "musedive_ota.c"
    PRIV_REQUIRES advp_core app_update bt nvs_flash esp_app_format esp_partition esp_timer
                  esp_driver_gpio esp_driver_uart esp_driver_usb_serial_jtag esp_hal_usb mbedtls)
