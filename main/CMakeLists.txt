idf_component_register(
    SRC_DIRS  "."
    INCLUDE_DIRS "."
    REQUIRES esp_lcd esp_driver_spi esp_driver_ledc esp_wifi esp_http_server json nvs_flash esp_netif esp_timer
)
