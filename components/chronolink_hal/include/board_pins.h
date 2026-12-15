#pragma once

#include "sdkconfig.h"
#include "pdl_pins.h"
#include <stdint.h>

/* LCD control resolution.
 * The four pins are board facts owned by the board header (pdl_pins.h ->
 * pdl_pins_<board>.h). The CONFIG_BOARD_LCD_* entries that used to sit in
 * main/Kconfig.projbuild were removed on 2026-12-14 -- a Kconfig default
 * could not follow the -D BOARD_* flag and would have driven V4 pads on the
 * rig. The `#ifndef CONFIG_BOARD_LCD_*` blocks below are kept on purpose:
 * they are the documented fallback (the board header wins whenever the
 * symbol is absent), and keeping the CONFIG_ name in the chain is what lets
 * the PDL_STATIC_ASSERTs at the end of this file fail the build if a stale
 * persisted sdkconfig still carries a CONFIG_BOARD_LCD_* that disagrees. */
#ifndef CONFIG_BOARD_LCD_CS
#define CONFIG_BOARD_LCD_CS  PDL_PIN_SPI_CS_DISPLAY
#endif

#ifndef CONFIG_BOARD_LCD_DC
#define CONFIG_BOARD_LCD_DC  PDL_PIN_DISPLAY_DC
#endif

#ifndef CONFIG_BOARD_LCD_RST
#define CONFIG_BOARD_LCD_RST  PDL_PIN_DISPLAY_RST
#endif

#ifndef CONFIG_BOARD_LCD_BL
#define CONFIG_BOARD_LCD_BL  PDL_PIN_DISPLAY_BL
#endif

/* Resolve BOARD_LCD_* at compile time */
#ifndef BOARD_LCD_CS
#define BOARD_LCD_CS   CONFIG_BOARD_LCD_CS
#endif

#ifndef BOARD_LCD_DC
#define BOARD_LCD_DC   CONFIG_BOARD_LCD_DC
#endif

#ifndef BOARD_LCD_RST
#define BOARD_LCD_RST  CONFIG_BOARD_LCD_RST
#endif

#ifndef BOARD_LCD_BL
#define BOARD_LCD_BL   CONFIG_BOARD_LCD_BL
#endif

/* --------------------------------------------------------------------------
  I2C pin mapping and frequency
  - The board header (reached through pdl_pins.h) is the sole source of both
    pins; BOARD_I2C_* is an alias for the resolved PDL_PIN_I2C_* macro.
  - Deliberately no CONFIG_PDL_PIN_I2C_* / CONFIG_BOARD_I2C_* arm any more.
    The HAL Kconfig defined CONFIG_PDL_PIN_I2C_* unconditionally, so the
    CONFIG_BOARD_I2C_* arm was never taken and was removed 2026-12-12; the two
    CONFIG_PDL_PIN_I2C_* symbols themselves were removed 2026-12-14 together
    with their Kconfig entries (a pin is a board fact, and a Kconfig default
    cannot follow the -D BOARD_* flag). The effective values are unchanged:
    V4 SCL 17 / SDA 18 (now from pdl_pins_v4.h), rig SCL 15 / SDA 16.
  - BOARD_I2C_FREQ_HZ aliases PDL_I2C_FREQ_HZ (pdl_pins.h derives it from
    CONFIG_PDL_I2C_FREQ_HZ, which is kept, with 100000 as the literal
    fallback). One derivation, not two; see docs/DEFERRED_WORK.md A2 for the
    open question of whether the driver should ever consume it.
  -------------------------------------------------------------------------- */

/* BOARD_I2C_SDA */
#ifndef BOARD_I2C_SDA
  #define BOARD_I2C_SDA PDL_PIN_I2C_SDA
#endif

/* BOARD_I2C_SCL */
#ifndef BOARD_I2C_SCL
  #define BOARD_I2C_SCL PDL_PIN_I2C_SCL
#endif

/* BOARD_I2C_FREQ_HZ */
#ifndef BOARD_I2C_FREQ_HZ
  #define BOARD_I2C_FREQ_HZ PDL_I2C_FREQ_HZ
#endif

/* Cross-layer agreement: the resolved LCD control pins must still carry the
 * pin map's numbers. These live here, not in pdl_pins.h, because BOARD_* only
 * exists after the resolution above (and pdl_pins.h is included at the top, so
 * BOARD_* would be undefined there). With no Kconfig pin menu left the
 * resolution comes from the board header, so these are tautological on a clean
 * build -- they exist for the one case that is not clean: a stale persisted
 * sdkconfig.single_mcu* still carrying a CONFIG_BOARD_LCD_* from before
 * 2026-12-14. Then the sdkconfig value is what the panel actually gets and the
 * board header is the one that lies, and the build stops here instead of
 * driving the wrong pad. Do not weaken or delete them. See
 * docs/CONFIGURATION_RULES.md section 3. */
PDL_STATIC_ASSERT(BOARD_LCD_CS == PDL_PIN_SPI_CS_DISPLAY,
                  "BOARD_LCD_CS disagrees with the board pin map (stale CONFIG_BOARD_LCD_CS?)");
PDL_STATIC_ASSERT(BOARD_LCD_DC == PDL_PIN_DISPLAY_DC,
                  "BOARD_LCD_DC disagrees with the board pin map (stale CONFIG_BOARD_LCD_DC?)");