#pragma once
/* The extra compilations of the audio HAL in this binary, reduced to the calls
 * the suite makes.
 *
 *   driver_v4_gain15.c  the MAX98357A driver again, at the 15 dB JP1 strap
 *                       (the override force-includes the real board header, so
 *                       the backend macro is still PDL_AUDIO_BACKEND_MAX98357A
 *                       and the file gate compiles the driver).
 *   driver_v4_nosd.c    the MAX98357A driver again, on the V4 pin map with
 *                       SD_MODE read as -1 (strapped): no volume statics, no
 *                       ceiling, apply is HAL_ERR_DEV for every buffer.
 *   driver_rig.c        the ES3C40P rig's backend: the REAL
 *                       hal_audio_es8311.c, renamed (PDL_AUDIO_BACKEND_ES8311).
 *                       Its table is driven DIRECTLY too: this binary has one
 *                       selector object, built for V4.
 *
 * test_gain15_ceiling() and the ES8311 tests drive these, so the ceiling is
 * measured coming out of each build rather than read back out of a macro -- a
 * driver that ignored PDL_AUDIO_GAIN_DB (V4) or the register table (rig) would
 * fail here.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "hal.h"
#include "hal_audio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 12 dB -> 15 dB strap. */
hal_status_t gain15_init(void);
hal_status_t gain15_deinit(void);
hal_status_t gain15_set_volume(uint8_t vol);
hal_status_t gain15_apply_volume(int16_t *pcm, size_t samples);

/* V4 pin map, SD_MODE read as "not under firmware control" (the third
   compilation, driver_v4_nosd.c): the whole volume block is compiled out, so
   HAL_Audio_ApplyVolume() is HAL_ERR_DEV for ANY buffer and HAL_Audio_Play()
   must refuse a valid one. nsm_init()/nsm_deinit() are deliberately NOT
   exported: that copy shares hal_audio_i2s.c's single channel with the V4
   object and must never initialise it. */
hal_status_t nosd_set_volume(uint8_t vol);
hal_status_t nosd_play(int16_t *pcm, size_t samples);

/* ES3C40P rig: PDL_AUDIO_BACKEND_ES8311. The table lives in
   hal_audio_es8311.c (included by driver_rig.c, its public symbols renamed to
   rig_*); the test drives it DIRECTLY, because the one selector object here
   was built for V4. */
extern const hal_audio_ops_t rig_hal_audio_es8311_ops;
hal_status_t rig_init(void);
hal_status_t rig_deinit(void);
hal_status_t rig_set_volume(uint8_t vol);
hal_status_t rig_play(int16_t *pcm, size_t samples);
hal_status_t rig_apply_volume(int16_t *pcm, size_t samples);
hal_status_t rig_output_start(void);
hal_status_t rig_output_stop(void);
/* HAL_Audio_Stop(): the cooperative stop flag play() checks between chunks. */
hal_status_t rig_stop(void);

#ifdef __cplusplus
}
#endif
