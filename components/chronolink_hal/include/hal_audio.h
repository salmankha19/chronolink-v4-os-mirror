/*
 * hal_audio.h
 *
 * ChronoLink V4 OS — Audio HAL
 *
 * Copyright (c) 2026 ChronoLink Project
 */
#pragma once
#include "hal.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Backend dispatch -- the COARSE per-board contract.
 *
 * A board has exactly one audio backend. The board header picks it with
 * PDL_AUDIO_BACKEND_* (pdl_pins_v4.h: PDL_AUDIO_BACKEND_MAX98357A;
 * pdl_pins_es3c40p.h: PDL_AUDIO_BACKEND_ES8311) and hal_audio_selector.c refuses
 * a build that selects zero or two of them. hal_audio_get_ops() returns the
 * table for the backend this image was built with: a constant address, valid
 * before any Init, never NULL -- so a caller (the HIL adapter audio_api.c)
 * calls a verb directly, hal_audio_get_ops()->play(pcm, samples), with no
 * cached copy and no NULL check.
 *
 * Only the verbs EVERY backend can answer are in the table. HAL_Audio_Init(),
 * HAL_Audio_Deinit() and HAL_Audio_AmpSetEnabled() are deliberately NOT here:
 * they are the driver's own bring-up contract (a codec with no SD_MODE pin has
 * no amplifier gate to set), and they stay ordinary public HAL functions that
 * the backend compiles or stubs out. HAL_Audio_Stop() is not a verb either --
 * its cooperative-stop flag has no caller at all (docs/DEFERRED_WORK.md A7), so
 * a `stop` entry would be a table slot nothing reads.
 *
 * Four verbs -- and NO `apply_volume` (removed 2026-12-24). Volume used to be
 * a fifth verb because the MAX98357A has no digital volume control and its
 * driver has to scale each buffer in software. That is an implementation
 * detail of THIS part, not a capability every backend has: an ES8311 has a
 * real DAC volume register and needs no per-frame step at all, so the verb
 * would force that driver -- and every future one -- to implement a verb it
 * does not need. `play()` therefore means "get these samples to the speaker
 * at the configured volume": a software-scaling backend scales inside play(),
 * a hardware-volume backend leaves the buffer untouched. Do not add
 * `apply_volume` back to this table.
 *
 * The backend tables themselves are selector-internal: they are declared in
 * hal_audio_selector.c and nowhere else. Nothing outside chronolink_hal names
 * one: the MAX98357A backend lives in hal_audio_max98357a.c (V4) and the ES8311
 * codec + FM8002E backend in hal_audio_es8311.c (the ES3C40P rig). There is no
 * generic "no audio" backend -- the honest stub the rig used to select
 * (hal_audio_none.c, PDL_AUDIO_BACKEND_NONE) was deleted on 2026-12-24 with the
 * ES8311 backend, because no board selected it any more. */
typedef struct {
    const char *name;                          /* "MAX98357A", "NONE", ...    */
    hal_status_t (*output_start)(void);        /* HAL_Audio_OutputStart       */
    hal_status_t (*output_stop)(void);         /* HAL_Audio_OutputStop        */
    /* play() may modify the buffer in place; samples are consumed. A backend
       that scales in software does so here; a backend with hardware volume
       leaves the buffer untouched. */
    hal_status_t (*play)(int16_t *pcm, size_t samples);  /* HAL_Audio_Play      */
    hal_status_t (*set_volume)(uint8_t pct);   /* HAL_Audio_SetVolume         */
} hal_audio_ops_t;

/* The selected backend's table. Never NULL, never changes: a link-time constant
 * (hal_audio_selector.c returns the address of a const table). */
const hal_audio_ops_t *hal_audio_get_ops(void);

hal_status_t HAL_Audio_Init(void);
hal_status_t HAL_Audio_Deinit(void);

/* Play a 16-bit mono PCM buffer (blocking) at the volume last stored by
   HAL_Audio_SetVolume(). The I2S channel is configured for mono; a stereo
   buffer is not accepted.

   THE BUFFER IS MUTABLE AND IS CONSUMED: a backend that scales in software
   does so here, in place, before the write (MAX98357A: the same Q15 ceiling,
   the same rounding, and the same code as HAL_Audio_ApplyVolume(), which is
   what it calls). A backend with a hardware volume register (ES8311) leaves
   the samples untouched and writes them exactly as passed. A caller must
   therefore not read its buffer afterwards and expect the values it passed
   in. There is no separate apply step in the contract -- see the note on
   hal_audio_ops_t above for why the verb is gone.

   If the volume step fails the buffer is NOT written and its status is
   returned (HAL_ERR_DEV): a backend that cannot attenuate must not emit samples
   at an unknown level, because full-scale PCM into the strapped 12 dB gain sits
   4.7 dB above the -4.7 dBFS ceiling and would demand ~7.4 W of the 2.5 W rail
   (2.5 W x 10^(4.7/10) = 7.38 W; docs/audio-adhan-design.md section 3.1).
   So HAL_ERR_DEV from HAL_Audio_Play() can mean "no samples were written"
   (volume step refused) as well as "the write failed"; either way nothing of
   this buffer reached the amplifier. */
hal_status_t HAL_Audio_Play(int16_t *pcm, size_t samples);

/* Request a stop of any in-flight HAL_Audio_Play() from another task.
   Returns HAL_OK if a stop was requested, HAL_ERR_INIT if not initialised.

   NOT a vtable verb, and it has NO caller in the tree as of 2026-12-23: the
   HIL exposes no stop, and svc_audio lets a playback finish. The cooperative
   abort path it triggers (hal_audio_i2s_request_stop() / the write loop's
   check of s_stop_requested) therefore has no trigger; kept, not removed, and
   registered in docs/DEFERRED_WORK.md A7 (needs a real caller -- adhan
   interrupted, mute -- or removal of the mechanism). */
hal_status_t HAL_Audio_Stop(void);

/* Software volume, 0..100 (clamped: > 100 means the ceiling, not more).

   The MAX98357A has no digital volume control -- its gain is fixed by the
   SD_MODE strap (JP1 on the V4 PCB). What this driver offers is digital
   ATTENUATION below a per-board ceiling derived from that strap, the rail
   limit and the datasheet gain window (AUDIO_VOLUME_MAX_Q15 in
   hal_audio_max98357a.c; derivation in docs/audio-adhan-design.md 3.1):

     PDL_AUDIO_GAIN_DB == 12 (V4, JP1 1-2)  -> ceiling Q15 19074  (-4.7 dBFS)
     PDL_AUDIO_GAIN_DB == 15 (JP1 2-3)      -> ceiling Q15 13503  (-7.7 dBFS)

   100 is therefore NOT digital full scale: it is the loudest level this board
   may drive into 4 ohm without leaving the amplifier's linear range. 0 is
   digital silence. Volume is sampled once per playback by svc_audio (design
   H3) and applied by HAL_Audio_Play() to every buffer it writes (there is no
   separate apply call in the contract -- see hal_audio_ops_t above).

   HAL_Audio_SetVolume() is state only on the MAX98357A backend: no I2S call,
   no dependency on HAL_Audio_Init(), valid at any time before the next
   HAL_Audio_Play(). ON THE ES8311 BACKEND (rig) IT IS A REGISTER WRITE: the
   percentage goes to esp_codec_dev_set_out_vol(), which needs the codec to be
   open, so a set_volume() BEFORE HAL_Audio_OutputStart() is refused (HAL_ERR_DEV,
   nothing stored). svc_audio's order -- audio_output_start() first,
   audio_set_volume() second -- already respects that, and HAL_Audio_Init()
   arms 100 % itself, so an output that is started and never set is at the
   ceiling. On the ES8311, 0 % ALSO sets the codec's mute (the vendor's 0x32
   floor is -95.5 dB, not silence) and any value above 0 % clears it.

   Return contract:
     HAL_OK       the multiplier is stored (MAX98357A); applies from the next
                  HAL_Audio_Play() call. On the ES8311 the codec's DAC volume
                  register now holds the new level.
     HAL_ERR_DEV  this backend has no volume path, or the volume write failed:
                  no amplifier strap to derive a ceiling from
                  (PDL_PIN_AUDIO_SD_MODE < 0 under the MAX98357A backend), or --
                  on the ES8311 backend -- the output is not open, or the vendor
                  call (esp_codec_dev_set_out_vol() / _set_out_mute()) was
                  refused (nothing is stored and nothing is retried: the codec
                  is left at the level it already had). Nothing was stored -- an
                  honest failure, never a silent no-op HAL_OK. On a MAX98357A
                  build with no strap HAL_Audio_Play() then REFUSES (the volume
                  step cannot run, so no sample is written); it does not fall
                  back to unattenuated playback. */
hal_status_t HAL_Audio_SetVolume(uint8_t vol);

/* Apply the current software volume to a mono 16-bit PCM buffer IN PLACE.
 *
 * NOT a vtable verb any more (removed from hal_audio_ops_t on 2026-12-24):
 * the MAX98357A driver's HAL_Audio_Play() calls this itself before the I2S
 * write, so the `play()` verb already carries the volume, and an ES8311 will
 * use its hardware volume register instead of scaling at all. Kept public
 * because the host suite tests this multiply directly and play() is defined
 * in terms of it.
 *
 *   pcm      caller's buffer; the same memory comes back scaled (no second
 *            buffer is allocated anywhere, so resident RAM is unchanged).
 *   samples  number of int16_t samples.
 *
 * Each sample becomes ((sample * s_volume_q15) + 16384) >> 15. The multiplier
 * is always below 32768, so no sample can leave int16_t range: there is no
 * clamp and no branch in the loop. The +16384 rounding term makes s and -s
 * differ by at most one count.
 *
 * Return contract:
 *   HAL_OK       buffer scaled in place with the multiplier stored by the last
 *                HAL_Audio_SetVolume() (AUDIO_VOLUME_MAX_Q15 after
 *                HAL_Audio_Init(), i.e. volume 100).
 *   HAL_ERR_DEV  no software scaling step on this backend (PDL_PIN_AUDIO_SD_MODE
 *                < 0 on a MAX98357A build, or the ES8311 backend, whose volume
 *                is the codec's DAC register and which never scales) or
 *                pcm == NULL. The buffer is left EXACTLY as passed. On a
 *                MAX98357A build with no strap HAL_Audio_Play() -- the only
 *                caller in the driver -- returns this status WITHOUT writing, so
 *                no sample reaches the amplifier at a level nobody chose.
 *
 * Task context only, and only from the task that owns the playback: the
 * multiplier is plain driver state, not atomic. */
hal_status_t HAL_Audio_ApplyVolume(int16_t *pcm, size_t samples);

/* Amplifier power state — MAX98357A SD_MODE (PDL_PIN_AUDIO_SD_MODE).
 *
 * On the shipped V4 PCB GPIO2 drives SD_MODE (U7 pin 4) THROUGH R27 (56K 1%),
 * and R15 (10 kR) pulls the SD_MODE node DIRECTLY to GND -- on the amplifier
 * side of R27, the same node as U7 pin 4. The divider is therefore
 * R27 : (R15 || internal R_PD ~100k), NOT "R15 pulls low through R27": if R15
 * sat on the GPIO side, the only pull-down left on the SD_MODE node would be
 * the amplifier's own R_PD, and 3.3V x 100/(56+100) = 2.12V is the LEFT
 * channel strap (> 1.4V), not the summed window. As built, GPIO2 high puts
 * 0.46V typ (0.428-0.495V worst case) on the pin -- inside the guaranteed
 * (L/2 + R/2) window (0.355V < V(SD_MODE) < 0.65V) -- and GPIO2 low is
 * shutdown (0.6 uA, high-Z outputs). R21 (0R to +3V3, bench-only hard-enable
 * in left mode) is DNP. That is the state pdl_board_init() leaves it in, so a
 * boot can never click.
 *
 *   en = true   drive SD_MODE high: amplifier running. This call BLOCKS for
 *               the >= 10 ms tON guard (MAX98357A tON is 7-7.5 ms, datasheet
 *               EC table) so the amplifier is fully out of shutdown before the
 *               first sample reaches it — call it on a task, before
 *               HAL_Audio_Init(), or the adhan's attack is truncated.
 *   en = false  drive SD_MODE low: shutdown, 0.6 uA instead of 340-400 uA
 *               standby. Do it after SDIN has been ramped to zero.
 *
 * MAX98357A datasheet constraints the I2S side must keep honouring. Each
 * bullet below cites its source section and page: LRCLK Polarity p16, I2S/LJ
 * Mode p19, Startup p18, Click-and-Pop p28, and the EC table (tON). The quoted
 * value is the requirement:
 *   - LRCLK/WS supports ONLY 8, 16, 32, 44.1, 48, 88.2 and 96 kHz. 11.025,
 *     12, 22.05 and 24 kHz are NOT supported by the part. 44100 Hz today
 *     (HAL_Audio_Init -> I2S_STD_CLK_DEFAULT_CONFIG(44100)) is valid -- do
 *     NOT "optimise" it to 22050; that rate does not exist on this amplifier.
 *   - BCLK must be 32, 48 or 64 x LRCLK. The current 16-bit, two-slot config
 *     gives 32 x 44100 = 1.4112 MHz.
 *   - PROHIBITION (datasheet LRCLK Polarity p16, repeated I2S/LJ Mode p19):
 *     "Do not remove LRCLK while BCLK is present. Removing LRCLK while BCLK is
 *     present can cause unexpected output behavior including a large DC output
 *     voltage." HAL_Audio_Deinit() satisfies it through i2s_channel_disable(),
 *     which gates the shared clock generator so BCLK and LRCLK stop together.
 *     Not a preference; must not be reordered. LOAD-BEARING ASSUMPTION: that
 *     the two stop together is ESP-IDF implementation behaviour we RELY ON,
 *     not a datasheet guarantee -- if a future IDF version stops them
 *     separately this prohibition would be violated; re-verify on any IDF
 *     upgrade.
 *   - RECOMMENDATION (Click-and-Pop p28): the part has no hardware volume
 *     ramp-down, so "for optimal click-and-pop performance, ramp down the
 *     digital data on SDIN before powering down". svc_audio's silence_flush()
 *     does this before HAL_Audio_OutputStop().
 *   - REQUIRED at all rates (Startup p18): "LRCLK must start within 1/2 LRCLK
 *     period of BCLK starting." ESP-IDF starts both from one channel enable.
 *   - NOT REQUIRED at our rate: the clock/SD_MODE order. Click-and-Pop (p28)
 *     says click-and-pop is "unaffected by power-up or power-down sequencing";
 *     "clocks cannot be applied before the part is enabled" is item 1 of the
 *     BCLK = 256 kHz list (p18), and we run 1.4112 MHz = 44.1k x 32. The driver
 *     still enables the amplifier first and waits >= 10 ms (tON 7-7.5 ms,
 *     datasheet EC table) so the amplifier is out of shutdown before the first
 *     SAMPLE -- otherwise the adhan attack is truncated. That ordering is a
 *     design choice, not a sequencing rule.
 *   - Teardown pointer (the ramp-down itself is the RECOMMENDATION above):
 *     svc_audio's silence_flush() (components/svc_audio/src/svc_audio.c,
 *     AMEND-2) already writes >= 2 DMA chunks of zeros ahead of
 *     audio_output_stop() -- do not reorder that teardown: silence flush ->
 *     HAL_Audio_OutputStop() (amplifier off, then the clocks). The
 *     enable/disable ORDER below is the driver's since
 *     HAL_Audio_OutputStart() / HAL_Audio_OutputStop() exist; svc_audio no
 *     longer calls this function directly.
 *
 * Idempotent: requesting the state the pin is already in returns HAL_OK and
 * does NOT restart the tON guard, so HAL_Audio_Init()'s internal enable is a
 * no-op for a caller that already enabled the amplifier.
 *
 * Return contract:
 *   HAL_OK       the requested state is in effect (or already was).
 *   HAL_ERR_DEV  the pin could not be configured or driven, OR this board has
 *                no firmware-controlled SD_MODE (PDL_PIN_AUDIO_SD_MODE < 0).
 *                A caller that needs the amplifier on (HAL_Audio_OutputStart())
 *                must treat this as a hard failure: the adhan would be silent.
 *                HAL_OK is never returned from the no-pin build, because the
 *                request would not have taken effect (Constitution section 12).
 *
 * Task context only — the OFF->ON transition blocks for the 10 ms tON guard
 * rounded up to at least one tick.
 *
 * The flag it maintains is what makes HAL_Audio_Deinit() disable the
 * amplifier if and only if this driver enabled it. */
hal_status_t HAL_Audio_AmpSetEnabled(bool en);

/* Output lifecycle — the MAX98357A bring-up and teardown ORDER, owned by this
 * driver so a service cannot state it, or state it differently.
 *
 * Datasheet EC table: tON is 7-7.5 ms from SD_MODE low -> high to the amplifier
 * accepting data. Enabling first and waiting tON out puts the amplifier fully
 * out of shutdown before the first sample, so the adhan's attack is not
 * truncated. (At our BCLK, 1.4112 MHz = 44.1 kHz x 32, the datasheet's
 * click-and-pop section says clock/SD_MODE sequencing does not affect
 * click-and-pop; "clocks must not precede enable" is the 256 kHz BCLK mode,
 * which this build does not use. The order is kept regardless, as the
 * conservative one.) HAL_Audio_OutputStart() is therefore amplifier (blocking
 * through the tON guard), then I2S. HAL_Audio_OutputStop() is amplifier into
 * shutdown, then I2S down (Deinit stops BCLK and LRCLK together, so LRCLK is
 * never removed while BCLK is present).
 *
 * Neither function writes a sample: the caller ramps SDIN to zero first
 * (no hardware ramp-down in the part).
 *
 * HAL_Audio_OutputStart() return contract:
 *   HAL_OK       output running: the amplifier is out of shutdown and I2S is
 *                up (SD_MODE boards only — every other build takes HAL_ERR_DEV
 *                below).
 *   HAL_ERR_DEV  nothing was started, for one of two reasons:
 *                  - this board has an amplifier gate and it could not be
 *                    enabled: I2S was never touched and the amplifier was not
 *                    left enabled;
 *                  - the MAX98357A backend is selected but SD_MODE is not
 *                    under firmware control (PDL_PIN_AUDIO_SD_MODE sentinel
 *                    < 0): firmware cannot know whether the part is in
 *                    shutdown, so it refuses rather than play into a silent
 *                    amplifier.
 *                  - (ES8311 backend, the ES3C40P rig) the codec did not answer
 *                    its chip-id probe (0xFD/0xFE), or the vendor codec stack
 *                    (espressif/esp_codec_dev) could not be created, opened or
 *                    given its volume: the I2S channel is released again and the
 *                    FM8002E gate was never enabled. <br>
 *                  The same shaped contract holds for the ES8311 backend's
 *                  bring-up: I2S + MCLK -> chip-id probe -> vendor codec stack
 *                  (esp_codec_dev: its power-up sequence and DAC unmute at open)
 *                  -> ceiling (100 %) armed -> amp enable LOW -> T_D wait
 *                  (>= 100 ms), and the teardown in reverse (mute, amp HIGH,
 *                  esp_codec_dev_close, free the vendor objects, delete the
 *                  channel).
 *   HAL_ERR_INIT I2S could not be brought up. The amplifier, if this driver
 *                enabled it, has already been released by the call.
 *
 * HAL_Audio_OutputStop() return contract:
 *   HAL_OK       amplifier in shutdown (if this driver enabled it) and the
 *                channel released.
 *   HAL_ERR_DEV  the amplifier release failed — reported even when the channel
 *                was released, because an amp left on is a 340-400 uA standby
 *                drain. The channel release is still attempted.
 *   (HAL_ERR_INIT / channel-retry status from HAL_Audio_Deinit() when the
 *   amplifier release succeeded: a retained TX channel blocks the next
 *   OutputStart until a retry succeeds.)
 * Both steps always run; the amplifier failure is the one returned. */
hal_status_t HAL_Audio_OutputStart(void);
hal_status_t HAL_Audio_OutputStop(void);

#ifdef __cplusplus
}
#endif