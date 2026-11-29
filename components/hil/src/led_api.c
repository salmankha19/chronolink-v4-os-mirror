/*
 * led_api.c
 *
 * Thin adapter over chronolink_hal's HAL_WS2812B_* (hal_ws2812b.h). The HAL
 * owns the RMT channel, the WS2812B bit timing and the latch pulse; the only
 * thing this layer adds is the RGB -> GRB wire-order conversion and the
 * "whole strip, one colour" policy.
 *
 * The frame buffer is static (.bss) rather than heap: rmt_transmit() rejects
 * payloads outside internal RAM, and a static buffer keeps the call usable
 * from any task without an allocation on the night-lamp path.
 */
#include "led_api.h"
#include "hal_ws2812b.h"
#include "esp_log.h"
#include <stddef.h>

static const char *TAG = "LED_API";

/* A 300-pixel strip is 900 bytes of static frame buffer; longer than any
   strip this board's 5 V rail is specced for. */
_Static_assert(HIL_NIGHTLAMP_LED_COUNT > 0,
               "HIL_NIGHTLAMP_LED_COUNT must be at least 1");
_Static_assert(HIL_NIGHTLAMP_LED_COUNT <= 300,
               "HIL_NIGHTLAMP_LED_COUNT is above the supported 300-pixel strip");

/* G,R,B per LED -- WS2812B wire order, which is NOT the 0xRRGGBB order the
   callers use. */
static uint8_t s_grb[HIL_NIGHTLAMP_LED_COUNT * 3u];

bool hil_nightlamp_init(void)
{
    return HAL_WS2812B_Init() == HAL_OK;
}

bool hil_nightlamp_deinit(void)
{
    return HAL_WS2812B_Deinit() == HAL_OK;
}

/* Broadcast one colour to every LED. HIL_NIGHTLAMP_LED_COUNT is at most 300,
   so the sizeof() argument is always a non-zero multiple of 3. */
static bool nightlamp_fill(uint8_t r, uint8_t g, uint8_t b)
{
    for (size_t i = 0; i < HIL_NIGHTLAMP_LED_COUNT; ++i) {
        s_grb[i * 3u + 0u] = g;
        s_grb[i * 3u + 1u] = r;
        s_grb[i * 3u + 2u] = b;
    }
    return HAL_WS2812B_SetPixels(s_grb, sizeof(s_grb)) == HAL_OK;
}

bool hil_nightlamp_set_color(uint8_t r, uint8_t g, uint8_t b)
{
    if (!nightlamp_fill(r, g, b)) {
        ESP_LOGE(TAG, "hil_nightlamp_set_color(%u,%u,%u) failed",
                 (unsigned)r, (unsigned)g, (unsigned)b);
        return false;
    }
    return true;
}

bool hil_nightlamp_off(void)
{
    if (!nightlamp_fill(0, 0, 0)) {
        ESP_LOGE(TAG, "hil_nightlamp_off() failed");
        return false;
    }
    return true;
}
