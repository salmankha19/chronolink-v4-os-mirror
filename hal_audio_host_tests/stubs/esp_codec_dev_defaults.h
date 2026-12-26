#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's include/
   esp_codec_dev_defaults.h: the I2S data-interface configuration the rig
   driver fills in (port + tx handle) and its constructor. In firmware the
   component's own implementation owns the channel from here (it reconfigures
   the slot/clock in esp_codec_dev_open() and enables/disables it with the
   codec); in this suite the stand-in records the handle and answers OK. */
#include "audio_codec_if.h"
#include "audio_codec_ctrl_if.h"
#include "audio_codec_data_if.h"
#include "audio_codec_gpio_if.h"
#include "esp_codec_dev_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t port;       /* I2S port the channel was created on   */
    void   *rx_handle;
    void   *tx_handle;  /* the channel the driver created        */
    int     clk_src;
} audio_codec_i2s_cfg_t;

const audio_codec_data_if_t *audio_codec_new_i2s_data(audio_codec_i2s_cfg_t *i2s_cfg);

#ifdef __cplusplus
}
#endif
