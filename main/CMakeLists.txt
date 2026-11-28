idf_component_register(
    SRCS "main.c" "rm67162.c" "wifi_scan.c" "ui.c"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_timer esp_wifi esp_netif esp_event nvs_flash lvgl__lvgl
)
