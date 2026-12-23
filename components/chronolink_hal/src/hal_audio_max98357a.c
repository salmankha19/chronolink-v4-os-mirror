/*
 * hal_audio_max98357a.c
 *
 * ChronoLink V4 OS — MAX98357A I2S Class-D Amp
 *
 * No I2C/SPI control. I2S TX plus the SD_MODE power gate (GPIO2).
 *
 * What lives here is the PART: the SD_MODE power gate and its tON guard, the
 * software-volume ceiling the fitted gain derives, the LRCLK rate this chip
 * accepts, and the order this chip's bring-up and teardown must happen in. The
 * I2S channel itself -- the channel, its chunking, the write timeout, the stop
 * flag, and the clock start/stop order -- is hal_audio_i2s.c, which includes no
 * board header and holds no chip logic (split out of this file 2026-12-23, a
 * pure move). What stays here is what would have to differ for another part.
 *
 * Copyright (c) 2026 ChronoLink Project
 */
#include "hal_audio.h"
#include "hal_audio_i2s.h"
#include "board_pins.h"
#include "esp_log.h"
#include "driver/gpio.h"
/* I2S_GPIO_UNUSED only: the channel itself is hal_audio_i2s.c's. Included
   because "this part needs no MCLK" is the MAX98357A's fact and therefore
   stated here, not defaulted inside the plumbing. */
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "HAL_AUDIO";

/* LRCLK rate this driver configures, passed to hal_audio_i2s_start(). It lives
   here and not in the plumbing because the legal-rate list is the part's: the
   MAX98357A accepts only 8, 16, 32, 44.1, 48, 88.2 and 96 kHz (datasheet LRCLK
   Polarity). 44.1 kHz matches the adhan assets and svc_audio's own rate. */
#define HAL_AUDIO_MAX98357A_RATE_HZ  44100

/* I2S and SD_MODE pins come from pdl_pins.h (included via board_pins.h
   at the top of this file). PDL_PIN_I2S_BCLK=47, PDL_PIN_I2S_WS=48,
   PDL_PIN_I2S_DOUT=21, PDL_PIN_AUDIO_SD_MODE=2 (GPIO2) on the final PCB.
   GPIO1 is the WS2812B night-lamp data line there, not SD_MODE.

   The three I2S pins are handed to hal_audio_i2s_start() in HAL_Audio_Init();
   hal_audio_i2s.c includes no board header, so the pin values stay here. The
   fourth cfg field is mclk_pin = I2S_GPIO_UNUSED: the MAX98357A derives its
   internal clock from BCLK and has no MCLK pin (datasheet pin list), and that
   is a fact about this part, so it is passed here rather than defaulted in
   hal_audio_i2s.c. A codec that does need a master clock (ES8311, GPIO4 on
   the rig) passes its real pin through the same field.

   An earlier #ifndef fallback block lived here with values 26/25/27,
   routed through CONFIG_BOARD_AUDIO_*. It was unreachable: board_pins.h
   already pulls in pdl_pins.h, which unconditionally defines every
   PDL_PIN_I2S_* and PDL_PIN_AUDIO_SD_MODE macro, so the fallback
   branch never compiled in. The 26/25/27 values did not match this
   PCB anyway. Removed in PR 3. */

/* MAX98357A tON is 7-7.5 ms (datasheet EC table). HAL_Audio_AmpSetEnabled(true)
   waits this long after releasing shutdown so the amplifier is fully out of
   shutdown before the first sample reaches it; otherwise the first
   milliseconds of the adhan -- its attack -- are truncated. The wait is our
   choice, not a hard datasheet sequencing rule: see the output-lifecycle
   comment below (clock/SD_MODE sequencing is click-and-pop relevant only at
   the 256 kHz BCLK mode, which this build does not use). */
#define HAL_AUDIO_AMP_TON_GUARD_MS  10

/* The TX channel, the ready flag and the stop flag are hal_audio_i2s.c's: this
   file reaches them only through hal_audio_i2s_state() / _start() / _write() /
   _request_stop() / _stop(). */

/* Amplifier state, owned by this driver. s_amp_enabled is true only while
   this driver has driven SD_MODE high; it is the single test HAL_Audio_*
   uses to decide whether it may drive the pin low again. That is the third
   pair of the discipline svc_audio applies one layer up: disable iff we
   enabled. s_amp_gpio_ready caches the one-time gpio_config() so a second
   playback does not re-run it.

   Both exist only on a board that has a firmware-controlled SD_MODE pin.
   The only readers/writers are inside HAL_Audio_AmpSetEnabled() and
   amp_release(), each already under the same guard below, so on a board with
   PDL_PIN_AUDIO_SD_MODE = -1 (the ES3C40P rig) there are neither variables
   nor references to them -- an unused static is a -Wunused-variable error,
   and the honest fix is that the state does not exist, not a cast to void. */
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
static bool s_amp_enabled = false;
static bool s_amp_gpio_ready = false;
#endif

/* Software volume ceiling, in Q15. The MAX98357A has no digital volume
   control: its gain is fixed by the SD_MODE strap (JP1: 12 dB shunt fitted on
   the V4 PCB) and the part's own spread, so the only honest volume control is
   digital attenuation BELOW that ceiling. The ceiling is the highest
   multiplier that keeps the speaker inside its linear range, derived from the
   fitted gain and the rail limit (docs/audio-adhan-design.md section 3.1):

     rail limit at the speaker     10.0 dBV   (3.2 W into 4 ohm ~ 11 dBV, margin)
     MAX98357A 0 dBFS output        2.1 dBV   (VDD 5 V, 4 ohm, datasheet EC table)
     fitted maximum gain           12.6 dB    (12 dB strap + 0.6 dB top of the
                                              EC-table gain window)
     ---------------------------------------------------------------------
     0 dBFS into the speaker       14.7 dBV   -> 4.7 dB OVER the rail limit
     ceiling                       -4.7 dBFS  -> 10^(-4.7/20) = 0.5821
                                              -> floor(0.5821 * 32768) = 19074

   15 dB strap (JP1 2-3): 2.1 + 15.6 = 17.7 dBV -> -7.7 dBFS -> 0.4121
   -> floor(0.4121 * 32768) = 13503.

   floor(), not round(): the ceiling is a hard limit, so the rounding error
   has to fall on the quiet side.

   PDL_AUDIO_GAIN_DB (pdl_pins_v4.h, 12) is the board-header fact the strap is
   described in, so the ceiling cannot drift from the fitted resistor: a board
   that changes JP1 and not that symbol fails to build instead of silently
   clipping. A board with no amplifier strap at all (the ES3C40P rig,
   PDL_PIN_AUDIO_SD_MODE = -1) has no gain to derive a ceiling from -- which is
   why this block, the state and both volume entry points sit behind the same
   guard as the SD_MODE state above, and the rig keeps the honest
   HAL_ERR_DEV stub. */
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
#if PDL_AUDIO_GAIN_DB == 12
#define AUDIO_VOLUME_MAX_Q15  19074     /* -4.7 dBFS, 12 dB strap        */
#elif PDL_AUDIO_GAIN_DB == 15
#define AUDIO_VOLUME_MAX_Q15  13503     /* -7.7 dBFS, 15 dB strap        */
#else
#error "PDL_AUDIO_GAIN_DB has no volume ceiling: add its row here and in docs/audio-adhan-design.md section 3.1"
#endif

/* Current multiplier, 0..AUDIO_VOLUME_MAX_Q15. Written by
   HAL_Audio_SetVolume(), read by HAL_Audio_ApplyVolume(). Always <= the
   ceiling, so the shifted product can never leave int16_t range.
   Initialised to the ceiling so a caller that never sets a volume still gets
   the safe level, and re-armed by HAL_Audio_Init() on every playback. */
static int32_t s_volume_q15 = AUDIO_VOLUME_MAX_Q15;
#endif

/* Drive SD_MODE and maintain s_amp_enabled. See hal_audio.h for the full
   contract; this is the only place that writes the pin after board init. */
hal_status_t HAL_Audio_AmpSetEnabled(bool en)
{
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
    /* Idempotent, and deliberately does NOT restart the tON guard: a second
       enable (HAL_Audio_OutputStart()'s explicit call followed by
       HAL_Audio_Init()'s internal one) must not add another 10 ms. */
    if (en == s_amp_enabled) {
        return HAL_OK;
    }

    if (!s_amp_gpio_ready) {
        gpio_config_t sd_conf = {
            .pin_bit_mask = (1ULL << PDL_PIN_AUDIO_SD_MODE),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t cfg_err = gpio_config(&sd_conf);
        if (cfg_err != ESP_OK) {
            /* Do not fall through to gpio_set_level(): driving a pin whose
               configuration failed is not a defined operation. */
            ESP_LOGE(TAG, "SD_MODE GPIO%d config failed: %s",
                     (int)PDL_PIN_AUDIO_SD_MODE, esp_err_to_name(cfg_err));
            return HAL_ERR_DEV;
        }
        s_amp_gpio_ready = true;
    }

    esp_err_t lvl_err = gpio_set_level((gpio_num_t)PDL_PIN_AUDIO_SD_MODE,
                                       en ? 1 : 0);
    if (lvl_err != ESP_OK) {
        ESP_LOGE(TAG, "SD_MODE GPIO%d set %d failed: %s",
                 (int)PDL_PIN_AUDIO_SD_MODE, en ? 1 : 0,
                 esp_err_to_name(lvl_err));
        return HAL_ERR_DEV;
    }

    s_amp_enabled = en;

    if (en) {
        /* The pin is high now; wait tON out so the amplifier is fully out of
           shutdown before the caller puts a sample in front of it. This runs
           before any I2S channel exists, on the caller's task (svc_audio's),
           so the wait costs a delay, not a stall. */
        TickType_t guard = pdMS_TO_TICKS(HAL_AUDIO_AMP_TON_GUARD_MS);
        if (guard == 0) {
            guard = 1;   /* tick rate too coarse to express 10 ms */
        }
        vTaskDelay(guard);
        ESP_LOGI(TAG, "SD_MODE GPIO%d high -- amplifier enabled (waited %d ms for tON)",
                 (int)PDL_PIN_AUDIO_SD_MODE, HAL_AUDIO_AMP_TON_GUARD_MS);
    } else {
        ESP_LOGI(TAG, "SD_MODE GPIO%d low -- amplifier in shutdown",
                 (int)PDL_PIN_AUDIO_SD_MODE);
    }
    return HAL_OK;
#else
    /* No control pin on this board: the hardware strap decides the amplifier's
       state and firmware cannot change it. Returning HAL_OK would claim the
       request took effect, which Constitution section 12 forbids. */
    ESP_LOGW(TAG, "SD_MODE not under firmware control (pin %d) -- amp state unchanged",
             (int)PDL_PIN_AUDIO_SD_MODE);
    (void)en;
    return HAL_ERR_DEV;
#endif
}

/* Return the amplifier to shutdown iff this driver enabled it. Both
   HAL_Audio_Deinit() exit paths call this, so "returning from Deinit leaves
   the amplifier off" holds even when the teardown is the idle one. */
static hal_status_t amp_release(void)
{
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
    if (!s_amp_enabled) {
        return HAL_OK;
    }
    return HAL_Audio_AmpSetEnabled(false);
#else
    return HAL_OK;
#endif
}

hal_status_t HAL_Audio_Init(void)
{
    /* Already up: nothing to re-do, and above all no second volume re-arm --
       the multiplier a caller set between two Init calls survives, which is
       what the pre-split `if (s_inited) return HAL_OK;` did. */
    switch (hal_audio_i2s_state()) {
    case HAL_AUDIO_I2S_UP:
        return HAL_OK;
    case HAL_AUDIO_I2S_HANDLE_STUCK:
        /* A retained handle here means a previous HAL_Audio_Deinit() failed to
           delete the channel. Refused BEFORE the amplifier is touched, exactly
           as before the split: a start that cannot bring the channel up must
           not leave the amplifier enabled. */
        ESP_LOGE(TAG, "HAL_Audio_Init: TX channel still allocated -- "
                      "retry HAL_Audio_Deinit() first");
        return HAL_ERR_INIT;
    case HAL_AUDIO_I2S_DOWN:
        break;
    }

    /* Amplifier first, and before any channel exists: an I2S channel with the
       amplifier in shutdown is silence, so Init is not "ready" until the amp
       is out of shutdown. The >= 10 ms tON wait happens inside the setter,
       i.e. still before the first sample can be played. Idempotent, so
       HAL_Audio_OutputStart()'s explicit enable just before this call is
       normally a no-op. */
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
    hal_status_t amp_status = HAL_Audio_AmpSetEnabled(true);
    if (amp_status != HAL_OK) {
        /* Nothing was allocated yet, so there is no channel to unwind.
           Deinit is still safe to call later: amp_release() runs on its
           idle path too. */
        ESP_LOGE(TAG, "amplifier enable failed (%d) -- I2S not started",
                 (int)amp_status);
        return amp_status;
    }
#endif

    /* The channel itself: hal_audio_i2s.c. The pins, the MCLK decision and the
       rate are the only facts the plumbing cannot know, and the rate is here
       because the legal LRCLK rates are this part's (HAL_AUDIO_MAX98357A_RATE_HZ
       above). Nothing is left allocated when this fails, so the error is
       returned as-is. */
    hal_audio_i2s_cfg_t i2s_cfg = {
        .mclk_pin       = (int)I2S_GPIO_UNUSED,  /* MAX98357A has no MCLK pin */
        .bclk_pin       = PDL_PIN_I2S_BCLK,
        .ws_pin         = PDL_PIN_I2S_WS,
        .dout_pin       = PDL_PIN_I2S_DOUT,
        .sample_rate_hz = HAL_AUDIO_MAX98357A_RATE_HZ,
    };
    hal_status_t io_status = hal_audio_i2s_start(&i2s_cfg);
    if (io_status != HAL_OK) {
        return io_status;
    }

#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
    /* Every playback starts at the board ceiling (volume 100). svc_audio
       calls HAL_Audio_SetVolume() right after this, so the default is for
       a caller that never sets one -- and it means a volume left over from
       the previous adhan cannot survive the Deinit/Init pair. */
    s_volume_q15 = AUDIO_VOLUME_MAX_Q15;
#endif
    ESP_LOGI(TAG, "MAX98357A I2S ready");
    return HAL_OK;
}

hal_status_t HAL_Audio_Deinit(void)
{
    /* Caller contract: do not call this while HAL_Audio_Play() is in
       flight on another task. The channel side of that caveat now lives in
       hal_audio_i2s_stop(); what is specific to this file is that the
       amplifier is a SEPARATE resource from the channel, so it is released on
       BOTH exit paths below, and only if this driver enabled it
       (amp_release). */
    if (hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN) {
        /* Idle path. Still release the amplifier: a failed HAL_Audio_Init()
           may have enabled it before the channel was reached. */
        hal_status_t idle_amp = amp_release();
        if (idle_amp != HAL_OK) {
            ESP_LOGW(TAG, "amplifier shutdown failed on idle deinit (%d)",
                     (int)idle_amp);
        }
        return idle_amp;
    }

    /* (1) Clocks and handle: the plumbing's teardown. It disables then deletes,
       in that order (BCLK and LRCLK stop together), and keeps a handle IDF
       refused to delete -- Init then refuses until a retry succeeds, exactly as
       before the split. */
    hal_status_t status = hal_audio_i2s_stop();

    /* (2) Clocks are gone (or were never up). Put the amplifier back into
       shutdown. HAL_Audio_OutputStop() does this itself, before this call, so
       the usual outcome here is a no-op; the call is what keeps the invariant
       true for any other caller -- and it is where a failed amp_release() in
       OutputStop() is retried. */
    hal_status_t amp_status = amp_release();
    if (amp_status != HAL_OK && status == HAL_OK) {
        status = amp_status;
    }

    ESP_LOGI(TAG, "MAX98357A I2S deinitialized");
    return status;
}

/* ---------------------------------------------------------------------------
 * Output lifecycle -- the bring-up and teardown ORDER, owned here.
 *
 * MAX98357A tON is 7-7.5 ms (datasheet EC table: SD_MODE low -> high to the
 * part accepting data). We enable the amplifier first and wait tON out
 * (HAL_Audio_AmpSetEnabled(true) blocks through HAL_AUDIO_AMP_TON_GUARD_MS,
 * 10 ms) so the amplifier is fully out of shutdown before the first sample is
 * played; inside that window the adhan's attack is truncated. That is why the
 * order is enable -> wait -> clocks, and why it lives with the part's driver:
 * no service can get it wrong.
 *
 * It is NOT a hard datasheet sequencing rule at our clock rate. The datasheet's
 * click-and-pop section says that at our BCLK (1.4112 MHz = 44.1 kHz x 32)
 * clock/SD_MODE sequencing does not affect click-and-pop; the "clocks must not
 * precede enable" rule belongs to the 256 kHz BCLK mode, which this build does
 * not use. The teardown order (amplifier off, then the clocks) is kept as the
 * conservative counterpart of the same habit, not because removing LRCLK while
 * BCLK runs would corrupt the output at this rate -- HAL_Audio_Deinit() stops
 * both clocks together through hal_audio_i2s_stop() (i2s_channel_disable() in
 * hal_audio_i2s.c) in any case.
 *
 * Neither function writes a sample. The part has no hardware volume ramp-down,
 * so the caller ramps SDIN to zero first (svc_audio's silence_flush(), AMEND-2)
 * before HAL_Audio_OutputStop().
 *
 * A board with no firmware-controlled SD_MODE (PDL_PIN_AUDIO_SD_MODE sentinel
 * < 0) is not a board with an unavailable amplifier but a board with no output
 * path this backend can drive (ES8311 codec: no driver, no MCLK in the pin
 * table), so HAL_Audio_OutputStart() fails there without touching I2S.
 * INTERIM until PDL_AUDIO_BACKEND_* selects a backend per board.
 * ------------------------------------------------------------------------- */

hal_status_t HAL_Audio_OutputStart(void)
{
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
    /* (1) Amplifier out of shutdown FIRST: this is the call that pays the tON
       guard, and no I2S channel exists yet, so the amplifier is fully out of
       shutdown before the first sample can reach it (our order by choice --
       see the comment above). Nothing has been acquired at this point, so a
       failure returns with nothing to unwind. */
    hal_status_t amp_status = HAL_Audio_AmpSetEnabled(true);
    if (amp_status != HAL_OK) {
        ESP_LOGE(TAG, "output start: amplifier enable failed (%d) -- I2S not started",
                 (int)amp_status);
        return amp_status;
    }
#else
    /* INTERIM, until PDL_AUDIO_BACKEND_* lands: this build has no audio OUTPUT
       PATH at all, which is a stronger statement than "no amplifier gate".
       PDL_PIN_AUDIO_SD_MODE is the sentinel (< 0), and the part this board
       actually carries -- an ES8311 codec -- has no driver here and no MCLK in
       the pin table, so there is no configuration I2S could be brought up
       into. Failing the start is the honest answer, and it restores the
       pre-refactor outcome: svc_audio publishes EVENT_AUDIO_ERROR
       (stage=HAL_INIT) and skips the adhan instead of decoding a whole file
       into an unconfigured codec. The decision belongs to the backend, so
       svc_audio gets NO board #if for it. Nothing was acquired here, so there
       is nothing to unwind and I2S is never touched. */
    ESP_LOGW(TAG, "output start: no audio output path on this board (SD_MODE "
                  "sentinel %d; ES8311 codec driver not present, MCLK not in the "
                  "pin table) -- output not started, INTERIM until "
                  "PDL_AUDIO_BACKEND_* lands",
             (int)PDL_PIN_AUDIO_SD_MODE);
    return HAL_ERR_DEV;
#endif

    /* (2) Clocks, only now. HAL_Audio_Init() enables the amplifier internally
       too; that call is idempotent and does not pay the tON guard a second
       time (see HAL_Audio_AmpSetEnabled). */
    hal_status_t io_status = HAL_Audio_Init();
    if (io_status != HAL_OK) {
        /* Unwind what this function acquired. amp_release() disables the
           amplifier iff this driver enabled it and is a HAL_OK no-op on a
           board with no SD_MODE pin, so one call serves both builds. */
        hal_status_t rel = amp_release();
        if (rel != HAL_OK) {
            ESP_LOGW(TAG, "output start: amplifier release after a failed I2S "
                          "init returned %d -- HAL_Audio_Deinit() retries it",
                     (int)rel);
        }
        return io_status;
    }
    return HAL_OK;
}

hal_status_t HAL_Audio_OutputStop(void)
{
    /* (1) Amplifier into shutdown first: 0.6 uA instead of 340-400 uA standby,
       and a live output stage cannot mask a later I2S fault. amp_release()
       disables iff this driver enabled it and is a no-op without SD_MODE. */
    hal_status_t amp_status = amp_release();
    if (amp_status != HAL_OK) {
        ESP_LOGW(TAG, "output stop: amplifier shutdown failed (%d)", (int)amp_status);
    }

    /* (2) Clocks next, and unconditionally: BCLK/LRCLK must still stop when (1)
       failed, and HAL_Audio_Deinit() is also what retries the amplifier
       release. */
    hal_status_t io_status = HAL_Audio_Deinit();
    if (io_status != HAL_OK) {
        ESP_LOGW(TAG, "output stop: I2S deinit failed (%d) -- Init refuses to "
                      "run until a retry succeeds", (int)io_status);
    }

    /* The amplifier failure is reported first: an amp left out of shutdown is
       a 340-400 uA standby drain plus a live output stage into the next
       playback, while a retained channel only blocks the next start (loudly). */
    return (amp_status != HAL_OK) ? amp_status : io_status;
}

hal_status_t HAL_Audio_Play(const int16_t *pcm, size_t samples)
{
    /* The chunking, the write timeout, the short-write check, the error
       mapping and the cooperative-stop check are all hal_audio_i2s_write()
       (hal_audio_i2s.c), and that is the contract this function keeps:
       HAL_ERR_INIT when the channel is not up, HAL_ERR_DEV for a bad argument
       or a failed/short write, HAL_ERR_BUS on a write timeout, and HAL_OK --
       not an error -- when a stop was requested. */
    return hal_audio_i2s_write(pcm, samples);
}

hal_status_t HAL_Audio_Stop(void)
{
    /* Cooperative stop: sets the flag the write loop checks between chunks. It
       does not touch the channel -- doing so here would race with an in-flight
       i2s_channel_write() on another task. The caller is expected to see
       HAL_Audio_Play() return HAL_OK early, not an error; see the header
       comment on HAL_Audio_Stop(). */
    return hal_audio_i2s_request_stop();
}

hal_status_t HAL_Audio_SetVolume(uint8_t vol)
{
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
    /* Digital attenuation below the board's analog ceiling, NOT a gain
       control: the MAX98357A's own gain is fixed by the SD_MODE strap and this
       call cannot change it. What it changes is the Q15 multiplier
       HAL_Audio_ApplyVolume() will use for the next buffer. The ceiling is
       AUDIO_VOLUME_MAX_Q15 above (docs/audio-adhan-design.md section 3.1).

       vol is CLAMPED, not rejected: 100 means "as loud as the board may safely
       go", so a larger value cannot mean louder. State only -- no I2S call and
       no dependency on the channel state, so it is valid before or after
       HAL_Audio_Init() and cannot fail on this board. */
    uint32_t pct = (vol > 100) ? 100u : (uint32_t)vol;

    s_volume_q15 = (int32_t)((pct * (uint32_t)AUDIO_VOLUME_MAX_Q15) / 100u);
    ESP_LOGI(TAG, "software volume %u %% -> Q15 %d of ceiling %d",
             (unsigned)pct, (int)s_volume_q15, (int)AUDIO_VOLUME_MAX_Q15);
    return HAL_OK;
#else
    /* No amplifier on this board (PDL_PIN_AUDIO_SD_MODE = -1), so there is no
     * fitted gain to derive a ceiling from and nothing to attenuate below.
     *
     * Constitution section 12 (honest-stub rule): returning HAL_OK from a
     * function that does nothing is forbidden -- a caller that checked the
     * result would conclude volume had been set. Return HAL_ERR_DEV so the
     * failure is visible; svc_audio treats it as "no volume path" and plays
     * unattenuated.
     *
     * If a future revision fits an amplifier on the rig (or replaces the amp
     * with a digitally controlled one), this function becomes real. Until
     * then, it is a stub. */
    ESP_LOGW(TAG, "Volume control not supported on this board (pin %d): no "
                  "amplifier gain to derive a ceiling from",
             (int)PDL_PIN_AUDIO_SD_MODE);
    (void)vol;
    return HAL_ERR_DEV;
#endif
}

hal_status_t HAL_Audio_ApplyVolume(int16_t *pcm, size_t samples)
{
#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0
    size_t i;

    if (!pcm) {
        return HAL_ERR_DEV;
    }

    /* In place: the caller's PCM buffer (svc_audio's ctx->mono / ctx->pcm) is
       the only storage involved, so no buffer is added anywhere and the
       resident-RAM figures do not move.

       s_volume_q15 <= AUDIO_VOLUME_MAX_Q15 < 32768, so the shifted product can
       never leave int16_t range: no clamp and no branch per sample. The +16384
       term is the round-half-up of the Q15 shift: without it every small
       negative sample would round towards zero's neighbour, and with it a
       sample and its negation differ by at most one count. */
    for (i = 0; i < samples; i++) {
        pcm[i] = (int16_t)(((int32_t)pcm[i] * s_volume_q15 + 16384) >> 15);
    }
    return HAL_OK;
#else
    /* Nothing to attenuate below: this board has no amplifier strap
       (PDL_PIN_AUDIO_SD_MODE = -1) and therefore no derived ceiling. The buffer
       is left EXACTLY as passed -- an honest HAL_ERR_DEV, never a half-applied
       scale.

       No log here: svc_audio calls this once per decoded frame (~38/s) and
       logs the false return itself, once per playback. */
    (void)pcm;
    (void)samples;
    return HAL_ERR_DEV;
#endif
}
