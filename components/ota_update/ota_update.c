/*
 * ota_update: streaming OTA writer with early image-header check and rollback support.
 */
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "esp_partition.h"

#include "ota_update.h"

static const char *TAG = "ota_update";

#define HEADER_LEN (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))

static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;

static bool s_active;
static esp_ota_handle_t s_handle;
static const esp_partition_t *s_target;
static uint8_t s_header[HEADER_LEN];
static size_t s_header_len;      /* bytes buffered until the header is checked */
static bool s_header_ok;
static size_t s_written;

static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void lock_init(void)
{
    /* Static creation cannot fail; the critical section makes first use thread-safe. */
    taskENTER_CRITICAL(&s_init_mux);
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    }
    taskEXIT_CRITICAL(&s_init_mux);
}

static esp_err_t check_header(void)
{
    const esp_image_header_t *img = (const esp_image_header_t *)s_header;
    const esp_app_desc_t *desc = (const esp_app_desc_t *)
        (s_header + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
    const esp_app_desc_t *running = esp_app_get_description();

    if (img->magic != ESP_IMAGE_HEADER_MAGIC) {
        ESP_LOGE(TAG, "Not an ESP app image (magic 0x%02x)", img->magic);
        return ESP_ERR_INVALID_VERSION;
    }
    if (img->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) {
        ESP_LOGE(TAG, "Image is for chip id %d, this is %d", img->chip_id, CONFIG_IDF_FIRMWARE_CHIP_ID);
        return ESP_ERR_INVALID_VERSION;
    }
    if (desc->magic_word != ESP_APP_DESC_MAGIC_WORD) {
        ESP_LOGE(TAG, "Image has no app description");
        return ESP_ERR_INVALID_VERSION;
    }
    if (strncmp(desc->project_name, running->project_name, sizeof(desc->project_name)) != 0) {
        ESP_LOGE(TAG, "Image is for project \"%.*s\", expected \"%s\"",
                 (int)sizeof(desc->project_name), desc->project_name, running->project_name);
        return ESP_ERR_INVALID_VERSION;
    }
    ESP_LOGI(TAG, "Incoming image: %s %.*s (running %s)", desc->project_name,
             (int)sizeof(desc->version), desc->version, running->version);
    return ESP_OK;
}

static void reset_state(void)
{
    s_active = false;
    s_handle = 0;
    s_target = NULL;
    s_header_len = 0;
    s_header_ok = false;
    s_written = 0;
}

esp_err_t ota_update_begin(void)
{
    lock_init();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;

    if (s_active) {
        err = ESP_ERR_INVALID_STATE;
        ESP_LOGW(TAG, "Update already in progress");
        goto out;
    }
    s_target = esp_ota_get_next_update_partition(NULL);
    if (!s_target) {
        err = ESP_ERR_NOT_FOUND;
        ESP_LOGE(TAG, "No OTA partition available");
        goto out;
    }
    /* Sequential writes erase sector by sector instead of the whole 4 MB slot up front,
     * so the caller (HTTP server task) is never blocked for seconds. */
    err = esp_ota_begin(s_target, OTA_WITH_SEQUENTIAL_WRITES, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
        reset_state();
        goto out;
    }
    s_active = true;
    ESP_LOGI(TAG, "Writing to partition %s at 0x%08" PRIx32, s_target->label, s_target->address);
out:
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t ota_update_write(const void *data, size_t len)
{
    lock_init();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    const uint8_t *p = data;

    if (!s_active) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }
    if (!s_header_ok) {
        size_t take = HEADER_LEN - s_header_len;
        if (take > len) {
            take = len;
        }
        memcpy(s_header + s_header_len, p, take);
        s_header_len += take;
        p += take;
        len -= take;
        if (s_header_len < HEADER_LEN) {
            goto out; /* need more bytes */
        }
        err = check_header();
        if (err != ESP_OK) {
            goto out;
        }
        s_header_ok = true;
        err = esp_ota_write(s_handle, s_header, HEADER_LEN);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
            goto out;
        }
        s_written += HEADER_LEN;
    }
    if (len) {
        err = esp_ota_write(s_handle, p, len);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
            goto out;
        }
        s_written += len;
    }
out:
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t ota_update_finish(void)
{
    lock_init();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err;

    if (!s_active) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }
    if (!s_header_ok) {
        ESP_LOGE(TAG, "Image too short (%u bytes)", (unsigned)s_header_len);
        esp_ota_abort(s_handle);
        reset_state();
        err = ESP_ERR_INVALID_SIZE;
        goto out;
    }
    err = esp_ota_end(s_handle); /* verifies the image; frees the handle either way */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Image verification failed: %s", esp_err_to_name(err));
        reset_state();
        goto out;
    }
    err = esp_ota_set_boot_partition(s_target);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Update written (%u bytes) to %s; restart to boot it",
                 (unsigned)s_written, s_target->label);
    }
    reset_state();
out:
    xSemaphoreGive(s_lock);
    return err;
}

void ota_update_abort(void)
{
    lock_init();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_active) {
        esp_err_t err = esp_ota_abort(s_handle);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_ota_abort: %s", esp_err_to_name(err));
        }
        ESP_LOGW(TAG, "Update aborted after %u bytes", (unsigned)s_written);
        reset_state();
    }
    xSemaphoreGive(s_lock);
}

bool ota_update_in_progress(void)
{
    return s_active;
}

bool ota_update_pending_verify(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

esp_err_t ota_update_mark_valid(void)
{
    if (!ota_update_pending_verify()) {
        return ESP_OK;
    }
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "New image confirmed, rollback cancelled");
    } else {
        ESP_LOGE(TAG, "esp_ota_mark_app_valid_cancel_rollback: %s", esp_err_to_name(err));
    }
    return err;
}
