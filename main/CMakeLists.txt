idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES drive failsafe net_prov ota_update web_ui esp_system esp_psram spi_flash esp_app_format log)
