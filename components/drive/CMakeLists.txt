idf_component_register(SRCS "drive.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_common freertos
                    PRIV_REQUIRES esp_driver_ledc log)
