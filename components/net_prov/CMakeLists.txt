idf_component_register(SRCS "net_prov.c"
                    INCLUDE_DIRS "include"
                    REQUIRES freertos esp_common
                    PRIV_REQUIRES esp_wifi esp_netif esp_event esp_timer nvs_flash
                                  esp_driver_gpio protocomm
                                  espressif__network_provisioning espressif__qrcode)
