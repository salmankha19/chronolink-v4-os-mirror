#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's interface/
   audio_codec_if.h. The driver only passes the pointer around (it is the
   vendor ES8311 codec interface that es8311_codec_new() returns) and frees it
   with audio_codec_delete_codec_if(), so the struct stays OPAQUE here -- the
   host suite stands in for es8311_codec_new() itself, and a vtable the test
   never calls is not worth mirroring field for field. */
#include "esp_codec_dev_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_codec_if_t audio_codec_if_t;

int audio_codec_delete_codec_if(const audio_codec_if_t *codec_if);

#ifdef __cplusplus
}
#endif
