#pragma once
/* The two extra copies of the MAX98357A driver (driver_v4_gain15.c at the
 * 15 dB JP1 strap, driver_rig.c on the amplifier-less ES3C40P rig), reduced to
 * the calls the suite makes.
 *
 * Same driver source, three configurations, three sets of static state in one
 * process. test_gain15_ceiling() and test_rig_no_volume() drive these, so the
 * ceiling is measured coming out of each build rather than read back out of a
 * macro -- a driver that ignored PDL_AUDIO_GAIN_DB would fail here.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 12 dB -> 15 dB strap. */
hal_status_t gain15_init(void);
hal_status_t gain15_deinit(void);
hal_status_t gain15_set_volume(uint8_t vol);
hal_status_t gain15_apply_volume(int16_t *pcm, size_t samples);

/* ES3C40P rig: PDL_PIN_AUDIO_SD_MODE = -1, no PDL_AUDIO_GAIN_DB. */
hal_status_t rig_init(void);
hal_status_t rig_deinit(void);
hal_status_t rig_set_volume(uint8_t vol);
hal_status_t rig_apply_volume(int16_t *pcm, size_t samples);
hal_status_t rig_amp_set_enabled(bool en);
hal_status_t rig_output_start(void);
hal_status_t rig_output_stop(void);

#ifdef __cplusplus
}
#endif
