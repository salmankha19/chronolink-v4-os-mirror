/*
 * backlight_api.c
 *
 * Thin adapter over chronolink_hal's HAL_Backlight_* (hal_backlight.h). The HAL
 * owns the LEDC timer, the channel, the pin routing and the percent clamp; this
 * layer only turns hal_status_t into bool, which is the HIL contract. No
 * ESP-IDF or driver header: a service that includes backlight_api.h must not
 * learn anything about PWM.
 */
#include "backlight_api.h"
#include "hal_backlight.h"

bool hil_backlight_init(void)
{
    return HAL_Backlight_Init() == HAL_OK;
}

bool hil_backlight_set(uint8_t percent)
{
    /* The HAL clamps percent to 100 and logs a failure; nothing to translate
       here, and no level is cached -- a caller that wants to know the current
       brightness keeps it itself, since reading it back would be a lie once
       another service has set a different level. */
    return HAL_Backlight_SetBrightness(percent) == HAL_OK;
}

bool hil_backlight_off(void)
{
    return HAL_Backlight_Off() == HAL_OK;
}
