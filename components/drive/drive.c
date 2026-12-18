/*
 * drive: differential mixer and L9110S output control on four LEDC channels.
 *
 * The API functions only post to s_queue. drive_task() is the only code that
 * touches LEDC, so the safety rules (never both inputs of a motor active,
 * pause when reversing) are enforced in one place, in apply_outputs().
 */
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_check.h"
#include "driver/ledc.h"

#include "drive.h"

static const char *TAG = "drive";

/* Flash (26-32), octal PSRAM (33-37), USB (19-20), UART0 console (43-44) and
 * strapping pins (0, 3, 45, 46) must not drive a motor input. */
#define PIN_USABLE(p) (!((p) >= 26 && (p) <= 37) && (p) != 19 && (p) != 20 && (p) != 43 && \
                       (p) != 44 && (p) != 0 && (p) != 3 && (p) != 45 && (p) != 46)
_Static_assert(PIN_USABLE(CONFIG_RC_DRIVE_GPIO_LA), "RC_DRIVE_GPIO_LA is a reserved pin");
_Static_assert(PIN_USABLE(CONFIG_RC_DRIVE_GPIO_LB), "RC_DRIVE_GPIO_LB is a reserved pin");
_Static_assert(PIN_USABLE(CONFIG_RC_DRIVE_GPIO_RA), "RC_DRIVE_GPIO_RA is a reserved pin");
_Static_assert(PIN_USABLE(CONFIG_RC_DRIVE_GPIO_RB), "RC_DRIVE_GPIO_RB is a reserved pin");
_Static_assert(CONFIG_RC_DRIVE_GPIO_LA != CONFIG_RC_DRIVE_GPIO_LB &&
               CONFIG_RC_DRIVE_GPIO_LA != CONFIG_RC_DRIVE_GPIO_RA &&
               CONFIG_RC_DRIVE_GPIO_LA != CONFIG_RC_DRIVE_GPIO_RB &&
               CONFIG_RC_DRIVE_GPIO_LB != CONFIG_RC_DRIVE_GPIO_RA &&
               CONFIG_RC_DRIVE_GPIO_LB != CONFIG_RC_DRIVE_GPIO_RB &&
               CONFIG_RC_DRIVE_GPIO_RA != CONFIG_RC_DRIVE_GPIO_RB,
               "The four motor GPIOs must be different");

#define PWM_SPEED_MODE   LEDC_LOW_SPEED_MODE
#define PWM_TIMER        LEDC_TIMER_0
#define PWM_RESOLUTION   LEDC_TIMER_10_BIT
#define PWM_FULL         (1u << 10)          /* duty value for 100 % */

#define QUEUE_LEN        16
#define TASK_STACK       3072
#define TASK_PRIO        10                  /* above the HTTP server (5) */

/* Both inputs low between directions. Much longer than one PWM period
 * (50 us at 20 kHz), and LEDC only latches a new duty at the end of the
 * current period, so the gap is always longer than one full period. */
#define REVERSE_PAUSE_MS 20

#if CONFIG_RC_DRIVE_INVERT_LEFT
#define INVERT_LEFT_STR ", left inverted"
#else
#define INVERT_LEFT_STR ""
#endif
#if CONFIG_RC_DRIVE_INVERT_RIGHT
#define INVERT_RIGHT_STR ", right inverted"
#else
#define INVERT_RIGHT_STR ""
#endif

static const int s_gpio[DRIVE_CH_COUNT] = {
    CONFIG_RC_DRIVE_GPIO_LA, CONFIG_RC_DRIVE_GPIO_LB,
    CONFIG_RC_DRIVE_GPIO_RA, CONFIG_RC_DRIVE_GPIO_RB,
};
static const ledc_channel_t s_ledc[DRIVE_CH_COUNT] = {
    LEDC_CHANNEL_0, LEDC_CHANNEL_1, LEDC_CHANNEL_2, LEDC_CHANNEL_3,
};
static const char *const s_names[DRIVE_CH_COUNT] = { "LA", "LB", "RA", "RB" };

typedef enum { ITEM_STOP, ITEM_DRIVE, ITEM_TEST, ITEM_MODE } item_type_t;

typedef struct {
    item_type_t type;
    union {
        drive_cmd_t drive;
        struct {
            drive_ch_t ch;
            uint16_t duty;
        } test;
        drive_mode_t mode;
        uint32_t stop_seq;
    };
} item_t;

static QueueHandle_t s_queue;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint16_t s_out[DRIVE_CH_COUNT];      /* applied duties; written by drive_task only */
static volatile drive_mode_t s_mode = DRIVE_MODE_DRIVE;
static uint32_t s_stop_seq_posted;          /* guarded by s_lock */
static volatile uint32_t s_stop_seq_done;

/* ---------- hardware (drive task only, after init) ---------- */

static uint16_t cap_duty(uint32_t duty)
{
    if (duty > DRIVE_CMD_MAX) {
        duty = DRIVE_CMD_MAX;
    }
    return (uint16_t)(duty * CONFIG_RC_DRIVE_MAX_DUTY_PCT / 100);
}

static void set_applied(drive_ch_t ch, uint16_t duty)
{
    taskENTER_CRITICAL(&s_lock);
    s_out[ch] = duty;
    taskEXIT_CRITICAL(&s_lock);
}

static esp_err_t hw_write(drive_ch_t ch, uint16_t duty)
{
    uint32_t hw = (uint32_t)duty * PWM_FULL / DRIVE_CMD_MAX;
    esp_err_t err = ledc_set_duty(PWM_SPEED_MODE, s_ledc[ch], hw);
    if (err == ESP_OK) {
        err = ledc_update_duty(PWM_SPEED_MODE, s_ledc[ch]);
    }
    if (err == ESP_OK) {
        set_applied(ch, duty);
    }
    return err;
}

/* Error path: force every output to its idle level (low) at once. */
static void hw_all_off(void)
{
    for (int ch = 0; ch < DRIVE_CH_COUNT; ch++) {
        esp_err_t err = ledc_stop(PWM_SPEED_MODE, s_ledc[ch], 0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ledc_stop %s: %s", s_names[ch], esp_err_to_name(err));
        }
        set_applied(ch, 0);
    }
}

/*
 * Apply a full set of target duties (already capped). The only function that
 * changes outputs during normal operation, so all output rules live here.
 */
static void apply_outputs(const uint16_t target_in[DRIVE_CH_COUNT])
{
    uint16_t t[DRIVE_CH_COUNT];
    memcpy(t, target_in, sizeof(t));

    bool pause = false;
    esp_err_t err = ESP_OK;
    for (int a = 0; a < DRIVE_CH_COUNT; a += 2) {
        int b = a + 1;
        /* Rule 1: never both inputs of one motor active. */
        if (t[a] && t[b]) {
            ESP_LOGE(TAG, "Both inputs of motor %s requested, stopping it", a == 0 ? "L" : "R");
            t[a] = t[b] = 0;
        }
        /* Rule 2: changing direction passes through both-low. */
        if ((s_out[a] && t[b]) || (s_out[b] && t[a])) {
            if (err == ESP_OK) {
                err = hw_write(a, 0);
            }
            if (err == ESP_OK) {
                err = hw_write(b, 0);
            }
            pause = true;
        }
    }
    if (err == ESP_OK && pause) {
        TickType_t ticks = pdMS_TO_TICKS(REVERSE_PAUSE_MS);
        vTaskDelay(ticks < 2 ? 2 : ticks);
    }

    /* Outputs going to 0 first, then the ones turning on. */
    for (int pass = 0; pass < 2 && err == ESP_OK; pass++) {
        for (int ch = 0; ch < DRIVE_CH_COUNT && err == ESP_OK; ch++) {
            if ((pass == 0) == (t[ch] == 0) && s_out[ch] != t[ch]) {
                err = hw_write(ch, t[ch]);
            }
        }
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LEDC update failed, all outputs off");
        hw_all_off();
    }
}

static void all_off(void)
{
    static const uint16_t zero[DRIVE_CH_COUNT] = { 0 };
    apply_outputs(zero);
}

static uint16_t speed_to_duty(int32_t speed)
{
    return cap_duty((uint32_t)(speed < 0 ? -speed : speed));
}

static int32_t clamp_cmd(int32_t v)
{
    return v > DRIVE_CMD_MAX ? DRIVE_CMD_MAX : (v < -DRIVE_CMD_MAX ? -DRIVE_CMD_MAX : v);
}

static void do_drive(drive_cmd_t cmd)
{
    int32_t t = clamp_cmd(cmd.throttle);
    int32_t s = clamp_cmd(cmd.steering);
    int32_t left = t + s;
    int32_t right = t - s;

    /* Scale both down by the same factor so the left/right ratio is kept. */
    int32_t m = abs(left) > abs(right) ? abs(left) : abs(right);
    if (m > DRIVE_CMD_MAX) {
        left = left * DRIVE_CMD_MAX / m;
        right = right * DRIVE_CMD_MAX / m;
    }
#if CONFIG_RC_DRIVE_INVERT_LEFT
    left = -left;
#endif
#if CONFIG_RC_DRIVE_INVERT_RIGHT
    right = -right;
#endif

    /* L9110S: forward = PWM on IA, IB low; reverse = IA low, PWM on IB; 0 = both low. */
    uint16_t target[DRIVE_CH_COUNT] = {
        [DRIVE_CH_LA] = left > 0 ? speed_to_duty(left) : 0,
        [DRIVE_CH_LB] = left < 0 ? speed_to_duty(left) : 0,
        [DRIVE_CH_RA] = right > 0 ? speed_to_duty(right) : 0,
        [DRIVE_CH_RB] = right < 0 ? speed_to_duty(right) : 0,
    };
    apply_outputs(target);
}

static void do_test(drive_ch_t ch, uint16_t duty)
{
    uint16_t target[DRIVE_CH_COUNT];
    memcpy(target, s_out, sizeof(target));
    target[ch] = cap_duty(duty);
    if (target[ch]) {
        target[ch ^ 1] = 0;   /* the other input of the same motor */
    }
    apply_outputs(target);
}

static void drive_task(void *arg)
{
    item_t it;
    for (;;) {
        if (xQueueReceive(s_queue, &it, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (it.type) {
        case ITEM_STOP:
            all_off();
            s_stop_seq_done = it.stop_seq;
            break;
        case ITEM_MODE:
            all_off();
            if (s_mode != it.mode) {
                s_mode = it.mode;
                ESP_LOGI(TAG, "Mode: %s", it.mode == DRIVE_MODE_TEST ? "test" : "drive");
            }
            break;
        case ITEM_DRIVE:
            if (s_mode == DRIVE_MODE_DRIVE) {
                do_drive(it.drive);
            } else {
                ESP_LOGD(TAG, "Drive command ignored in test mode");
            }
            break;
        case ITEM_TEST:
            if (s_mode == DRIVE_MODE_TEST) {
                do_test(it.test.ch, it.test.duty);
            } else {
                ESP_LOGD(TAG, "Test command ignored in drive mode");
            }
            break;
        }
    }
}

/* ---------- API ---------- */

static esp_err_t post(const item_t *it)
{
    ESP_RETURN_ON_FALSE(s_queue, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    if (xQueueSendToBack(s_queue, it, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Command queue full, command dropped");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t post_stop(uint32_t *seq_out)
{
    ESP_RETURN_ON_FALSE(s_queue, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    item_t it = { .type = ITEM_STOP };
    taskENTER_CRITICAL(&s_lock);
    it.stop_seq = ++s_stop_seq_posted;
    taskEXIT_CRITICAL(&s_lock);
    if (seq_out) {
        *seq_out = it.stop_seq;
    }
    if (xQueueSendToFront(s_queue, &it, 0) != pdTRUE) {
        /* A stop must never be lost: drop whatever is pending instead. */
        xQueueReset(s_queue);
        if (xQueueSendToFront(s_queue, &it, 0) != pdTRUE) {
            ESP_LOGE(TAG, "Could not queue stop");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t drive_stop(void)
{
    return post_stop(NULL);
}

esp_err_t drive_stop_wait(TickType_t timeout)
{
    uint32_t seq;
    ESP_RETURN_ON_ERROR(post_stop(&seq), TAG, "stop");
    TickType_t start = xTaskGetTickCount();
    while ((int32_t)(s_stop_seq_done - seq) < 0) {
        if (xTaskGetTickCount() - start >= timeout) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    return ESP_OK;
}

esp_err_t drive_set(int16_t throttle, int16_t steering)
{
    item_t it = { .type = ITEM_DRIVE, .drive = { .throttle = throttle, .steering = steering } };
    return post(&it);
}

esp_err_t drive_test_set(drive_ch_t ch, uint16_t duty)
{
    ESP_RETURN_ON_FALSE((int)ch >= 0 && ch < DRIVE_CH_COUNT, ESP_ERR_INVALID_ARG, TAG, "channel");
    item_t it = { .type = ITEM_TEST, .test = { .ch = ch, .duty = duty > DRIVE_CMD_MAX ? DRIVE_CMD_MAX : duty } };
    return post(&it);
}

esp_err_t drive_set_mode(drive_mode_t mode)
{
    ESP_RETURN_ON_FALSE(mode == DRIVE_MODE_DRIVE || mode == DRIVE_MODE_TEST, ESP_ERR_INVALID_ARG, TAG, "mode");
    item_t it = { .type = ITEM_MODE, .mode = mode };
    return post(&it);
}

drive_mode_t drive_get_mode(void)
{
    return s_mode;
}

void drive_get_outputs(uint16_t out[DRIVE_CH_COUNT])
{
    taskENTER_CRITICAL(&s_lock);
    memcpy(out, s_out, sizeof(s_out));
    taskEXIT_CRITICAL(&s_lock);
}

const char *drive_ch_name(drive_ch_t ch)
{
    return ((int)ch >= 0 && ch < DRIVE_CH_COUNT) ? s_names[ch] : "?";
}

int drive_ch_gpio(drive_ch_t ch)
{
    return ((int)ch >= 0 && ch < DRIVE_CH_COUNT) ? s_gpio[ch] : -1;
}

esp_err_t drive_init(void)
{
    ESP_RETURN_ON_FALSE(s_queue == NULL, ESP_ERR_INVALID_STATE, TAG, "already initialized");

    const ledc_timer_config_t timer = {
        .speed_mode = PWM_SPEED_MODE,
        .duty_resolution = PWM_RESOLUTION,
        .timer_num = PWM_TIMER,
        .freq_hz = CONFIG_RC_DRIVE_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LEDC timer: %s", esp_err_to_name(err));
        return err;
    }

    /* Duty 0: each pin is driven low from the moment it is attached to LEDC. */
    for (int ch = 0; ch < DRIVE_CH_COUNT; ch++) {
        const ledc_channel_config_t cfg = {
            .gpio_num = s_gpio[ch],
            .speed_mode = PWM_SPEED_MODE,
            .channel = s_ledc[ch],
            .timer_sel = PWM_TIMER,
            .duty = 0,
            .hpoint = 0,
        };
        err = ledc_channel_config(&cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "LEDC channel %s (GPIO %d): %s", s_names[ch], s_gpio[ch], esp_err_to_name(err));
            hw_all_off();
            return err;
        }
    }

    QueueHandle_t q = xQueueCreate(QUEUE_LEN, sizeof(item_t));
    if (!q) {
        hw_all_off();
        return ESP_ERR_NO_MEM;
    }
    s_queue = q;
    if (xTaskCreate(drive_task, "drive", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        s_queue = NULL;
        vQueueDelete(q);
        hw_all_off();
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Outputs low: LA=%d LB=%d RA=%d RB=%d, %d Hz, max duty %d %%%s%s",
             s_gpio[0], s_gpio[1], s_gpio[2], s_gpio[3], CONFIG_RC_DRIVE_PWM_FREQ_HZ,
             CONFIG_RC_DRIVE_MAX_DUTY_PCT,
             INVERT_LEFT_STR, INVERT_RIGHT_STR);
    return ESP_OK;
}
