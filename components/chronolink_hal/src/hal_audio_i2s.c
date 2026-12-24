/*
 * hal_audio_i2s.c
 *
 * ChronoLink V4 OS — generic I2S TX plumbing for an amplifier driver
 *
 * Moved verbatim out of hal_audio_max98357a.c (2026-12-23): the channel, the
 * chunking, the write timeout, the stop flag and the teardown order are the
 * same for every I2S amplifier, so they live in one place that includes no
 * board header and holds no chip logic. What stayed with the chip driver is
 * everything that is the chip's: its power gate and timing guard, its volume
 * ceiling, its legal LRCLK rate, and the order its bring-up and teardown must
 * happen in. See hal_audio_i2s.h for the boundary.
 *
 * Copyright (c) 2026 ChronoLink Project
 */
#include "hal_audio_i2s.h"
#include "esp_log.h"
#include "driver/i2s_std.h"

/* The tag is UNCHANGED from the pre-split file on purpose: a playback's serial
   log is byte-identical to what the chip driver printed before the plumbing
   moved here, which is what makes this a move rather than a rewrite. */
static const char *TAG = "HAL_AUDIO";

/* Channel state, owned by this file. s_ready is true only while the channel is
   created, configured and enabled. s_tx_chan doubles as the retained-handle
   flag: a failed i2s_del_channel() leaves a handle behind that has to be
   deleted before a new channel may be created (see hal_audio_i2s_stop()). */
static i2s_chan_handle_t s_tx_chan = NULL;
static bool s_ready = false;
static volatile bool s_stop_requested = false;

hal_audio_i2s_state_t hal_audio_i2s_state(void)
{
    if (s_ready)   return HAL_AUDIO_I2S_UP;
    if (s_tx_chan) return HAL_AUDIO_I2S_HANDLE_STUCK;
    return HAL_AUDIO_I2S_DOWN;
}

hal_status_t hal_audio_i2s_start(const hal_audio_i2s_cfg_t *cfg)
{
    if (!cfg) {
        return HAL_ERR_DEV;
    }

    switch (hal_audio_i2s_state()) {
    case HAL_AUDIO_I2S_UP:
        /* Idempotent: nothing is created and no clock is touched. */
        return HAL_OK;
    case HAL_AUDIO_I2S_HANDLE_STUCK:
        /* A retained handle here means a previous stop() failed to delete the
           channel. Calling i2s_new_channel() would overwrite s_tx_chan and
           leak the old one, so refuse and ask the caller to retry the stop
           first (see the contract comment on hal_audio_i2s_stop()). */
        ESP_LOGE(TAG, "HAL_Audio_Init: TX channel still allocated -- "
                      "retry HAL_Audio_Deinit() first");
        return HAL_ERR_INIT;
    case HAL_AUDIO_I2S_DOWN:
        break;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    esp_err_t ch_err = i2s_new_channel(&chan_cfg, &s_tx_chan, NULL);
    if (ch_err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(ch_err));
        s_tx_chan = NULL;
        return HAL_ERR_INIT;
    }

    /* 16-bit Philips mono for every chip this plumbing serves: another slot
       layout or a second data line gets a field in hal_audio_i2s_cfg_t, never a
       #if here. MCLK comes from the caller because needing one is the part's
       fact (MAX98357A: none, derives its clock from BCLK; ES8311: a real
       MCLK), so this file never hardcodes I2S_GPIO_UNUSED. The rate is the
       caller's for the same reason: which LRCLK rates exist is the part's
       datasheet fact. */
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(cfg->sample_rate_hz),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = (gpio_num_t)cfg->mclk_pin,
            .bclk = (gpio_num_t)cfg->bclk_pin,
            .ws   = (gpio_num_t)cfg->ws_pin,
            .dout = (gpio_num_t)cfg->dout_pin,
            .din  = I2S_GPIO_UNUSED,
        },
    };

    /* MCLK / LRCLK ratio. The default config above fills it with
       I2S_MCLK_MULTIPLE_256, which is what the ES8311's clock-manager values
       are derived for; a caller that depends on the ratio states it through
       the cfg and it lands HERE, so the dependency is visible at the seam
       instead of being an assumption about what the IDF macro happens to
       contain. 0 means "leave the default" (the V4 MAX98357A driver and the
       direct start() in the host suite do not set it -- the part has no MCLK
       pin, so the value moves no clock). */
    if (cfg->mclk_multiple != 0u) {
        std_cfg.clk_cfg.mclk_multiple = (i2s_mclk_multiple_t)cfg->mclk_multiple;
    }

    esp_err_t init_err = i2s_channel_init_std_mode(s_tx_chan, &std_cfg);
    if (init_err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(init_err));
        i2s_del_channel(s_tx_chan);
        s_tx_chan = NULL;
        return HAL_ERR_INIT;
    }

    /* ONE enable for both clocks: BCLK and LRCLK start together, which is what
       the LRCLK-start timing rule asks for (MAX98357A datasheet Startup: LRCLK
       must start within half an LRCLK period of BCLK). */
    esp_err_t en_err = i2s_channel_enable(s_tx_chan);
    if (en_err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(en_err));
        i2s_del_channel(s_tx_chan);
        s_tx_chan = NULL;
        return HAL_ERR_INIT;
    }

    s_ready = true;

    return HAL_OK;
}

hal_status_t hal_audio_i2s_write(const int16_t *pcm, size_t samples)
{
    /* Split the arg checks so callers can tell "not initialised" apart
       from "bad argument". The old code returned HAL_ERR_INIT for both. */
    if (!s_ready || !s_tx_chan) return HAL_ERR_INIT;
    if (!pcm || samples == 0)   return HAL_ERR_DEV;

    /* Clear any stop request left over from a previous call so a stop
       issued between two write() calls does not cancel this one. */
    s_stop_requested = false;

    size_t offset = 0;
    while (offset < samples) {
        if (s_stop_requested) {
            ESP_LOGI(TAG, "playback stopped at %u/%u samples",
                     (unsigned)offset, (unsigned)samples);
            return HAL_OK;   /* caller-requested stop is not a failure */
        }

        size_t chunk = samples - offset;
        if (chunk > HAL_AUDIO_CHUNK_SAMPLES) chunk = HAL_AUDIO_CHUNK_SAMPLES;

        size_t bytes_written = 0;
        esp_err_t err = i2s_channel_write(
            s_tx_chan,
            pcm + offset,
            chunk * sizeof(int16_t),
            &bytes_written,
            HAL_AUDIO_WRITE_TIMEOUT_MS);

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "i2s_channel_write failed at %u/%u samples: %s",
                     (unsigned)offset, (unsigned)samples, esp_err_to_name(err));
            return (err == ESP_ERR_TIMEOUT) ? HAL_ERR_BUS : HAL_ERR_DEV;
        }
        if (bytes_written != chunk * sizeof(int16_t)) {
            ESP_LOGE(TAG, "short write: %u of %u bytes",
                     (unsigned)bytes_written, (unsigned)(chunk * sizeof(int16_t)));
            return HAL_ERR_DEV;
        }

        offset += chunk;
    }

    return HAL_OK;
}

hal_status_t hal_audio_i2s_request_stop(void)
{
    /* Cooperative stop: sets the flag write() checks between chunks. Does not
       touch the channel -- doing so here would race with an in-flight
       i2s_channel_write() on another task. The caller is expected to see
       write() return HAL_OK early, not an error. */
    if (!s_ready) return HAL_ERR_INIT;
    s_stop_requested = true;
    ESP_LOGI(TAG, "stop requested");
    return HAL_OK;
}

hal_status_t hal_audio_i2s_stop(void)
{
    /* Caller contract: do not call this while a write() is in flight on
       another task. There is no lock guarding s_tx_chan or s_ready here; a
       stop-then-teardown sequence should go through request_stop() first and
       wait for write() to return. Enforcing that with a mutex is future work.

       If i2s_del_channel() failed on a previous call, call this again before
       the next start(): start() expects the TX channel slot to be free. */
    if (!s_ready && !s_tx_chan) {
        return HAL_OK;
    }

    hal_status_t status = HAL_OK;

    if (s_tx_chan) {
        /* Disable is best-effort: on a retry after a failed delete,
           the channel is already disabled and IDF returns
           ESP_ERR_INVALID_STATE, which is not a real failure. The
           success criterion is whether the handle is freed below.

           The ORDER is load-bearing: i2s_channel_disable() gates the shared
           clock generator, so BCLK and LRCLK stop TOGETHER. Removing LRCLK
           while BCLK runs is prohibited by the MAX98357A datasheet (LRCLK
           Polarity / I2S-LJ Mode: it can cause unexpected output behaviour
           including a large DC output voltage). That the two stop together is
           ESP-IDF implementation behaviour this code RELIES ON, not a datasheet
           guarantee -- re-verify on any IDF upgrade. */
        esp_err_t dis_err = i2s_channel_disable(s_tx_chan);
        if (dis_err != ESP_OK && dis_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "i2s_channel_disable failed: %s", esp_err_to_name(dis_err));
            /* do not set status here; i2s_del_channel decides success */
        }

        esp_err_t del_err = i2s_del_channel(s_tx_chan);
        if (del_err != ESP_OK) {
            ESP_LOGW(TAG, "i2s_del_channel failed: %s -- keeping handle for retry",
                     esp_err_to_name(del_err));
            status = HAL_ERR_DEV;
        } else {
            s_tx_chan = NULL;
        }
    }

    s_ready = false;
    s_stop_requested = false;
    return status;
}
