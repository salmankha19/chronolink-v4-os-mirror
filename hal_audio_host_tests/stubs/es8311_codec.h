#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's device/include/
   es8311_codec.h (1.x line): the configuration struct the rig driver fills in
   and es8311_codec_new(), which the host suite stands in for so the whole
   vendor register sequence is out of this binary. Every field the driver
   initialises is here, with the vendor's name and type. */
#include "audio_codec_if.h"
#include "audio_codec_ctrl_if.h"
#include "audio_codec_gpio_if.h"
#include "esp_codec_dev_types.h"
#include "esp_codec_dev_vol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The vendor's 8-bit form of the address (7-bit 0x18 << 1). The rig driver
   never uses it -- its control adapter is built on ES8311_I2C_ADDR -- but the
   constant exists in the real header and this one mirrors it. */
#define ES8311_CODEC_DEFAULT_ADDR (0x30)

typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;
    const audio_codec_gpio_if_t *gpio_if;
    esp_codec_dec_work_mode_t    codec_mode;
    int16_t                      pa_pin;
    bool                         pa_reverted;
    bool                         master_mode;
    bool                         use_mclk;
    bool                         digital_mic;
    bool                         invert_mclk;
    bool                         invert_sclk;
    esp_codec_dev_hw_gain_t      hw_gain;
    bool                         no_dac_ref;
    uint16_t                     mclk_div;
} es8311_codec_cfg_t;

const audio_codec_if_t *es8311_codec_new(es8311_codec_cfg_t *codec_cfg);

#ifdef __cplusplus
}
#endif
