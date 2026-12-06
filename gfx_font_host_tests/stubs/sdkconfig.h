#pragma once
/* Host stand-in for the ESP-IDF-generated header of the same name.
 *
 * board_pins.h and pdl_pins.h both open with `#include "sdkconfig.h"` and then
 * use `#ifndef CONFIG_...` fallbacks, and pdl_pins.h is the authoritative pin
 * map. Including this header therefore compiles the pin map with its documented
 * defaults instead of this machine's ESP-IDF configuration -- which is what a
 * host test wants, and is why the pins the driver drives (CS 7, DC 10, RST 16,
 * BL 8) are the ones the schematic has.
 *
 * The five CHRONOLINK_HAL_ST7796S_* symbols are the exception, and they are
 * defined here deliberately: they are the ones the driver under test reads, and
 * `components/chronolink_hal/Kconfig` gives them exactly these defaults. The
 * host build has to take the same path as the firmware, or the suite would pin
 * a configuration the firmware never builds. They mirror Kconfig; a change
 * there has to be mirrored here, and `test_fill_store_count()` measures the
 * driver's own chunk against the 8 KB below, so a drift fails the suite.
 *
 * Each is behind `#ifndef`: one file in this directory (chunk4k_driver.c)
 * compiles a SECOND copy of the driver with CONFIG_..._DMA_CHUNK_KB=4 to prove
 * the Kconfig derivation is live rather than assumed. Every other CONFIG_*
 * macro stays undefined on purpose -- inventing one would let the suite pass
 * with a configuration the firmware does not actually build.
 */
#ifndef CONFIG_CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM
#define CONFIG_CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM  2     /* 2 = SPI2_HOST */
#endif

#ifndef CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ
#define CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ 20    /* MHz           */
#endif

#ifndef CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB
#define CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB  8     /* KB            */
#endif

#ifndef CONFIG_CHRONOLINK_HAL_ST7796S_WIDTH
#define CONFIG_CHRONOLINK_HAL_ST7796S_WIDTH         320   /* pixels        */
#endif

#ifndef CONFIG_CHRONOLINK_HAL_ST7796S_HEIGHT
#define CONFIG_CHRONOLINK_HAL_ST7796S_HEIGHT        480   /* pixels        */
#endif

