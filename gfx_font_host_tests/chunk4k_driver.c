/*
 * chunk4k_driver.c
 *
 * A SECOND compilation of the real ST7796S driver, configured through the
 * Kconfig path with a non-default DMA chunk (4 KB, not 8 KB), so the suite can
 * show that the CHRONOLINK_HAL_ST7796S_* wiring is live instead of assuming it.
 * At the Kconfig defaults every derived macro equals the literal it replaced,
 * so a driver that ignored CONFIG_* entirely would still behave identically --
 * only a build where the two disagree can tell them apart.
 *
 * The source is #included rather than compiled as a separate translation unit
 * because the test needs it in the same binary as the 8 KB copy. Its public
 * symbols are renamed first so the two copies link; everything else in the
 * driver is static, so each copy gets its own fill scratch, fill cache, window
 * state and SPI handle. That is what "a differently configured driver" means
 * here: same code, different configuration, independently observable.
 *
 * If a new public function is added to hal_display_st7796s.c and not renamed
 * below, the link fails on a duplicate symbol -- loud, never silent.
 *
 * The include resolves through -I$(HAL)/src (see the Makefile), so a scratch
 * copy of the component (make HAL=<temp>/chronolink_hal ...) redirects it. That
 * is how the negative control builds an unwired driver without touching the
 * tree: it edits only the temp copy.
 */

/* The one configuration this copy exists to exercise. Must stay in sync with
 * C4K_BYTES in test_gfx.cpp; the check compares the measured chunk against
 * that constant, so a mismatch fails rather than passing quietly. */
#define CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB 4

#define HAL_Display_ST7796S_Init              hal_c4k_Init
#define HAL_Display_ST7796S_Deinit            hal_c4k_Deinit
#define HAL_Display_ST7796S_DrawPixel         hal_c4k_DrawPixel
#define HAL_Display_ST7796S_Fill              hal_c4k_Fill
#define HAL_Display_ST7796S_Clear             hal_c4k_Clear
#define HAL_Display_ST7796S_Show              hal_c4k_Show
#define HAL_Display_ST7796S_WriteText         hal_c4k_WriteText
#define HAL_Display_ST7796S_SetMadctl         hal_c4k_SetMadctl
#define HAL_Display_ST7796S_FillRect          hal_c4k_FillRect
#define HAL_Display_ST7796S_BlitRow           hal_c4k_BlitRow
#define HAL_Display_ST7796S_BlitRect          hal_c4k_BlitRect
#define HAL_Display_ST7796S_SetScrollArea     hal_c4k_SetScrollArea
#define HAL_Display_ST7796S_SetScrollStart    hal_c4k_SetScrollStart
#define HAL_Display_ST7796S_HasCapability     hal_c4k_HasCapability
#define HAL_Display_ST7796S_GetWidth          hal_c4k_GetWidth
#define HAL_Display_ST7796S_GetHeight         hal_c4k_GetHeight
#define HAL_DISPLAY_ST7796S_OPS               hal_c4k_OPS

#include "hal_display_st7796s.c"

/* Probe surface, so the test only sees what it uses. */
#include "chunk4k_probe.h"

hal_status_t chunk4k_init(void)
{
    return hal_c4k_Init();
}

hal_status_t chunk4k_deinit(void)
{
    return hal_c4k_Deinit();
}

hal_status_t chunk4k_fill(uint32_t color)
{
    return hal_c4k_Fill(color);
}

hal_status_t chunk4k_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                               uint32_t color)
{
    return hal_c4k_FillRect(x, y, w, h, color);
}

hal_status_t chunk4k_blit_row(uint16_t x, uint16_t y, const uint32_t *pixels24,
                              uint16_t len)
{
    return hal_c4k_BlitRow(x, y, pixels24, len);
}
