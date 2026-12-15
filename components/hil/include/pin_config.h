/*
 * pin_config.h
 *
 * ChronoLink V4 OS — HIL pin name aliases
 *
 * IMPORTANT: this file does NOT define its own Kconfig entries, and since
 * 2026-12-14 there is no Kconfig pin menu at all: the single source of truth
 * for every pin is the board header that pdl_pins.h selects (-D BOARD_V4 ->
 * pdl_pins_v4.h, -D BOARD_ES3C40P_RIG -> pdl_pins_es3c40p.h), reached through
 * chronolink_hal's board_pins.h. main/Kconfig.projbuild (the "ChronoLink HAL
 * Board Pins" menu) is gone; a Kconfig default cannot follow the board flag
 * and it was a second source for pins that already had one. This header only
 * gives the resolved values more readable names for HIL/service/app code to
 * use, so there is exactly one place to ever change a pin.
 *
 * If you need a pin that isn't aliased here yet, add the alias -- do NOT add
 * a new `config` block anywhere for a pin.
 */
#pragma once

#include "sdkconfig.h"
#include "board_pins.h"   /* chronolink_hal: BOARD_LCD_*, BOARD_I2C_* */

#ifdef __cplusplus
extern "C" {
#endif

/* Display (ST7796S) -- source: BOARD_LCD_* */
#define PIN_DISPLAY_CS   BOARD_LCD_CS
#define PIN_DISPLAY_DC   BOARD_LCD_DC
#define PIN_DISPLAY_RST  BOARD_LCD_RST
#define PIN_DISPLAY_BL   BOARD_LCD_BL

/* I2C bus (sensors) -- source: BOARD_I2C_*, which alias PDL_PIN_I2C_* */
#define PIN_I2C_SDA      BOARD_I2C_SDA
#define PIN_I2C_SCL      BOARD_I2C_SCL
/* One derivation: PDL_I2C_FREQ_HZ (pdl_pins.h, from CONFIG_PDL_I2C_FREQ_HZ
   with 100000 as the literal fallback) -> BOARD_I2C_FREQ_HZ -> here. This
   header used to re-state CONFIG_PDL_I2C_FREQ_HZ and the 100000 literal,
   which was a third statement of the same value. */
#define PIN_I2C_FREQ_HZ  BOARD_I2C_FREQ_HZ

/* Audio pins (I2S BCLK/WS/DOUT, SD_MODE) are defined in pdl_pins.h.
   This header intentionally does not duplicate them. */

#ifdef __cplusplus
}
#endif
