#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's interface/
   audio_codec_data_if.h. Opaque on purpose, like audio_codec_if.h: the rig
   driver hands the vendor data interface to esp_codec_dev_new() and frees it
   with audio_codec_delete_data_if(); the host suite stands in for the whole
   vendor stack, so no member of the vtable is ever reached from here. */
#include "esp_codec_dev_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_codec_data_if_t audio_codec_data_if_t;

int audio_codec_delete_data_if(const audio_codec_data_if_t *data_if);

#ifdef __cplusplus
}
#endif
