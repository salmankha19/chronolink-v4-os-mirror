/*
 * audio_api.c
 *
 * Thin adapter over chronolink_hal's HAL_Audio_* (hal_audio.h /
 * hal_audio_max98357a.c). See audio_api.h for why audio_play_mp3()
 * isn't implemented here -- decoding lives in svc_audio
 * (chmorgan/esp-libhelix-mp3, declared in svc_audio's idf_component.yml),
 * and this file stays a pass-through so there is
 * exactly one description of the audio lifecycle.
 */
#include "audio_api.h"
#include "hal_audio.h"
#include "esp_log.h"

static const char *TAG = "AUDIO_API";
static volatile bool s_is_playing = false;

bool audio_init(void)
{
    return HAL_Audio_Init() == HAL_OK;
}

bool audio_deinit(void)
{
    return HAL_Audio_Deinit() == HAL_OK;
}

bool audio_play_pcm(const int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0) return false;
    s_is_playing = true;
    hal_status_t hs = HAL_Audio_Play(pcm, samples);
    s_is_playing = false;
    return hs == HAL_OK;
}

bool audio_play_mp3(const char *filepath)
{
    (void)filepath;
    ESP_LOGE(TAG, "audio_play_mp3: no decoder in the HIL -- svc_audio decodes "
                  "/storage/adhan.mp3 with libhelix-mp3 and calls "
                  "audio_play_pcm() per chunk. Use audio_play_pcm() here.");
    return false;
}

bool audio_set_volume(uint8_t percent_0_100)
{
    /* Pass-through to the HAL, which owns the ceiling: the MAX98357A has no
       digital volume control, so HAL_Audio_SetVolume() stores a Q15
       attenuation multiplier below the board's derived ceiling and
       HAL_Audio_ApplyVolume() applies it per buffer. On a board with no
       amplifier strap the HAL honestly returns HAL_ERR_DEV and this is false;
       the caller decides what "no volume path" means for it. */
    return HAL_Audio_SetVolume(percent_0_100) == HAL_OK;
}

bool audio_apply_volume(int16_t *pcm, size_t samples)
{
    /* Direct pass-through. No log here: svc_audio calls this once per decoded
       frame (~38/s) and reports a false return once per playback. */
    return HAL_Audio_ApplyVolume(pcm, samples) == HAL_OK;
}

bool audio_is_playing(void)
{
    return s_is_playing;
}

/* Amplifier power gate. Direct pass-through: the HAL owns the SD_MODE pin,
   the tON guard and the "disable iff we enabled" flag. */
bool audio_amp_set_enabled(bool en)
{
    return HAL_Audio_AmpSetEnabled(en) == HAL_OK;
}

/* Output bring-up / teardown ORDER. Direct pass-through: the HAL owns the
   amplifier-before-clocks sequence (MAX98357A tON 7-7.5 ms) and unwinds the
   amplifier itself when I2S cannot come up. Call once per playback, around the
   decode loop; silence flush first, then audio_output_stop(). */
bool audio_output_start(void)
{
    return HAL_Audio_OutputStart() == HAL_OK;
}

bool audio_output_stop(void)
{
    return HAL_Audio_OutputStop() == HAL_OK;
}
