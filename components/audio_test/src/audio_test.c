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
#include "svc_audio.h"   /* svc_audio_play_asset(), the bench console commands */
#include "esp_console.h" /* console REPL over USB-Serial-JTAG (commands only)  */
#include "hal_i2c.h"     /* HAL_I2C_Read: the `audio_peek` bench command (read-only) */
#include "es8311_regs.h" /* ES8311_I2C_ADDR (0x18): same header the codec driver uses */
#include "svc_network.h" /* svc_network_set_credentials(): the `wifi_set` bench command */
#include "esp_system.h"  /* esp_restart(): `wifi_set` reboots; esp_get_minimum_free_heap_size(): `heap` */
#include "svc_http.h"    /* svc_http_get_api_token(): the `api_token` bench command */
#include "esp_heap_caps.h" /* heap_caps_get_free_size()/largest_free_block(): the `heap` command */
#include "esp_wifi.h"    /* esp_wifi_set_bandwidth()/get_bandwidth(): the `wifi_bw` command */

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
   static const tone table may be passed here.

   The buffer is MONO, and stays mono: the SLOTS are the plumbing's. Since
   2026-12-26 the rig's ES8311 backend runs the VENDOR codec stack
   (espressif/esp_codec_dev) on its own MONO-slot channel, so its play() hands
   these mono samples to esp_codec_dev_write() unchanged and the vendor data
   interface narrows them to the LEFT slot -- the one 0x09 SDP_IN_SEL = 0 feeds
   the DAC from. On V4 the MAX98357A keeps MONO slots too, and the ESP32-S3 TX
   peripheral repeats the active slot on the inactive one. Duplicating here
   would put TWO frames in for every sample and halve the pitch on both boards. */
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
           write) instead of failing to link. The return code is the HIL's
           bool (the backend's hal_status_t is folded into it in audio_api.c;
           the backend itself logs the detail), so it is logged here with the
           offset and chunk size on failure and at DEBUG on success. */
        bool played = audio_play_pcm(buf + offset, chunk);
        if (!played) {
            /* The return code IS the status the HIL exposes (bool; the
               backend's hal_status_t is folded into it inside audio_api.c),
               so it is logged as-is and the caller gets ESP_FAIL: nothing
               downstream may claim the tone completed. */
            ESP_LOGE(TAG, "audio_play_pcm(chunk at offset %u, %u samples) returned %d (false) "
                          "-- playback FAILED, the tone is NOT complete",
                     (unsigned)offset, (unsigned)chunk, (int)played);
            return ESP_FAIL;
        }
        ESP_LOGD(TAG, "audio_play_pcm(chunk at offset %u, %u samples) returned %d (true)",
                 (unsigned)offset, (unsigned)chunk, (int)played);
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
       amplifier-before-clocks sequence and its tON guard on V4; on the rig
       I2S + MCLK, the ES8311 chip-id probe, the vendor codec stack
       (esp_codec_dev: power-up, open, DAC unmute), the ceiling, then the
       FM8002E gate and its T_D wait. A false return is an honest failure of
       that bring-up (nothing started), never a missing symbol. (No
       audio_test_deinit() exists, so the output is not stopped at the end of a
       test run -- same as before.) */
    bool started = audio_output_start();
    if (!started) {
        ESP_LOGE(TAG, "audio_output_start() returned %d (false) -- no audio output path on this board",
                 (int)started);
        return ESP_FAIL;
    }
    s_is_playing = false;
    s_stop_requested = false;
    ESP_LOGI(TAG, "audio_output_start() returned %d (true) -- backend %s up",
             (int)started, hal_audio_get_ops()->name);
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
    } else {
        ESP_LOGE(TAG, "   Tone NOT complete (play_buffer_chunked -> %s)",
                 esp_err_to_name(err));
    }
    return err;
#endif
}

/* The three-beep sequence that used to follow the boot tone (3 x 880 Hz /
   200 ms with 300 ms gaps) was removed on 2026-12-28: bring-up scaffolding,
   not a boot sound. The single tone audio_test_play_tone() plays is now the
   whole of the boot chime; the volume bracket around it (half the configured
   adhan_volume, restored afterwards) lives in app_main() -- this component
   plays the tone it is handed, at whatever level the output is at. */

esp_err_t audio_test_play_sweep(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "PLAYING FREQUENCY SWEEP");
    ESP_LOGI(TAG, "   Range: 200Hz -> 2000Hz");
    ESP_LOGI(TAG, "   Duration: 3000ms");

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
    } else {
        ESP_LOGE(TAG, "   Sweep NOT complete (play_buffer_chunked -> %s)",
                 esp_err_to_name(err));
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

/* ---------------------------------------------------------------------------
 * Bench console (CONFIG_AUDIO_TEST_ENABLE only)
 *
 * Eight commands, registered on the ESP-IDF console (`console` component) and
 * served by a REPL over USB-Serial-JTAG -- the board's only populated serial
 * path (main.c #errors when CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG is off; that
 * symbol is what defines esp_console_dev_usb_serial_jtag_config_t at all):
 *
 *   play_adhan   -> svc_audio_play_asset("/storage/adhan.mp3")
 *   play_fajr    -> svc_audio_play_asset("/storage/fajr.mp3")
 *   audio_peek   -> READ ONE ES8311 register at 0x18, full 0x00-0xFF range,
 *                   never writes; 0xFC bits 6:4 decoded as FLAG_CSM_CHIP
 *   wifi_set     -> svc_network_set_credentials(ssid, pass) + esp_restart():
 *                   the bench bypass for the whole OOBE path (no AP, no QR,
 *                   no portal) -- see cmd_wifi_set()
 *   api_token    -> svc_http_get_api_token(): print the X-Chronolink-Auth
 *                   token (the web UI's "Bearer" secret) -- see cmd_api_token()
 *   heap         -> read-only heap snapshot: free + largest free block per
 *                   capability (INTERNAL / DMA / SPIRAM / 8-bit) plus the
 *                   all-time low-water mark -- see cmd_heap()
 *   wifi_bw      -> switch the STA interface between 20 and 40 MHz at runtime
 *                   and read the value back (the bulk-throughput A/B) --
 *                   see cmd_wifi_bw()
 *   heapmon      -> the INTERNAL/DMA free+largest pairs, SPIRAM free and the
 *                   since-boot minimum, sampled every 250 ms for 1..60 s, to
 *                   catch a collapse between two requests -- see cmd_heapmon()
 *
 * Trust model for the two secret-touching commands: physical access to the
 * USB-Serial-JTAG console IS the credential. `wifi_set` therefore writes the
 * home-WiFi credentials and `api_token` reads the HTTP token back out, with no
 * further proof of identity -- same model as holding the board and the cable.
 * Neither command exists in the production image: audio_test.c is compiled
 * only when CONFIG_AUDIO_TEST_ENABLE is set (the rig), never on V4.
 *
 * There is deliberately NO register-write command: the ES8311's register state
 * belongs to the vendor stack (espressif/esp_codec_dev), so writing a register
 * from the bench would corrupt its state behind its back (a later
 * esp_codec_dev_set_out_vol() would be fighting an unknown value).
 *
 * The trigger goes through svc_audio, never through the HAL directly: the
 * service owns the ONE audio task and the whole output lifecycle
 * (docs/audio-adhan-design.md section 5-I2), so a second task calling
 * audio_output_start() / audio_play_pcm() would race that task's stop against
 * its write. svc_audio_play_asset() queues the request and the audio task
 * runs the same sequence a scheduled adhan runs; this file only reports what
 * the API answered.
 *
 * The two paths are BENCH LITERALS. Per-prayer asset selection (Fajr ->
 * fajr.mp3) is a separate PR (docs/ROADMAP.md Phase 3,
 * docs/audio-adhan-design.md section 1.2); when it lands, svc_audio owns the
 * mapping and these two literals are replaced by its constants.
 * ------------------------------------------------------------------------ */
#define AUDIO_TEST_ADHAN_ASSET "/storage/adhan.mp3"
#define AUDIO_TEST_FAJR_ASSET  "/storage/fajr.mp3"

static int bench_play_asset(const char *path) {
    esp_err_t err = svc_audio_play_asset(path);

    if (err == ESP_OK) {
        printf("playback queued: %s\n", path);
        return 0;
    }
    if (err == ESP_ERR_INVALID_STATE) {
        /* Already playing or already queued: svc_audio refused rather than
           disturbed the playback in flight -- v1 has no pre-emption (design
           section 1.2). Friendly, not an error code the operator has to
           look up. */
        printf("already playing -- %s not started; wait for it to finish\n", path);
        return 1;
    }
    /* ESP_ERR_INVALID_ARG: NULL/empty/over-long path -- a bug in the literal
       above, not an operator mistake, so name the code. */
    printf("playback refused (%s): %s\n", esp_err_to_name(err), path);
    return 1;
}

static int cmd_play_adhan(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return bench_play_asset(AUDIO_TEST_ADHAN_ASSET);
}

static int cmd_play_fajr(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return bench_play_asset(AUDIO_TEST_FAJR_ASSET);
}

/* `audio_peek <reg_hex>`: READ ONE ES8311 register at 0x18 and print the value.
   READ-ONLY at every address -- the whole of this console writes no register.
   The FULL byte range 0x00-0xFF is accepted, including the chip-id / status
   area (0xFA..0xFE): reading those is the whole point (0xFD/0xFE = chip id,
   0xFC = FLAG_CSM_CHIP). 0xFC bits 6:4 are decoded as FLAG_CSM_CHIP -> S0..S7.
   The bus is the HAL's: HAL_I2C_Read self-initialises it, so this never calls
   HAL_I2C_Init(). */
#define AUDIO_PEEK_CSM_REG 0xFC

static int cmd_audio_peek(int argc, char **argv) {
    if (argc != 2) {
        printf("usage: audio_peek <reg_hex>   (e.g. audio_peek fd)\n");
        return 1;
    }

    char *end = NULL;
    unsigned long reg = strtoul(argv[1], &end, 16);
    if (end == argv[1] || *end != '\0' || reg > 0xFF) {
        printf("audio_peek: register '%s' is not a hex byte\n", argv[1]);
        return 1;
    }

    uint8_t r = 0;
    hal_status_t st = HAL_I2C_Read(ES8311_I2C_ADDR, (uint8_t)reg, &r, 1);
    if (st != HAL_OK) {
        printf("audio_peek: read 0x%02lX failed (%d)\n", reg, (int)st);
        return 1;
    }

    printf("audio_peek: 0x%02lX = 0x%02X\n", reg, (unsigned)r);
    if (reg == AUDIO_PEEK_CSM_REG) {
        printf("audio_peek: 0xFC FLAG_CSM_CHIP (bits 6:4) = S%u\n",
               ((unsigned)r >> 4) & 0x7u);
    }
    return 0;
}

/* `wifi_set <ssid> <pass>`: store home-WiFi credentials in NVS and reboot.
   The bench bypass for the whole OOBE path: no AP to join, no QR to scan and
   no portal page -- one line on the USB-Serial-JTAG console and the board
   boots into STA.

   svc_network_set_credentials() only WRITES NVS (svc_network.h: "Does NOT
   reconnect"), so esp_restart() is what applies them: the next boot reaches
   svc_network_start() (main.c), which reads the keys back and takes the STA
   path. A reboot is also the only way to apply them safely from here -- the
   console task would otherwise have to drive svc_network_stop()/start() against
   the network service's own workers.

   The password goes to argv[2], so esp_console's own quoting applies for a
   passphrase with spaces: wifi_set MyNet "my pass phrase". An open network
   needs the empty string: wifi_set MyNet "". */
static int cmd_wifi_set(int argc, char **argv) {
    if (argc != 3) {
        printf("usage: wifi_set <ssid> <pass>   (quote a passphrase with spaces)\n");
        return 1;
    }

    esp_err_t err = svc_network_set_credentials(argv[1], argv[2]);
    if (err != ESP_OK) {
        /* ESP_ERR_INVALID_ARG: empty SSID, or over the 802.11 limits (ssid <=
           32, pass <= 64). Anything else is the NVS write itself. Nothing was
           stored, so do NOT reboot -- the clock keeps its previous state. */
        printf("wifi_set: refused (%s) -- nothing stored, not rebooting\n",
               esp_err_to_name(err));
        return 1;
    }

    /* esp_restart() does not return. The newline-terminated printf is flushed
       by the line-buffered console stdout before the reset. */
    printf("creds saved, rebooting to STA\n");
    esp_restart();
    return 0; /* not reached */
}

/* `api_token`: print the device API token -- the "Bearer" secret the web UI
   sends as X-Chronolink-Auth on every state-changing request -- on the
   USB-Serial-JTAG console.

   Read-only and side-effect free: svc_http_get_api_token() only copies the
   value svc_http_start() already loaded/generated, so this can neither rotate
   the token nor lock an installer out.

   Bench-only, and the trust model is the same as `wifi_set`: whoever can type
   here already holds the board and the cable, which is exactly the proof the
   token exists to stand in for (see the console block comment above).
   audio_test.c is not compiled on V4 (CONFIG_AUDIO_TEST_ENABLE is rig-only), so
   the production image has no such command. The token is printed once at first
   boot (generated) or on every boot with CHRONOLINK_DEBUG_PRINT_TOKEN; this
   command is how to read it again without a reboot.

   Takes no arguments: there is one token, and a stray argument is a typo, not
   something to guess at. */
static int cmd_api_token(int argc, char **argv) {
    (void)argv;
    if (argc != 1) {
        printf("usage: api_token   (no arguments)\n");
        return 1;
    }

    /* The token is 16 hex chars + NUL today (17 B); 64 leaves headroom for a
       longer token without touching this call site. Initialised so nothing is
       ever printed from an unwritten buffer. */
    char tok[64] = {0};
    esp_err_t err = svc_http_get_api_token(tok, sizeof(tok));
    if (err != ESP_OK) {
        /* ESP_ERR_INVALID_STATE: svc_http_start() has not run or failed, so
           there is no token in memory yet (main.c starts HTTP before the
           console, so this means the HTTP server itself is down).
           ESP_ERR_INVALID_ARG cannot happen with a 64-byte buffer -- it would
           be a bug in this file, not an operator mistake. */
        printf("api_token: unavailable (%s) -- HTTP server not up\n",
               esp_err_to_name(err));
        return 1;
    }

    printf("api token: %s\n", tok);
    return 0;
}

/* `heap`: print the current heap state, one line per capability, plus the
   all-time low-water mark. Read-only and side-effect free: it allocates
   nothing, so running it next to a stalled `GET /` cannot itself change the
   number it is measuring.

   Why these four caps (the bulk-throughput diagnostic): the working hypothesis
   for the `GET /` body trickle is internal / internal-DMA RAM starvation
   inside the WiFi driver -- the earlier AP crash logged
   `wifi:alloc eb len=752 type=4 fail`, which is that allocator refusing a
   driver TX buffer. MALLOC_CAP_DMA is the DMA-capable pool (internal only on
   this part -- PSRAM is not DMA-capable), so `dma` / `largest_dma` collapsing
   while `spiram` stays healthy points at the fixed driver buffers, and
   `internal` covers the rest of the non-PSRAM heap. `8-bit` (MALLOC_CAP_8BIT)
   is every byte the allocator can hand out in any width, internal + PSRAM.
   `esp_get_minimum_free_heap_size()` is the lowest free size of that 8-bit
   heap since boot: it shows a TRANSIENT collapse the instantaneous counters
   have already recovered from by the time the operator types the command. All
   four caps are ESP-IDF's own `heap_caps_get_free_size()` /
   `heap_caps_get_largest_free_block()` (esp_heap_caps.h). */
static int cmd_heap(int argc, char **argv) {
    (void)argv;
    if (argc != 1) {
        printf("usage: heap   (no arguments)\n");
        return 1;
    }

    printf("heap: internal free=%u largest=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    printf("heap: dma free=%u largest=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    printf("heap: spiram free=%u largest=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    printf("heap: 8bit free=%u largest=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    printf("heap: min_free=%u (since boot)\n",
           (unsigned)esp_get_minimum_free_heap_size());
    return 0;
}

/* `wifi_bw <20|40>`: switch the STA interface's channel width at runtime and
   read the value back.

   What it is for: the other half of the bulk-throughput diagnostic. A 40 MHz
   (HT40) channel on 2.4 GHz occupies two adjacent 20 MHz channels and needs
   the secondary channel to be clear, so a busy band can leave the radio
   waiting for airtime -- which looks like a 0.5-2 KB/s body send while a
   32-byte ping is perfect (small frames fit the primary channel). This command
   lets the bench A/B 20 MHz against 40 MHz on the same link, with no rebuild
   and no config change.

   RUNTIME ONLY: it calls the driver and nothing else -- no NVS write, no
   sdkconfig edit, no Kconfig entry. The setting does not survive a reboot; the
   next boot comes back on whatever the image/config built.

   The readback is the point, not an echo: esp_wifi_set_bandwidth() may accept
   the call and leave the width at what the peer / regulatory domain allows, so
   the value the bench acts on is the one esp_wifi_get_bandwidth() returns.

   Enum names: ESP-IDF 6 renamed the wifi_bandwidth_t enumerators -- the
   installed framework (components/esp_wifi/include/esp_wifi_types_generic.h)
   defines WIFI_BW20 = 1 and WIFI_BW40 = 2 (plus BW80 / BW160 / BW80_BW80).
   There is no WIFI_BW_HT20 / WIFI_BW_HT40 in this framework; those are the
   names this command was asked for with, and WIFI_BW20 / WIFI_BW40 are the
   same two widths under the framework's real names. */
static int cmd_wifi_bw(int argc, char **argv) {
    if (argc != 2) {
        printf("usage: wifi_bw <20|40>   (STA channel width in MHz, runtime only)\n");
        return 1;
    }

    wifi_bandwidth_t bw;
    const char *want;
    if (strcmp(argv[1], "20") == 0) {
        bw = WIFI_BW20;
        want = "20 MHz (HT20)";
    } else if (strcmp(argv[1], "40") == 0) {
        bw = WIFI_BW40;
        want = "40 MHz (HT40)";
    } else {
        /* Anything else (including "20MHz", "ht20", "80") is refused rather
           than guessed at: the command's whole value is the two widths it
           compares. */
        printf("usage: wifi_bw <20|40>   (STA channel width in MHz, runtime only)\n");
        return 1;
    }

    esp_err_t err = esp_wifi_set_bandwidth(WIFI_IF_STA, bw);
    if (err != ESP_OK) {
        /* ESP_ERR_WIFI_NOT_INIT: svc_network_start() has not brought the
           driver up. ESP_ERR_WIFI_NOT_STARTED: esp_wifi_start() has not run,
           so the STA interface does not exist yet. Both leave the link on its
           previous width -- an honest failure, never a crash. */
        printf("wifi_bw: set %s failed (%s) -- is the STA up?\n",
               want, esp_err_to_name(err));
        ESP_LOGW(TAG, "wifi_bw: esp_wifi_set_bandwidth(STA, %d) failed: %s",
                 (int)bw, esp_err_to_name(err));
        return 1;
    }

    /* Initialised so nothing is ever named from an unwritten value if the
       getter fails without touching the out-param. */
    wifi_bandwidth_t rb = WIFI_BW20;
    esp_err_t gerr = esp_wifi_get_bandwidth(WIFI_IF_STA, &rb);
    if (gerr != ESP_OK) {
        printf("wifi_bw: set %s ok, readback failed (%s)\n",
               want, esp_err_to_name(gerr));
        ESP_LOGW(TAG, "wifi_bw: esp_wifi_get_bandwidth(STA) failed: %s",
                 esp_err_to_name(gerr));
        return 1;
    }

    const char *rb_name = (rb == WIFI_BW20) ? "20 MHz (HT20)"
                        : (rb == WIFI_BW40) ? "40 MHz (HT40)"
                        : "other";
    ESP_LOGI(TAG, "wifi_bw: STA bandwidth requested %s, read back %s (%d)",
             want, rb_name, (int)rb);
    printf("wifi_bw: STA bandwidth = %s (requested %s)\n", rb_name, want);
    return 0;
}

/* `heapmon <seconds>`: print the heap snapshot of `heap` every 250 ms for
   <seconds> seconds (1..60), so a collapse that lasts less than a second is
   still caught.

   Why it exists: `heap` is a single instant and the `html start` / `html end`
   pair in get_html_handler() is two instants, one per request -- neither sees
   a transient between two requests or inside one body send. This command
   samples the same numbers -- the INTERNAL and DMA free+largest pairs, the
   SPIRAM free size and the since-boot minimum (it drops `heap`'s `8bit` row
   and the SPIRAM largest block) -- on a fixed 250 ms grid (4 Hz, the same
   rate as the UI producer's poll -- see docs/STATUS.md) for long enough to
   cover a page load from the PC while the operator reads both outputs.

   Read-only: heap_caps_get_free_size() / heap_caps_get_largest_free_block() /
   esp_get_minimum_free_heap_size() only, no allocation, no WiFi call, no NVS.
   The REPL task is the one blocked for the duration (vTaskDelay per sample),
   so no other console command is accepted until it prints `heapmon: done` --
   the one deliberate side effect, and the reason the sample count is stated
   up front. Nothing here is stoppable by Ctrl-C: the console has no signal
   handling, so keep the argument short. */
#define HEAPMON_STEP_MS   250u   /* 4 samples/s at the 100 Hz tick (25 ticks) */
#define HEAPMON_MAX_SEC   60u

static int cmd_heapmon(int argc, char **argv) {
    if (argc != 2) {
        printf("usage: heapmon <seconds>   (1..%u, one sample every %u ms)\n",
               HEAPMON_MAX_SEC, HEAPMON_STEP_MS);
        return 1;
    }

    /* strtoul(): accepts a leading '-', so the range test below is what
       rejects it (the wrapped value is far above HEAPMON_MAX_SEC). "3x"
       leaves *end at 'x' and is rejected by the terminator check. */
    char *end = NULL;
    unsigned long sec = strtoul(argv[1], &end, 10);
    if (end == argv[1] || *end != '\0' || sec < 1u || sec > HEAPMON_MAX_SEC) {
        printf("heapmon: '%s' is not a whole number of seconds in 1..%u\n",
               argv[1], HEAPMON_MAX_SEC);
        return 1;
    }

    const unsigned samples = (unsigned)(sec * (1000u / HEAPMON_STEP_MS));
    printf("heapmon: %lu s, %u samples every %u ms (console busy until done)\n",
           sec, samples, HEAPMON_STEP_MS);
    for (unsigned i = 0; i < samples; i++) {
        /* `t` is the offset from the first sample, so a line can be lined up
           with the timestamped svc_http log lines it was printed beside. */
        printf("heapmon: t=%u ms internal=%u largest=%u dma=%u largest_dma=%u spiram=%u min_free=%u\n",
               i * HEAPMON_STEP_MS,
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
               (unsigned)esp_get_minimum_free_heap_size());
        vTaskDelay(pdMS_TO_TICKS(HEAPMON_STEP_MS));
    }
    printf("heapmon: done (%u samples)\n", samples);
    return 0;
}

/* The command table. Static + const: esp_console_cmd_register() copies the
   struct but keeps the string pointers, so `command` and `help` must stay
   valid for the life of the REPL -- these do. */
static const esp_console_cmd_t s_play_adhan_cmd = {
    .command = "play_adhan",
    .help    = "Play the adhan MP3 file for bench testing",
    .hint    = NULL,
    .func    = &cmd_play_adhan,
};

static const esp_console_cmd_t s_play_fajr_cmd = {
    .command = "play_fajr",
    .help    = "Play the fajr MP3 file for bench testing",
    .hint    = NULL,
    .func    = &cmd_play_fajr,
};

static const esp_console_cmd_t s_audio_peek_cmd = {
    .command = "audio_peek",
    .help    = "audio_peek <reg_hex>: READ one ES8311 register (0x18), 0x00-0xFF, never writes",
    .hint    = NULL,
    .func    = &cmd_audio_peek,
};

static const esp_console_cmd_t s_wifi_set_cmd = {
    .command = "wifi_set",
    .help    = "wifi_set <ssid> <pass>: store WiFi credentials in NVS, then reboot into STA",
    .hint    = NULL,
    .func    = &cmd_wifi_set,
};

static const esp_console_cmd_t s_api_token_cmd = {
    .command = "api_token",
    .help    = "api_token: print the X-Chronolink-Auth token (read-only, no arguments)",
    .hint    = NULL,
    .func    = &cmd_api_token,
};

static const esp_console_cmd_t s_heap_cmd = {
    .command = "heap",
    .help    = "heap: free + largest block for INTERNAL/DMA/SPIRAM/8-bit, plus min free (read-only, no arguments)",
    .hint    = NULL,
    .func    = &cmd_heap,
};

static const esp_console_cmd_t s_wifi_bw_cmd = {
    .command = "wifi_bw",
    .help    = "wifi_bw <20|40>: set the STA channel width at runtime, read it back (no NVS, not persistent)",
    .hint    = NULL,
    .func    = &cmd_wifi_bw,
};

static const esp_console_cmd_t s_heapmon_cmd = {
    .command = "heapmon",
    .help    = "heapmon <seconds>: heap snapshot every 250 ms for 1..60 s (read-only; console busy until done)",
    .hint    = NULL,
    .func    = &cmd_heapmon,
};

esp_err_t audio_test_console_start(void) {
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    esp_console_dev_usb_serial_jtag_config_t hw_config =
        ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t err;

    /* No history file: history_save_path stays NULL from the default macro.
       /storage is FATFS owned by the services (svc_timetable writes it), and
       a bench REPL does not get to add a second writer for a nicety. */
    repl_config.prompt = "chronolink>";
    repl_config.max_cmdline_length = 128;

    err = esp_console_new_repl_usb_serial_jtag(&hw_config, &repl_config, &repl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console REPL (USB-Serial-JTAG) failed: %s", esp_err_to_name(err));
        return err;
    }

    /* `help` is what makes the commands discoverable -- without it the
       REPL answers nothing to the first command an operator tries. A failure
       here is logged and the commands still register. */
    err = esp_console_register_help_command();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "console help command not registered: %s", esp_err_to_name(err));
    }

    err = esp_console_cmd_register(&s_play_adhan_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "play_adhan not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_cmd_register(&s_play_fajr_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "play_fajr not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_cmd_register(&s_audio_peek_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "audio_peek not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_cmd_register(&s_wifi_set_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi_set not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_cmd_register(&s_api_token_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "api_token not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_cmd_register(&s_heap_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "heap not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_cmd_register(&s_wifi_bw_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi_bw not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_cmd_register(&s_heapmon_cmd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "heapmon not registered: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_start_repl(repl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console REPL start failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "bench console up -- 'help' lists play_adhan / play_fajr / audio_peek / wifi_set / api_token / heap / wifi_bw / heapmon");
    return ESP_OK;
}