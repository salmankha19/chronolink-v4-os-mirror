/*
 * hal_ws2812b.c
 *
 * ChronoLink V4 OS — WS2812B night-lamp strip driver (RMT TX)
 *
 * Copyright (c) 2026 ChronoLink Project
 *
 * One RMT TX channel on PDL_PIN_WS2812B_DIN (GPIO1 via R26 100 R) and two
 * encoders:
 *
 *   bytes encoder  - one RMT symbol per data bit (T0H/T0L, T1H/T1L)
 *   copy encoder   - one symbol carrying the >= 300 us low latch pulse
 *
 * A frame is two queued transactions, bytes then latch, under one mutex, so
 * a concurrent caller cannot land its own frame between them (a WS2812B
 * shifts a continuous bit stream; an interleaved frame would be applied to
 * the wrong LEDs). The caller blocks until both have been clocked out.
 *
 * ESP-IDF v5+/v6 RMT API only (rmt_new_tx_channel / rmt_transmit /
 * rmt_bytes_encoder_config_t). The legacy rmt_write_items()/rmt_item32_t
 * API does not exist in IDF 6.
 */
#include "hal_ws2812b.h"
#include "pdl_pins.h"
#include "esp_log.h"
#include "esp_err.h"
#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "HAL_WS2812B";

/* --------------------------------------------------------------------------
 * WS2812B bit timing (datasheet, ns)
 *
 * A bit is a high pulse followed by a low gap; the total is 1.25 us on an
 * 800 kHz data line, with +/-150 ns tolerance per part:
 *
 *   '0': T0H 400 ns high, T0L 850 ns low
 *   '1': T1H 800 ns high, T1L 450 ns low
 *
 * After the last bit the strip needs the line held low to latch (>= 50 us on
 * the original part, >= 280 us on WS2812B-V5, so 300 us covers both).
 * -------------------------------------------------------------------------- */
#define WS2812B_T0H_NS       400u
#define WS2812B_T0L_NS       850u
#define WS2812B_T1H_NS       800u
#define WS2812B_T1L_NS       450u
#define WS2812B_LATCH_US     300u

/* RMT tick resolution. 20 MHz = 50 ns per tick, which represents every
 * datasheet value exactly (400/850/800/450 ns = 8/17/16/9 ticks) and keeps
 * the 300 us latch inside one 15-bit duration field (6000 ticks).
 *
 * 10 MHz would round 850 ns to 800 or 900 ns. The source is the APB clock
 * (80 MHz), so the divider is exactly 4 and the driver logs no resolution
 * loss. Override only if another RMT user needs the group's resolution:
 * all channels in an RMT group share one, and a conflict makes
 * rmt_new_tx_channel() fail with ESP_ERR_INVALID_ARG. */
#ifndef HAL_WS2812B_RESOLUTION_HZ
#define HAL_WS2812B_RESOLUTION_HZ 20000000u
#endif

/* Nanoseconds -> RMT ticks, rounded to nearest. */
#define WS2812B_TICKS(ns) \
    ((uint16_t)(((uint64_t)(ns) * (uint64_t)HAL_WS2812B_RESOLUTION_HZ + 500000000ULL) / 1000000000ULL))

/* One full memory block: the driver requires mem_block_symbols to be even
 * and at least SOC_RMT_MEM_WORDS_PER_CHANNEL (48 on the ESP32-S3). 48 keeps
 * the channel to a single block, so 8 RMT channels stay available. */
#define WS2812B_MEM_BLOCK_SYMBOLS 48u

/* Two transactions (bytes + latch) must fit without blocking. */
#define WS2812B_TRANS_QUEUE_DEPTH 4u

_Static_assert(HAL_WS2812B_RESOLUTION_HZ % 1000000u == 0u,
               "HAL_WS2812B_RESOLUTION_HZ must be a whole number of MHz so the "
               "latch conversion below cannot round to zero");
_Static_assert(WS2812B_TICKS(WS2812B_T0H_NS) > 0u && WS2812B_TICKS(WS2812B_T0L_NS) > 0u &&
               WS2812B_TICKS(WS2812B_T1H_NS) > 0u && WS2812B_TICKS(WS2812B_T1L_NS) > 0u,
               "WS2812B bit timing is finer than one RMT tick -- raise HAL_WS2812B_RESOLUTION_HZ");
_Static_assert(WS2812B_LATCH_US * (HAL_WS2812B_RESOLUTION_HZ / 1000000u) < 32768u,
               "latch pulse does not fit in one 15-bit RMT duration -- lower the resolution");

/* --------------------------------------------------------------------------
 * Internal state
 * -------------------------------------------------------------------------- */
static rmt_channel_handle_t s_tx_chan = NULL;
static rmt_encoder_handle_t s_bytes_encoder = NULL;  /* GRB bit stream */
static rmt_encoder_handle_t s_latch_encoder = NULL;  /* reset / latch pulse */
static rmt_symbol_word_t    s_latch_symbol;
static SemaphoreHandle_t    s_lock = NULL;
static bool                 s_inited = false;

/* Mutex is created once in HAL_WS2812B_Init() and retained across Deinit,
 * mirroring hal_spi_esp32.c / hal_i2c_esp32.c. */
static bool ws2812b_lock(void)
{
    if (!s_lock) {
        return false;
    }
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(HAL_WS2812B_LOCK_TIMEOUT_MS)) == pdTRUE;
}

static void ws2812b_unlock(void)
{
    if (s_lock) {
        xSemaphoreGive(s_lock);
    }
}

/* Free whatever Init managed to allocate. Safe on a partially initialised
 * driver and on a fully initialised one. rmt_disable() legitimately returns
 * ESP_ERR_INVALID_STATE for a channel that was never enabled. */
static void ws2812b_release(void)
{
    if (s_tx_chan) {
        (void)rmt_disable(s_tx_chan);
    }
    if (s_bytes_encoder) {
        (void)rmt_del_encoder(s_bytes_encoder);
        s_bytes_encoder = NULL;
    }
    if (s_latch_encoder) {
        (void)rmt_del_encoder(s_latch_encoder);
        s_latch_encoder = NULL;
    }
    if (s_tx_chan) {
        (void)rmt_del_channel(s_tx_chan);
        s_tx_chan = NULL;
    }
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */
hal_status_t HAL_WS2812B_Init(void)
{
    if (s_inited) {
        return HAL_OK;
    }

#if defined(PDL_PIN_WS2812B_DIN) && PDL_PIN_WS2812B_DIN >= 0
    /* A channel handle without s_inited means a previous Deinit failed to
       delete it. Allocating another would leak it (and a second RMT
       channel), so refuse and ask the caller to retry Deinit first. */
    if (s_tx_chan != NULL) {
        ESP_LOGE(TAG, "HAL_WS2812B_Init: RMT channel still allocated -- "
                      "retry HAL_WS2812B_Deinit() first");
        return HAL_ERR_INIT;
    }

    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) {
            ESP_LOGE(TAG, "HAL_WS2812B_Init: no mem for channel mutex");
            return HAL_ERR_INIT;
        }
    }

    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = (gpio_num_t)PDL_PIN_WS2812B_DIN,
        .clk_src = RMT_CLK_SRC_DEFAULT,       /* APB, 80 MHz on this part */
        .resolution_hz = HAL_WS2812B_RESOLUTION_HZ,
        .mem_block_symbols = WS2812B_MEM_BLOCK_SYMBOLS,
        .trans_queue_depth = WS2812B_TRANS_QUEUE_DEPTH,
        .intr_priority = 0,                   /* driver picks a low priority */
        .flags = {
            .invert_out = 0,                  /* WS2812B is non-inverted */
            .with_dma = 0,                    /* a frame is < 1 ms; normal mode */
            .allow_pd = 0,                    /* channel must survive light sleep */
            .init_level = 0,                  /* idle low: no spurious first bit */
        },
    };

    esp_err_t err = rmt_new_tx_channel(&tx_cfg, &s_tx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_tx_channel(GPIO%d) failed: %s",
                 (int)PDL_PIN_WS2812B_DIN, esp_err_to_name(err));
        s_tx_chan = NULL;
        return HAL_ERR_INIT;
    }

    /* '0' = 400 ns high, 850 ns low; '1' = 800 ns high, 450 ns low. */
    rmt_bytes_encoder_config_t bytes_cfg = {
        .bit0 = {
            .level0 = 1,
            .duration0 = WS2812B_TICKS(WS2812B_T0H_NS),
            .level1 = 0,
            .duration1 = WS2812B_TICKS(WS2812B_T0L_NS),
        },
        .bit1 = {
            .level0 = 1,
            .duration0 = WS2812B_TICKS(WS2812B_T1H_NS),
            .level1 = 0,
            .duration1 = WS2812B_TICKS(WS2812B_T1L_NS),
        },
        .flags = {
            .msb_first = 1,                   /* WS2812B shifts MSB first */
        },
    };

    err = rmt_new_bytes_encoder(&bytes_cfg, &s_bytes_encoder);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_bytes_encoder failed: %s", esp_err_to_name(err));
        ws2812b_release();
        return HAL_ERR_INIT;
    }

    /* Copy encoder + one symbol carrying the latch pulse. Two durations per
       symbol, so the whole 300 us fits in duration0; duration1 must be
       non-zero or the driver would read the symbol as an EOF marker. */
    rmt_copy_encoder_config_t copy_cfg;
    memset(&copy_cfg, 0, sizeof(copy_cfg));

    err = rmt_new_copy_encoder(&copy_cfg, &s_latch_encoder);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_copy_encoder failed: %s", esp_err_to_name(err));
        ws2812b_release();
        return HAL_ERR_INIT;
    }

    s_latch_symbol.level0 = 0;
    s_latch_symbol.duration0 = WS2812B_TICKS(WS2812B_LATCH_US * 1000u);
    s_latch_symbol.level1 = 0;
    s_latch_symbol.duration1 = 1;

    err = rmt_enable(s_tx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_enable failed: %s", esp_err_to_name(err));
        ws2812b_release();
        return HAL_ERR_INIT;
    }

    s_inited = true;
    ESP_LOGI(TAG, "WS2812B on GPIO%d: RMT TX @ %u Hz, T0H=%u T0L=%u T1H=%u T1L=%u ticks, "
                  "latch %u us (%u ticks)",
             (int)PDL_PIN_WS2812B_DIN, (unsigned)HAL_WS2812B_RESOLUTION_HZ,
             (unsigned)WS2812B_TICKS(WS2812B_T0H_NS), (unsigned)WS2812B_TICKS(WS2812B_T0L_NS),
             (unsigned)WS2812B_TICKS(WS2812B_T1H_NS), (unsigned)WS2812B_TICKS(WS2812B_T1L_NS),
             (unsigned)WS2812B_LATCH_US,
             (unsigned)WS2812B_TICKS(WS2812B_LATCH_US * 1000u));
    return HAL_OK;
#else
    /* No lamp on this board. Returning HAL_OK would claim a frame went out,
       which Constitution section 12 forbids. */
    ESP_LOGW(TAG, "HAL_WS2812B_Init: this board has no WS2812B data pin "
                  "(PDL_PIN_WS2812B_DIN < 0)");
    return HAL_ERR_DEV;
#endif
}

hal_status_t HAL_WS2812B_Deinit(void)
{
    if (!s_inited) {
        return HAL_ERR_INIT;
    }

    ws2812b_release();
    s_inited = false;
    ESP_LOGI(TAG, "WS2812B released (the strip keeps its last latched colour)");
    return HAL_OK;
}

hal_status_t HAL_WS2812B_SetPixels(const uint8_t *grb, size_t len)
{
    if (!s_inited || !s_tx_chan || !s_bytes_encoder || !s_latch_encoder) {
        ESP_LOGE(TAG, "HAL_WS2812B_SetPixels: driver not initialised");
        return HAL_ERR_INIT;
    }
    if (!grb || len == 0 || (len % 3u) != 0u) {
        ESP_LOGE(TAG, "HAL_WS2812B_SetPixels: len %u is not a non-zero multiple of 3 "
                      "(G,R,B per LED)", (unsigned)len);
        return HAL_ERR_DEV;
    }

    if (!ws2812b_lock()) {
        ESP_LOGE(TAG, "HAL_WS2812B_SetPixels: channel lock timeout (%d ms)",
                 HAL_WS2812B_LOCK_TIMEOUT_MS);
        return HAL_ERR_BUS;
    }

    rmt_transmit_config_t tx_cfg = {
        .loop_count = 0,                      /* one shot; no repeat */
        .flags = {
            .eot_level = 0,                   /* line idles low after the frame */
            .queue_nonblocking = 0,           /* block until a queue slot frees */
        },
    };

    /* 1.25 us per bit (8 bits per byte) + latch + the lock timeout as slack
       for scheduling delay. */
    const uint32_t timeout_ms =
        (uint32_t)(((uint64_t)len * 8u * 1250u) / 1000000u)
        + (WS2812B_LATCH_US / 1000u)
        + HAL_WS2812B_LOCK_TIMEOUT_MS;

    hal_status_t result = HAL_OK;
    esp_err_t err = rmt_transmit(s_tx_chan, s_bytes_encoder, grb, len, &tx_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_transmit(%u grb bytes) failed: %s",
                 (unsigned)len, esp_err_to_name(err));
        result = HAL_ERR_BUS;
    } else {
        /* Queue the latch behind the data. The RMT hardware transmits in
           queue order, so the >= 300 us low period is guaranteed even if the
           caller immediately sends another frame. */
        err = rmt_transmit(s_tx_chan, s_latch_encoder, &s_latch_symbol,
                           sizeof(s_latch_symbol), &tx_cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "rmt_transmit(latch) failed: %s", esp_err_to_name(err));
            result = HAL_ERR_BUS;
        }

        /* Always drain, even when the latch could not be queued: the encoder
           reads `grb` asynchronously until the frame is out, so returning
           before the channel is idle would leave the caller's buffer live. */
        err = rmt_tx_wait_all_done(s_tx_chan, (int)timeout_ms);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "rmt_tx_wait_all_done(%u ms) failed: %s",
                     (unsigned)timeout_ms, esp_err_to_name(err));
            result = HAL_ERR_BUS;
        }
    }

    ws2812b_unlock();
    return result;
}
