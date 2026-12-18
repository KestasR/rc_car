/*
 * failsafe: software timer restarted by every valid command; timeout or link
 * loss -> drive_stop().
 */
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_wifi.h"

#include "drive.h"
#include "failsafe.h"

static const char *TAG = "failsafe";

static TimerHandle_t s_timer;
static volatile bool s_tripped = true;

void failsafe_trip(const char *reason)
{
    /* Stop first, whatever the state: a stop is cheap and always safe. */
    esp_err_t err = drive_stop();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "drive_stop: %s", esp_err_to_name(err));
    }
    if (s_timer) {
        xTimerStop(s_timer, 0);
    }
    if (!s_tripped) {
        s_tripped = true;
        ESP_LOGW(TAG, "Outputs stopped: %s", reason);
    }
}

static void timer_cb(TimerHandle_t t)
{
    failsafe_trip("command timeout");
}

esp_err_t failsafe_feed(void)
{
    if (!s_timer) {
        return ESP_ERR_INVALID_STATE;   /* no failsafe, no driving */
    }
    /* From a task, not an ISR. If the timer command queue is full the timer
     * keeps its old deadline, which only stops the car earlier. */
    if (xTimerReset(s_timer, 0) != pdPASS) {
        ESP_LOGW(TAG, "Timer reset not queued");
        return ESP_ERR_TIMEOUT;
    }
    if (s_tripped) {
        s_tripped = false;
        ESP_LOGI(TAG, "Commands arriving, failsafe released");
    }
    return ESP_OK;
}

bool failsafe_tripped(void)
{
    return s_tripped;
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    failsafe_trip("Wi-Fi disconnected");
}

esp_err_t failsafe_init(void)
{
    ESP_RETURN_ON_FALSE(s_timer == NULL, ESP_ERR_INVALID_STATE, TAG, "already initialized");
    TimerHandle_t t = xTimerCreate("failsafe", pdMS_TO_TICKS(CONFIG_RC_FAILSAFE_TIMEOUT_MS),
                                   pdFALSE, NULL, timer_cb);
    ESP_RETURN_ON_FALSE(t, ESP_ERR_NO_MEM, TAG, "timer");
    esp_err_t err = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_event, NULL);
    if (err != ESP_OK) {
        xTimerDelete(t, 0);
        ESP_LOGE(TAG, "Wi-Fi event handler: %s", esp_err_to_name(err));
        return err;
    }
    s_timer = t;
    ESP_LOGI(TAG, "Timeout %d ms", CONFIG_RC_FAILSAFE_TIMEOUT_MS);
    return ESP_OK;
}
