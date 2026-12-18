idf_component_register(SRCS "failsafe.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_common
                    PRIV_REQUIRES drive esp_event esp_wifi freertos log)
