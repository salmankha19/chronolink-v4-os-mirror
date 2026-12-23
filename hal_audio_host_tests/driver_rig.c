/*
 * driver_rig.c
 *
 * A SECOND compilation of the same MAX98357A driver for the ES3C40P bring-up
 * rig (-DBOARD_ES3C40P_RIG). That board header sets PDL_PIN_AUDIO_SD_MODE = -1
 * and defines no PDL_AUDIO_GAIN_DB at all, so the whole volume block -- the
 * ceiling, s_volume_q15, the multiply -- is compiled OUT and both entry points
 * are the honest HAL_ERR_DEV stub (Constitution section 12: a stub must not
 * return success).
 *
 * This copy is what stops that guard from being assumed: it is the build in
 * which HAL_Audio_ApplyVolume() must leave the caller's buffer byte-identical
 * and report failure, and in which HAL_Audio_AmpSetEnabled() must never touch
 * a GPIO. If the guard is ever dropped, this copy either fails to compile (no
 * ceiling) or is caught here scaling samples on a board that has no amplifier.
 *
 * Symbols are renamed so it links next to the V4 copy; same rule as
 * driver_v4_gain15.c.
 */

#define HAL_Audio_Init           rig_HAL_Audio_Init
#define HAL_Audio_Deinit         rig_HAL_Audio_Deinit
#define HAL_Audio_Play           rig_HAL_Audio_Play
#define HAL_Audio_Stop           rig_HAL_Audio_Stop
#define HAL_Audio_SetVolume      rig_HAL_Audio_SetVolume
#define HAL_Audio_ApplyVolume    rig_HAL_Audio_ApplyVolume
#define HAL_Audio_AmpSetEnabled  rig_HAL_Audio_AmpSetEnabled
#define HAL_Audio_OutputStart    rig_HAL_Audio_OutputStart
#define HAL_Audio_OutputStop     rig_HAL_Audio_OutputStop

#include "hal_audio_max98357a.c"

/* Probe surface, so the test only sees what it uses. */
#include "volume_probe.h"

hal_status_t rig_init(void)
{
    return rig_HAL_Audio_Init();
}

hal_status_t rig_deinit(void)
{
    return rig_HAL_Audio_Deinit();
}

hal_status_t rig_set_volume(uint8_t vol)
{
    return rig_HAL_Audio_SetVolume(vol);
}

hal_status_t rig_apply_volume(int16_t *pcm, size_t samples)
{
    return rig_HAL_Audio_ApplyVolume(pcm, samples);
}

hal_status_t rig_amp_set_enabled(bool en)
{
    return rig_HAL_Audio_AmpSetEnabled(en);
}

hal_status_t rig_output_start(void)
{
    return rig_HAL_Audio_OutputStart();
}

hal_status_t rig_output_stop(void)
{
    return rig_HAL_Audio_OutputStop();
}
