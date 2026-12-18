idf_component_register(SRCS "web_ui.c" "ws_drive.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_common
                    PRIV_REQUIRES esp_http_server esp_wifi esp_netif esp_timer esp_system
                                  app_update esp_app_format esp_psram heap mbedtls
                                  ota_update net_prov drive failsafe
                                  espressif__mdns espressif__cjson
                    EMBED_TXTFILES "www/index.html" "www/drive.html")
