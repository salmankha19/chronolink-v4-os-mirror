#ifndef HIL_AUDIO_API_H
#define HIL_AUDIO_API_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Play a mono or stereo 16-bit PCM buffer (blocking). This is the
   actual capability chronolink_hal has today. */
bool audio_play_pcm(const int16_t *pcm, size_t samples);

/* NOT IMPLEMENTED HERE: there is no decoder in the HIL. chronolink_hal's
   HAL_Audio_Play() only accepts raw PCM, so an .mp3 file has to be decoded
   to PCM in chunks and fed to audio_play_pcm(). That decoder now exists:
   chmorgan/esp-libhelix-mp3 (managed component, fixed-point; declared in
   svc_audio's idf_component.yml) is driven by
   components/svc_audio, which is the ONE owner of the audio lifecycle
   (audio_output_start -> audio_play_pcm* -> audio_output_stop, called on its
   own task).
   This function stays a documented failure so no caller believes the HIL
   can play a file by itself. */
bool audio_play_mp3(const char *filepath);

/* Software volume, 0..100: digital attenuation below the board's analog
   ceiling (see hal_audio.h). 100 is the loudest level this board may safely
   drive, NOT digital full scale; 0 is silence. Sampled once per playback by
   svc_audio (design H3) and applied per buffer by audio_apply_volume().

   Returns false when this board has no volume path at all: no amplifier strap
   to derive a ceiling from, or a board that selects PDL_AUDIO_BACKEND_NONE.
   "No volume" is a capability fact, not a fault: svc_audio logs it once and
   plays unattenuated. */
bool audio_set_volume(uint8_t percent_0_100);

/* Scale a mono 16-bit PCM buffer in place by the volume set with
   audio_set_volume(). One call per decoded buffer (~38/s), no allocation, no
   second buffer. Returns false and leaves the buffer untouched when this board
   has no volume path (or pcm is NULL); the caller decides whether that is
   worth a log line. */
bool audio_apply_volume(int16_t *pcm, size_t samples);

/* Output bring-up and teardown ORDER. MAX98357A tON is 7-7.5 ms (datasheet EC
   table), so the amplifier is enabled and settled before the first sample: it
   comes out of shutdown BEFORE any BCLK edge exists, and goes back into
   shutdown BEFORE the clocks stop. That order lives in the driver, not in a
   service: svc_audio calls these two once per playback. Neither writes a
   sample -- the caller's silence flush stays where it is, ahead of
   audio_output_stop().

   There is no HIL wrapper for the amplifier gate or for Init/Deinit: the SD_MODE
   pin (PDL_PIN_AUDIO_SD_MODE = GPIO2 on the final PCB, >= 10 ms tON guard on
   the enable transition) and the I2S channel are both driven inside this pair.
   The old audio_init() / audio_deinit() / audio_amp_set_enabled() wrappers had
   zero callers and were removed on 2026-12-23; the HAL entry points behind them
   stay public in hal_audio.h.

   Both are backend verbs: the adapter calls hal_audio_get_ops()->output_start()
   / ->output_stop() (hal_audio.h), so the board header's PDL_AUDIO_BACKEND_*
   decides what runs and the caller needs no #if. Since 2026-12-23 the ES3C40P
   rig selects PDL_AUDIO_BACKEND_NONE, whose two verbs are honest HAL_ERR_DEV
   stubs (one WARN on the start) -- nothing started, I2S untouched.

   audio_output_start() returns false when the output could not be started:
   the amplifier could not be enabled (nothing was started), I2S could not come
   up (the driver has already released the amplifier), the backend was built
   without a firmware-controlled SD_MODE (the driver refuses rather than play
   into a part it cannot verify), or the board selects PDL_AUDIO_BACKEND_NONE
   (no output path at all).

   audio_output_stop() returns false when either step reported a failure (the
   amplifier release is the status returned when both did); both steps always
   ran. */
bool audio_output_start(void);
bool audio_output_stop(void);
bool audio_is_playing(void);

#ifdef __cplusplus
}
#endif

#endif /* HIL_AUDIO_API_H */
