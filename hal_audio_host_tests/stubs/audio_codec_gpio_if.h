#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's interface/
   audio_codec_gpio_if.h. The rig driver passes gpio_if = NULL with pa_pin = -1
   (the FM8002E gate is HAL_Audio_AmpSetEnabled()'s), so only the type is
   needed: es8311_codec_cfg_t names it. */
#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_codec_gpio_if_t audio_codec_gpio_if_t;

#ifdef __cplusplus
}
#endif
