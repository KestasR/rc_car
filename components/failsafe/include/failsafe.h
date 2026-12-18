#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * failsafe: stops the car when valid commands stop arriving.
 *
 * A one-shot FreeRTOS software timer (CONFIG_RC_FAILSAFE_TIMEOUT_MS) is
 * restarted by every valid drive or test command. When it expires, or when
 * the link is lost (Wi-Fi disconnect, WebSocket close) or an OTA upload
 * starts, the outputs are stopped and the failsafe is "tripped" until the
 * next valid command. It starts tripped: no command has arrived yet.
 */

/** Create the timer and watch for Wi-Fi disconnects. Call after net_prov_start(). */
esp_err_t failsafe_init(void);

/**
 * A valid command arrived: restart the timeout and clear the tripped state.
 * Not ESP_OK when the timeout cannot be guaranteed: the command must then be refused.
 */
esp_err_t failsafe_feed(void);

/** Stop the outputs now and report the failsafe as tripped. reason is logged. */
void failsafe_trip(const char *reason);

/** true while tripped (no valid command since the last stop). */
bool failsafe_tripped(void);

#ifdef __cplusplus
}
#endif
