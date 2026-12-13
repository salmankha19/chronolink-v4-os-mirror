#pragma once

#include "sdkconfig.h"
#include "pdl_pins.h"
#include <stdint.h>

/* LCD control config fallbacks (preserve existing behavior) */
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
  - Prefer CONFIG_PDL_PIN_* if present (the HAL Kconfig defines it)
  - Otherwise fall back to the PCB default
  - Use #ifndef BOARD_I2C_* to avoid redefinition errors
  - Deliberately no CONFIG_BOARD_I2C_* arm. It was a second source for a pin
    that already has one, reachable only while CONFIG_PDL_PIN_I2C_* was absent,
    and the HAL Kconfig defines that unconditionally -- so the arm was never
    taken. Removed 2026-12-12 with the BOARD_I2C_* Kconfig entries.
  -------------------------------------------------------------------------- */

/* BOARD_I2C_SDA */
#ifndef BOARD_I2C_SDA
  #if defined(CONFIG_PDL_PIN_I2C_SDA)
    #define BOARD_I2C_SDA CONFIG_PDL_PIN_I2C_SDA
  #else
    /* PCB default: I2C SDA on IO18 */
    #define BOARD_I2C_SDA 18
  #endif
#endif

/* BOARD_I2C_SCL */
#ifndef BOARD_I2C_SCL
  #if defined(CONFIG_PDL_PIN_I2C_SCL)
    #define BOARD_I2C_SCL CONFIG_PDL_PIN_I2C_SCL
  #else
    /* PCB default: I2C SCL on IO17 */
    #define BOARD_I2C_SCL 17
  #endif
#endif

/* BOARD_I2C_FREQ_HZ */
#ifndef BOARD_I2C_FREQ_HZ
  #if defined(CONFIG_PDL_I2C_FREQ_HZ)
    #define BOARD_I2C_FREQ_HZ CONFIG_PDL_I2C_FREQ_HZ
  #else
    #define BOARD_I2C_FREQ_HZ 100000
  #endif
#endif

/* Cross-layer agreement: the Kconfig-overridable LCD control pins must still
 * carry the pin map's numbers. These live here, not in pdl_pins.h, because
 * BOARD_* only exists after the resolution above (and pdl_pins.h is included
 * at the top, so BOARD_* would be undefined there). When they disagree the
 * Kconfig value is what the panel actually gets and pdl_pins.h is the one
 * that lies -- see docs/CONFIGURATION_RULES.md section 3. */
PDL_STATIC_ASSERT(BOARD_LCD_CS == PDL_PIN_SPI_CS_DISPLAY,
                  "Kconfig BOARD_LCD_CS disagrees with pdl_pins.h (CONFIGURATION_RULES 3)");
PDL_STATIC_ASSERT(BOARD_LCD_DC == PDL_PIN_DISPLAY_DC,
                  "Kconfig BOARD_LCD_DC disagrees with pdl_pins.h (CONFIGURATION_RULES 3)");