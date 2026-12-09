idf_component_register(SRCS "main.c" "mjpeg_probe.c"
                       PRIV_REQUIRES esp_event esp_http_client esp_netif esp_timer esp_wifi mbedtls nvs_flash lwip microlink)
