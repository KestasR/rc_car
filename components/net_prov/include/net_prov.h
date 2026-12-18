#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Bring up NVS, netif, the default event loop and Wi-Fi STA.
 *
 * If no Wi-Fi credentials are stored, starts BLE provisioning (security 2,
 * device name PROV_RCCAR_XXXXXX) and prints the QR code for the ESP BLE
 * Provisioning app. Otherwise connects to the stored network and keeps
 * reconnecting with backoff. Also starts the re-provision button watcher.
 *
 * Call once, from app_main.
 */
esp_err_t net_prov_start(void);

/**
 * @brief Wait until the station has an IP address.
 *
 * @param timeout ticks to wait (portMAX_DELAY to wait forever)
 * @return true if connected
 */
bool net_prov_wait_connected(TickType_t timeout);

/** @brief true while the station has an IP address. */
bool net_prov_is_connected(void);

/**
 * @brief Forget the stored Wi-Fi credentials and restart into provisioning.
 *
 * Does not return on success.
 */
esp_err_t net_prov_reprovision(void);

#ifdef __cplusplus
}
#endif
