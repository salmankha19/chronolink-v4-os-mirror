#ifndef HIL_AUDIO_API_H
#define HIL_AUDIO_API_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Play a mono 16-bit PCM buffer (blocking) at the volume set with
   audio_set_volume(). This is the actual capability chronolink_hal has today.

   THE BUFFER IS MUTABLE AND IS CONSUMED: the backend's play() applies the
   volume itself, so a backend that scales in software (MAX98357A) scales these
   samples IN PLACE before the write, and a caller must not rely on the buffer
   afterwards. A backend with a hardware volume register (ES8311) leaves the
   samples untouched. There is no separate apply step -- see hal_audio.h.

   Returns false for a NULL buffer, a zero length, a failed/short write, OR a
   backend whose volume step cannot run: the HAL refuses to emit samples at an
   unknown level (full-scale PCM into the strapped 12 dB gain sits 4.7 dB above
   the -4.7 dBFS ceiling, ~7.4 W demanded against the 2.5 W rail), so "no volume
   path" means NO audio, never unattenuated audio. svc_audio treats that like
   any other write failure. */
bool audio_play_pcm(int16_t *pcm, size_t samples);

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
   svc_audio (design H3); audio_play_pcm() applies it to every buffer it
   writes, so there is no separate apply call (audio_apply_volume() was
   deleted on 2026-12-24: the MAX98357A's per-frame scale step is inside its
   play(), and an ES8311 will use its hardware volume register).

   Returns false when this board has no volume path at all: no amplifier strap
   to derive a ceiling from (a MAX98357A build whose SD_MODE is strapped to
   VDD), or the codec's register write failed (the ES3C40P rig's ES8311, whose
   volume IS the DAC register 0x32 -- 0 % = the 0x31 mute bits, 100 % = the
   PROVISIONAL -4.0 dB ceiling 0xB7). "No volume" is a capability fact, not a
   fault, and it is NOT a licence to play: audio_play_pcm() then refuses as
   well (see above), so a board with an amplifier but no ceiling produces no
   adhan instead of a 4.7 dB-over-rail one. svc_audio logs this once per
   playback at DEBUG. */
bool audio_set_volume(uint8_t percent_0_100);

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
   decides what runs and the caller needs no #if. Since 2026-12-24 the ES3C40P
   rig selects PDL_AUDIO_BACKEND_ES8311: its output_start brings up I2S + MCLK,
   probes the codec (0xFD/0xFE), writes the register table, unmutes the DAC,
   drives the FM8002E gate LOW and waits T_D (>= 100 ms); its output_stop is
   the reverse (mute, gate HIGH, I2S off, then the channel released).

   audio_output_start() returns false when the output could not be started:
   the amplifier could not be enabled (nothing was started), I2S could not come
   up (the driver has already released the amplifier), the backend was built
   without a firmware-controlled SD_MODE (the driver refuses rather than play
   into a part it cannot verify), or -- on the rig -- the codec did not answer
   its chip-id probe or a register write failed (the channel is stopped again
   and the gate was never enabled).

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
