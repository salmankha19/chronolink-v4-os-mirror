#pragma once

#include "esp_err.h"
#include "lvgl.h"
#include "svc_prayer_engine_service.h"

/* Prayer face -- ChronoLink V4 OS, rig only (`PDL_UI_BACKEND_LVGL`).
 *
 * App band (layer 6, LVGL_MIGRATION_PLAN.md section 0). The product face of
 * Phase 2: deep-navy panel, 12-hour clock with the Gregorian and Hijri dates
 * beside it, a solar-status line, temperature / humidity chips, and a row of
 * five prayer cards (Fajr, Dhuhr, Asr, Maghrib, Isha) carrying their adhan
 * times. `lvgl_port.c` feeds all of it; nothing here calls a service.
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
 * the tree and every update refuses a caller from any other task, so an
 * event-bus subscriber on core 0 cannot write into the tree: it only enqueues
 * a signal, and the LVGL task calls these from core 1. */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build the prayer face on a registered display.
 *
 * Sets the screen background to deep navy (#0B101B, opaque, no border),
 * adds the large 12-hour clock label (Montserrat 40, near-white #F8FAFC, top
 * left), the status line below it (Montserrat 20, gold #F5B041), the Gregorian
 * and Hijri dates right-aligned in the header (Montserrat 20, near-white over
 * #9FB3D1), the two sensor chips (right-aligned, created HIDDEN) and a flex row
 * along the bottom holding five equal-width cards (#1F2C46 fill, 1 px #33456F
 * border, white name over white adhan time), one per prayer in
 * `svc_config_prayer_t` order. The labels start on their placeholders; the
 * update functions below write the real values. Every surface is set
 * LV_OPA_COVER: the theme in use is the light one and paints the screen grey,
 * so a translucent surface would show that grey, not the navy. The init reads
 * the screen's resolved background back out of LVGL and logs it
 * (`lv_obj_get_style_bg_opa` / `_bg_color`) plus the object's identity, so the
 * style is verified at run time, not by eye.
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
 * @brief Write the wall clock, the Gregorian date and the status line.
 *
 * Formats `epoch_sec` in local time (the POSIX TZ `svc_time` installs) as
 * 12-hour `H:MM:SS AM/PM`, the same broken-down value as `%a %d %b %Y` for the
 * Gregorian date, and re-derives the solar-status line and the card highlight
 * from the local time-of-day and the snapshot last given to
 * `ui_prayer_face_update_prayers()`:
 *
 *   inside a window    "Dhuhr \u2022 15m elapsed" (hours once past 60 min)
 *   last 30 min of it  "Next Asr in 25m"
 *   between windows    "Next Asr in 25m" / "Next Asr in 2h 05m"
 *   zawal band         "Zawal \u2022 no prayer"
 *   no payload yet     "Waiting for prayer times"
 *
 * Each label is written only when its text changed -- a label invalidates on
 * every `lv_label_set_text()` even for identical text, so the face keeps what
 * it has already shown: the clock redraws once a second, the status line once a
 * minute, the highlight only when the state moves. Must be called from the
 * LVGL task.
 *
 * @param epoch_sec Seconds since the Unix epoch.
 * @return ESP_OK when the call was applied; ESP_ERR_INVALID_STATE when the face
 *         is not built or the caller is not the LVGL task; ESP_FAIL when
 *         `localtime_r()` rejects the value or `strftime()` cannot fit the
 *         clock line.
 */
esp_err_t ui_prayer_face_update_time(uint32_t epoch_sec);

/**
 * @brief Write a prayer-times snapshot onto the face.
 *
 * Draws the five adhan times (`fajr_sec` ... `isha_sec`) into the cards, the
 * Hijri date (`hijri_day/month/year`, filled by the service from
 * `svc_config_get_hijri_date()`) and re-derives the status line and highlight.
 * The snapshot is copied and kept, not retained by pointer. Fields with the
 * payload's `UINT32_MAX` sentinel, an empty window (`end <= start`) or
 * `valid == false` leave the cards on `--:--` and the status line on its
 * placeholder -- a sentinel is never rendered and never does arithmetic. The
 * Fajr window ends at `sunrise_sec` and the Isha window at `midnight_sec`, the
 * Islamic midnight the engine already computes; the zawal band is
 * `[zawal_start_sec, dhuhr_sec)`. Must be called from the LVGL task.
 *
 * @param times Snapshot to draw (from `svc_prayer_engine_service_get_times()`).
 * @return ESP_OK when the snapshot was applied; ESP_ERR_INVALID_ARG for NULL;
 *         ESP_ERR_INVALID_STATE when the face is not built or the caller is not
 *         the LVGL task.
 */
esp_err_t ui_prayer_face_update_prayers(const svc_prayer_engine_times_t *times);

/**
 * @brief Show or hide the temperature and humidity chips.
 *
 * A chip is drawn only for a reading that is present and inside the range the
 * part can produce (temperature -40..85 C, the BME280's; humidity 0..100 %RH);
 * NaN fails the range test too. Anything else -- sensor absent, not compiled
 * in, unconfigured, or a failed read, all of which reach here as `false` from
 * HIL `sensor_get_*()` -- HIDES the chip, so the panel never shows a "0.0" or a
 * "--" that could be read as a measurement. Must be called from the LVGL task.
 *
 * @param have_temp_c   True when `temp_c` is a real reading.
 * @param temp_c        Temperature in degrees Celsius (ignored when absent).
 * @param have_humidity True when `humidity_pct` is a real reading.
 * @param humidity_pct  Relative humidity in percent (ignored when absent).
 * @return ESP_OK when applied; ESP_ERR_INVALID_STATE when the face is not built
 *         or the caller is not the LVGL task.
 */
esp_err_t ui_prayer_face_update_sensors(bool have_temp_c, float temp_c,
                                        bool have_humidity, float humidity_pct);

#ifdef __cplusplus
}
#endif
