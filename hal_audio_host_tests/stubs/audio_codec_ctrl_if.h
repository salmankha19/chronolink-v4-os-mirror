#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's interface/
   audio_codec_ctrl_if.h. The struct is NOT opaque here: the rig driver
   IMPLEMENTS this vtable (es8311_ctrl_* in hal_audio_es8311.c -- the adapter
   that keeps every codec register access on the HAL's I2C bus), so the field
   names and signatures must be the vendor's. */
#include "esp_codec_dev_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_codec_ctrl_if_t audio_codec_ctrl_if_t;

typedef enum {
    AUDIO_CODEC_CTRL_NONE = 0,
    AUDIO_CODEC_CTRL_I2C,
    AUDIO_CODEC_CTRL_SPI,
} audio_codec_ctrl_type_t;

typedef struct {
    audio_codec_ctrl_type_t type;
    union {
        struct {
            uint16_t addr;
            uint8_t  port;
        } i2c;
        struct {
            int16_t cs_pin;
        } spi;
    };
} audio_codec_ctrl_info_t;

struct audio_codec_ctrl_if_t {
    int (*open)(const audio_codec_ctrl_if_t *ctrl, void *cfg, int cfg_size);
    bool (*is_open)(const audio_codec_ctrl_if_t *ctrl);
    int (*read_reg)(const audio_codec_ctrl_if_t *ctrl,
                    int reg, int reg_len, void *data, int data_len);
    int (*write_reg)(const audio_codec_ctrl_if_t *ctrl,
                     int reg, int reg_len, void *data, int data_len);
    int (*get_info)(const audio_codec_ctrl_if_t *ctrl, audio_codec_ctrl_info_t *info);
    int (*close)(const audio_codec_ctrl_if_t *ctrl);
};

#ifdef __cplusplus
}
#endif
