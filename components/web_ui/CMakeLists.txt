idf_component_register(SRCS "web_ui.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_common
                    PRIV_REQUIRES esp_http_server esp_wifi esp_netif esp_timer esp_system
                                  app_update esp_app_format esp_psram heap mbedtls
                                  ota_update net_prov espressif__mdns
                    EMBED_TXTFILES "www/index.html")
