#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the HTTP server (status page, /api/status, OTA upload,
 *        /drive phone control page and /ws WebSocket,
 *        re-provision) and advertise it over mDNS as <CONFIG_RC_HOSTNAME>.local.
 *
 * Call after the network is up.
 */
esp_err_t web_ui_start(void);

#ifdef __cplusplus
}
#endif
