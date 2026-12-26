/*
 * driver_rig.c
 *
 * The ES3C40P rig's audio backend, compiled into this binary
 * (-DBOARD_ES3C40P_RIG -> PDL_AUDIO_BACKEND_ES8311 in pdl_pins_es3c40p.h):
 * the REAL components/chronolink_hal/src/hal_audio_es8311.c.
 *
 * Until 2026-12-24 this object included hal_audio_none.c, the honest-stub
 * backend the rig carried while neither the ES8311 codec nor the FM8002E had
 * a driver. That file is gone: no board selected it any more. The rig now links
 * the codec driver, and this object is the second compilation of it that makes
 * the suite able to test it at all.
 *
 * SHARED-STATICS INVARIANT (hal_audio_host_tests/README.md): hal_audio_i2s.c is
 * compiled ONCE for the whole binary -- one channel, exactly as the firmware
 * has -- so every rig test that brings the channel up MUST put it back down
 * (rig_deinit() / rig_output_stop()) before the V4 checks run. The driver's own
 * statics (amplifier state, stored volume) are per-copy: this one carries its
 * own.
 *
 * The source is #included, so every public symbol is renamed first: the V4
 * driver (hal_audio_v4.o) already defines the HAL_Audio_* names in this binary,
 * and a new public function added to hal_audio_es8311.c and not renamed below
 * fails the link on a duplicate symbol -- loud, never silent.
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
/* The backend table is a global symbol too: renamed for the same reason. */
#define hal_audio_es8311_ops     rig_hal_audio_es8311_ops

#include "hal_audio_es8311.c"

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

hal_status_t rig_play(int16_t *pcm, size_t samples)
{
    return rig_HAL_Audio_Play(pcm, samples);
}

hal_status_t rig_apply_volume(int16_t *pcm, size_t samples)
{
    return rig_HAL_Audio_ApplyVolume(pcm, samples);
}

hal_status_t rig_stop(void)
{
    return rig_HAL_Audio_Stop();
}

hal_status_t rig_output_start(void)
{
    return rig_HAL_Audio_OutputStart();
}

hal_status_t rig_output_stop(void)
{
    return rig_HAL_Audio_OutputStop();
}
