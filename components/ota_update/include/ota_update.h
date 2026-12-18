#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Streaming OTA writer. One update at a time:
 *   ota_update_begin() -> ota_update_write() ... -> ota_update_finish()
 * or ota_update_abort() on any error. The transport (HTTP upload today,
 * HTTPS pull later) only feeds bytes.
 */

/** Start writing into the next OTA slot. ESP_ERR_INVALID_STATE if an update is running. */
esp_err_t ota_update_begin(void);

/**
 * Write the next chunk. The image header (chip and project name) is checked
 * as soon as enough bytes have arrived; ESP_ERR_INVALID_VERSION on mismatch.
 */
esp_err_t ota_update_write(const void *data, size_t len);

/** Validate the whole image and make it the boot partition. Restart afterwards. */
esp_err_t ota_update_finish(void);

/** Abandon the running update (safe to call when none is running). */
void ota_update_abort(void);

/** true while an update is being written. */
bool ota_update_in_progress(void);

/**
 * Confirm the running image after an update. Until this is called, a reset
 * rolls back to the previous image. No-op if the image is already confirmed.
 */
esp_err_t ota_update_mark_valid(void);

/** true if the running image was just updated and is not confirmed yet. */
bool ota_update_pending_verify(void);

#ifdef __cplusplus
}
#endif
