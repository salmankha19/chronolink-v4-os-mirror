#ifndef CHRONOLINK_HAL_PDL_COMPAT_H
#define CHRONOLINK_HAL_PDL_COMPAT_H

#include "esp_err.h"

/* Compatibility shim for legacy includes.
   Map old legacy header names to the new component headers. */

/* pdl_pins.h now owns the PDL_PINS_H include guard and dispatches to the
   board header selected by -D BOARD_V4 / -D BOARD_ES3C40P_RIG. Do NOT
   pre-define PDL_PINS_H here: doing so would make pdl_pins.h's own guard skip
   its entire body and leave every PDL_PIN_* macro undefined. */
#include "pdl_pins.h"

/* pdl_capabilities.h is gone (2026-12-14). The PDL_HAS_* capability flags
   live in the board header that pdl_pins.h selects, so including pdl_pins.h
   above is the one way to reach them -- there is no capability header to
   include any more, and re-adding one would put a board fact back outside the
   board header. */

#ifndef PDL_PARTITIONS_H
#define PDL_PARTITIONS_H
#include "pdl_partitions.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t pdl_board_init(void);

#ifdef __cplusplus
}
#endif

/* Legacy aliases only. The PIN_* family (PIN_I2C_SDA, PIN_DISPLAY_CS,
   etc.) has moved to components/hil/include/pin_config.h -- the sole
   owner of those names. This file now exists only for the two PDL_PIN_*
   aliases below, retained for older callers. See docs/hal.md. */
#ifndef PDL_PIN_SPI_SCK
#define PDL_PIN_SPI_SCK PDL_PIN_SPI_SCLK
#endif

#ifndef PDL_PIN_DISPLAY_CS
#define PDL_PIN_DISPLAY_CS PDL_PIN_SPI_CS_DISPLAY
#endif

#endif /* CHRONOLINK_HAL_PDL_COMPAT_H */
