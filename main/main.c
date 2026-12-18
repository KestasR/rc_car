#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_app_desc.h"
#include "esp_idf_version.h"
#include "esp_system.h"

#include "drive.h"
#include "failsafe.h"
#include "net_prov.h"
#include "ota_update.h"
#include "web_ui.h"

static const char *TAG = "rc_car";

static void log_system_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);

    uint32_t flash_size = 0;
    esp_err_t err = esp_flash_get_size(NULL, &flash_size);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_flash_get_size: %s", esp_err_to_name(err));
    }

    const esp_app_desc_t *app = esp_app_get_description();

    ESP_LOGI(TAG, "%s v%s, built %s %s", app->project_name, app->version, app->date, app->time);
    ESP_LOGI(TAG, "ESP-IDF %s", esp_get_idf_version());
    ESP_LOGI(TAG, "%s rev v%d.%d, %d cores, flash %" PRIu32 " MB, PSRAM %u MB",
             CONFIG_IDF_TARGET, chip.revision / 100, chip.revision % 100, chip.cores,
             flash_size / (1024 * 1024),
             (unsigned)(esp_psram_get_size() / (1024 * 1024)));
}

void app_main(void)
{
    log_system_info();

    /* Motor outputs low before anything else, Wi-Fi included. A failure is not
     * fatal: the outputs stay low and the car can still be updated over the air. */
    esp_err_t err = drive_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Drive not available: %s", esp_err_to_name(err));
    }

    /* Without networking the car cannot be controlled or updated. */
    ESP_ERROR_CHECK(net_prov_start());

    /* Needs the event loop created by net_prov_start(). Without it every drive
     * command is refused, but the image can still be replaced. */
    err = failsafe_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failsafe not available: %s", esp_err_to_name(err));
    }

    if (ota_update_pending_verify()) {
        ESP_LOGW(TAG, "Running a new image: it is confirmed once the network and web UI are up, "
                 "a reset before that rolls back");
    }

    net_prov_wait_connected(portMAX_DELAY);
    ESP_LOGI(TAG, "Network ready");

    err = web_ui_start();
    if (err != ESP_OK) {
        /* Without the web UI a new image could never be replaced over the air:
         * leave it unconfirmed so the next reset rolls back. */
        ESP_LOGE(TAG, "Web UI failed to start: %s", esp_err_to_name(err));
        return;
    }

    /* Network and web UI work, so this image can receive the next update: keep it. */
    err = ota_update_mark_valid();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not confirm the running image: %s", esp_err_to_name(err));
    }
}
