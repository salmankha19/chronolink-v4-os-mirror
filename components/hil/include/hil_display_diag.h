/*
 * hil_display_diag.h
 *
 * ChronoLink V4 OS — HIL panel diagnostics (CHRONOLINK_TEST_HOOKS builds only)
 *
 * The adapter behind POST /debug/panel. It exists for one reason: to keep the
 * layer rule intact. svc_http is a service and services talk to the HIL, not to
 * the HAL, so the HTTP handler calls these functions and they call the HAL --
 * the same shape as hil_touch_read() and hil_backlight_set(). There is no SPI
 * device, no bus handle and no GPIO access anywhere above this line.
 *
 * Test hooks only. Every function here is compiled out when
 * CHRONOLINK_TEST_HOOKS is undefined, which is the production build; the
 * declarations vanish with them, so nothing can call them by accident.
 *
 * The report type is the ST7796S driver's (hal_display_st7796s.h). That is a
 * deliberate leak: a diagnostic that hid which panel it was talking to, or
 * dressed a register address up as a generic "pixel error", would not be worth
 * having. This is the one place where the HIL names a backend, and it is not
 * compiled into a shipped image.
 *
 * Contract: the caller MUST have paused the pump (hil_display_diag_pause(true))
 * and waited, with a bound, for hil_display_diag_pause_acked() to go true
 * before any probe. Elapsed time is not a substitute: the ack is the pump
 * saying it is parked between frames/commands, and a probe that runs without
 * it can interleave with a frame on the SPI bus. See docs/bringup.md, "Panel
 * bring-up diagnostics".
 */
#pragma once

#ifdef CHRONOLINK_TEST_HOOKS

#include "hal.h"
#include "hal_display_st7796s.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Pause or release the display pump (HAL_Display_TestHookPause). Returns the
 * paused state after the call, so a caller can report what actually holds. */
bool hil_display_diag_pause(bool pause);
bool hil_display_diag_paused(void);
/* True only once the pump has acknowledged the pause from one of its stop
 * points (HAL_Display_TestHookPauseAcked). Poll this with a bound; it is the
 * condition a probe may run in, not elapsed time. */
bool hil_display_diag_pause_acked(void);

/* Full-panel fill through the driver directly (raw) vs through the normal
 * display_fill() chain (gfx). Comparing the two is the point: a panel that
 * lights on one and not the other localises the fault to that path. */
hal_status_t hil_display_diag_raw_fill(uint32_t rgb24, st7796s_probe_report_t *report);
bool hil_display_diag_gfx_fill(uint32_t rgb24);

/* Minimal wake (SLPOUT, 120 ms, DISPON) and full re-init. */
hal_status_t hil_display_diag_wake(st7796s_probe_report_t *report);
hal_status_t hil_display_diag_reinit(st7796s_probe_report_t *report);

/* Single-register writes: MADCTL (0x36) and COLMOD (0x3A). */
hal_status_t hil_display_diag_madctl(uint8_t val, st7796s_probe_report_t *report);
hal_status_t hil_display_diag_colmod(uint8_t val, st7796s_probe_report_t *report);

/* Hold DC at a level (0 command, 1 data; anything else toggles) and read the
 * panel ID (RDDID). */
hal_status_t hil_display_diag_dc(int level, st7796s_probe_report_t *report);
hal_status_t hil_display_diag_read_id(st7796s_probe_report_t *report);

#ifdef __cplusplus
}
#endif

#endif /* CHRONOLINK_TEST_HOOKS */
