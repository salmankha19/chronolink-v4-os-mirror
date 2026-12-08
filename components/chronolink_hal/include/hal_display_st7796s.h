/*
 * hal_display_st7796s.h
 *
 * ChronoLink V4 OS — Hardware Abstraction Layer
 * ST7796S 320x480 TFT LCD Display Driver (Header)
 *
 * This header exposes the public HIL API for the ST7796S display backend
 * and exports its ops table for the router.
 *
 * Features:
 *  - DMA-safe SPI operations
 *  - MADCTL orientation control (low-level)
 *  - Pixel, fill, clear, and show operations
 *  - Capability reporting for HAL router
 *  - Hardware vertical scroll (VSCRDEF + VSCSAD)
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include "hal_display.h"
#include "hal.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Panel dimensions.

   This header is the single owner of the panel size: hal_display_st7796s.c
   uses ST7796S_WIDTH/ST7796S_HEIGHT from here and the host suite reads them
   too. The value comes from Kconfig (menu "ST7796S Driver",
   components/chronolink_hal/Kconfig) and can still be pre-defined by a board
   or a build flag, which wins; when the symbol is absent -- host builds, or a
   build that does not select the ST7796S backend, which hides that menu -- the
   historical literal is used, so nothing changes for a build that does not use
   this panel. This is the ONLY route: until 2026-12-08 the HAL CMakeLists.txt
   also passed the same two values as -D defines, and that block was deleted
   (docs/CONFIGURATION_RULES.md section 1 -- one source, one resolution point). */
#ifndef ST7796S_WIDTH
#  ifdef CONFIG_CHRONOLINK_HAL_ST7796S_WIDTH
#    define ST7796S_WIDTH  CONFIG_CHRONOLINK_HAL_ST7796S_WIDTH
#  else
#    define ST7796S_WIDTH  320
#  endif
#endif

#ifndef ST7796S_HEIGHT
#  ifdef CONFIG_CHRONOLINK_HAL_ST7796S_HEIGHT
#    define ST7796S_HEIGHT CONFIG_CHRONOLINK_HAL_ST7796S_HEIGHT
#  else
#    define ST7796S_HEIGHT 480
#  endif
#endif

/* --------------------------------------------------------------------------
 * Public HIL API
 * -------------------------------------------------------------------------- */

hal_status_t HAL_Display_ST7796S_Init(void);
hal_status_t HAL_Display_ST7796S_Deinit(void);

hal_status_t HAL_Display_ST7796S_DrawPixel(uint16_t x, uint16_t y, uint32_t color);
hal_status_t HAL_Display_ST7796S_Fill(uint32_t color);
hal_status_t HAL_Display_ST7796S_Clear(void);
hal_status_t HAL_Display_ST7796S_Show(void);

hal_status_t HAL_Display_ST7796S_WriteText(const char *text);

/* Raw MADCTL register write (low-level orientation control) */
hal_status_t HAL_Display_ST7796S_SetMadctl(uint8_t madctl);

hal_status_t HAL_Display_ST7796S_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t color);
hal_status_t HAL_Display_ST7796S_BlitRow(uint16_t x, uint16_t y, const uint32_t *pixels24, uint16_t len);

/* Bulk rect blit: one address window, native RGB565 source, chunked stream
   through the shared DMA scratch. See display_backend_ops_t.blit_rect. */
hal_status_t HAL_Display_ST7796S_BlitRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                          const uint16_t *pixels16_native);

/* Hardware vertical scroll */
hal_status_t HAL_Display_ST7796S_SetScrollArea(uint16_t tfa, uint16_t vsa, uint16_t bfa);
hal_status_t HAL_Display_ST7796S_SetScrollStart(uint16_t vss);

/* Capability query */
hal_status_t HAL_Display_ST7796S_HasCapability(hal_display_cap_t cap);

/* Panel dimensions (runtime accessors) */
int HAL_Display_ST7796S_GetWidth(void);
int HAL_Display_ST7796S_GetHeight(void);

/* Ops table exported to the router (defined in hal_display_st7796s.c) */
extern const display_backend_ops_t HAL_DISPLAY_ST7796S_OPS;

#ifdef __cplusplus
}
#endif