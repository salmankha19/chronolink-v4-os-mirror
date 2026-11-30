/*
 * svc_led.h
 *
 * ChronoLink V4 OS -- night-lamp automation (service, layer 5)
 *
 * Phase 1 of docs/night-lamp-design.md: three modes, one user colour, one
 * low-priority task. Phase 2 adds the two things that make it an ambient lamp:
 * a slow palette cycle (`led_cycle_enable`) and a 0..100 % brightness scale
 * (`led_brightness`) applied to the colour, to every palette entry and therefore
 * to both ends of every fade. Phase 3 makes the four cycle colours and the loop
 * period user configurable (`led_palette[]` / `led_cycle_period_s`); the
 * palette COUNT stays fixed at four because it is the geometry of the loop.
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

/* Phase 2 cycle geometry, exposed because it is part of the observable state
   (`cycle_step` above) and the layer-6 UI will want to draw a phase bar. The
   COUNT is fixed at four on purpose and is shared with the config schema: the
   interpolator, the phase arithmetic and the step interval are all built on
   4 x 256, so growing the palette would change the shape of the loop. What is
   user configurable (Phase 3) is the four colours and the loop period, both
   persisted in svc_config as `led_palette[]` / `led_cycle_period_s`. */
#define SVC_LED_PALETTE_COUNT   SVC_CONFIG_LED_PALETTE_COUNT
#define SVC_LED_CYCLE_SEG_STEPS 256    /* interpolation steps per palette segment */
#define SVC_LED_CYCLE_STEPS     (SVC_LED_PALETTE_COUNT * SVC_LED_CYCLE_SEG_STEPS)

/* One consistent view of the lamp. `commanded_on` is the decision ("the lamp
   should be lit"), which leads the physical strip by at most one 500 ms fade.
   `latched_rgb` is the colour the service last wrote to the strip, so a caller
   can tell a finished fade from one in flight.

   `color` is the configured single colour and `cycle_color` the palette entry
   the cycle is currently on; `latched_rgb` is whichever of those the mode chose,
   after the brightness scale. With the cycle enabled and the lamp lit,
   `latched_rgb` tracks the cycle, not `color`. */
typedef struct {
    uint8_t  mode;                /* svc_led_mode_t as applied by the task */
    bool     commanded_on;         /* decision: lamp should be lit */
    uint32_t color;                /* configured colour, 0xRRGGBB, unscaled */
    uint32_t latched_rgb;          /* last colour written, 0xRRGGBB (0 = black) */
    uint8_t  brightness;           /* applied 0..100 % scale */
    bool     cycle_enable;         /* led_cycle_enable as read from config */
    bool     cycle_active;         /* the palette is driving the lamp right now */
    uint16_t cycle_step;           /* 0..SVC_LED_CYCLE_STEPS-1 (phase of the loop) */
    uint32_t cycle_color;          /* palette colour at that step, unscaled */
    uint32_t cycle_period_s;       /* configured loop period, seconds */
    uint32_t cycle_step_ms;        /* derived step interval (period / 1024) */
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
 * Persist a new colour via svc_config. The colour is not gamma corrected; the
 * separate brightness scale (`svc_led_set_brightness`) is applied on top of it,
 * so the stored value stays the reference look. While the lamp is lit the
 * change is faded in from the current colour. Ignored while the palette cycle
 * is enabled (the cycle, not this colour, drives the strip).
 *
 * Returns ESP_ERR_INVALID_ARG if any component exceeds 255 (there is no
 * wrapping cast), ESP_ERR_INVALID_STATE if svc_config has not started, or the
 * NVS error if the write failed (the colour still applies in RAM).
 */
esp_err_t svc_led_set_color(uint8_t r, uint8_t g, uint8_t b);

/*
 * Persist the brightness scale: a linear per-channel multiply, 0..100 %,
 * applied to the colour (or the current palette entry) and therefore to both
 * ends of every fade before hil_nightlamp_set_color() is called. 100 % is a
 * no-op, 0 % is a dark strip (not a mode -- OFF is the mode).
 *
 * Returns ESP_ERR_INVALID_ARG for percent > 100, ESP_ERR_INVALID_STATE if
 * svc_config has not started, or the NVS error if the write failed (the level
 * still applies in RAM). The task is woken, so a change is sub-second.
 */
esp_err_t svc_led_set_brightness(uint8_t percent);

/*
 * Persist the palette-cycle switch. When enabled the lamp steps through the
 * configured palette (one step per period/(palette x 256) seconds, 3516 ms for
 * the default 1 h loop) instead of showing the single colour; position is not
 * persisted and restarts at the first entry on every ON.
 *
 * Returns ESP_ERR_INVALID_STATE if svc_config has not started, or the NVS error
 * if the write failed (the switch still applies in RAM).
 */
esp_err_t svc_led_set_cycle_enable(bool enabled);

/*
 * Persist one palette colour of the cycle, via svc_config. `index` is the
 * palette position (0..SVC_LED_PALETTE_COUNT-1, fixed at four: the count is the
 * geometry of the loop, not a preference) and the lamp fades to the new look
 * immediately when it is lit. A change restarts the phase at entry 1 -- the
 * colours the old index mapped to no longer exist, so keeping the index would
 * jump to an arbitrary new colour. Ignored while the cycle is off, exactly like
 * led_color is ignored while it is on.
 *
 * Returns ESP_ERR_INVALID_ARG if index >= SVC_LED_PALETTE_COUNT or the colour is
 * black (0x000000 is what mode OFF means, and a black entry would make a whole
 * segment of the loop invisible). A component above 255 cannot be expressed by
 * these uint8_t parameters; the equivalent guard lives in
 * svc_config_set_led_palette_entry(), which takes 0xRRGGBB and rejects anything
 * above 0xFFFFFF. Returns ESP_ERR_INVALID_STATE if svc_config has not started,
 * or the NVS error if the write failed (the colour still applies in RAM).
 */
esp_err_t svc_led_set_palette_entry(uint8_t index, uint8_t r, uint8_t g, uint8_t b);

/*
 * Persist the length of one full palette loop, in seconds (300..86400, default
 * 3600). The step interval is derived, never stored: period / (4 x 256),
 * rounded to the nearest millisecond, so 3600 s -> 3516 ms and 300 s -> 293 ms.
 * The phase restarts at entry 1, so the new cadence applies from the first
 * colour instead of from a position chosen for the old period.
 *
 * Returns ESP_ERR_INVALID_ARG for a period outside [SVC_CONFIG_LED_CYCLE_PERIOD_MIN_S,
 * SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S] (rejected, never clamped), ESP_ERR_INVALID_STATE
 * if svc_config has not started, or the NVS error if the write failed (the
 * period still applies in RAM). The task is woken, so a change is sub-second.
 */
esp_err_t svc_led_set_cycle_period_s(uint32_t period_s);

/*
 * Copy the current state. Returns ESP_ERR_INVALID_ARG if out is NULL,
 * ESP_ERR_INVALID_STATE if svc_led_start() has not run, or ESP_ERR_TIMEOUT if
 * the snapshot lock could not be taken within 100 ms.
 */
esp_err_t svc_led_get_state(svc_led_state_t *out);

#ifdef __cplusplus
}
#endif
