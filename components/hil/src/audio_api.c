/*
 * audio_api.c
 *
 * Thin adapter over chronolink_hal's audio HAL (hal_audio.h), through the
 * per-board ops table (hal_audio_get_ops()). See audio_api.h for why
 * audio_play_mp3()
 * isn't implemented here --
 * decoding lives in svc_audio
 * (chmorgan/esp-libhelix-mp3, declared in svc_audio's idf_component.yml),
 * and this file stays a pass-through so there is
 * exactly one description of the audio lifecycle.
 *
 * Since 2026-12-23 (branch feat/audio-ops-vtable) the per-board verbs go
 * through hal_audio_get_ops()->verb(). No cached copy, no NULL check: the
 * selector returns the address of a const table chosen at compile time by the
 * board header's PDL_AUDIO_BACKEND_*, so the call is a load of a fixed pointer.
 * That is what lets this one file serve every board -- the MAX98357A backend
 * answers with the V4 driver, PDL_AUDIO_BACKEND_ES8311 with the rig's ES8311
 * codec driver -- and this adapter needs no board #if.
 *
 * HAL_Audio_Init() / _Deinit() / _AmpSetEnabled() are NOT vtable verbs (they
 * are the driver's bring-up contract, hal_audio.h) and they are NOT wrapped
 * here either: audio_init(), audio_deinit() and audio_amp_set_enabled() had
 * zero callers and were removed on 2026-12-23. Nothing in this file calls a
 * HAL_Audio_* entry point by name any more, which is why the NONE backend no
 * longer needs to stub any of them (the rig build links nothing from
 * hal_audio_max98357a.c and nothing misses it).
 */
#include "audio_api.h"
#include "hal_audio.h"
#include "esp_log.h"

static const char *TAG = "AUDIO_API";
static volatile bool s_is_playing = false;

bool audio_play_pcm(int16_t *pcm, size_t samples)
{
    /* The buffer is handed over as mutable on purpose: a backend that scales
       in software (MAX98357A) does it inside play(), before the I2S write, and
       the samples are consumed. Nothing here copies or rescales them. */
    if (!pcm || samples == 0) return false;
    s_is_playing = true;
    hal_status_t hs = hal_audio_get_ops()->play(pcm, samples);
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
    /* Dispatch to the backend, which owns the volume: the MAX98357A has no
       digital volume control, so its set_volume() stores a Q15 attenuation
       multiplier below the board's derived ceiling and its play() applies it
       to every buffer; the rig's ES8311 has a real DAC volume register (0x32)
       and its play() passes the samples through untouched. When the verb
       fails (no strap on a MAX98357A build, or a failed I2C write on the
       codec) it returns HAL_ERR_DEV and this is false; the caller decides what
       "no volume path" means for it. */
    return hal_audio_get_ops()->set_volume(percent_0_100) == HAL_OK;
}

bool audio_is_playing(void)
{
    return s_is_playing;
}

/* Output bring-up / teardown ORDER, through the backend table. The backend
   owns the sequence and unwinds what it acquired itself when a step fails: on
   V4 the amplifier-before-clocks order (MAX98357A tON 7-7.5 ms); on the rig
   I2S + MCLK, the ES8311 probe and register init, the DAC unmute, the FM8002E
   gate LOW and the T_D wait (>= 100 ms). Call once per playback, around the
   decode loop; silence flush first, then audio_output_stop(). */
bool audio_output_start(void)
{
    return hal_audio_get_ops()->output_start() == HAL_OK;
}

bool audio_output_stop(void)
{
    return hal_audio_get_ops()->output_stop() == HAL_OK;
}
