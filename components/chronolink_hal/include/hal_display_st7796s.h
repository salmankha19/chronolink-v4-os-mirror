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
   (docs/CONFIGURATION_RULES.md section 1 -- one source, one resolution point).

   These two are the PANEL-NATIVE size -- the glass's own 320x480 scan frame --
   and they stay that on every board. The DISPLAY FRAME (what GetWidth/GetHeight
   below return, and what the driver addresses, clips against and clears in) is
   resolved in hal_display_st7796s.c from the board's orientation fact:
   PDL_DISPLAY_ORIENTATION_LANDSCAPE in pdl_pins_<board>.h transposes it to
   480x320 on the ES3C40P rig (MV set). A board header that does not define that
   macro stays panel-native. See the orientation block at the top of the driver
   and docs/bringup.md "ES3C40P orientation: landscape display frame". */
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

/* Display-frame dimensions (runtime accessors): 320x480 panel-native, or
   480x320 when the board header sets PDL_DISPLAY_ORIENTATION_LANDSCAPE.
   ST7796S_WIDTH/ST7796S_HEIGHT above stay the panel's own size. */
int HAL_Display_ST7796S_GetWidth(void);
int HAL_Display_ST7796S_GetHeight(void);

/* --------------------------------------------------------------------------
 * Test-hook probes (CHRONOLINK_TEST_HOOKS builds only)
 *
 * Backing for POST /debug/panel. Each probe is a single, self-contained bus
 * operation issued from the HTTP task, so the display pump MUST already be
 * paused (HAL_Display_TestHookPause(true)) and acknowledged its stop point
 * (HAL_Display_TestHookPauseAcked()) before any of these is called: they drive
 * the panel directly, the pump would paint over them, and the scratch-ownership
 * assert would see a second drawing task. A flag without the ack does not prove
 * the bus is idle -- a command already in flight is up to ~125 ms of SPI.
 *
 * The report is the evidence, not a summary of intent: every command byte that
 * went out while the probe ran is recorded in order, together with the address
 * window that was programmed, the number of data bytes that followed on the
 * wire, and the DC level the probe left behind. That is what the bring-up
 * decision table in docs/bringup.md is read against -- a probe that reports
 * "RAMWR sent, 153600 pixels, no pixel readable" is a different fault from one
 * that reports "nothing was sent at all".
 *
 * Tests that need no bus access to be useful still return a report: `wake`
 * (SLPOUT + DISPON), `reinit` (the whole Init() sequence), `madctl`/`colmod`
 * (one register write), `dc` (hold DC at a level for a multimeter) and `id`
 * (RDDID readback).
 * -------------------------------------------------------------------------- */
#ifdef CHRONOLINK_TEST_HOOKS

/* Upper bound on the commands one probe may log. A fill logs three
 * (CASET, RASET, RAMWR); Init() logs the whole init sequence (~25 as of
 * PR 5.x). Longer sequences are truncated, never wrapped. */
#define ST7796S_PROBE_MAX_CMDS 64

typedef struct {
    uint8_t  cmds[ST7796S_PROBE_MAX_CMDS]; /* command bytes, in wire order     */
    uint8_t  cmd_count;                    /* 0..ST7796S_PROBE_MAX_CMDS        */
    uint16_t x1, y1, x2, y2;               /* last address window programmed   */
    uint32_t data_bytes;                   /* payload bytes sent (DC high)     */
    uint32_t pixels;                       /* pixels streamed by a fill probe  */
    uint8_t  readback[4];                  /* RDDID bytes (id probe only)      */
    uint8_t  readback_len;                 /* 0 when nothing was read back     */
    uint8_t  madctl;                       /* driver's cached MADCTL afterwards */
    int8_t   dc_level;                     /* DC pin level after the probe     */
    bool     initialized;                  /* driver's init flag after it      */
} st7796s_probe_report_t;

/* Full-panel solid fill written straight to the driver (CASET, RASET, RAMWR,
 * then W*H RGB565 pixels through the DMA scratch). `rgb24` is 0xRRGGBB. */
hal_status_t HAL_Display_ST7796S_TestHook_RawFill(uint32_t rgb24, st7796s_probe_report_t *report);

/* Leave sleep and turn the display on: SLPOUT, 120 ms, DISPON. Does not touch
 * MADCTL, COLMOD or the pixel memory. The bring-up once suspected the init
 * sequence's 10 ms SWRESET->SLPOUT gap was breaking this; the rig bench
 * (2026-12-16) retired that suspect: the probe changed nothing, and the fault
 * was extension registers (INVCTR, B6/E8, C1/C2, C5, E0/E1) written outside
 * the CSCON unlock, which this glass ignores. The rig path in
 * st7796s_run_init_sequence() now unlocks before those writes; V4's glass
 * renders correctly with the legacy table, and unifying the two is a separate
 * bench decision. */
hal_status_t HAL_Display_ST7796S_TestHook_Wake(st7796s_probe_report_t *report);

/* Re-run the whole backend init sequence (hard reset, init, black clear, BL). */
hal_status_t HAL_Display_ST7796S_TestHook_Reinit(st7796s_probe_report_t *report);

/* Raw MADCTL (0x36) write, recorded in the driver's cache like the real one. */
hal_status_t HAL_Display_ST7796S_TestHook_SetMadctlRaw(uint8_t val, st7796s_probe_report_t *report);

/* Raw COLMOD (0x3A) write -- 0x55 is 16-bit/pixel, 0x77 24-bit, 0x66 18-bit. */
hal_status_t HAL_Display_ST7796S_TestHook_SetColmod(uint8_t val, st7796s_probe_report_t *report);

/* Drive DC to a level and leave it there (0 = command, 1 = data). level not in
 * {0,1} toggles the current level -- for a multimeter on the DC pad. */
hal_status_t HAL_Display_ST7796S_TestHook_SetDc(int level, st7796s_probe_report_t *report);

/* RDDID readback. Four 0xFF bytes is the floating-MISO answer, recorded as
 * data; only a bus-level failure sets readback_len to 0. */
hal_status_t HAL_Display_ST7796S_TestHook_ReadId(st7796s_probe_report_t *report);

/* Drop the scratch ownership record (st7796s_scratch_release). Exists for ONE
 * probe: `gfx?color=` calls display_fill() -- the production path -- from the
 * HTTP task, and that path claims the scratch for its caller and KEEPS it.
 * Without this hand-off the ownership assert fires on the HTTP task (the pump
 * claimed it first) and would fire again on the pump when the pause ends. The
 * gfx probe calls it before and after display_fill(); nothing else does. */
void HAL_Display_ST7796S_TestHook_ReleaseScratch(void);

#endif /* CHRONOLINK_TEST_HOOKS */

/* Ops table exported to the router (defined in hal_display_st7796s.c) */
extern const display_backend_ops_t HAL_DISPLAY_ST7796S_OPS;

#ifdef __cplusplus
}
#endif