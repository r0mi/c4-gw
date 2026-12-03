idf_component_register(
    SRCS "main.c" "rs485.c" "gateway.c" "mbtcp.c" "web.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_wifi esp_netif esp_event nvs_flash
                  esp_http_server app_update esp_timer lwip)
