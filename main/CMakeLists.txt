idf_component_register(SRCS "main.cpp"
                            "boot_diagnostics.cpp"
                            "terminal.cpp"
                            "sixel_graphics.cpp"
                            "display.cpp"
                            "bell_notification.cpp"
                            "usb_serial.cpp"
                            "porta_uart.cpp"
                            "mbus_uart.cpp"
                            "serial_transport.cpp"
                            "settings.cpp"
                            "settings_ui.cpp"
                            "ime_skk.cpp"
                            "ime_ui.cpp"
                            "dictionary_ui.cpp"
                            "dictionary_transfer.cpp"
                            "sd_dictionary.cpp"
                            "sd_serial_log.cpp"
                            "file_transfer.cpp"
                            "file_transfer_ui.cpp"
                            "file_transfer_plain.cpp"
                            "file_transfer_autodetect.cpp"
                            "file_transfer_xymodem.cpp"
                            "file_transfer_zmodem.cpp"
                            "file_transfer_store.cpp"
                            "file_transfer_names.cpp"
                            "fonts/lv_font_cjk_16.c"
                            "fonts/lv_font_cjk_28.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_timer esp_app_format hal soc esp_driver_uart esp_driver_sdmmc esp_driver_i2s esp_driver_i2c m5_tab5_component i2c_bus m5_tab5_keyboard_component nvs_flash spiffs fatfs espressif__esp_codec_dev)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error=missing-field-initializers)

# Bundle the read-only UTF-8/LF system and TAB5 supplementary SKK dictionaries
# into the `skk` SPIFFS partition. The separate `userdict` partition is writable at runtime
# and therefore remains intact when the bundled dictionary image is reflashed.
spiffs_create_partition_image(skk "${CMAKE_CURRENT_LIST_DIR}/../assets" FLASH_IN_PROJECT)
