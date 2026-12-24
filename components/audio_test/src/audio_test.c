#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "audio_test.h"
#include "audio_api.h"   /* HIL: audio_output_start / audio_play_pcm / ...  */
#include "hal_audio.h"   /* hal_audio_get_ops()->name, a log line only       */

#define TAG "AUDIO_TEST"

/* Must match the sample rate the selected audio backend configures the I2S
   channel for (HAL_AUDIO_MAX98357A_RATE_HZ in hal_audio_max98357a.c for the
   V4 MAX98357A backend, passed to hal_audio_i2s_start() ->
   I2S_STD_CLK_DEFAULT_CONFIG). If that ever changes, update this too —
   there's no runtime query for it. */
#define AUDIO_TEST_SAMPLE_RATE 44100
#define AUDIO_TEST_CHUNK_SAMPLES 1024
#define AUDIO_TEST_AMPLITUDE 8000 /* ~25% of int16 full scale; leaves headroom */
#define AUDIO_TEST_FADE_MS 5      /* short fade in/out to avoid click/pop */

static volatile bool s_is_playing = false;
static volatile bool s_stop_requested = false;

/* Fill `out` with `count` samples of a sine tone at `freq_hz`, applying a
   short linear fade in/out so starting/stopping doesn't produce an
   audible click. `phase_start` lets callers chain buffers (e.g. the
   sweep) without a phase discontinuity; returns the phase to resume at. */
static double fill_tone(int16_t *out, size_t count, double freq_hz, double phase_start)
{
    size_t fade_samples = (AUDIO_TEST_SAMPLE_RATE * AUDIO_TEST_FADE_MS) / 1000;
    if (fade_samples > count / 2) fade_samples = count / 2;

    double phase = phase_start;
    double phase_inc = 2.0 * M_PI * freq_hz / AUDIO_TEST_SAMPLE_RATE;

    for (size_t i = 0; i < count; i++) {
        double amp = AUDIO_TEST_AMPLITUDE;
        if (fade_samples > 0) {
            if (i < fade_samples) {
                amp *= (double)i / (double)fade_samples;
            } else if (i >= count - fade_samples) {
                amp *= (double)(count - 1 - i) / (double)fade_samples;
            }
        }
        out[i] = (int16_t)(amp * sin(phase));
        phase += phase_inc;
        if (phase > 2.0 * M_PI) phase -= 2.0 * M_PI;
    }
    return phase;
}

/* Fill `out` with `count` samples of a linear chirp from f0 to f1 Hz
   across the whole buffer. */
static void fill_sweep(int16_t *out, size_t count, double f0, double f1)
{
    size_t fade_samples = (AUDIO_TEST_SAMPLE_RATE * AUDIO_TEST_FADE_MS) / 1000;
    if (fade_samples > count / 2) fade_samples = count / 2;

    double duration_s = (double)count / AUDIO_TEST_SAMPLE_RATE;
    double k = (f1 - f0) / duration_s; /* Hz per second */

    for (size_t i = 0; i < count; i++) {
        double t = (double)i / AUDIO_TEST_SAMPLE_RATE;
        /* Instantaneous phase for a linear frequency sweep:
           phase(t) = 2*pi*(f0*t + k*t^2/2) */
        double phase = 2.0 * M_PI * (f0 * t + 0.5 * k * t * t);

        double amp = AUDIO_TEST_AMPLITUDE;
        if (fade_samples > 0) {
            if (i < fade_samples) {
                amp *= (double)i / (double)fade_samples;
            } else if (i >= count - fade_samples) {
                amp *= (double)(count - 1 - i) / (double)fade_samples;
            }
        }
        out[i] = (int16_t)(amp * sin(phase));
    }
}

/* Push `buf` (count samples) to the HAL in chunks, re-checking
   s_stop_requested between chunks so audio_test_stop() actually cuts
   playback short instead of just being a no-op flag nobody reads.

   `buf` is MUTABLE, not const: audio_play_pcm() hands the samples to the
   backend's play(), and a software-volume backend (MAX98357A) scales them in
   place before the write. The buffers this file passes are malloc'd by
   audio_test_play_tone() / audio_test_play_sweep(), so that is legal; no
   static const tone table may be passed here. */
static esp_err_t play_buffer_chunked(int16_t *buf, size_t count)
{
    size_t offset = 0;
    while (offset < count) {
        if (s_stop_requested) {
            ESP_LOGI(TAG, "   [STOP] Playback cut short by audio_test_stop()");
            break;
        }
        size_t chunk = count - offset;
        if (chunk > AUDIO_TEST_CHUNK_SAMPLES) chunk = AUDIO_TEST_CHUNK_SAMPLES;

        /* HIL, not HAL: audio_play_pcm() dispatches through the selected
           backend's table, so this component runs on any board and reports an
           honest failure (a bring-up that did not finish, a refused volume
           write) instead of failing to link. The HAL's own failure detail
           (which error, which chunk) is logged by the backend / reported by
           svc_audio; here only the offset matters. */
        if (!audio_play_pcm(buf + offset, chunk)) {
            ESP_LOGE(TAG, "audio_play_pcm failed at offset %u", (unsigned)offset);
            return ESP_FAIL;
        }
        offset += chunk;
    }
    return ESP_OK;
}

esp_err_t audio_test_init(void) {
    ESP_LOGI(TAG, "========================================");
#if CONFIG_AUDIO_TEST_SIMULATION
    ESP_LOGI(TAG, "AUDIO TEST - SIMULATION MODE");
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "Board: %s (audio backend: %s)", PDL_BOARD_NAME,
             hal_audio_get_ops()->name);
    ESP_LOGI(TAG, "I2S Pins (would be configured):");
    ESP_LOGI(TAG, "  -> BCLK  = GPIO%d", PDL_PIN_I2S_BCLK);
    ESP_LOGI(TAG, "  -> LRCK  = GPIO%d", PDL_PIN_I2S_WS);
    ESP_LOGI(TAG, "  -> DOUT  = GPIO%d", PDL_PIN_I2S_DOUT);
#ifdef PDL_PIN_I2S_MCLK
    ESP_LOGI(TAG, "  -> MCLK  = GPIO%d (the ES8311 divides it; V4 has none)", PDL_PIN_I2S_MCLK);
#endif
    ESP_LOGI(TAG, "  -> amp gate (PDL_PIN_AUDIO_SD_MODE) = GPIO%d (-1: not firmware-owned)",
             PDL_PIN_AUDIO_SD_MODE);
#ifdef PDL_PIN_AUDIO_AMP_EN
    ESP_LOGI(TAG, "  -> amp enable (PDL_PIN_AUDIO_AMP_EN) = GPIO%d (ACTIVE LOW: LOW enables)",
             PDL_PIN_AUDIO_AMP_EN);
#endif
    ESP_LOGI(TAG, "The selected backend decides what a real playback does: the");
    ESP_LOGI(TAG, "MAX98357A driver on V4 (PDL_AUDIO_BACKEND_MAX98357A), the ES8311");
    ESP_LOGI(TAG, "codec + FM8002E driver on the rig (PDL_AUDIO_BACKEND_ES8311).");
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "Audio test initialized (SIMULATION — no hardware touched)");
    s_is_playing = false;
    s_stop_requested = false;
    return ESP_OK;
#else
    ESP_LOGI(TAG, "AUDIO TEST - HARDWARE MODE");
    ESP_LOGI(TAG, "========================================");
    /* HIL, not HAL: audio_output_start() calls the selected backend's
       output_start(), which owns the bring-up order -- the MAX98357A's
       amplifier-before-clocks sequence and its tON guard on V4, I2S + MCLK,
       the ES8311 probe and register init, the DAC unmute, the FM8002E gate and
       its T_D wait on the rig. A false return is an honest failure of that
       bring-up (nothing started), never a missing symbol. (No
       audio_test_deinit() exists, so the output is not stopped at the end of a
       test run -- same as before.) */
    if (!audio_output_start()) {
        ESP_LOGE(TAG, "audio_output_start failed -- no audio output path on this board");
        return ESP_FAIL;
    }
    s_is_playing = false;
    s_stop_requested = false;
    ESP_LOGI(TAG, "Audio test initialized (backend %s up)",
             hal_audio_get_ops()->name);
    return ESP_OK;
#endif
}

esp_err_t audio_test_play_tone(uint32_t freq, uint32_t duration_ms) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "PLAYING TEST TONE");
    ESP_LOGI(TAG, "   Frequency: %u Hz", (unsigned)freq);
    ESP_LOGI(TAG, "   Duration:  %u ms", (unsigned)duration_ms);
    ESP_LOGI(TAG, "   Channel:   RIGHT (mono)");

#if CONFIG_AUDIO_TEST_SIMULATION
    ESP_LOGI(TAG, "   [SIMULATION] Tone playing...");
    s_is_playing = true;
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    s_is_playing = false;
    ESP_LOGI(TAG, "   [SIMULATION] Tone complete!");
    return ESP_OK;
#else
    size_t count = ((uint64_t)AUDIO_TEST_SAMPLE_RATE * duration_ms) / 1000;
    int16_t *buf = malloc(count * sizeof(int16_t));
    if (!buf) {
        ESP_LOGE(TAG, "malloc(%u samples) failed", (unsigned)count);
        return ESP_ERR_NO_MEM;
    }
    fill_tone(buf, count, (double)freq, 0.0);

    s_stop_requested = false;
    s_is_playing = true;
    esp_err_t err = play_buffer_chunked(buf, count);
    s_is_playing = false;
    free(buf);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "   Tone complete");
    }
    return err;
#endif
}

esp_err_t audio_test_play_beep_sequence(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "PLAYING BEEP SEQUENCE");
    ESP_LOGI(TAG, "   Channel: RIGHT (mono)");

    int beep_durations[] = {200, 200, 200};
    int pause_durations[] = {300, 300, 0};

    s_stop_requested = false;
    for (int i = 0; i < 3; i++) {
        if (s_stop_requested) {
            ESP_LOGI(TAG, "   [STOP] Beep sequence cut short");
            break;
        }
        ESP_LOGI(TAG, "   Beep %d/3 (880Hz, %dms)", i + 1, beep_durations[i]);
        esp_err_t err = audio_test_play_tone(880, beep_durations[i]);
        if (err != ESP_OK) return err;

        if (pause_durations[i] > 0 && !s_stop_requested) {
            vTaskDelay(pdMS_TO_TICKS(pause_durations[i]));
        }
    }

    ESP_LOGI(TAG, "   Beep sequence complete");
    return ESP_OK;
}

esp_err_t audio_test_play_sweep(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "PLAYING FREQUENCY SWEEP");
    ESP_LOGI(TAG, "   Range: 200Hz -> 2000Hz");
    ESP_LOGI(TAG, "   Duration: 3000ms");
    ESP_LOGI(TAG, "   Channel: RIGHT (mono)");

#if CONFIG_AUDIO_TEST_SIMULATION
    ESP_LOGI(TAG, "   [SIMULATION] Sweep playing...");
    s_is_playing = true;
    vTaskDelay(pdMS_TO_TICKS(3000));
    s_is_playing = false;
    ESP_LOGI(TAG, "   [SIMULATION] Sweep complete!");
    return ESP_OK;
#else
    size_t count = ((uint64_t)AUDIO_TEST_SAMPLE_RATE * 3000) / 1000;
    int16_t *buf = malloc(count * sizeof(int16_t));
    if (!buf) {
        ESP_LOGE(TAG, "malloc(%u samples) failed", (unsigned)count);
        return ESP_ERR_NO_MEM;
    }
    fill_sweep(buf, count, 200.0, 2000.0);

    s_stop_requested = false;
    s_is_playing = true;
    esp_err_t err = play_buffer_chunked(buf, count);
    s_is_playing = false;
    free(buf);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "   Sweep complete");
    }
    return err;
#endif
}

esp_err_t audio_test_stop(void) {
    /* Chunked playback loops (play_buffer_chunked) poll this between
       chunks, so this actually interrupts a tone/sweep in progress
       instead of just flipping a flag nobody reads. */
    s_stop_requested = true;
    ESP_LOGI(TAG, "Audio stop requested");
    return ESP_OK;
}

bool audio_test_is_playing(void) {
    return s_is_playing;
}