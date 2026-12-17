/*
 * hal_ws2812b.h
 *
 * ChronoLink V4 OS — Hardware Abstraction Layer
 * WS2812B addressable RGB strip (night lamp)
 *
 * Copyright (c) 2026 ChronoLink Project
 *
 * The data line is PDL_PIN_WS2812B_DIN (GPIO1 on the final V4 PCB, through
 * R26 100 R). It is driven by the RMT TX peripheral using the ESP-IDF
 * v5+/v6 RMT driver (rmt_new_tx_channel -> rmt_transmit), never by GPIO
 * bit-banging: a WS2812B latches a frame bit by bit with ~150 ns of
 * tolerance, which only a hardware shifter can hold while Wi-Fi runs.
 *
 * Only HAL_WS2812B_Init() / HAL_WS2812B_SetPixels() own the pin. Board
 * init leaves GPIO1 as an undriven input (see pdl_pins.h), so the strip
 * stays dark until the first frame is latched.
 */
#pragma once
#include "hal.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Allocate and enable one RMT TX channel on PDL_PIN_WS2812B_DIN, plus the
 * byte and latch encoders. Idempotent: a second call returns HAL_OK.
 *
 * This is NOT called from HAL_Init(): like the audio path, the lamp owns
 * its peripheral only while a light is wanted, so nothing holds an enabled
 * RMT channel for the whole uptime. Call it before the first
 * HAL_WS2812B_SetPixels().
 *
 * Returns HAL_ERR_DEV when this board has no lamp pin (pin < 0) and
 * HAL_ERR_INIT when the RMT channel or an encoder cannot be allocated.
 */
hal_status_t HAL_WS2812B_Init(void);

/*
 * Disable and free the RMT channel and encoders. The strip keeps whatever
 * colour it last latched: a WS2812B has no reset line, so "lamp off" is a
 * frame of zeros (HAL_WS2812B_SetPixels() with an all-zero buffer), not a
 * deinit.
 *
 * Returns HAL_ERR_INIT when the channel is not initialised.
 */
hal_status_t HAL_WS2812B_Deinit(void);

/*
 * Send one frame of raw GRB bytes.
 *
 * @param grb  Frame bytes in WS2812B wire order: G, R, B per LED, MSB
 *             first. len must be 3 * (number of LEDs). RGB -> GRB
 *             conversion belongs one layer up (hil led_api.c).
 * @param len  Frame length in bytes, a non-zero multiple of 3.
 *
 * Blocking: returns only after the frame and its latch pulse (>= 300 us
 * low) have been clocked out, so the caller may reuse or free the buffer
 * on return. The buffer must be in internal RAM because rmt_transmit()
 * rejects payloads outside it; the PSRAM heap enabled in LVGL Phase 0 does not
 * change that, so a frame must never be allocated with MALLOC_CAP_SPIRAM.
 *
 * Returns HAL_ERR_INIT when not initialised, HAL_ERR_DEV for a NULL, empty
 * or non-multiple-of-3 buffer, and HAL_ERR_BUS when the frame in flight
 * could not be queued, timed out, or the channel lock was not obtained
 * within HAL_WS2812B_LOCK_TIMEOUT_MS.
 */
hal_status_t HAL_WS2812B_SetPixels(const uint8_t *grb, size_t len);

/* Max time HAL_WS2812B_SetPixels() waits for the channel mutex. */
#define HAL_WS2812B_LOCK_TIMEOUT_MS 500

#ifdef __cplusplus
}
#endif
