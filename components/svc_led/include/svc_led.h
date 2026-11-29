/*
 * svc_led.h
 *
 * ChronoLink V4 OS -- night-lamp automation (service, layer 5)
 *
 * Phase 1 of docs/night-lamp-design.md: ONE user colour, three modes, one
 * low-priority task. The multi-colour cycle (section 7.2) is Phase 2 and is
 * not implemented here -- `led_cycle_enable` is persisted by svc_config and
 * deliberately ignored by this service.
 *
 * Hardware access goes through the HIL only: `led_api.h` for the strip and
 * `sensor_api.h` for lux (`sensor_get_light()` -> HAL_Sensors_Read() -> the
 * VEML7700 driver on the shared I2C bus, whose mutex the HAL takes around the
 * transfer). This file includes no HAL header and no ESP-IDF driver header.
 *
 * Modes (one enum, stored in svc_config as `led_mode`):
 *
 *   OFF     the strip is driven black and the RMT channel is released. This is
 *           the factory default: a freshly flashed board must not light up on
 *           its own at 02:00.
 *   MANUAL  on inside the configured manual window (default 20:00-07:00 local,
 *           `led_manual_on_min` / `led_manual_off_min`); lux is ignored.
 *   AUTO    on when the Maghrib->sunrise window is open AND the lux decision
 *           says dark. The window falls back to 18:00-06:00 local when no
 *           trusted prayer snapshot exists.
 *
 * Nothing here publishes per-frame events: a 1 Hz fade would be 86 400 events
 * a day on a 32-slot bus. The service subscribes to EVENT_PRAYER_TIMES_UPDATED
 * and EVENT_TIME_DATE_CHANGED (window recompute) and publishes nothing.
 *
 * Threading: svc_led_start() is called once from app_main(); the setters and
 * the state query may be called from any task (they take the config/snapshot
 * locks). The setters write through svc_config, so a panel write and a web
 * write take the same path and there is exactly one source of truth.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "svc_config.h"   /* svc_config_led_mode_t -- the one mode enum */

#ifdef __cplusplus
extern "C" {
#endif

/* The mode enum lives in svc_config (it is persisted there). These aliases
   keep svc_led call sites readable without a second enum that could drift. */
typedef svc_config_led_mode_t svc_led_mode_t;

#define SVC_LED_MODE_OFF        SVC_CONFIG_LED_MODE_OFF
#define SVC_LED_MODE_MANUAL     SVC_CONFIG_LED_MODE_MANUAL
#define SVC_LED_MODE_AUTO       SVC_CONFIG_LED_MODE_AUTO
#define SVC_LED_MODE_COUNT      SVC_CONFIG_LED_MODE_COUNT

/* One consistent view of the lamp. `commanded_on` is the decision ("the lamp
   should be lit"), which leads the physical strip by at most one 500 ms fade.
   `latched_rgb` is the colour the service last wrote to the strip, so a caller
   can tell a finished fade from one in flight. */
typedef struct {
    uint8_t  mode;                /* svc_led_mode_t as applied by the task */
    bool     commanded_on;         /* decision: lamp should be lit */
    uint32_t color;                /* configured colour, 0xRRGGBB */
    uint32_t latched_rgb;          /* last colour written, 0xRRGGBB (0 = black) */
    bool     window_open;          /* active window is open right now */
    bool     window_fallback;      /* AUTO is using 18:00-06:00, not Maghrib->sunrise */
    bool     window_valid;         /* a window could be computed at all */
    bool     clock_ok;             /* svc_time returned an epoch on the last tick */
    bool     lux_valid;            /* last lux sample succeeded */
    float    lux;                  /* last good lux reading (only if lux_valid) */
    int64_t  window_start_epoch;   /* UTC epoch of the current window's opening */
    int64_t  window_end_epoch;     /* UTC epoch of the current window's closing */
} svc_led_state_t;

/*
 * Start the service: create the mailbox, the state lock and the single
 * automation task (tskIDLE_PRIORITY + 1, 3 KB, core 0), read the config
 * snapshot and subscribe to EVENT_PRAYER_TIMES_UPDATED and
 * EVENT_TIME_DATE_CHANGED.
 *
 * Non-blocking and idempotent: it does not touch the strip, so with the factory
 * default (mode OFF) no frame is ever transmitted and the RMT channel is never
 * claimed. A missing VEML7700, a failed HIL init or an untrusted clock are all
 * logged and tolerated -- the lamp simply stays dark.
 *
 * Returns ESP_ERR_NO_MEM if the mailbox, the lock or the task could not be
 * created.
 */
esp_err_t svc_led_start(void);

/*
 * Persist a new mode via svc_config and apply it on the next tick (the task is
 * woken immediately, so "next tick" is sub-second).
 *
 * Returns ESP_ERR_INVALID_ARG for a mode >= SVC_LED_MODE_COUNT (rejected, never
 * clamped into a different mode), ESP_ERR_INVALID_STATE if svc_config has not
 * started, or the NVS error if the write failed (the mode still applies in RAM).
 */
esp_err_t svc_led_set_mode(svc_led_mode_t mode);

/*
 * Persist a new colour via svc_config. The colour is not scaled or gamma
 * corrected: brightness is the colour's own level. While the lamp is lit the
 * change is faded in from the current colour.
 *
 * Returns ESP_ERR_INVALID_ARG if any component exceeds 255 (there is no
 * wrapping cast), ESP_ERR_INVALID_STATE if svc_config has not started, or the
 * NVS error if the write failed (the colour still applies in RAM).
 */
esp_err_t svc_led_set_color(uint8_t r, uint8_t g, uint8_t b);

/*
 * Copy the current state. Returns ESP_ERR_INVALID_ARG if out is NULL,
 * ESP_ERR_INVALID_STATE if svc_led_start() has not run, or ESP_ERR_TIMEOUT if
 * the snapshot lock could not be taken within 100 ms.
 */
esp_err_t svc_led_get_state(svc_led_state_t *out);

#ifdef __cplusplus
}
#endif
