#pragma once

#include "esp_err.h"
#include "lvgl.h"
#include "svc_prayer_engine_service.h"
#include "ui_face_mode.h"

/* Prayer face -- ChronoLink V4 OS, rig only (`PDL_UI_BACKEND_LVGL`).
 *
 * App band (layer 6, LVGL_MIGRATION_PLAN.md section 0). The product face of
 * Phase 2: deep-navy panel, 12-hour clock with the Gregorian and Hijri dates
 * beside it, a solar-status line, a next-prayer block (NEXT / prayer name /
 * countdown) on the left of the middle band, temperature / humidity chips and
 * a speaker + night-lamp indicator row on the right of it, and a row of five
 * prayer cards (Fajr, Dhuhr, Asr, Maghrib, Isha). Phase 2c-1 gives the cards
 * two layouts, chosen at boot by `ui_face_mode_load()` and passed to
 * `ui_prayer_face_init()`: UI_FACE_ADHAN (one adhan time per card) and
 * UI_FACE_IQAMAH (jamat time large, adhan small beneath it). Phase 2c-2
 * promotes the adhan time row to Montserrat 16, centres the name + time block
 * in the card, fills the middle band and adds the two status indicators.
 * `lvgl_port.c` feeds all of it; nothing here calls a service.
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
 * #9FB3D1), the next-prayer block on the left of the middle band (NEXT,
 * Montserrat 14 dim at y=96; prayer name, Montserrat 20 white at y=114; bare
 * countdown, Montserrat 40 gold at y=140; all on the `face_next_target()`
 * answer the status machine already uses), the two sensor chips (right-aligned,
 * created HIDDEN), the speaker and night-lamp indicators under them
 * (Montserrat 16 glyph / drawn 12 px dot at y=152, both created HIDDEN) and a
 * flex row along the bottom holding five equal-width cards (#1F2C46 fill, 1 px
 * #33456F border, white name), one per prayer in `svc_config_prayer_t` order.
 *
 * `mode` picks the card layout and the clock the status line runs on:
 *
 *   UI_FACE_ADHAN   one time per card: the adhan (12-hour H:MM AM/PM,
 *                   Montserrat 16, with the Montserrat 14 name above it and the
 *                   pair vertically centred in the card's content box)
 *   UI_FACE_IQAMAH  two rows: the jamat (12-hour H:MM AM/PM, Montserrat 16)
 *                   with the adhan beneath it (12-hour, Montserrat 14, dim)
 *
 * Both layouts print the clock's own 12-hour form and both use the same
 * Montserrat 16 primary time row (Phase 2c-2; ADHAN was 14 before it). The
 * 16 px row is the largest that fits the card's measured content width: over
 * all 1,440 `H:MM AM/PM` strings the widest at Montserrat 16 is 74 px
 * (`"10:00 AM"`; `"10:04 AM"`, `"10:40 AM"`, `"10:44 AM"` tie) against 76 px of
 * content on the narrowest highlighted card (see `FACE_CARD_PAD_H` in the
 * source; `CONFIG_LV_FONT_MONTSERRAT_16=y` in sdkconfig.defaults).
 * A jamat is drawn, and used as a status anchor, only when it is VALID: inside
 * `[adhan, window_end)` (window ends: sunrise after Fajr, the next prayer's
 * adhan, `midnight_sec` after Isha) and, for Fajr, at least
 * `FAJR_JAMAT_MARGIN_SEC` (10 minutes by default) before sunrise -- a Fajr
 * jamat at or after sunrise would lead a Qaza prayer as ada. An unset and an
 * invalid jamat are treated identically: never an anchor, never a countdown
 * target, never rendered -- the card shows the adhan in its primary row instead
 * and one warning per boot per prayer names the rejected times.
 *
 * The mode is chosen at boot and never changed in place: `ui_face_cmd()` only
 * writes the NVS key `lvgl_port_start()` reads, and the next boot builds the
 * other layout. An IQAMAH face whose first usable snapshot has no VALID jamat
 * for any prayer degrades to the ADHAN layout (one warning, and the status
 * machine then runs on the adhan windows it can show): it returns to IQAMAH if
 * a later snapshot carries a valid jamat.
 *
 * The labels start on their placeholders; the update functions below write the
 * real values. Every surface is set LV_OPA_COVER: the theme in use is the light
 * one and paints the screen grey, so a translucent surface would show that
 * grey, not the navy. The init reads the screen's resolved background back out
 * of LVGL and logs it (`lv_obj_get_style_bg_opa` / `_bg_color`) plus the
 * object's identity, so the style is verified at run time, not by eye. It also
 * measures, once and at the end of init, the widest card time against the
 * narrowest highlighted card (`jamat fit:` is the Montserrat 16 primary row,
 * which since 2c-2 is the adhan row too; `adhan fit:` is the Montserrat 14
 * IQAMAH sub-row; `ESP_LOGW` below 2 px) and the free LVGL heap (`lvgl heap:`),
 * the headroom a later face swap has to fit in. Both card time labels are
 * pinned to `pad_all` 0 and `LV_LABEL_LONG_CLIP` -- the label default is
 * `LV_LABEL_LONG_WRAP` (a width constraint would fold a time into a second
 * line inside the card) and `LV_LABEL_LONG_DOT` only dots text that has
 * already overflowed.
 *
 * The middle band (y=88..222) is filled deliberately: the next-prayer block on
 * the left (rows at y=96, 114, 140 from the Montserrat 14 / 20 / 40 real line
 * heights: 16, 22 and 44 px) and, on the right, the temperature / humidity
 * chips at y=96 / 126 with the indicator row under them at y=152 (a Montserrat
 * 16 glyph in an 18 px line, the lamp dot centred at y=155). Every indicator is
 * created HIDDEN and is only shown by `ui_prayer_face_update_indicators()`: a
 * feature that is absent on the board, or whose service has not started, draws
 * NOTHING -- never an "off" state for hardware that is not there. The face
 * reads no service; the next-prayer block starts on the `--` placeholder and
 * the indicators stay hidden until the first update reports a live feature.
 *
 * Must be called from the LVGL task. Called once, by `lvgl_task`, right after
 * the port is up -- never from `lvgl_port_start()` itself, which runs on the
 * caller's task (core 0) and would create widgets off the owner task.
 *
 * @param disp The display registered by the port (`lv_disp_drv_register()`).
 * @param mode The layout for this boot (UI_FACE_ADHAN or UI_FACE_IQAMAH, from
 *             `ui_face_mode_load()`).
 * @return ESP_OK on success; ESP_ERR_INVALID_ARG when `disp` is NULL or `mode`
 *         is not a `ui_face_mode_t` value; ESP_ERR_INVALID_STATE when the face
 *         was already built or that display has no screen; ESP_ERR_NO_MEM when
 *         the LVGL heap cannot hold a widget (nothing half-built is left
 *         behind).
 */
esp_err_t ui_prayer_face_init(lv_disp_t *disp, ui_face_mode_t mode);

/**
 * @brief Write the wall clock, the Gregorian date and the status line.
 *
 * Formats `epoch_sec` in local time (the POSIX TZ `svc_time` installs) as
 * 12-hour `H:MM:SS AM/PM`, the same broken-down value as `%a %d %b %Y` for the
 * Gregorian date, and re-derives the solar-status line, the card highlight and
 * the next-prayer block (name + bare remaining time, the same
 * `face_next_target()` answer the status machine and the cyan card use) from the
 * local time-of-day and the snapshot last given to
 * `ui_prayer_face_update_prayers()`:
 *
 *   inside a window    "Dhuhr \u2022 15m elapsed" (hours once past 60 min;
 *                      through the window's last 30 minutes too)
 *   between windows    "" -- empty: no window is running, so there is no
 *                      current state to report. The label object stays (layout
 *                      is stable) and the countdown to the next prayer is the
 *                      next-prayer block's row and NOTHING else's
 *   zawal band         "Zawal \u2022 no prayer"
 *   no payload yet     "Waiting for prayer times"
 *
 * The status line renders the current state only; the next-prayer block is the
 * sole owner of the next-prayer countdown (Phase 2c-2 -- before it, a gap
 * printed the same number twice). Each label is written only when its text
 * changed -- a label invalidates on
 * every `lv_label_set_text()` even for identical text, so the face keeps what
 * it has already shown: the clock redraws once a second, the status line once a
 * minute, the highlight only when the state moves. Must be called from the
 * LVGL task.
 *
 * Which clock the windows and the countdown are measured from follows the
 * layout: the adhan times in UI_FACE_ADHAN, the jamat times in UI_FACE_IQAMAH
 * (a prayer whose jamat is unset -- `UINT32_MAX` -- or fails the validity rule
 * in `ui_prayer_face_init()` is not a candidate anchor, so it is never active
 * and never a target). The window ends stay the adhan times of the next prayer
 * (sunrise after Fajr, `midnight_sec` after Isha) and the zawal band stays
 * bounded by the Dhuhr adhan in both layouts. The texts are the same in both.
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
 * Draws the five times into the cards -- the adhan alone in UI_FACE_ADHAN; in
 * UI_FACE_IQAMAH the jamat (`jamat_sec[]`, 12-hour, Montserrat 16) over the
 * adhan (dim, Montserrat 14), where a prayer whose jamat is unset or invalid
 * (see `ui_prayer_face_init()`) falls back to the adhan in its primary row with
 * the secondary row hidden and is skipped by the status machine, and a snapshot
 * with no valid jamat at all degrades the layout to ADHAN (see
 * `ui_prayer_face_init()`) -- the Hijri date (`hijri_day`,
 * `hijri_month_name_short` and `hijri_year`, filled by the service from
 * `svc_config_get_hijri_date()`, drawn as `17 Jumada I 1448 AH`; an EMPTY name
 * falls back to the numeric `17/06/1448 AH` and is logged once, and a
 * day/month/year out of range leaves the placeholder rather than a partial
 * date) and re-derives the status line and highlight. The snapshot is copied
 * and kept, not retained by pointer. Fields with the payload's `UINT32_MAX`
 * sentinel, an empty window (`end <= start`) or `valid == false` leave the
 * cards on `--:--` and the status line on its placeholder -- a sentinel is
 * never rendered and never does arithmetic. The Fajr window ends at
 * `sunrise_sec` and the Isha window at `midnight_sec`, the Islamic midnight the
 * engine already computes; the zawal band is `[zawal_start_sec, dhuhr_sec)`.
 * Must be called from the LVGL task.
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

/**
 * @brief Show the speaker (adhan mute) and night-lamp status indicators.
 *
 * Phase 2c-2. Two indicators sit under the sensor chips, right-aligned at
 * y=152: the speaker glyph at Montserrat 16 (`LV_SYMBOL_MUTE` when the adhan
 * is OFF, `LV_SYMBOL_VOLUME_MAX` otherwise; both are in the FontAwesome5
 * subset of the shipped Montserrat data) and, in a fixed slot to its left, a
 * drawn 12 px dot for the night lamp (gold when lit, dim outline when the lamp
 * is configured and dark -- no moon glyph exists in the shipped fonts and no
 * new font is added for one).
 *
 * HIDDEN is the resting state: `have_audio` / `have_lamp` false hides that
 * indicator entirely, so a board with no audio output or no lamp, or a service
 * that has not started, draws NOTHING -- never an "off" state for a feature
 * that is not there. `lvgl_port.c` builds the four arguments on the LVGL task
 * from `svc_config_get()` (`adhan_mode == SVC_CONFIG_ADHAN_OFF`) and
 * `svc_led_get_state()` (`mode != SVC_LED_MODE_OFF`, `commanded_on`), guarded
 * by the board header's I2S DOUT / WS2812B DIN pins; nothing here reads a
 * service. A repeated state invalidates nothing (glyph text compare, cached
 * dot state). Must be called from the LVGL task.
 *
 * @param have_audio   True when the board has an I2S output and the adhan mode
 *                     is known (indicator shown).
 * @param audio_muted  True when the adhan mode is OFF (mute glyph).
 * @param have_lamp    True when the board has a night lamp and `svc_led` reports
 *                     a mode other than OFF (indicator shown).
 * @param lamp_on      True when `svc_led` commands the lamp on.
 * @return ESP_OK when applied; ESP_ERR_INVALID_STATE when the face is not built
 *         or the caller is not the LVGL task.
 */
esp_err_t ui_prayer_face_update_indicators(bool have_audio, bool audio_muted,
                                           bool have_lamp, bool lamp_on);

#ifdef __cplusplus
}
#endif
