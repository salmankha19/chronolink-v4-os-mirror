/*
 * driver_v4_gain15.c
 *
 * A SECOND compilation of the real MAX98357A driver, same V4 pin map, but with
 * the JP1 strap read as 15 dB instead of the fitted 12 dB default -- the build
 * the second row of the ceiling table in hal_audio_max98357a.c exists for.
 * stubs/gain15/gain_override_15db.h is force-included (-include) and supplies
 * the strap value; every pin still comes from the real board header.
 *
 * Without this copy the 15 dB arm would be compiled by nothing at all: the
 * shipped board header pins PDL_AUDIO_GAIN_DB to 12, so a mistake in the
 * 13503 constant (or a missing #undef of the arm) would ship unnoticed.
 *
 * The source is #included rather than compiled on its own because the test
 * needs it in the same binary as the 12 dB copy. Its public symbols are renamed
 * first so the two link; everything else in the driver is static, so each copy
 * gets its own amplifier state and its own s_volume_q15. If a new public
 * function is added to hal_audio_max98357a.c and not renamed below, the link
 * fails on a duplicate symbol -- loud, never silent.
 */

#define HAL_Audio_Init           g15_HAL_Audio_Init
#define HAL_Audio_Deinit         g15_HAL_Audio_Deinit
#define HAL_Audio_Play           g15_HAL_Audio_Play
#define HAL_Audio_Stop           g15_HAL_Audio_Stop
#define HAL_Audio_SetVolume      g15_HAL_Audio_SetVolume
#define HAL_Audio_ApplyVolume    g15_HAL_Audio_ApplyVolume
#define HAL_Audio_AmpSetEnabled  g15_HAL_Audio_AmpSetEnabled
#define HAL_Audio_OutputStart    g15_HAL_Audio_OutputStart
#define HAL_Audio_OutputStop     g15_HAL_Audio_OutputStop
/* The backend table is a global symbol too (the selector points at the V4 one):
   renamed for the same reason as the nine functions above. */
#define hal_audio_max98357a_ops  g15_hal_audio_max98357a_ops

#include "hal_audio_max98357a.c"

/* Probe surface, so the test only sees what it uses. */
#include "volume_probe.h"

hal_status_t gain15_init(void)
{
    return g15_HAL_Audio_Init();
}

hal_status_t gain15_deinit(void)
{
    return g15_HAL_Audio_Deinit();
}

hal_status_t gain15_set_volume(uint8_t vol)
{
    return g15_HAL_Audio_SetVolume(vol);
}

hal_status_t gain15_apply_volume(int16_t *pcm, size_t samples)
{
    return g15_HAL_Audio_ApplyVolume(pcm, samples);
}
