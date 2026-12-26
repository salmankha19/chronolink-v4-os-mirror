#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's include/esp_codec_dev.h
   (1.x line): the calls the rig driver makes, with the vendor's names and
   signatures. test_volume.cpp implements them and records the call order, so
   the suite asserts OUR wrapper's behaviour (start/stop ordering, the volume
   percentage passed through, mono passthrough) against this seam. */
#include "audio_codec_if.h"
#include "audio_codec_data_if.h"
#include "esp_codec_dev_types.h"
#include "esp_codec_dev_vol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    esp_codec_dev_type_t         dev_type;
    const audio_codec_if_t      *codec_if;
    const audio_codec_data_if_t *data_if;
} esp_codec_dev_cfg_t;

typedef void *esp_codec_dev_handle_t;

esp_codec_dev_handle_t esp_codec_dev_new(esp_codec_dev_cfg_t *codec_dev_cfg);
int  esp_codec_dev_open(esp_codec_dev_handle_t codec, esp_codec_dev_sample_info_t *fs);
int  esp_codec_dev_close(esp_codec_dev_handle_t codec);
void esp_codec_dev_delete(esp_codec_dev_handle_t codec);
int  esp_codec_dev_write(esp_codec_dev_handle_t codec, void *data, int len);
int  esp_codec_dev_set_out_vol(esp_codec_dev_handle_t codec, int volume);
int  esp_codec_dev_get_out_vol(esp_codec_dev_handle_t codec, int *volume);
int  esp_codec_dev_set_out_mute(esp_codec_dev_handle_t codec, bool mute);
int  esp_codec_dev_get_out_mute(esp_codec_dev_handle_t codec, bool *muted);

#ifdef __cplusplus
}
#endif
