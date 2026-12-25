#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name: exactly the
   types, macros and five calls the MAX98357A driver uses (new_channel,
   init_std_mode, enable, disable, del_channel, write). The doubles live in
   test_volume.cpp, where they also record which pins and clock the driver
   asked for, so the INIT sequence runs for real and only the bus is faked.

   Nothing here attenuates anything: the volume path is pure C arithmetic in
   the driver and never reaches this seam. */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/gpio.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void *i2s_chan_handle_t;

typedef enum {
    I2S_NUM_0 = 0,
    I2S_NUM_1 = 1,
} i2s_port_t;

typedef enum {
    I2S_ROLE_MASTER = 0,
    I2S_ROLE_SLAVE  = 1,
} i2s_role_t;

typedef enum {
    I2S_DATA_BIT_WIDTH_8BIT  = 8,
    I2S_DATA_BIT_WIDTH_16BIT = 16,
    I2S_DATA_BIT_WIDTH_32BIT = 32,
} i2s_data_bit_width_t;

typedef enum {
    I2S_SLOT_MODE_MONO = 1,
    I2S_SLOT_MODE_STEREO = 2,
} i2s_slot_mode_t;

/* The MCLK / LRCLK ratios ESP-IDF names. Only the names the audio HAL uses are
   here: 256 is the default I2S_STD_CLK_DEFAULT_CONFIG fills in and the ratio
   the ES8311's clock-manager values are derived for, 512 is used by one direct
   helper check to prove hal_audio_i2s_cfg_t.mclk_multiple reaches the seam. */
typedef enum {
    I2S_MCLK_MULTIPLE_128  = 128,
    I2S_MCLK_MULTIPLE_256  = 256,
    I2S_MCLK_MULTIPLE_384  = 384,
    I2S_MCLK_MULTIPLE_512  = 512,
    I2S_MCLK_MULTIPLE_1024 = 1024,
} i2s_mclk_multiple_t;

typedef struct {
    i2s_port_t id;
    i2s_role_t role;
    bool       auto_clear;
} i2s_chan_config_t;

/* The parameters are p/r, not port/role, on purpose: the preprocessor
   substitutes by identifier, so a parameter named `role` would also rewrite
   the `.role` designator in the initializer and produce
   `.I2S_ROLE_MASTER = ...` -- gcc's "has no member named I2S_ROLE_MASTER". */
#define I2S_CHANNEL_DEFAULT_CONFIG(p, r) \
    { .id = (p), .role = (r), .auto_clear = false }

typedef struct {
    uint32_t sample_rate_hz;
    int      mclk_multiple;   /* an i2s_mclk_multiple_t value; the double
                                 records it so the ES8311's 256 x fs
                                 dependency is visible at the seam */
} i2s_std_clk_config_t;

#define I2S_STD_CLK_DEFAULT_CONFIG(rate) \
    { .sample_rate_hz = (uint32_t)(rate), .mclk_multiple = I2S_MCLK_MULTIPLE_256 }

typedef struct {
    i2s_data_bit_width_t bit_width;
    i2s_slot_mode_t      slot_mode;
} i2s_std_slot_config_t;

#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(bits, mode) \
    { .bit_width = (bits), .slot_mode = (mode) }

#define I2S_GPIO_UNUSED ((gpio_num_t)-1)

typedef struct {
    gpio_num_t mclk;
    gpio_num_t bclk;
    gpio_num_t ws;
    gpio_num_t dout;
    gpio_num_t din;
} i2s_std_gpio_config_t;

typedef struct {
    i2s_std_clk_config_t  clk_cfg;
    i2s_std_slot_config_t slot_cfg;
    i2s_std_gpio_config_t gpio_cfg;
} i2s_std_config_t;

esp_err_t i2s_new_channel(const i2s_chan_config_t *chan_cfg,
                          i2s_chan_handle_t *ret_tx_handle,
                          i2s_chan_handle_t *ret_rx_handle);
esp_err_t i2s_channel_init_std_mode(i2s_chan_handle_t handle,
                                    const i2s_std_config_t *std_cfg);
esp_err_t i2s_channel_enable(i2s_chan_handle_t handle);
esp_err_t i2s_channel_disable(i2s_chan_handle_t handle);
esp_err_t i2s_del_channel(i2s_chan_handle_t handle);
esp_err_t i2s_channel_write(i2s_chan_handle_t handle, const void *src,
                            size_t size, size_t *bytes_written,
                            uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
