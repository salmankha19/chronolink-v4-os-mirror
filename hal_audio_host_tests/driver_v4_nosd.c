/*
 * driver_v4_nosd.c
 *
 * A THIRD compilation of the real MAX98357A driver: the same V4 pin map, but
 * with PDL_PIN_AUDIO_SD_MODE read as the "not under firmware control" sentinel
 * (-1), i.e. the build a V4 PCB with SD_MODE strapped to VDD would produce.
 * stubs/nosd/nosd_override.h is force-included (-include) and supplies that one
 * fact; every pin still comes from the real board header.
 *
 * Without this copy the `#else` arm of the volume block (the honest HAL_ERR_DEV
 * with no ceiling, no s_volume_q15 and no multiply) is compiled by nothing at
 * all, and the refusal branch of HAL_Audio_Play() could only ever be reached
 * with pcm == NULL -- HAL_Audio_ApplyVolume()'s argument guard, not a missing
 * volume path. This object is what lets the suite fail the volume step on a
 * VALID buffer.
 *
 * SHARED-STATICS INVARIANT: hal_audio_i2s.c is compiled ONCE for the whole
 * binary (one channel, exactly as the firmware has). This copy therefore must
 * never be initialised: the test drives nsm_play() only, which refuses before
 * hal_audio_i2s_write() is reached, and it asserts that the I2S/GPIO seam saw
 * nothing at all. Its own statics (amplifier state, volume) are compiled out
 * in this build, so nothing here can be shared or interleaved with the V4 copy.
 *
 * The source is #included, so every public symbol is renamed first: if a new
 * public function is added to hal_audio_max98357a.c and not renamed below, the
 * link fails on a duplicate symbol -- loud, never silent.
 */

#define HAL_Audio_Init           nsm_HAL_Audio_Init
#define HAL_Audio_Deinit         nsm_HAL_Audio_Deinit
#define HAL_Audio_Play           nsm_HAL_Audio_Play
#define HAL_Audio_Stop           nsm_HAL_Audio_Stop
#define HAL_Audio_SetVolume      nsm_HAL_Audio_SetVolume
#define HAL_Audio_ApplyVolume    nsm_HAL_Audio_ApplyVolume
#define HAL_Audio_AmpSetEnabled  nsm_HAL_Audio_AmpSetEnabled
#define HAL_Audio_OutputStart    nsm_HAL_Audio_OutputStart
#define HAL_Audio_OutputStop     nsm_HAL_Audio_OutputStop
/* The backend table is a global symbol too: renamed for the same reason. */
#define hal_audio_max98357a_ops  nsm_hal_audio_max98357a_ops

#include "hal_audio_max98357a.c"

/* Probe surface, so the test only sees what it uses. */
#include "volume_probe.h"

hal_status_t nosd_set_volume(uint8_t vol)
{
    return nsm_HAL_Audio_SetVolume(vol);
}

hal_status_t nosd_play(int16_t *pcm, size_t samples)
{
    return nsm_HAL_Audio_Play(pcm, samples);
}
