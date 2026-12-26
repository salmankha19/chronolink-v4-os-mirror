#pragma once
/* Minimal host stand-in for espressif/esp_codec_dev's include/
   esp_codec_dev_vol.h: the hw_gain struct the ES8311 codec configuration
   carries (pa_voltage / codec_dac_voltage / pa_gain). The arithmetic that
   turns it into a register (esp_codec_dev_col_calc_hw_gain /
   esp_codec_dev_vol_calc_reg) lives in the vendor component, which the host
   suite deliberately does NOT compile -- the suite pins OUR wrapper's calls
   (esp_codec_dev_set_out_vol(pct)), not the vendor's dB curve. */
#include "esp_codec_dev_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float pa_voltage;
    float codec_dac_voltage;
    float pa_gain;
} esp_codec_dev_hw_gain_t;

#ifdef __cplusplus
}
#endif
