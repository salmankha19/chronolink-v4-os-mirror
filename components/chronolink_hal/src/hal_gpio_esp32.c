#include "hal.h"
#include "hal_gpio.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "hal_gpio_safe.h"

void HAL_GPIO_Init(void)
{
    /* No board-independent GPIO init is needed: pdl_board_init() has
     * already configured every pin the board actually uses (I2C, SPI,
     * display control, audio SD_MODE). This hook exists so HAL_Init()
     * has a stable call site if a future chip or board needs it.
     *
     * An earlier version configured GPIO 2 as an output here as an
     * example. That is now pdl_board_init()'s job: GPIO2 is the
     * MAX98357A SD_MODE line (PDL_PIN_AUDIO_SD_MODE) and must be driven
     * low before any audio code runs. GPIO1 is the WS2812B night-lamp
     * data line (PDL_PIN_WS2812B_DIN); GPIO3/GPIO11 are the FT6336U
     * touch reset/interrupt. This board has no status LED. */
}

void HAL_GPIO_Write(uint32_t pin, gpio_level_t level)
{
    /* Single-pin wrapper. Range-checked inside board_gpio_set_level(). */
    board_gpio_set_level((int)pin, (int)level, "HAL_GPIO_Write");
}

gpio_level_t HAL_GPIO_Read(uint32_t pin)
{
    return gpio_get_level((gpio_num_t)pin) ? GPIO_HIGH : GPIO_LOW;
}