#pragma once

#include "esp_err.h"
#include "lvgl.h"
#include "svc_prayer_engine_service.h"

/* Prayer face -- ChronoLink V4 OS, rig only (`PDL_UI_BACKEND_LVGL`).
 *
 * App band (layer 6, LVGL_MIGRATION_PLAN.md section 0). The product face of
 * Phase 2: deep-navy panel, 12-hour clock, status line, and a row of five
 * prayer cards (Fajr, Dhuhr, Asr, Maghrib, Isha). Phase 2a builds that
 * skeleton and the two write-through hook points; the event-bus wiring that
 * feeds them is Phase 2b, so until then the status line and the cards hold
 * their placeholders.
 *
 * The implementation is compiled only when the selected board header
 * (pdl_pins.h -> pdl_pins_<board>.h) defines PDL_UI_BACKEND_LVGL, exactly as
 * lvgl_port.c is: on V4 this is an empty translation unit and nothing here is
 * referenced, so the V4 image does not move.
 *
 * NOT THREAD-SAFE, BY CONTRACT. Every function below must be called from the
 * LVGL task -- the task `lvgl_port_start()` creates -- and never from a
 * service, an event subscriber or the caller of `lvgl_port_start()`. LVGL is
 * not thread-safe and that task is the single owner of the widget tree (plan
 * section 5). The face enforces this at run time rather than trusting the
 * comment: `ui_prayer_face_init()` records the handle of the task that built
 * the tree and every update refuses a caller from any other task. */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build the prayer face on a registered display.
 *
 * Sets the screen background to deep navy (#0B101B, opaque, no border),
 * adds the large 12-hour clock label (Montserrat 40, near-white #F8FAFC, top
 * left), the status line below it (Montserrat 20, gold #F5B041) and a flex row
 * along the bottom holding five equal-width card stubs (#1F2C46 fill, 1 px
 * #33456F border, white names), one per prayer in `svc_config_prayer_t`
 * order. The labels start on their placeholders; the update functions below
 * write the real values. Every surface is set LV_OPA_COVER: the theme in use is
 * the light one and paints the screen grey, so a translucent surface would show
 * that grey, not the navy. The init reads the screen's resolved background back
 * out of LVGL and logs it (`lv_obj_get_style_bg_opa` / `_bg_color`) plus the
 * object's identity, so the style is verified at run time, not by eye.
 *
 * Must be called from the LVGL task. Called once, by `lvgl_task`, right after
 * the port is up -- never from `lvgl_port_start()` itself, which runs on the
 * caller's task (core 0) and would create widgets off the owner task.
 *
 * @param disp The display registered by the port (`lv_disp_drv_register()`).
 * @return ESP_OK on success; ESP_ERR_INVALID_ARG when `disp` is NULL;
 *         ESP_ERR_INVALID_STATE when the face was already built or that display
 *         has no screen; ESP_ERR_NO_MEM when the LVGL heap cannot hold a widget
 *         (nothing half-built is left behind).
 */
esp_err_t ui_prayer_face_init(lv_disp_t *disp);

/**
 * @brief Write the wall clock.
 *
 * Formats `epoch_sec` in local time (the POSIX TZ `svc_time` installs) as
 * 12-hour `H:MM:SS AM/PM` and draws it only when the string changed -- the
 * label invalidates on every `lv_label_set_text()` even for identical text, so
 * the face keeps what it has already shown. Must be called from the LVGL task.
 *
 * @param epoch_sec Seconds since the Unix epoch.
 * @return ESP_OK when the clock was updated (or already showed that second);
 *         ESP_ERR_INVALID_STATE when the face is not built or the caller is not
 *         the LVGL task; ESP_FAIL when `localtime_r()` rejects the value or
 *         `strftime()` cannot fit the line.
 */
esp_err_t ui_prayer_face_update_time(uint32_t epoch_sec);

/**
 * @brief Write a prayer-times snapshot onto the face.
 *
 * Phase 2a hook point: validated and refused with ESP_ERR_NOT_SUPPORTED, which
 * is deliberate -- a caller must not believe the cards were drawn. Phase 2b
 * fills them from this same payload (`svc_prayer_engine_service_get_times()`
 * output: the five `*_sec` adhan times, `jamat_sec[]`, and `sunrise_sec` /
 * `sunset_sec` for the Fajr-window rule). Must be called from the LVGL task.
 *
 * @param times Snapshot to draw; not retained by the face.
 * @return ESP_ERR_NOT_SUPPORTED until Phase 2b; ESP_ERR_INVALID_ARG for NULL;
 *         ESP_ERR_INVALID_STATE when the face is not built or the caller is not
 *         the LVGL task.
 */
esp_err_t ui_prayer_face_update_prayers(const svc_prayer_engine_times_t *times);

#ifdef __cplusplus
}
#endif
