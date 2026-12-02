/*
 * svc_backlight.h
 *
 * ChronoLink V4 OS -- LCD backlight level (service, layer 5)
 *
 * The panel's LED string is switched by PDL_PIN_DISPLAY_BL (GPIO8) and the
 * ST7796S has no brightness command, so brightness is duty-cycle control of
 * that pin. `hal_backlight.c` owns the PWM (LEDC channel 0 / timer 0, 5 kHz,
 * 10-bit, low-speed mode) and `backlight_api.h` exposes it as a bool; this
 * service is the policy layer above both:
 *
 *   - it calls hil_backlight_init() once, at boot, and
 *   - it applies a level IMMEDIATELY afterwards, because the HAL leaves the
 *     pad at duty 0 and the panel is dark until something sets a level (the
 *     "duty-0 trap": init without a set looks exactly like a broken display),
 *   - it persists the level in svc_config (`backlight_percent`, NVS
 *     `backlight_pc`) so a reboot comes back to the level the user chose,
 *   - and it applies a new level synchronously, so POST /api/config dims the
 *     panel inside the request instead of at the next poll.
 *
 * Hardware access goes through the HIL only. This file includes no HAL header
 * and no ESP-IDF driver header.
 *
 * TWO MODES, one owner of the pad:
 *
 *   MANUAL (`auto_brightness` false, the factory default). The level is
 *   `backlight_percent` and svc_backlight_set_percent() applies it
 *   synchronously -- that is what makes "save the form, the panel dims" true
 *   inside the request.
 *
 *   AUTO (`auto_brightness` true). One low-priority task samples the VEML7700
 *   through `sensor_get_light()` every 5 s, smooths the reading with an EMA,
 *   maps lux -> percent through a clamped log curve
 *   (svc_backlight_auto_percent_for_lux()) and slews the duty toward that
 *   target at <= 5 %/s, ignoring target moves of <= 3 %. A failed read is
 *   "no information", never "dark": the target is held. The mode lives in
 *   svc_config (`auto_brightness`, NVS `auto_bright`), so a reboot comes back
 *   in the mode the user chose, and a switch applies within ~1 s without a
 *   reboot.
 *
 * The two modes hand over without a visible step, in both directions: AUTO is
 * entered at the level the pad is already at (the ramp starts there, it does
 * not jump to the sensor's opinion), and AUTO is left by seeding
 * `backlight_percent` from the duty that is on the pad *now*, so the manual
 * level the user inherits is the brightness they are looking at.
 *
 * Out of scope here, deliberately (each is a separate PR):
 *
 *   - **Named modes.** `brightness_mode` (0 = daylight, 1 = evening,
 *     2 = calm) has no consumer. The level actually applied is
 *     `backlight_percent`, which is a number, not a preset: do not wire the
 *     two together without deciding what the three names mean in percent.
 *   - **Fades and the LCD night mode.** `night_lamp_enable` is the
 *     full-screen warm fill + low backlight idea; a 500 ms fade would be the
 *     same shape as svc_led's. Both are UI/design work.
 *
 * Threading: svc_backlight_start() is called once from app_main(), after
 * svc_config_start() and before the first frame is produced; it also creates
 * the one AUTO task ("backlight", prio idle+1, core 0).
 * svc_backlight_set_percent() and svc_backlight_set_auto() may be called from
 * any task -- svc_http's handlers and any future panel control both go through
 * them -- and they take the svc_config lock indirectly, exactly like every
 * other config setter. Shared state between the setters and the task is behind
 * one mutex; no NVS, HIL or logging call is made while it is held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Same range as the HAL and the config field. 0 % is a dark panel (the clock
   keeps running), 100 % is duty 1023/1024. */
#define SVC_BACKLIGHT_PERCENT_MIN 0u
#define SVC_BACKLIGHT_PERCENT_MAX 100u

/* ---------------------------------------------------------------------------
 * AUTO (room light) mode -- the whole policy, as numbers.
 *
 * The curve. lux -> percent is a clamped log interpolation between two
 * anchors, not a straight line:
 *
 *     pct = FLOOR + (100 - FLOOR) * (log10(lux) - log10(LUX_FLOOR))
 *                                 / (log10(LUX_CEIL) - log10(LUX_FLOOR))
 *
 *   lux <= LUX_FLOOR   -> FLOOR (10 %)
 *   lux >= LUX_CEIL    -> 100 %
 *   in between         -> the formula above, rounded to whole percent
 *
 * With these anchors the curve gives ~10 % at 1 lx, ~27 % at 3 lx, ~46 % at
 * 10 lx, ~64 % at 30 lx, ~83 % at 100 lx and 100 % at 300 lx. Log rather than
 * linear because a room's usable range spans two decades and because perceived
 * brightness is roughly logarithmic in emitted light. FLOOR is 10 % and not
 * 0 %: 0 % at night is an unreadable panel, and 0 % stays reachable by turning
 * AUTO off. The anchors are the only calibration knob -- if the VEML7700's lux
 * scale turns out to be the ~16x one STATUS.md "Known issues" 1 warns about,
 * change LUX_FLOOR / LUX_CEIL here and nothing else.
 *
 * The ramp and the deadband. A new lux sample only moves the target when it
 * differs from the current target by more than DEADBAND_PCT (3 %), which is
 * what keeps a noisy sensor from twitching the panel; the duty then slews
 * toward the target at no more than RAMP_PCT_PER_S (5 %/s), re-evaluated every
 * 200 ms (1 % per tick). A full floor -> ceiling transition therefore takes
 * ~18 s and is visibly continuous. Measured cost: one I2C read per 5 s plus
 * one task wake per second -- ~0.05 % CPU.
 *
 * The EMA. The 5 s samples feed an exponential moving average with
 * EMA_ALPHA (0.3), i.e. a ~3-sample (~15 s) time constant: fast enough that
 * covering the sensor starts dimming within one sample, slow enough that a
 * hand passing over it does not flicker the panel.
 * ------------------------------------------------------------------------- */
#define SVC_BACKLIGHT_AUTO_SAMPLE_MS      5000u   /* lux cadence while AUTO is on */
#define SVC_BACKLIGHT_AUTO_EMA_ALPHA      0.3f    /* EMA weight of the new sample */
#define SVC_BACKLIGHT_AUTO_LUX_FLOOR      1.0f    /* <= this: PCT_FLOOR */
#define SVC_BACKLIGHT_AUTO_LUX_CEIL       300.0f  /* >= this: 100 % */
#define SVC_BACKLIGHT_AUTO_PCT_FLOOR      10u     /* the darkest AUTO ever goes */
#define SVC_BACKLIGHT_AUTO_DEADBAND_PCT   3u      /* ignore target moves this small */
#define SVC_BACKLIGHT_RAMP_PCT_PER_S      5u      /* slew limit, both directions */

/*
 * Bring the backlight up: hil_backlight_init(), then apply the persisted
 * `backlight_percent` (or SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT when svc_config
 * has not started or cannot be read). Idempotent -- a second call returns
 * ESP_OK and leaves the current level alone.
 *
 * Returns ESP_OK when the panel is lit at the persisted level, ESP_ERR_NOT_SUPPORTED
 * when this board has no backlight pin (PDL_PIN_DISPLAY_BL < 0) or the LEDC
 * peripheral cannot be configured, and ESP_FAIL when the pin came up but the
 * first level could not be written. On any error the panel stays dark; nothing
 * else in the firmware depends on the backlight, so a caller treats this as a
 * warning, never as a boot failure.
 */
esp_err_t svc_backlight_start(void);

/*
 * Set the LCD backlight, 0..100 %. Values above 100 are rejected
 * (ESP_ERR_INVALID_ARG), not clamped into a different setting -- the HAL
 * clamps as a last resort, but the API should not silently accept 300.
 *
 * The new level is written to the PWM first (the panel is the observable
 * effect, and it keeps working even when NVS is dead) and then persisted to
 * svc_config, which returns ESP_ERR_NVS_NOT_INITIALIZED / ESP_ERR_TIMEOUT in
 * that case. A board without a backlight still stores the value, so it
 * survives to a board that has one -- the level is simply not applied.
 *
 * Returns ESP_OK, ESP_ERR_INVALID_ARG for an out-of-range percent, or the
 * svc_config error from the persist step.
 *
 * In AUTO mode this setter persists the number but does NOT touch the pad:
 * AUTO owns the brightness, and a slider write must not fight the ramp. The
 * stored value is what the panel returns to the moment AUTO is switched off.
 */
esp_err_t svc_backlight_set_percent(uint8_t percent);

/*
 * The level the pad is driven at right now, 0..100 -- during an AUTO ramp that
 * is a number on its way to the target, not the target itself. It is the
 * service's own record, not a read-back: the LEDC duty cannot be read back, and
 * another writer would make a cached read misleading. Before
 * svc_backlight_start() it returns 0.
 */
uint8_t svc_backlight_get_percent(void);

/*
 * Switch AUTO (room-light) mode on or off. Persists `auto_brightness` through
 * svc_config and wakes the backlight task, so the change is in effect within
 * milliseconds -- no reboot, no waiting for the next poll.
 *
 *   off -> on : sampling resumes immediately (first sample on the next
 *               iteration) and the ramp starts at the level the pad is on, so
 *               enabling AUTO never produces a step.
 *   on -> off : sampling stops, the ramp stops where it is, and
 *               `backlight_percent` is seeded from the current duty, so the
 *               manual level the UI shows is the brightness on the screen.
 *
 * Returns ESP_OK, or the persist error from svc_config. On an error nothing is
 * switched locally: the task reconciles against the config cache within a
 * second, so there is exactly one writer of the policy and no fight between the
 * setter and the task.
 */
esp_err_t svc_backlight_set_auto(bool enabled);

/*
 * The mode the service is in: true when AUTO owns the panel. Before
 * svc_backlight_start() -- or on a board with no backlight channel, where there
 * is no task to own the mode -- it reports the persisted `auto_brightness`.
 */
bool svc_backlight_get_auto(void);

/*
 * lux -> percent, the AUTO curve, as a pure function (same shape as
 * svc_scheduler's decision logic: testable without hardware). Clamped at both
 * ends, NaN-safe, monotonic non-decreasing. See the constants above for the
 * formula and the values it produces.
 */
float svc_backlight_auto_percent_for_lux(float lux);

#ifdef __cplusplus
}
#endif
