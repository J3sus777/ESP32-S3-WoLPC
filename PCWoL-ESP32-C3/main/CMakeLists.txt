idf_component_register(SRCS "main.cpp" "settings.cpp" "wol.cpp" "web_cfg.cpp" "pc_monitor.cpp" "reset_button.cpp"
                            "status_led.cpp" "diag.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES esp_http_server nvs_flash esp_netif esp_event esp_timer lwip esp_wifi
                                esp_driver_gpio mbedtls heap esp_system)
