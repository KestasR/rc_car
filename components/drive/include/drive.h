#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * drive: the only owner of the four motor outputs (two L9110S, IA/IB each).
 *
 * Every API call only posts a command to a queue; one drive task owns LEDC and
 * applies the commands in order. Duties are in 0..1000 (0.1 %).
 *
 * Guarantees, whatever the caller sends:
 *  - never both inputs of one motor active;
 *  - a motor changing direction passes through "both inputs low" for more
 *    than one PWM period;
 *  - every duty is capped at CONFIG_RC_DRIVE_MAX_DUTY_PCT.
 */

#define DRIVE_CMD_MAX 1000

typedef struct {
    int16_t throttle;   /* -1000 (full reverse) .. +1000 (full forward) */
    int16_t steering;   /* -1000 (full left)    .. +1000 (full right)   */
} drive_cmd_t;

typedef enum {
    DRIVE_MODE_DRIVE = 0,  /* drive_set(): mixer + L9110S mapping */
    DRIVE_MODE_TEST,       /* drive_test_set(): one pin at a time */
} drive_mode_t;

typedef enum {
    DRIVE_CH_LA = 0,  /* left motor IA */
    DRIVE_CH_LB,      /* left motor IB */
    DRIVE_CH_RA,      /* right motor IA */
    DRIVE_CH_RB,      /* right motor IB */
    DRIVE_CH_COUNT,
} drive_ch_t;

/**
 * Configure LEDC with all outputs low and start the drive task.
 * Call first in app_main, before Wi-Fi starts. On failure the outputs are
 * left low and every other call returns ESP_ERR_INVALID_STATE.
 */
esp_err_t drive_init(void);

/** Drive mode: mix throttle and steering into left/right motor speeds. Values are clamped. */
esp_err_t drive_set(int16_t throttle, int16_t steering);

/** All outputs low (coast). Never dropped: goes to the front of the queue. */
esp_err_t drive_stop(void);

/** drive_stop(), then wait until the drive task has applied it. */
esp_err_t drive_stop_wait(TickType_t timeout);

/**
 * Test mode: set one output directly (no invert flags). Setting one input of
 * a motor forces the other input of that motor to 0.
 */
esp_err_t drive_test_set(drive_ch_t ch, uint16_t duty);

/** Switch mode. Every switch stops all outputs first. Commands for the other mode are ignored. */
esp_err_t drive_set_mode(drive_mode_t mode);

/** Mode currently applied by the drive task. */
drive_mode_t drive_get_mode(void);

/** Duty currently applied to each output, 0..1000, indexed by drive_ch_t. */
void drive_get_outputs(uint16_t out[DRIVE_CH_COUNT]);

/** Short name of an output ("LA", "LB", "RA", "RB"). */
const char *drive_ch_name(drive_ch_t ch);

/** GPIO of an output (from Kconfig), -1 for an invalid channel. */
int drive_ch_gpio(drive_ch_t ch);

#ifdef __cplusplus
}
#endif
