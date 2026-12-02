#ifndef HIL_BACKLIGHT_API_H
#define HIL_BACKLIGHT_API_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* LCD backlight dimming: PWM on PDL_PIN_DISPLAY_BL (GPIO8) through
   chronolink_hal's hal_backlight.h (LEDC channel 0 / timer 0, 5 kHz, 10-bit,
   low-speed mode).

   No ESP-IDF or driver header is included on purpose, so a service can use this
   file without seeing the PWM peripheral.

   Out of scope here, deliberately: persisting a brightness level, ramping
   (fades), and deciding a level from ambient light. Each is a policy that
   belongs to the service which owns the panel, not to a thin adapter -- and all
   three now live in svc_backlight (auto mode: 5 s lux sample, <= 5 %/s ramp,
   3 % deadband). This layer must stay a plain duty write with no state. */

/* Configures the LEDC timer and channel and routes GPIO8 onto the LEDC signal.
   The backlight goes OFF when this returns (the HAL initialises at duty 0), so
   call hil_backlight_set() straight afterwards -- the pad is left untouched by
   pdl_board_init() precisely so LEDC is its only owner, which also means the
   panel is dark from reset until the first hil_backlight_set().
   Idempotent.

   Returns false when the board has no backlight pin or the LEDC peripheral
   cannot be configured -- there is no mock fallback. */
bool hil_backlight_init(void);

/* Brightness in percent, 0..100. Values above 100 are clamped, so a caller
   ramping a uint8_t cannot overflow the duty. 0 = off, 100 = 1023/1024 of full
   scale. Returns false when the driver is not initialised or the LEDC call
   fails (the HAL logs the error). */
bool hil_backlight_set(uint8_t percent);

/* Backlight off (0 %). Returns false under the same conditions as
   hil_backlight_set(). */
bool hil_backlight_off(void);

#ifdef __cplusplus
}
#endif

#endif /* HIL_BACKLIGHT_API_H */
