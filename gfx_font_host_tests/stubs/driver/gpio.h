#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name.
   Only what the ST7796S driver touches: DC / RST / BL as plain outputs. */
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int gpio_num_t;

typedef enum {
    GPIO_MODE_DISABLE = 0,
    GPIO_MODE_INPUT,
    GPIO_MODE_OUTPUT,
    GPIO_MODE_OUTPUT_OD,
    GPIO_MODE_INPUT_OUTPUT_OD,
    GPIO_MODE_INPUT_OUTPUT,
} gpio_mode_t;

#define GPIO_PULLUP_DISABLE    0
#define GPIO_PULLUP_ENABLE     1
#define GPIO_PULLDOWN_DISABLE  0
#define GPIO_PULLDOWN_ENABLE   1
#define GPIO_INTR_DISABLE      0
#define GPIO_NUM_MAX           64

typedef struct {
    uint64_t    pin_bit_mask;
    gpio_mode_t mode;
    int         pull_up_en;
    int         pull_down_en;
    int         intr_type;
} gpio_config_t;

esp_err_t gpio_config(const gpio_config_t *cfg);
esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level);

#ifdef __cplusplus
}
#endif
