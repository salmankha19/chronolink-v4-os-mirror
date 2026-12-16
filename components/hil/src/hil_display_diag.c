/*
 * hil_display_diag.c
 *
 * Thin forwarders for POST /debug/panel (CHRONOLINK_TEST_HOOKS only). Each one
 * calls exactly one HAL function and decides nothing: the panel logic, the
 * scratch hand-off and the wire log all live in the driver. The production
 * image compiles this file to an empty translation unit.
 */

#include "sdkconfig.h"
#include "hil_display_diag.h"

#ifdef CHRONOLINK_TEST_HOOKS

#include "hal_display.h"   /* HAL_Display_TestHookPause / Paused / PauseAcked */
#include "display_api.h"   /* display_fill -- the production gfx path */

bool hil_display_diag_pause(bool pause)
{
    HAL_Display_TestHookPause(pause);
    return HAL_Display_TestHookPaused();
}

bool hil_display_diag_paused(void)
{
    return HAL_Display_TestHookPaused();
}

bool hil_display_diag_pause_acked(void)
{
    return HAL_Display_TestHookPauseAcked();
}

hal_status_t hil_display_diag_raw_fill(uint32_t rgb24, st7796s_probe_report_t *report)
{
    return HAL_Display_ST7796S_TestHook_RawFill(rgb24, report);
}

bool hil_display_diag_gfx_fill(uint32_t rgb24)
{
    /* The real chain: HIL -> HAL_Display_Fill -> router mutex -> backend
       Fill() -> the same CASET/RASET/RAMWR a frame would issue.

       That chain claims the driver's scratch for the calling task and keeps it
       (the display pump owns it for the life of the process), so the hand-off
       has to happen here: release before, so the HTTP task's claim does not
       trip the ownership assert against the pump's, and release after, so the
       pump re-claims cleanly on resume. The other probes go through the driver's
       own probe_begin()/probe_end() pair, which does the same thing. */
    HAL_Display_ST7796S_TestHook_ReleaseScratch();
    bool ok = display_fill(rgb24);
    HAL_Display_ST7796S_TestHook_ReleaseScratch();
    return ok;
}

hal_status_t hil_display_diag_wake(st7796s_probe_report_t *report)
{
    return HAL_Display_ST7796S_TestHook_Wake(report);
}

hal_status_t hil_display_diag_reinit(st7796s_probe_report_t *report)
{
    return HAL_Display_ST7796S_TestHook_Reinit(report);
}

hal_status_t hil_display_diag_madctl(uint8_t val, st7796s_probe_report_t *report)
{
    return HAL_Display_ST7796S_TestHook_SetMadctlRaw(val, report);
}

hal_status_t hil_display_diag_colmod(uint8_t val, st7796s_probe_report_t *report)
{
    return HAL_Display_ST7796S_TestHook_SetColmod(val, report);
}

hal_status_t hil_display_diag_dc(int level, st7796s_probe_report_t *report)
{
    return HAL_Display_ST7796S_TestHook_SetDc(level, report);
}

hal_status_t hil_display_diag_read_id(st7796s_probe_report_t *report)
{
    return HAL_Display_ST7796S_TestHook_ReadId(report);
}

#endif /* CHRONOLINK_TEST_HOOKS */
