/*
 * hal_audio.h
 *
 * ChronoLink V4 OS — Audio HAL
 *
 * Copyright (c) 2026 ChronoLink Project
 */
#pragma once
#include "hal.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

hal_status_t HAL_Audio_Init(void);
hal_status_t HAL_Audio_Deinit(void);

/* Play a 16-bit mono PCM buffer (blocking). The I2S channel is
   configured for mono; a stereo buffer is not accepted. */
hal_status_t HAL_Audio_Play(const int16_t *pcm, size_t samples);

/* Request a stop of any in-flight HAL_Audio_Play() from another task.
   Returns HAL_OK if a stop was requested, HAL_ERR_INIT if not initialised. */
hal_status_t HAL_Audio_Stop(void);

/* Software volume, 0..100 (clamped: > 100 means the ceiling, not more).

   The MAX98357A has no digital volume control -- its gain is fixed by the
   SD_MODE strap (JP1 on the V4 PCB). What this driver offers is digital
   ATTENUATION below a per-board ceiling derived from that strap, the rail
   limit and the datasheet gain window (AUDIO_VOLUME_MAX_Q15 in
   hal_audio_max98357a.c; derivation in docs/audio-adhan-design.md 3.1):

     PDL_AUDIO_GAIN_DB == 12 (V4, JP1 1-2)  -> ceiling Q15 19074  (-4.7 dBFS)
     PDL_AUDIO_GAIN_DB == 15 (JP1 2-3)      -> ceiling Q15 13503  (-7.7 dBFS)

   100 is therefore NOT digital full scale: it is the loudest level this board
   may drive into 4 ohm without leaving the amplifier's linear range. 0 is
   digital silence. Volume is sampled once per playback by svc_audio (design
   H3) and applied by HAL_Audio_ApplyVolume() per buffer.

   HAL_Audio_SetVolume() is state only: no I2S call, no dependency on
   HAL_Audio_Init(), valid at any time before the next ApplyVolume().

   Return contract:
     HAL_OK       the multiplier is stored; applies from the next
                  HAL_Audio_ApplyVolume() call.
     HAL_ERR_DEV  this board has no amplifier strap to derive a ceiling from
                  (PDL_PIN_AUDIO_SD_MODE < 0, the ES3C40P rig). Nothing was
                  stored -- an honest failure, never a silent no-op HAL_OK. */
hal_status_t HAL_Audio_SetVolume(uint8_t vol);

/* Apply the current software volume to a mono 16-bit PCM buffer IN PLACE.
 *
 *   pcm      caller's buffer; the same memory comes back scaled (no second
 *            buffer is allocated anywhere, so resident RAM is unchanged).
 *   samples  number of int16_t samples.
 *
 * Each sample becomes ((sample * s_volume_q15) + 16384) >> 15. The multiplier
 * is always below 32768, so no sample can leave int16_t range: there is no
 * clamp and no branch in the loop. The +16384 rounding term makes s and -s
 * differ by at most one count.
 *
 * Return contract:
 *   HAL_OK       buffer scaled in place with the multiplier stored by the last
 *                HAL_Audio_SetVolume() (AUDIO_VOLUME_MAX_Q15 after
 *                HAL_Audio_Init(), i.e. volume 100).
 *   HAL_ERR_DEV  no volume path on this board (PDL_PIN_AUDIO_SD_MODE < 0) or
 *                pcm == NULL. The buffer is left EXACTLY as passed; a caller
 *                that ignores this plays unattenuated, which is the board's
 *                real capability.
 *
 * Task context only, and only from the task that owns the playback: the
 * multiplier is plain driver state, not atomic. */
hal_status_t HAL_Audio_ApplyVolume(int16_t *pcm, size_t samples);

/* Amplifier power state — MAX98357A SD_MODE (PDL_PIN_AUDIO_SD_MODE).
 *
 * On the shipped V4 PCB GPIO2 drives SD_MODE (U7 pin 4) THROUGH R27 (56K 1%),
 * and R15 (10 kR) pulls the SD_MODE node DIRECTLY to GND -- on the amplifier
 * side of R27, the same node as U7 pin 4. The divider is therefore
 * R27 : (R15 || internal R_PD ~100k), NOT "R15 pulls low through R27": if R15
 * sat on the GPIO side, the only pull-down left on the SD_MODE node would be
 * the amplifier's own R_PD, and 3.3V x 100/(56+100) = 2.12V is the LEFT
 * channel strap (> 1.4V), not the summed window. As built, GPIO2 high puts
 * 0.46V typ (0.428-0.495V worst case) on the pin -- inside the guaranteed
 * (L/2 + R/2) window (0.355V < V(SD_MODE) < 0.65V) -- and GPIO2 low is
 * shutdown (0.6 uA, high-Z outputs). R21 (0R to +3V3, bench-only hard-enable
 * in left mode) is DNP. That is the state pdl_board_init() leaves it in, so a
 * boot can never click.
 *
 *   en = true   drive SD_MODE high: amplifier running. This call BLOCKS for
 *               the >= 10 ms tON guard (MAX98357A tON is 7-7.5 ms) so the
 *               first BCLK edge cannot fall inside the amplifier's wake-up —
 *               call it on a task, before HAL_Audio_Init().
 *   en = false  drive SD_MODE low: shutdown, 0.6 uA instead of 340-400 uA
 *               standby. Do it after SDIN has been ramped to zero.
 *
 * MAX98357A datasheet constraints the I2S side must keep honouring (the
 * datasheet's I2S/LRCLK timing tables; the exact heading names were not
 * re-fetched when this comment was written -- the values are the requirement):
 *   - LRCLK/WS supports ONLY 8, 16, 32, 44.1, 48, 88.2 and 96 kHz. 11.025,
 *     12, 22.05 and 24 kHz are NOT supported by the part. 44100 Hz today
 *     (HAL_Audio_Init -> I2S_STD_CLK_DEFAULT_CONFIG(44100)) is valid -- do
 *     NOT "optimise" it to 22050; that rate does not exist on this amplifier.
 *   - BCLK must be 32, 48 or 64 x LRCLK. The current 16-bit, two-slot config
 *     gives 32 x 44100 = 1.4112 MHz.
 *   - Do not remove LRCLK while BCLK is still present: the datasheet warns
 *     that this can put a large DC voltage on the output. HAL_Audio_Deinit()
 *     stops both together (i2s_channel_disable stops BCLK and LRCLK).
 *   - There is no volume ramp-down in hardware: ramp the digital data to
 *     silence BEFORE dropping SD_MODE. svc_audio's silence_flush()
 *     (components/svc_audio/src/svc_audio.c, AMEND-2) already writes >= 2 DMA
 *     chunks of zeros ahead of audio_amp_set_enabled(false) -- do not reorder
 *     that teardown: silence flush -> amplifier off -> audio_deinit().
 *
 * Idempotent: requesting the state the pin is already in returns HAL_OK and
 * does NOT restart the tON guard, so HAL_Audio_Init()'s internal enable is a
 * no-op for a caller that already enabled the amplifier.
 *
 * Return contract:
 *   HAL_OK       the requested state is in effect (or already was).
 *   HAL_ERR_DEV  the pin could not be configured or driven, OR this board has
 *                no firmware-controlled SD_MODE (PDL_PIN_AUDIO_SD_MODE < 0).
 *                A caller that needs the amplifier on (svc_audio) must treat
 *                this as a hard failure: the adhan would be silent.
 *                HAL_OK is never returned from the no-pin build, because the
 *                request would not have taken effect (Constitution section 12).
 *
 * Task context only — the OFF->ON transition blocks for the 10 ms tON guard
 * rounded up to at least one tick.
 *
 * The flag it maintains is what makes HAL_Audio_Deinit() disable the
 * amplifier if and only if this driver enabled it. */
hal_status_t HAL_Audio_AmpSetEnabled(bool en);

#ifdef __cplusplus
}
#endif