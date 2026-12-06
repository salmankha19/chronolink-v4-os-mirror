#pragma once
/* The 4 KB-configured copy of the ST7796S driver (chunk4k_driver.c), reduced to
 * the calls the suite makes.
 *
 * These are the same driver functions under different names, in the same
 * process, with their own static state. test_chunk_config_wiring() drives them
 * through the shared SPI/heap doubles, so the chunk size the second copy
 * actually uses is measured, not read back out of a macro.
 */
#include <stdint.h>
#include "hal.h"

#ifdef __cplusplus
extern "C" {
#endif

hal_status_t chunk4k_init(void);
hal_status_t chunk4k_deinit(void);
hal_status_t chunk4k_fill(uint32_t color);
hal_status_t chunk4k_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                               uint32_t color);
hal_status_t chunk4k_blit_row(uint16_t x, uint16_t y, const uint32_t *pixels24,
                              uint16_t len);

#ifdef __cplusplus
}
#endif
