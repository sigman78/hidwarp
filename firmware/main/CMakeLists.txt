idf_component_register(
    SRCS "main.c" "ble_hid.c" "hid_gatt.c" "status_led.c" "button.c" "store.c"
    INCLUDE_DIRS "."
    REQUIRES kbd_core bt nvs_flash esp_driver_usb_serial_jtag esp_driver_gpio esp_driver_rmt esp_timer
             esp_app_format)
