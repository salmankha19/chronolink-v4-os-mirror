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
 * Out of scope here, deliberately (each is a separate PR):
 *
 *   - **Ambient-light auto-dim.** `auto_brightness` is still stored-only:
 *     `sensor_get_light()` would be the input (svc_led already polls it for
 *     the night lamp) but the mapping lux -> percent, the hysteresis and the
 *     floor level are policy nobody has specified yet. Nothing here reads a
 *     sensor, so turning `auto_brightness` on changes nothing today.
 *   - **Named modes.** `brightness_mode` (0 = daylight, 1 = evening,
 *     2 = calm) has no consumer. The level actually applied is
 *     `backlight_percent`, which is a number, not a preset: do not wire the
 *     two together without deciding what the three names mean in percent.
 *   - **Fades and the LCD night mode.** `night_lamp_enable` is the
 *     full-screen warm fill + low backlight idea; a 500 ms fade would be the
 *     same shape as svc_led's. Both are UI/design work.
 *
 * Threading: svc_backlight_start() is called once from app_main(), after
 * svc_config_start() and before the first frame is produced.
 * svc_backlight_set_percent() may be called from any task -- svc_http's
 * handlers and any future panel control both go through it -- and it takes
 * the svc_config lock indirectly, exactly like every other config setter.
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
 */
esp_err_t svc_backlight_set_percent(uint8_t percent);

/*
 * The last level this service applied (or was asked to apply), 0..100. It is
 * the service's own copy, not a read-back: the LEDC duty cannot be read back
 * either, and another writer would make a cached read misleading. Before
 * svc_backlight_start() it returns 0.
 */
uint8_t svc_backlight_get_percent(void);

#ifdef __cplusplus
}
#endif
