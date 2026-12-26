#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's include/
   esp_codec_dev_types.h (1.x line). Only the types and codes
   components/chronolink_hal/src/hal_audio_es8311.c names and the doubles in
   test_volume.cpp answer with. The shapes follow the vendor header so the
   driver source is identical in firmware and here. */
#include <stdint.h>
#include <stdbool.h>

/* Error numbers inherit esp_err_t's shape (int). */
#define ESP_CODEC_DEV_OK           (0)
#define ESP_CODEC_DEV_DRV_ERR      (-1)
#define ESP_CODEC_DEV_INVALID_ARG  (0x102)
#define ESP_CODEC_DEV_NO_MEM       (0x101)
#define ESP_CODEC_DEV_NOT_SUPPORT  (0x106)
#define ESP_CODEC_DEV_NOT_FOUND    (0x105)
#define ESP_CODEC_DEV_WRONG_STATE  (0x103)
#define ESP_CODEC_DEV_TIMEOUT      (0x107)
#define ESP_CODEC_DEV_WRITE_FAIL   (0x10D)
#define ESP_CODEC_DEV_READ_FAIL    (0x10E)

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_CODEC_DEV_TYPE_NONE = 0,
    ESP_CODEC_DEV_TYPE_IN   = (1 << 0),
    ESP_CODEC_DEV_TYPE_OUT  = (1 << 1),
    ESP_CODEC_DEV_TYPE_IN_OUT = (ESP_CODEC_DEV_TYPE_IN | ESP_CODEC_DEV_TYPE_OUT),
} esp_codec_dev_type_t;

typedef struct {
    uint8_t  bits_per_sample;
    uint8_t  channel;
    uint16_t channel_mask;
    uint32_t sample_rate;
    int      mclk_multiple;
} esp_codec_dev_sample_info_t;

typedef enum {
    ESP_CODEC_DEV_WORK_MODE_NONE = 0,
    ESP_CODEC_DEV_WORK_MODE_ADC  = (1 << 0),
    ESP_CODEC_DEV_WORK_MODE_DAC  = (1 << 1),
    ESP_CODEC_DEV_WORK_MODE_BOTH = (ESP_CODEC_DEV_WORK_MODE_ADC | ESP_CODEC_DEV_WORK_MODE_DAC),
    ESP_CODEC_DEV_WORK_MODE_LINE = (1 << 2),
} esp_codec_dec_work_mode_t;

#ifdef __cplusplus
}
#endif
