#pragma once

#include "esp_err.h"
#include "lvgl.h"
#include "svc_prayer_engine_service.h"
#include "ui_face_mode.h"

/* Prayer face -- the Solar Prayer Panel (ChronoLink V4 OS, rig only,
 * `PDL_UI_BACKEND_LVGL`).
 *
 * App band (layer 6, LVGL_MIGRATION_PLAN.md section 0). The design reference
 * is tools/face1.html ("ChronoLink - Solar Prayer Panel 480x320",
 * 2026-12-20); this face is its LVGL port. The panel is 480 x 320 and the
 * height budget is fixed (tools/face1.html:746, :527):
 *
 *   y =   0.. 22  header 22 px    brand (gold), place name, Zawal pill,
 *                                 sunrise / sunset, Gregorian date
 *   y =  22.. 88  arc 66 px       Fajr -> Isha solar arc, apex at zawal,
 *                                 pale dashed twilight legs, Fajr / sunrise /
 *                                 sunset / Isha ticks, sun dot
 *   y =  88..172  clock 84 px     HH:MM (spec 44 px, Montserrat 40 placeholder)
 *                                 + seconds + AM/PM ON THE SAME BASELINE,
 *                                 Hijri line under the clock (AH in gold),
 *                                 moon phase disc + Moon % / phase / day on
 *                                 the right
 *   y = 172..194  sensor/status   temperature / humidity chips (hidden when
 *                                 absent -- never faked), the status pill
 *                                 (badge + coloured sentence), speaker and
 *                                 night-lamp indicators (hidden when absent)
 *   y = 194..208  detail 14 px    the sub-line that explains the status
 *   y = 214..276  deck            five prayer cards: 54 px start-only, 62 px
 *                                 iqamah; the deck sits 6 px below the detail
 *                                 row and clears the footer top by 12 px
 *   y = 288..320  footer 32 px    Sehri end / Iftar, segment progress bar,
 *                                 "<segment> <pct>%"
 *
 * `lvgl_port.c` feeds all of it; nothing here calls a service. The clock, the
 * date and the time-of-day come from `ui_prayer_face_update_time()`; the
 * prayer snapshot (adhan, jamat, sunrise, sunset, zawal guard, Islamic
 * midnight, sehri end) from `ui_prayer_face_update_prayers()`; the two
 * precomputed Islamic days of the day (and the rig's sighting offset) from
 * `ui_prayer_face_update_hijri()` / `ui_prayer_face_set_hijri_offset()`; the
 * sensor readings from `ui_prayer_face_update_sensors()`; the speaker and
 * night-lamp state from `ui_prayer_face_update_indicators()`; the header's
 * place name from `ui_prayer_face_update_place()`.
 *
 * The Hijri line is the one field the face does NOT read from the prayer
 * snapshot. The Islamic day turns at SUNSET, not at the civil midnight the
 * engine's `hijri_*` fields are computed for, so the port hands over both
 * variants for the current local date -- the Islamic day of the civil date and
 * the one that begins at sunset -- and the face selects between them on the
 * snapshot's `sunset_sec` alone (no conversion, no allocation, no date math on
 * the 5 Hz clock path). The port owns the conversion because it owns the
 * `svc_config` snapshot the offset lives in; the face stays a renderer.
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
 * the tree and every update refuses a caller from any other task.
 *
 * FONTS. The spec sets Roboto / Roboto Mono (Apache 2.0). Until those are
 * converted, the face uses LVGL's Montserrat sizes as placeholders -- see the
 * FACE_FONT_* table at the top of ui_prayer_face.c (each row carries a
 * `TODO: Swap to Roboto` note). Four of the sizes the spec needs are not in
 * the current sdkconfig: the source names CONFIG_LV_FONT_MONTSERRAT_8, _10,
 * _12 and _24 and fails the build with a `#error` naming the missing line,
 * the same way Phase 2a gated _20 and _40.
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build the Solar Prayer Panel on a registered display.
 *
 * Paints the screen #0B101B opaque (no theme grey through it) and builds, in
 * this order, all children of the screen:
 *
 *  - the header strip (y=0, 22 px, gold .22 bottom rule): "ChronoLink" in
 *    gold (Montserrat 8), the place label right after it (Montserrat 8 in
 *    the spec's muted colour, created EMPTY and HIDDEN, fed by
 *    `ui_prayer_face_update_place()` and clipped to its slot), the
 *    "Zawal \u2022 no prayer" pill (magenta, created HIDDEN, shown only while
 *    the zawal guard is open, placed after the brand + place group and clamped
 *    so it never reaches the sunrise label), the sunrise and
 *    sunset lines (`LV_SYMBOL_UP` / `LV_SYMBOL_DOWN` + 12-hour time,
 *    twilight / amber) and the Gregorian date right-aligned;
 *  - the solar arc strip (y=22, 480x66, ONE object drawn by a draw callback):
 *    the baseline at y=52, the Fajr -> Isha arc as a polyline coloured
 *    #EAF2FF -> #FF9E7A -> #F5B041 -> #F72585 -> #EAF2FF, the apex at zawal,
 *    the Fajr -> sunrise and sunset -> Isha legs pale and dashed, the zawal
 *    guard band (translucent magenta with a 1 px magenta outline -- the
 *    spec's diagonal hatch is not expressible with an lv_draw_line dsc), the
 *    band's opening time (`zawal_start_sec`, 12-hour) as a magenta caption
 *    under the band on the tick-caption row -- nudged clear of the tick and
 *    TWILIGHT captions, moving into the header caption as "ZAWAL <t> \u2022
 *    NO PRAYER" when no gap fits -- the four ticks with their captions,
 *    "ZAWAL \u2022 NO PRAYER" at the top
 *    centre, the sun dot (warm in daylight, white and pale in twilight,
 *    hidden outside [Fajr, Isha]) and "NIGHT \u2022 SUN BELOW HORIZON" /
 *    "TWILIGHT";
 *  - the clock block (y=88, 84 px): HH:MM at Montserrat 40 (spec 44),
 *    seconds at Montserrat 20 in gold, AM/PM at Montserrat 14 in muted, all
 *    three placed so their BASELINES coincide (LVGL v8 has no
 *    LV_ALIGN_BASELINE; the offset is derived from each font's base_line),
 *    the Hijri line under the clock at Montserrat 14 with the year and "AH"
 *    in gold, and the moon block on the right: a 50 px moon-phase disc drawn
 *    by a custom LV_EVENT_DRAW_MAIN callback on a plain box -- a filled
 *    #16203A disc with its 1 px rim and the lit #E8F0FF region painted row by
 *    row between the terminator half-ellipse (semi-axis |2k - 1| * r) and
 *    the limb, lit on the right while waxing and on the left while waning
 *    (it replaces an lv_arc ring, which read as a thin sliver at high
 *    illumination) -- with "Moon: <pct>%", the phase name and
 *    "Day <n> of 29";
 *  - the sensor row (y=172, 22 px): the temperature chip (cyan) and the
 *    humidity chip (green), both created HIDDEN and laid out from the left
 *    with `lv_obj_align_to`; on the right a flex group holding the status
 *    pill (a container with the badge label and the coloured status label),
 *    the speaker glyph (Montserrat 16, one fixed slot = the wider of its two
 *    glyphs, HIDDEN) and the night-lamp dot (12 px circle, HIDDEN). The group
 *    is right-aligned and EXACTLY as wide as its visible children -- the pill
 *    plus a 6 px gap and the slot of each indicator that is shown -- set
 *    explicitly, never content-sized: LVGL 8.3 cannot grow a content-sized
 *    flex box pinned to the row's right edge, and the pill's left 23 px were
 *    clipped off the glass as a result (rig, 2026-12-28);
 *  - the detail line (y=194, 14 px, Montserrat 10 slate);
 *  - the deck (top y=214, 458 px wide, `LV_FLEX_FLOW_ROW`, gap 5): five
 *    equal-width cards, each with a name label (Montserrat 8), a primary
 *    label and a secondary label. Start-only (54 px): name, the adhan as
 *    12-hour H:MM at Montserrat 24 (spec 24; no meridiem -- the spec's cards
 *    show H:MM) and a state word (now / next / done / later) at Montserrat
 *    8. Iqamah (62 px): name, the jamat as H:MM at Montserrat 16 in cyan (or
 *    "--" in slate when that jamat is unset or invalid) and "start H:MM" at
 *    Montserrat 14 in muted;
 *  - the footer (y=288, 32 px, #090D17, 1 px #26355A top rule):
 *    "Sehri end <t>  <bullet>  Iftar <t>" left (cyan / amber), the
 *    "<segment> <pct>%" label right, and an lv_bar 458x4 progress bar for the
 *    running segment.
 *
 * `mode` picks the deck and the card geometry for this boot:
 *
 *   UI_FACE_ADHAN   start-only deck (54 px): the adhan in the big row
 *   UI_FACE_IQAMAH  two-row deck (62 px): jamat over "start <adhan>"
 *
 * An IQAMAH boot whose first usable snapshot carries no VALID jamat for any
 * prayer degrades to the start-only deck with one warning
 * (`face_layout_choose()`, the Phase 2c-1 rule); it returns to IQAMAH when a
 * later snapshot carries a valid jamat. An ADHAN boot stays start-only even
 * when jamat times are configured -- `ui_face_mode.h` makes the deck a
 * boot-time choice (`ui_face_cmd()`), and auto-upgrading would leave
 * UI_FACE_ADHAN unreachable. A jamat is drawn and used only when it is
 * VALID: inside [adhan, window end) and, for Fajr, at least
 * `FAJR_JAMAT_MARGIN_SEC` before sunrise (see ui_prayer_face.c).
 *
 * Labels start on their placeholders ("--:--", "Waiting for prayer times",
 * "--- --- ---- AH"); the update functions write the real values. Each label
 * is only written when its text changed (lv_label_set_text() invalidates even
 * for identical text), so the 200 ms clock poll redraws once a second.
 *
 * Must be called from the LVGL task. Called once, by `lvgl_task`, right after
 * the port is up.
 *
 * @param disp The display registered by the port (`lv_disp_drv_register()`).
 * @param mode The deck for this boot (UI_FACE_ADHAN or UI_FACE_IQAMAH, from
 *             `ui_face_mode_load()`).
 * @return ESP_OK on success; ESP_ERR_INVALID_ARG when `disp` is NULL or `mode`
 *         is not a `ui_face_mode_t` value; ESP_ERR_INVALID_STATE when the face
 *         was already built or that display has no screen; ESP_ERR_NO_MEM when
 *         the LVGL heap cannot hold a widget (nothing half-built is left
 *         behind).
 */
esp_err_t ui_prayer_face_init(lv_disp_t *disp, ui_face_mode_t mode);

/**
 * @brief Write the wall clock, the Gregorian date and everything time-derived.
 *
 * Formats `epoch_sec` in local time (the POSIX TZ `svc_time` installs) into
 * the three clock labels -- HH:MM without a leading zero (`%I:%M`, "9:05"),
 * SS (`%S`, "05") and the meridiem (`%p`, "AM"/"PM"). Their geometry is FIXED
 * at init (`ui_prayer_face_init()`): three slots, each as wide as the widest
 * string it can hold, left-aligned inside them, with the seconds and the
 * meridiem on the HH:MM baseline:
 *
 *   baseline_y = hm_top + (line_height - base_line)   of the HH:MM font
 *   ss_top     = baseline_y - (line_height - base_line) of the seconds font
 *   ap_top     = baseline_y - (line_height - base_line) of the meridiem font
 *
 * (Montserrat 40: 44 - 8 = 36; 20: 22 - 4 = 18 -> +18; 14: 16 - 3 = 13 ->
 * +23. LVGL v8 has no LV_ALIGN_BASELINE, which the spec's C hand-off names;
 * this is the same lock computed from the font tables.) This call therefore
 * writes TEXT ONLY and never moves a label: the seconds and the meridiem hold
 * one x for the whole boot, so "9:05" turning into "10:05" cannot nudge them.
 *
 * It also writes the Gregorian date (`%a %d %b %Y`, the header's right-hand
 * slot), re-derives the status pill, its badge, the sub-line, the card states
 * and highlights, the footer progress bar and the sun dot on the arc from the
 * local time-of-day and the snapshot last given to
 * `ui_prayer_face_update_prayers()`, refreshes the moon block when the local
 * date changed, and swaps the Hijri line to its after-sunset variant at the
 * snapshot's astronomical `sunset_sec` (see `ui_prayer_face_update_hijri()`).
 *
 * The status rule is the spec's (tools/face1.html:1061-1065, :1221-1244); the
 * state word lives only in the badge, so the sentence beside it drops the
 * duplicated word (a deliberate deviation from the spec's "Next %s in %s",
 * "%s iqamah in %s" and "<dur> elapsed" -- see the deviation list in
 * ui_prayer_face.c, item 11):
 *
 *   zawal guard open     badge ZAWAL,   "No prayer for <dur>"
 *   iqamah pending       badge IQAMAH,  "<P> in <HH:MM:SS>"
 *   window open, more    badge ELAPSED, "<P> \u2022 <dur>" (under 60 s:
 *   than LEAD left                       "<P> \u2022 just started")
 *   otherwise            badge NEXT,    "<P> in <HH:MM:SS>" ("<P> Now"
 *                                        at 60 s or less, display only)
 *
 * with LEAD = FACE_STATUS_LEAD_SEC (1800 s, the spec's default). The windows
 * are the adhan windows: [fajr, sunrise), [dhuhr, asr), [asr, maghrib),
 * [maghrib, isha), [isha, midnight_sec), plus the three gaps (late night,
 * morning, after midnight). The zawal guard is [zawal_start_sec, dhuhr_sec),
 * the engine's own band. A gap always counts down; a window counts up until
 * its last LEAD seconds and then counts down. Before a usable snapshot and
 * clock the status is "Waiting for prayer times" with badge "--".
 *
 * @param epoch_sec Seconds since the Unix epoch.
 * @return ESP_OK when the call was applied; ESP_ERR_INVALID_STATE when the face
 *         is not built or the caller is not the LVGL task; ESP_FAIL when
 *         `localtime_r()` rejects the value or `strftime()` cannot fit one of
 *         the clock parts.
 */
esp_err_t ui_prayer_face_update_time(uint32_t epoch_sec);

/**
 * @brief Write a prayer-times snapshot onto the face.
 *
 * Draws the snapshot's own fields, nothing re-derived:
 *
 *  - the five adhan times into the cards (start-only: the big row; iqamah:
 *    the "start H:MM" row) and the header's sunrise / sunset lines
 *    (`sunrise_sec`, `sunset_sec`, 12-hour);
 *  - the jamat (`jamat_sec[]`) into the iqamah card's primary row where it is
 *    VALID (see `ui_prayer_face_init()`); an unset (`UINT32_MAX`) or invalid
 *    jamat is drawn as "--" and is never an anchor or a countdown target;
 *  - the footer's "Sehri end <fajr_sec>" (or "--:--" when `fajr_sec` is
 *    unset) -- the Fajr card's own minute, NOT the snapshot's `sehri_end_sec`
 *    floor, so the glass shows one Fajr time (deviation 12 in
 *    ui_prayer_face.c; docs/prayer-times-model.md §2.2; the API and the
 *    generated timetable keep the floor) -- and "Iftar <sunset_sec>" -- the
 *    ASTRONOMICAL sunset, which is the religious boundary (maghrib_sec carries
 *    the mosque's adhan offset and is never the iftar reference);
 *  - the arc's span (Fajr -> Isha), apex (zawal), zawal guard band and the
 *    band's opening time caption (`zawal_start_sec`);
 *  - the deck layout (start-only or iqamah, see `ui_prayer_face_init()`) and
 *    the status / card states via the same derivation as
 *    `ui_prayer_face_update_time()`.
 *
 * The snapshot is copied and kept, not retained by pointer. Fields with the
 * payload's `UINT32_MAX` sentinel, an empty window (`end <= start`) or
 * `valid == false` keep the face on its placeholders -- a sentinel is never
 * rendered and never does arithmetic. Must be called from the LVGL task.
 *
 * The snapshot's `hijri_year/month/day` and month names are NOT drawn: the
 * Hijri line comes from `ui_prayer_face_update_hijri()`, which carries both
 * the civil-day and the after-sunset Islamic day. They are kept and used for
 * one thing -- a consistency check: at offset 0 the snapshot's Hijri fields and
 * the port's first variant are the same conversion of the same local date, so
 * a disagreement means the two sides hold different dates (a stale snapshot, a
 * date that moved); it is logged once and the pushed variant stays on the
 * glass. `sunset_sec` is also the boundary the face rolls the Hijri line on.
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
 * "--" that could be read as a measurement. The spec's rule is the same
 * (tools/face1.html:588, :1301-1305: "absent sensors remove their chip rather
 * than faking a value"). A visible chip reads `TEMP 22.4\u00B0C` (cyan) or
 * `HUM 48%` (green), Montserrat 10; when only one chip is visible it sits at
 * the left edge of the sensor row, when both are visible the humidity chip
 * follows the temperature chip with a 6 px gap.
 *
 * Must be called from the LVGL task.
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
 * The Solar Prayer Panel has no dedicated slot for the two indicators the
 * Phase 2c-2 face carried, so they are drawn at the right end of the sensor
 * row, after the status pill, in the spec's own colours: the speaker glyph at
 * Montserrat 16 (`LV_SYMBOL_MUTE` when the adhan is OFF, `LV_SYMBOL_VOLUME_MAX`
 * otherwise; both are in the FontAwesome5 subset of the shipped Montserrat
 * data) and a drawn 12 px dot for the night lamp (gold when lit, a dim
 * outline when the lamp is configured and dark -- no moon glyph is in the
 * shipped fonts and no new font is added for one).
 *
 * HIDDEN is the resting state: `have_audio` / `have_lamp` false hides that
 * indicator entirely, so a board with no audio output or no lamp, or a service
 * that has not started, draws NOTHING -- never an "off" state for a feature
 * that is not there. `lvgl_port.c` builds the four arguments on the LVGL task
 * from `svc_config_get()` (`adhan_mode == SVC_CONFIG_ADHAN_OFF`) and
 * `svc_led_get_state()` (`mode != SVC_LED_MODE_OFF`, `commanded_on`), guarded
 * by the board header's I2S DOUT / WS2812B DIN pins; nothing here reads a
 * service. A repeated state invalidates nothing (glyph text compare, cached
 * dot state). Every show/hide also re-sizes the right-hand group to its new
 * visible children (face_sens_group_size() in the source), so the pill's left
 * edge can never fall outside the group's clip box and the speaker and the
 * lamp dot keep one slot whatever the pill prints. Must be called from the
 * LVGL task.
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

/**
 * @brief Write the header's place name.
 *
 * The spec's header is "ChronoLink <place>". The place is the installation's
 * location as svc_config holds it; `lvgl_port.c` passes `cfg.location_name`
 * from `svc_config_get()` on the LVGL task, so nothing here reads a service.
 *
 * The string is rendered VERBATIM: no trimming, no case folding, no city-only
 * split. The spec's `.pLoc = place.name.split(',')[0]` and the header CSS
 * `text-transform:uppercase` are NOT reproduced -- a view does not edit the
 * string it was handed (and the brand already renders in its own case). With
 * the preset field "Horsham, UK" the header shows "ChronoLink Horsham, UK" in
 * the spec's muted colour (#93A6C4) at Montserrat 8.
 *
 * The label sits 7 px after the brand and is clipped (LV_LABEL_LONG_CLIP) to
 * its slot: from the brand's right edge to 7 px before the measured sunrise
 * label -- ~184 px with the shipped fonts (brand 47, date 88, sun 55 + 55,
 * gaps 8 / 7 / 7, pad 11 -> sun_up_x = 256, place_x = 65; the exact
 * lv_txt_get_size() figures are logged at init as `place=<w>/<slot>`). The
 * sunrise / sunset lines and the Gregorian date are right-aligned and do not
 * move. The Zawal pill follows the brand + place group and is clamped to the
 * slot's end.
 *
 * NULL or "" hides the label (no location configured -> nothing is drawn,
 * never a blank or "--"); a non-empty name shows it. The call is a no-op when
 * the text and width already match, so a 10 s poll does not repaint. A name
 * wider than the slot is clipped by the label, not cut from the buffer
 * (`SVC_CONFIG_NAME_MAX` bytes, the field's own capacity).
 *
 * Must be called from the LVGL task.
 *
 * @param place The location name (`svc_config_t::location_name`), or NULL /
 *              "" when none is configured.
 * @return ESP_OK when applied; ESP_ERR_INVALID_STATE when the face is not
 *         built or the caller is not the LVGL task.
 */
esp_err_t ui_prayer_face_update_place(const char *place);

/**
 * @brief One precomputed Islamic day for the Hijri line.
 *
 * Built by `lvgl_port.c` with `svc_config_get_hijri_date()`; the face renders
 * it and never converts a date. The rig's sighting offset
 * (`svc_config_t::hijri_offset_days`, -3..+3) is applied inside that
 * conversion, once, on the JDN side (`hijri_calendar.c:152`, `jd +=
 * offset_days`), so it is already in `day` here and must not be re-applied by
 * anyone downstream.
 *
 * `month_short` / `month_full` are the service's own 16-byte fields: the short
 * form is drawn when it fits the field whole ("Jumada II", "Dhul Hijjah"), the
 * full form when the short one is empty, and the numeric date when both are.
 */
typedef struct {
    bool     valid;            /* false (or a field out of range) -> placeholder */
    uint16_t year;             /* 1448 */
    uint8_t  month;            /* 1..12 */
    uint8_t  day;              /* 1..30 */
    char     month_short[16];  /* "Dhul Hijjah" */
    char     month_full[16];   /* "Jumaada al-Thaani" -- used when short is "" */
} ui_prayer_face_hijri_t;

/**
 * @brief Write the two precomputed Islamic days of the local date.
 *
 * The Hijri line rolls at SUNSET, not at the civil midnight the prayer
 * snapshot's `hijri_*` fields are computed for: the Islamic day begins at
 * ghurub. `lvgl_port.c` therefore hands over BOTH days for the current local
 * date, converted with `svc_config_get_hijri_date()` on the rig's current
 * `hijri_offset_days` and `hijri_calc_method`:
 *
 *   @p today         the Islamic day of the civil date (before sunset)
 *   @p after_sunset  the Islamic day that begins at sunset (the civil date
 *                    + 1, through the same conversion)
 *
 * The strings are rendered and cached here, once per push. From then on the
 * face selects the variant: `today` while the local time-of-day is below the
 * snapshot's astronomical `sunset_sec`, `after_sunset` from that second on
 * (see `ui_prayer_face_update_prayers()` for the boundary). The swap at sunset
 * is a pointer compare and one `lv_label_set_text()` of a cached string -- no
 * conversion, no formatting pass, no allocation -- and it is driven by the
 * 5 Hz clock poll, so it lands within one poll of the boundary.
 *
 * `sunset_sec` is the ASTRONOMICAL sunset, the same instant the footer's Iftar
 * shows and the same one the Islamic day turns at; the mosque's maghrib
 * (adhan offset) is not the boundary. With no usable `sunset_sec` in the
 * snapshot the face cannot know the boundary and rolls on the civil date
 * instead: the pair pushed for a date it has since left is already past its own
 * sunset, so the label still turns exactly once a day (logged once).
 *
 * The moon block (disc, illumination, "Day n of 29") is astronomical and does
 * NOT follow these variants: it is keyed to the local date in
 * `ui_prayer_face_update_time()` and stays independent of the sighting offset.
 *
 * Each variant is rendered as "<day> <month> <year> AH" with the year and "AH"
 * in gold; an empty month name falls back to the numeric "19/6/1448 AH" and is
 * logged once; a variant that is `false` or out of range renders the
 * placeholder "--- --- ---- AH" rather than a partial date. An invalid
 * (@p today or @p after_sunset false) call is how the port shows "no trusted
 * date" (an untrusted RTC) -- the label goes back to the placeholder instead of
 * keeping a stale date.
 *
 * Must be called from the LVGL task. `lvgl_port.c` calls it on the existing
 * 10 s `svc_config_get()` poll, and only when the local date, the offset or
 * the method moved.
 *
 * @param today        The Islamic day of the civil date (not NULL).
 * @param after_sunset The Islamic day beginning at sunset (not NULL).
 * @return ESP_OK when applied; ESP_ERR_INVALID_ARG for a NULL pointer;
 *         ESP_ERR_INVALID_STATE when the face is not built or the caller is not
 *         the LVGL task.
 */
esp_err_t ui_prayer_face_update_hijri(const ui_prayer_face_hijri_t *today,
                                      const ui_prayer_face_hijri_t *after_sunset);

/**
 * @brief Record the rig's Hijri sighting offset (display only).
 *
 * The offset is already baked into the two variants
 * `ui_prayer_face_update_hijri()` receives, so the face never applies it to a
 * date. It is held for one purpose: the consistency check between the prayer
 * snapshot's own `hijri_*` fields and the first variant. At offset 0 both sides
 * convert the same local date the same way, so a disagreement is a real one (a
 * stale snapshot or a date that moved) and is logged once; at a non-zero offset
 * they can disagree legitimately while a `svc_config` edit has not yet reached
 * the prayer service, so the check is skipped.
 *
 * `lvgl_port.c` calls this on every 10 s `svc_config_get()` poll with
 * `cfg.hijri_offset_days`; an unchanged value is a no-op (no redraw, no log).
 * Values outside -3..+3 (the range `svc_config_set_hijri_offset()` enforces)
 * are clamped here and logged once.
 *
 * Must be called from the LVGL task.
 *
 * @param offset_days The offset in days (`svc_config_t::hijri_offset_days`).
 * @return ESP_OK when applied; ESP_ERR_INVALID_STATE when the face is not built
 *         or the caller is not the LVGL task.
 */
esp_err_t ui_prayer_face_set_hijri_offset(int8_t offset_days);

#ifdef __cplusplus
}
#endif

