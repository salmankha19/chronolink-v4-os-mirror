/*
 * hal_backlight.c
 *
 * ChronoLink V4 OS -- LCD backlight PWM (LEDC)
 *
 * PDL_PIN_DISPLAY_BL (GPIO8) is not driven on/off: it carries LEDC channel 0
 * of timer 0, 5 kHz at 10-bit resolution. The ST7796S module's LED string is
 * the load, so duty cycle is the only brightness control the panel has.
 *
 * This is a HAL file: it may configure an ESP-IDF peripheral driver, and it
 * uses driver/ledc.h only. No register access, no GPIO bit-banging and no ISR
 * -- PWM is generated entirely in hardware, so the CPU is not involved after
 * ledc_update_duty() returns.
 */
#include "hal_backlight.h"
#include "pdl_pins.h"
#include "esp_log.h"
#include "esp_err.h"
#include "driver/ledc.h"

static const char *TAG = "HAL_BACKLIGHT";

/* ESP32-S3: LEDC_LOW_SPEED_MODE is the only mode (SOC_LEDC_SUPPORT_HS_MODE is
   undefined), so it is written once here rather than at each call site. The
   timer/channel pair is this driver's reservation -- nothing else in the tree
   uses LEDC, and a future second PWM user must take another channel instead of
   sharing this duty register. */
#define BACKLIGHT_LEDC_MODE     LEDC_LOW_SPEED_MODE
#define BACKLIGHT_LEDC_TIMER    LEDC_TIMER_0
#define BACKLIGHT_LEDC_CHANNEL  LEDC_CHANNEL_0

_Static_assert(HAL_BACKLIGHT_LEDC_DUTY_BITS == 10u,
               "LEDC_TIMER_10_BIT is configured below; change both together");
_Static_assert(HAL_BACKLIGHT_DUTY_MAX == (1u << HAL_BACKLIGHT_LEDC_DUTY_BITS) - 1u,
               "HAL_BACKLIGHT_DUTY_MAX must be 2^bits - 1 so 100 % is the top "
               "of the duty range");

/* Pin presence, same shape as hal_touch_ft6336u.c: a board without the pad
   fails the init instead of pretending the backlight works. */
#if defined(PDL_PIN_DISPLAY_BL) && (PDL_PIN_DISPLAY_BL >= 0)
#define BACKLIGHT_PIN_PRESENT 1
#else
#define BACKLIGHT_PIN_PRESENT 0
#endif

static bool s_inited = false;

#if BACKLIGHT_PIN_PRESENT
/* Percent -> 10-bit duty, rounded to nearest so 50 % lands on 512 rather than
   511. The clamp lives here as well as in the header because the header only
   promises it -- one place has to enforce it. */
static uint32_t backlight_duty_from_percent(uint8_t percent)
{
    if (percent > 100u) {
        percent = 100u;
    }
    return ((uint32_t)percent * HAL_BACKLIGHT_DUTY_MAX + 50u) / 100u;
}
#endif

hal_status_t HAL_Backlight_Init(void)
{
    if (s_inited) {
        return HAL_OK;
    }

#if BACKLIGHT_PIN_PRESENT
    /* Timer first: a channel cannot be configured against a timer that has no
       resolution or frequency yet.

       Headroom check (a comment rather than an assert because the divider
       depends on the runtime APB clock): 10 bits at 5 kHz needs
       80 MHz / 5000 Hz / 1024 = 15.6 divider steps, so the ceiling at 5 kHz is
       13 bits. The request is accepted unchanged; ledc_timer_config() would
       otherwise log a resolution/frequency reduction and the panel would
       flicker at whatever frequency it picked. */
    const ledc_timer_config_t timer_cfg = {
        .speed_mode      = BACKLIGHT_LEDC_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num       = BACKLIGHT_LEDC_TIMER,
        .freq_hz         = HAL_BACKLIGHT_LEDC_FREQ_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,   /* APB; RC_FAST only as a fallback */
        .deconfigure     = false,
    };

    esp_err_t err = ledc_timer_config(&timer_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config(%u Hz, %u bit) failed: %s",
                 (unsigned)HAL_BACKLIGHT_LEDC_FREQ_HZ,
                 (unsigned)HAL_BACKLIGHT_LEDC_DUTY_BITS, esp_err_to_name(err));
        return HAL_ERR_INIT;
    }

    /* .intr_type is deliberately NOT set. In ESP-IDF 6 the field carries
       __attribute__((deprecated)) -- the LEDC driver manages the channel
       interrupt itself -- so writing it would add a deprecation warning to
       every build for no effect. Its zero value is LEDC_INTR_DISABLE, which is
       exactly what this driver wants: no fade, no callback, no interrupt.

       duty 0 = off. pdl_board_init() drove the pad high as a plain output, and
       the channel configuration below routes the pad to the LEDC signal, so
       the panel goes dark at this point until a level is set. */
    const ledc_channel_config_t channel_cfg = {
        .gpio_num   = (int)PDL_PIN_DISPLAY_BL,
        .speed_mode = BACKLIGHT_LEDC_MODE,
        .channel    = BACKLIGHT_LEDC_CHANNEL,
        .timer_sel  = BACKLIGHT_LEDC_TIMER,
        .duty       = 0,
        .hpoint     = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD, /* no output while asleep, domain stays on */
        .flags      = {
            .output_invert = 0,                       /* BL is active high here */
        },
        .deconfigure = false,
    };

    err = ledc_channel_config(&channel_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_channel_config(GPIO%d, channel %d) failed: %s",
                 (int)PDL_PIN_DISPLAY_BL, (int)BACKLIGHT_LEDC_CHANNEL,
                 esp_err_to_name(err));
        return HAL_ERR_INIT;
    }

    s_inited = true;
    ESP_LOGI(TAG, "Backlight PWM on GPIO%d: LEDC channel %d / timer %d, %u Hz, "
                  "%u bit (duty 0..%u), AUTO_CLK, low-speed mode; duty 0 (off) "
                  "until HAL_Backlight_SetBrightness()",
             (int)PDL_PIN_DISPLAY_BL, (int)BACKLIGHT_LEDC_CHANNEL,
             (int)BACKLIGHT_LEDC_TIMER, (unsigned)HAL_BACKLIGHT_LEDC_FREQ_HZ,
             (unsigned)HAL_BACKLIGHT_LEDC_DUTY_BITS,
             (unsigned)HAL_BACKLIGHT_DUTY_MAX);
    return HAL_OK;
#else
    /* No backlight pin on this board. HAL_OK would claim a duty was applied to
       a pad that does not exist. */
    ESP_LOGW(TAG, "HAL_Backlight_Init: this board has no backlight pin "
                  "(PDL_PIN_DISPLAY_BL < 0)");
    return HAL_ERR_DEV;
#endif
}

hal_status_t HAL_Backlight_SetBrightness(uint8_t percent)
{
    if (!s_inited) {
        return HAL_ERR_INIT;
    }

#if BACKLIGHT_PIN_PRESENT
    const uint32_t duty = backlight_duty_from_percent(percent);

    esp_err_t err = ledc_set_duty(BACKLIGHT_LEDC_MODE, BACKLIGHT_LEDC_CHANNEL, duty);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_set_duty(%u) failed: %s", (unsigned)duty,
                 esp_err_to_name(err));
        return HAL_ERR_DEV;
    }

    /* ledc_set_duty() only writes the channel's duty latch; without the update
       the comparator keeps using the previous value. */
    err = ledc_update_duty(BACKLIGHT_LEDC_MODE, BACKLIGHT_LEDC_CHANNEL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_update_duty failed: %s", esp_err_to_name(err));
        return HAL_ERR_DEV;
    }

    ESP_LOGD(TAG, "brightness %u%% -> duty %u/%u", (unsigned)percent,
             (unsigned)duty, (unsigned)HAL_BACKLIGHT_DUTY_MAX);
    return HAL_OK;
#else
    return HAL_ERR_DEV;
#endif
}

hal_status_t HAL_Backlight_Off(void)
{
    return HAL_Backlight_SetBrightness(0u);
}
