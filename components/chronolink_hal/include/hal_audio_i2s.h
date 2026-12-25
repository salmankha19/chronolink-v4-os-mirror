/*
 * hal_audio_i2s.h
 *
 * ChronoLink V4 OS — generic I2S TX plumbing for an amplifier driver
 *
 * Copyright (c) 2026 ChronoLink Project
 *
 * INTERNAL to chronolink_hal: no service includes this header, and nothing
 * outside the component links against it. The public audio contract stays
 * hal_audio.h.
 *
 * What lives here is everything about an I2S amplifier that is the SAME for
 * every chip this tree might drive (split out of hal_audio_max98357a.c on
 * 2026-12-23, a pure move -- no behaviour changed):
 *
 *   - one standard-mode TX channel: I2S_NUM_0, master role, auto_clear on,
 *     Philips slot format, 16-bit, mono, and the MCLK pin the caller names
 *   - blocking writes chunked at HAL_AUDIO_CHUNK_SAMPLES, so a cooperative
 *     stop has a bounded latency and a stalled DMA has a bounded wait
 *     (HAL_AUDIO_WRITE_TIMEOUT_MS)
 *   - the stop flag those two share (hal_audio_i2s_request_stop())
 *   - a teardown whose i2s_channel_disable() precedes i2s_del_channel(), so
 *     BCLK and LRCLK stop TOGETHER: removing LRCLK while BCLK runs is
 *     prohibited by the MAX98357A datasheet (LRCLK Polarity / I2S-LJ Mode)
 *   - a start that brings both clocks up from ONE i2s_channel_enable() (LRCLK
 *     must start within half an LRCLK period of BCLK, datasheet Startup)
 *
 * What does NOT live here, on purpose: the pins (the caller passes them, so
 * this file includes no board header and compiles for every board), the sample
 * rate (a chip fact -- the MAX98357A accepts only 8, 16, 32, 44.1, 48, 88.2
 * and 96 kHz), the chip's power gate, its timing guards, its volume ceiling
 * and the order its start-up and shutdown must happen in. Those stay with the
 * chip driver. No #if BOARD_*, no chip logic (the only chip name in this file
 * is the datasheet citation for the two clock-order rules above), no amplifier
 * control: if something would have to differ between two boards or two chips,
 * it is a parameter of hal_audio_i2s_cfg_t.
 */
#pragma once
#include "hal.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Chunk size for one write. Bounds the worst-case stop latency to
   (HAL_AUDIO_CHUNK_SAMPLES / sample_rate) ~= 23 ms at 44.1 kHz. */
#define HAL_AUDIO_CHUNK_SAMPLES     1024

/* Per-chunk write timeout. A stalled DMA must not hang the caller
   forever, which is what portMAX_DELAY did. */
#define HAL_AUDIO_WRITE_TIMEOUT_MS  1000

/* What the caller owns: where the pins are, whether there is a master clock
   and what rate its part accepts. Everything else about the channel is fixed
   in hal_audio_i2s.c. */
typedef struct {
    int      mclk_pin;        /* I2S master clock, or I2S_GPIO_UNUSED: whether
                                 the part needs one is a CHIP fact, not a
                                 generic one -- the MAX98357A derives its clock
                                 from BCLK and needs none, an ES8311 needs a
                                 real one (GPIO4 on the rig), so the caller
                                 decides and the helper never assumes */
    int      bclk_pin;        /* I2S bit clock   (BCLK / SCLK)                */
    int      ws_pin;          /* I2S word select (WS / LRCLK)                 */
    int      dout_pin;        /* I2S data out    (DOUT -> amplifier input)    */
    uint32_t sample_rate_hz;  /* LRCLK rate; the CHIP decides what is legal   */
    /* MCLK / LRCLK ratio as an ESP-IDF i2s_mclk_multiple_t value (256 =
       I2S_MCLK_MULTIPLE_256, 384, 512, ...), or 0 for "whatever
       I2S_STD_CLK_DEFAULT_CONFIG gives" (256 today). Added 2026-12-24 for the
       ES8311: that codec DIVIDES MCLK in its clock manager and its register
       values (0x01-0x08) are derived for one exact ratio, so the ratio is a
       fact the chip driver must state rather than one the plumbing may assume
       -- the same reason mclk_pin is a field. I2S_STD_CLK_DEFAULT_CONFIG could
       only ever express 256, implicitly; a caller asking for anything else had
       no way to say so. The MAX98357A backend still passes 256 explicitly (it
       derives its clock from BCLK and has no MCLK pin at all), so both boards
       now name the value they depend on. */
    uint32_t mclk_multiple;   /* I2S_MCLK_MULTIPLE_256, or 0 = helper default */
} hal_audio_i2s_cfg_t;

/* State of the one TX channel. The chip driver needs both facts the two
   non-DOWN values carry:
     DOWN          nothing allocated -- start() brings the channel up;
     UP            started -- start() is an idempotent HAL_OK;
     HANDLE_STUCK  a previous stop() could not delete the handle (IDF refused),
                   so start() refuses HAL_ERR_INIT until stop() retries: a
                   second i2s_new_channel() would leak the old handle. */
typedef enum {
    HAL_AUDIO_I2S_DOWN = 0,
    HAL_AUDIO_I2S_UP,
    HAL_AUDIO_I2S_HANDLE_STUCK
} hal_audio_i2s_state_t;

hal_audio_i2s_state_t hal_audio_i2s_state(void);

/* Bring the TX channel up (idempotent: a second call while UP is a HAL_OK
   no-op and creates nothing).
   HAL_OK       the channel is up, or already was.
   HAL_ERR_INIT i2s_new_channel / i2s_channel_init_std_mode /
                i2s_channel_enable failed (nothing is left allocated), or the
                state is HANDLE_STUCK.
   HAL_ERR_DEV  cfg == NULL. */
hal_status_t hal_audio_i2s_start(const hal_audio_i2s_cfg_t *cfg);

/* Write a 16-bit mono buffer, blocking, in HAL_AUDIO_CHUNK_SAMPLES chunks.
   The stop flag is cleared at entry and checked between chunks.
   HAL_OK       every sample was written, OR the stop flag was seen (a
                caller-requested stop is not a failure).
   HAL_ERR_INIT the channel is not up.
   HAL_ERR_DEV  pcm == NULL, samples == 0, or IDF reported a failed or short
                write.
   HAL_ERR_BUS  i2s_channel_write() timed out after
                HAL_AUDIO_WRITE_TIMEOUT_MS. */
hal_status_t hal_audio_i2s_write(const int16_t *pcm, size_t samples);

/* Ask an in-flight write() on another task to stop after the current chunk.
   Never touches the channel: doing so here would race that write.
   HAL_OK       the request was recorded.
   HAL_ERR_INIT the channel is not up. */
hal_status_t hal_audio_i2s_request_stop(void);

/* Tear the channel down: i2s_channel_disable() (best effort, see the .c) then
   i2s_del_channel(), in that order so BCLK and LRCLK stop together. The stop
   flag is cleared either way.
   HAL_OK       the channel was already down, or the handle was freed.
   HAL_ERR_DEV  i2s_del_channel() failed and the handle is kept for a retry --
                the state stays HANDLE_STUCK until a stop() succeeds. */
hal_status_t hal_audio_i2s_stop(void);

#ifdef __cplusplus
}
#endif
