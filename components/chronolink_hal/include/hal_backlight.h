#ifndef CHRONOLINK_HAL_BACKLIGHT_H
#define CHRONOLINK_HAL_BACKLIGHT_H

#include <stdint.h>
#include "hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* LCD backlight dimming: hardware PWM on PDL_PIN_DISPLAY_BL (GPIO8).
 *
 * The ST7796S has no brightness command -- the panel's LED string is switched
 * by the BL pin itself -- so brightness is duty-cycle control of that pin. A
 * plain GPIO can only be on or off, so the pin is driven by the ESP32-S3's
 * LEDC (LED PWM Controller): timer 0, channel 0.
 *
 *   5 kHz keeps the PWM above the band where an LED string is audible and
 *   leaves resolution headroom (at 5 kHz the APB clock supports 13 bits, so
 *   the 10 requested are accepted without the driver clamping the frequency).
 *
 *   10-bit gives 1024 steps; the panel's own contrast curve is far coarser,
 *   so more resolution would only add jitter, not visible smoothness.
 *
 * ESP32-S3 note: this part has LEDC_LOW_SPEED_MODE only --
 * SOC_LEDC_SUPPORT_HS_MODE is not defined in soc_caps.h, so
 * LEDC_HIGH_SPEED_MODE does not exist in ledc_mode_t here at all. Every call
 * in this module passes LEDC_LOW_SPEED_MODE explicitly.
 *
 * Pin ownership: pdl_board_init() configures GPIO8 as a plain output driven
 * high, so the boot screen is visible before any backlight driver exists.
 * HAL_Backlight_Init() takes the pad over and routes it to the LEDC signal,
 * leaving it at duty 0 -- the panel goes DARK at that moment; the caller must
 * set a level straight afterwards.
 *
 * Not called by HAL_Init(): see docs/hal.md section 3.
 */

/* LEDC configuration. Macros rather than Kconfig entries: Kconfig in this
   project is for pins and driver selection, and neither value is a board
   property. Changing them here is the single place to do it. */
#define HAL_BACKLIGHT_LEDC_FREQ_HZ     5000u   /* 5 kHz, above the audible band */
#define HAL_BACKLIGHT_LEDC_DUTY_BITS   10u     /* 1024 steps */
#define HAL_BACKLIGHT_DUTY_MAX         1023u   /* 2^10 - 1, i.e. 100 % */

/*
 * Configure LEDC timer 0 (low-speed mode, 10-bit, 5000 Hz, LEDC_AUTO_CLK) and
 * channel 0 (GPIO8 = PDL_PIN_DISPLAY_BL, timer 0, duty 0, hpoint 0, no output
 * inversion, interrupt left at LEDC_INTR_DISABLE). The channel configuration
 * is what routes the LEDC signal onto the pad.
 *
 * Idempotent: a second call returns HAL_OK and leaves the current level alone.
 *
 * The backlight is OFF when this returns (duty 0), so a caller that wants a
 * lit panel must call HAL_Backlight_SetBrightness() next.
 *
 * Returns HAL_ERR_DEV when this board has no backlight pin
 * (PDL_PIN_DISPLAY_BL < 0) -- never a silent HAL_OK -- and HAL_ERR_INIT when
 * the timer or the channel cannot be configured.
 */
hal_status_t HAL_Backlight_Init(void);

/*
 * Set brightness in percent. Values above 100 are clamped to 100, so a caller
 * ramping a uint8_t cannot overflow the duty. 0 = off, 100 = duty 1023
 * (1023/1024 of full scale; the missing thousandth is not visible, and staying
 * inside the counter range avoids depending on the comparator's out-of-range
 * behaviour).
 *
 * Returns HAL_ERR_INIT when the driver is not initialised and HAL_ERR_DEV when
 * the LEDC call fails (the error is logged either way).
 */
hal_status_t HAL_Backlight_SetBrightness(uint8_t percent);

/* Convenience wrapper for 0 %: duty 0, backlight off. */
hal_status_t HAL_Backlight_Off(void);

/* No Deinit by design: LEDC channel 0 / timer 0 is a single resource this
   board's firmware holds for the whole uptime, and there is no second LEDC
   user to hand it back to (the night lamp is RMT). Use HAL_Backlight_Off() to
   go dark; the timer keeps running at 0 % duty. */

#ifdef __cplusplus
}
#endif

#endif /* CHRONOLINK_HAL_BACKLIGHT_H */
