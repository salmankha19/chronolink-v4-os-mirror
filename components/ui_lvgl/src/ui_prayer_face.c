/* --------------------------------------------------------------------------
 * ui_prayer_face.c -- the product prayer face (LVGL v8). Rig only.
 *
 * LVGL_MIGRATION_PLAN.md P2: the panel is the product screen -- deep navy
 * background, a large 12-hour clock with the Gregorian and Hijri dates beside
 * it, a solar-status line, a next-prayer block (NEXT / prayer name /
 * countdown) on the left of the middle band, temperature / humidity chips and
 * a speaker + night-lamp indicator row on the right of it, and a row of five
 * prayer cards. Phase 2c-1 gives the cards two layouts, chosen at boot by
 * ui_face_mode_load() (ui_face_mode.h) and passed to ui_prayer_face_init():
 * UI_FACE_ADHAN (one adhan time per card) and UI_FACE_IQAMAH (the jamat time
 * large with the adhan beneath it); the status machine runs on the matching
 * anchors. Phase 2c-2 promotes the adhan time row to Montserrat 16 and centres
 * the name + time block in the card, fills the middle band (the next-prayer
 * block, the indicator row) and adds the two status indicators.
 *
 * Where the data comes from: nothing in this file calls a service. lvgl_port.c
 * reads svc_time (the clock, 200 ms poll), drains the prayer-times signal queue
 * and reads the snapshot behind that signal into
 * ui_prayer_face_update_prayers(), reads the HIL sensors into
 * ui_prayer_face_update_sensors(), and reads the adhan mute state (svc_config)
 * and the night-lamp state (svc_led) into ui_prayer_face_update_indicators().
 * Every function below is a write-through of what those pass in.
 *
 * The whole body sits under the same board guard lvgl_port.c uses, so on V4
 * this file is an empty translation unit and nothing here is linked: the V4
 * image does not move.
 *
 * Threading: everything in here runs on lvgl_task, the single owner of the
 * widget tree (plan section 5). LVGL is not thread-safe, so the event-bus
 * subscription -- whose fan-out runs on core 0 -- only ENQUEUES a signal on a
 * FreeRTOS queue; the task on core 1 drains it and does every lv_* call. The
 * init records the handle of the task that built the face and every update
 * refuses any other caller instead of corrupting the tree.
 * -------------------------------------------------------------------------- */

#include "pdl_pins.h"

#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)

#include "ui_prayer_face.h"
#include "ui_face_mode.h"  /* ui_face_mode_t: the layout this boot asked for */
#include "svc_config.h"   /* SVC_CONFIG_PRAYER_*: the card order */

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "ui_prayer";

/* --- Palette and geometry ------------------------------------------------- */

/* Colours are the face's own (display_faces carries the legacy face's palette
 * the same way); nothing here is configuration. Every surface is painted
 * LV_OPA_COVER on purpose: the theme in use is the light one
 * (CONFIG_LV_THEME_DEFAULT_DARK is not set) and its screen style is a light
 * grey at LV_OPA_COVER (lv_theme_default.c:251-256, styles->scr), so a surface
 * left transparent or translucent shows that grey through, not the navy. */
#define FACE_COLOR_BG         0x0B101Bu   /* deep navy, #0B101B */
#define FACE_COLOR_CLOCK      0xF8FAFCu   /* the clock line, near-white */
#define FACE_COLOR_TEXT       0xFFFFFFu   /* card names (and Phase 2b's times) */
#define FACE_COLOR_ACCENT     0xF5B041u   /* gold, #F5B041 -- the status line */
#define FACE_COLOR_CARD_BG    0x1F2C46u   /* card fill, a shade above the navy */
#define FACE_COLOR_CARD_EDGE  0x33456Fu   /* the 1 px card border */
#define FACE_COLOR_NEXT       0x38BDF8u   /* cyan -- the next prayer's card */
#define FACE_COLOR_DIM        0x9FB3D1u   /* the Hijri line, a shade off the clock */

/* Landscape 480x320: clock, status and the date block in the header, cards
 * along the bottom. Every one is an offset from its anchor, so a different
 * resolved frame still lays out sensibly instead of clipping at a hard-coded
 * size. The dates are right-aligned in the header rather than under the clock
 * (P2b): the status line occupies y=66 on the left, and the right half of the
 * header is empty beside the 40 px clock. The Hijri line sits under the
 * Gregorian one. The middle band between the status line (ends at y=88) and the
 * card row (top edge y=222) is split into two columns that start on one line:
 * left the next-prayer block (NEXT / name / countdown), right the sensor chips
 * (HIDDEN until a reading exists) with the speaker and night-lamp indicators
 * under them (HIDDEN until their feature reports in). */
#define FACE_PAD_X             20
#define FACE_CLOCK_Y           14
#define FACE_DATE_Y            14          /* Gregorian, top right */
#define FACE_HIJRI_Y           42          /* Hijri, under it */
#define FACE_STATUS_Y          66
#define FACE_CHIP_TEMP_Y       96
#define FACE_CHIP_HUM_Y       126
/* The indicator row sits under the chips: Montserrat 16 (line box 18 px) for
 * the speaker glyph, so 152 + 18 = 170 and 52 px of air before the card row
 * (top edge 320 - 84 - 14 = 222). The lamp dot is centred in that line box:
 * 152 + (18 - 12) / 2 = 155. */
#define FACE_IND_Y            152
#define FACE_IND_LAMP_D        12          /* the drawn night-lamp dot, px */
#define FACE_IND_SPEAKER_SLOT  18          /* widest glyph at Montserrat 16 */
#define FACE_IND_GAP            8          /* gap between the dot and glyph */
/* Middle band, left: the next-prayer block. Rows are stacked from the same
 * top y as the sensor chips (96) so the middle band has two columns that start
 * on one line, each row placed with the real font line heights
 * (lv_font_montserrat_14 = 16, _20 = 22, _40 = 44; the .line_height fields of
 * lv_font_montserrat_14/20/40.c):
 *   "NEXT"      M14  16 px line  96..112
 *   name        M20  22 px line 114..136  (2 px below the title)
 *   countdown   M40  44 px line 140..184  (4 px below the name)
 * 184 leaves 38 px above the card row's top edge at 222. Widths measured from
 * the shipped font data (adv_w, the arithmetic lv_txt_get_size() performs):
 * the widest countdown "10h 05m" is 172 px and the widest prayer name
 * "Maghrib" 87 px, both starting at x=20 -> the block ends at most at x=192;
 * the sensor chips are right-aligned against x=460 and the widest
 * ("-12.3 C" with the degree sign, 82 px) starts at x=378, so the two columns
 * cannot touch. */
#define FACE_NEXT_TITLE_Y      96
#define FACE_NEXT_NAME_Y      114
#define FACE_NEXT_COUNT_Y     140
#define FACE_CARD_ROW_H        84
#define FACE_CARD_ROW_BOTTOM   14
#define FACE_CARD_GAP           4          /* column gap between the cards */
#define FACE_CARD_PAD_H         2          /* horizontal pad inside a card */
#define FACE_CARD_PAD_V         6          /* vertical pad inside a card */
#define FACE_CARD_NAME_Y_IQAMAH 2          /* the name label, IQAMAH layout */
#define FACE_CARD_ROW_GAP       4          /* gap between the two ADHAN rows */

/* ADHAN layout rows (Phase 2c-2): the name (Montserrat 14, line box 16 px) and
 * the adhan time (Montserrat 16, line box 18 px -- the same size the jamat row
 * uses, and the largest the card can hold: 74 px worst case vs 76 px on the
 * narrowest highlighted card) are ONE block, vertically centred in the card's
 * content box. The rows are DERIVED at init from the real font line heights
 * (lv_font_get_line_height(), i.e. .line_height in lv_font_montserrat_14.c /
 * _16.c) and the resting card geometry, not literals: content height 84 - 2*6
 * (pad) - 2*1 (border) = 70 px, block = 16 + 4 (FACE_CARD_ROW_GAP) + 18 = 38,
 * top = (70 - 38) / 2 = 16, time = 16 + 16 + 4 = 36. That replaces the old
 * hard-coded rows (name 2, time 22 at 14 px), which left 2 px above the block
 * and 32 px below it. A highlighted card's 2 px border takes 1 px off each side
 * of the content box (68 px): 16 px above, 14 px below -- visually centred.
 * IQAMAH keeps its own rows (name 2, jamat 20, adhan 45), untouched. */
static lv_coord_t s_adhan_name_y = 0;
static lv_coord_t s_adhan_time_y = 0;

/* IQAMAH layout rows: the jamat at Montserrat 16 (line box 18 px) and the
 * adhan beneath it at Montserrat 14 (line box 16 px). The card's inner height
 * is 84 - 2*6 (pad) - 2*1 (border) = 70 px, so 45 + 16 = 61 fits with room; the
 * name label's box ends at about y=18 and the jamat's digit tops start inside
 * its own line box, so the two rows read as separate lines.
 *
 * Why the horizontal numbers are what they are (measured, not guessed). Both
 * layouts print 12-hour times; over all 1,440 "H:MM AM/PM" strings, measured
 * in the shipped font data with the per-glyph arithmetic
 * lv_font_get_glyph_dsc_fmt_txt() + lv_txt_get_width() do ((adv_w + kern + 8)
 * >> 4, summed), the widest is 74 px at Montserrat 16 ("10:00 AM", "10:04 AM",
 * "10:40 AM", "10:44 AM" tie), 82 px at 18, 91 px at 20 and 63 px at 14
 * ("10:48 AM"; "10:00 AM" is 62 px there). The
 * flex row's real card widths (lv_flex.c: grow_unit = grow_max / grow_sum,
 * remainder to the last card) with the original pad 6 / gap 8 were
 * 81,81,82,82,82 px, so the content width (lv_obj_get_content_width: width -
 * pad_left - pad_right - 2*border, and the highlighted card's border is 2 px)
 * was 67/68 px, 65/66 highlighted: only Montserrat 14 fitted, nothing >= 16.
 * Padding 2 and gap 4 give cards of 84,85,85,85,85 px -> content 78/79 px at
 * rest and 76/77 px highlighted: Montserrat 16 (74 px worst case) fits with
 * the required 2 px margin even on the narrowest (Fajr) card, and Montserrat
 * 18 (82 px) still does not. That is why sdkconfig.defaults sets
 * CONFIG_LV_FONT_MONTSERRAT_16=y: it is the largest size the card can hold. */
#define FACE_CARD_JAMAT_Y      20          /* IQAMAH layout: jamat time row */
#define FACE_CARD_ADHAN_Y      45          /* IQAMAH layout: adhan time row */

/* Longest dynamic strings, each asserted against its format below. The source
 * stays pure ASCII: the two non-ASCII glyphs the face needs (U+2022 the bullet
 * separator, U+00B0 the degree sign) are written as universal character names
 * in the string literals, and both are inside the cmap ranges LVGL's shipped
 * Montserrat subsets were generated with (-r 0x20-0x7F,0xB0,0x2022, see the
 * Opts line of lv_font_montserrat_14/16/20/40.c). U+00B7 -- the "middle dot" a
 * status line like "Dhuhr <dot> 15m elapsed" would normally use -- is NOT in
 * that range and would render as a missing glyph, which is why the bullet is
 * used instead. The speaker indicator's LV_SYMBOL_MUTE / LV_SYMBOL_VOLUME_MAX
 * (U+F026 / U+F028) come from the FontAwesome5 subset the same Opts line
 * selects (-r 61441,...,61478,61479,61480,...) and are present in all four
 * sizes; the night-lamp indicator is a drawn circle because NO moon glyph is
 * in that subset. */
#define FACE_STATUS_TEXT_MAX   48          /* "Maghrib <dot> 1h 59m elapsed" */
#define FACE_DATE_TEXT_MAX     24          /* "17 Dhul Hijjah 1448 AH" + slack */
#define FACE_TIME_TEXT_MAX     16          /* "12:59 PM", "10h 05m", "-0.4 C" */
#define FACE_CLOCK_TEXT_MAX    16          /* "12:59:59 PM" + NUL */
#define FACE_NEXT_NAME_MAX     16          /* "Maghrib" + slack */
#define FACE_NEXT_PLACEHOLDER  "--"        /* no snapshot / no clock yet */
#define FACE_SYMBOL_TEXT_MAX   8           /* a LV_SYMBOL_* UTF-8 glyph + NUL */
#define FACE_NEXT_TITLE        "NEXT"      /* the block's caption, static */

/* The widest string each card row can print -- the figures the fit log at the
 * end of init measures at run time -- and the margin the rows must keep. Both
 * come from enumerating all 1,440 "H:MM AM/PM" strings against the shipped
 * font data with the per-glyph arithmetic lv_font_get_glyph_dsc_fmt_txt() and
 * lv_txt_get_width() do ((adv_w + kern + 8) >> 4 per glyph, summed):
 *   Montserrat 16  "10:00 AM" (= "10:04 AM", "10:40 AM", "10:44 AM") = 74 px
 *   Montserrat 14  "10:48 AM" (= "10:48 PM")                          = 63 px
 * Since Phase 2c-2 the Montserrat 16 row is the PRIMARY time row in BOTH
 * layouts (the jamat in IQAMAH, the adhan in ADHAN), so the 74 px figure and
 * its 2 px margin are the binding constraint for the adhan card too; the
 * Montserrat 14 figure is the name row and the IQAMAH adhan sub-row.
 * FACE_FIT_MARGIN_MIN is the 2 px the 16 px row was chosen to have on the
 * narrowest (Fajr, highlighted) card, see FACE_CARD_PAD_H above;
 * face_log_fit() warns below it. */
#define FACE_JAMAT_WORST_STR   "10:00 AM"  /* 74 px at Montserrat 16 (primary) */
#define FACE_ADHAN_WORST_STR   "10:48 AM"  /* 63 px at Montserrat 14 (sub row) */
#define FACE_FIT_MARGIN_MIN    2

/* --- Compile-time gates on the fonts this face names ---------------------- */

/* Four sizes, all from Kconfig (sdkconfig.defaults, LVGL's own entries):
 * 40 for the clock and the next-prayer countdown, 20 for the status line, the
 * dates, the next-prayer name and the sensor chips, 16 for the card time row
 * in BOTH layouts (the jamat in IQAMAH, the adhan in ADHAN -- the largest size
 * that fits the measured card, see FACE_CARD_PAD_H above) and the speaker
 * indicator, 14 for the card names, the "NEXT" caption and the IQAMAH adhan
 * sub-row. LVGL's Kconfig defaults only Montserrat 14, so naming a size that
 * is off would be an undeclared symbol; the error here says which CONFIG_ line
 * is missing instead of leaving a bare "lv_font_montserrat_40 undeclared". */
#if !LV_FONT_MONTSERRAT_14
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_14=y (card names, NEXT caption, adhan sub-row)"
#endif
#if !LV_FONT_MONTSERRAT_16
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_16=y (card time row, speaker glyph)"
#endif
#if !LV_FONT_MONTSERRAT_20
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_20=y (status line)"
#endif
#if !LV_FONT_MONTSERRAT_40
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_40=y (clock, countdown)"
#endif

/* The card row is a flex row (lv_obj_set_flex_flow / lv_obj_set_flex_grow), so
 * the layout engine is a correctness dependency of this file, the same way the
 * colour depth and the tick are for lvgl_port.c. It is LVGL's default-on and is
 * not pinned in sdkconfig.defaults; this gate is what makes a future Kconfig
 * default flip a build error here instead of five overlapping cards. */
#if !LV_USE_FLEX
#error "ui_prayer_face.c needs CONFIG_LV_USE_FLEX=y (the card row is a flex row)"
#endif

/* --- State ---------------------------------------------------------------- */

/* Every handle is file-static and NULL until ui_prayer_face_init() fills it.
 * Kept, not local: the update functions below are the only writers of these
 * labels. */
static bool          s_built = false;
static TaskHandle_t  s_owner = NULL;
static lv_obj_t     *s_screen = NULL;
static lv_obj_t     *s_clock = NULL;
static lv_obj_t     *s_status = NULL;
static lv_obj_t     *s_date_greg = NULL;
static lv_obj_t     *s_date_hijri = NULL;
static lv_obj_t     *s_chip_temp = NULL;
static lv_obj_t     *s_chip_hum = NULL;
/* Phase 2c-2: the next-prayer block in the middle band (left) and the status
 * indicators under the chips (right). The speaker is a label carrying one
 * LV_SYMBOL_* glyph; the night lamp is a drawn circle (no moon glyph exists in
 * the shipped fonts, and no new font is added for one). Both indicators are
 * created HIDDEN and only an update that carries a live feature un-hides them. */
static lv_obj_t     *s_next_title = NULL;
static lv_obj_t     *s_next_name = NULL;
static lv_obj_t     *s_next_count = NULL;
static lv_obj_t     *s_ind_audio = NULL;
static lv_obj_t     *s_ind_lamp = NULL;
static lv_obj_t     *s_card[SVC_CONFIG_PRAYER_COUNT];
static lv_obj_t     *s_card_name[SVC_CONFIG_PRAYER_COUNT];
static lv_obj_t     *s_card_time[SVC_CONFIG_PRAYER_COUNT];   /* adhan, or jamat */
static lv_obj_t     *s_card_sub[SVC_CONFIG_PRAYER_COUNT];    /* adhan in IQAMAH */

/* The text already on the glass. lv_label_set_text() reallocates and
 * invalidates the object even when the new string is identical (lv_label.c
 * has no compare-and-return), so the face compares first: a repeated value
 * costs nothing and the 1 Hz clock tick redraws once a second, not once per
 * poll (plan section 3's dirty-zone floor). Every write goes through
 * face_set_text(), which is the only place the compare lives. */
static char s_clock_text[FACE_CLOCK_TEXT_MAX];
static char s_status_text[FACE_STATUS_TEXT_MAX];
static char s_greg_text[FACE_DATE_TEXT_MAX];
static char s_hijri_text[FACE_DATE_TEXT_MAX];
static char s_temp_text[FACE_TIME_TEXT_MAX];
static char s_hum_text[FACE_TIME_TEXT_MAX];
static char s_next_name_text[FACE_NEXT_NAME_MAX];
static char s_next_count_text[FACE_TIME_TEXT_MAX];
static char s_ind_audio_text[FACE_SYMBOL_TEXT_MAX];
static char s_card_time_text[SVC_CONFIG_PRAYER_COUNT][FACE_TIME_TEXT_MAX];
static char s_card_sub_text[SVC_CONFIG_PRAYER_COUNT][FACE_TIME_TEXT_MAX];
static bool s_off_task_logged = false;

/* The indicator state already on the glass, so a poll that repeats it costs
 * nothing: the speaker compare lives in its text cache (face_update_chip), the
 * lamp dot has no label to compare so the pair is kept here. */
static bool s_ind_lamp_have = false;
static bool s_ind_lamp_on = false;

/* The layout. s_requested_mode is what ui_prayer_face_init() was given and
 * never changes; s_layout_mode is what is on the glass right now, which is the
 * requested mode except while an IQAMAH boot is degraded to ADHAN because the
 * snapshot set no jamat at all (face_layout_choose). Both update paths read
 * s_layout_mode only -- it is the answer, the request is the input. */
static ui_face_mode_t s_requested_mode = UI_FACE_ADHAN;
static ui_face_mode_t s_layout_mode = UI_FACE_ADHAN;
static bool     s_iqamah_degraded_logged = false;

/* One warning per boot per prayer for a jamat that fails the validity check
 * (face_jamat_valid), and one for a payload whose Hijri month name is empty
 * and falls back to the numeric date. */
static bool     s_jamat_rejected_logged[SVC_CONFIG_PRAYER_COUNT];
static bool     s_hijri_numeric_logged = false;

/* The snapshot the cards and the status line are currently drawn from, and
 * whether it can be used at all (see face_times_usable()). Kept so the status
 * line can be re-derived on every clock poll without reading the service
 * again -- the clock polls 5 times a second, the payload changes once a day. */
static svc_prayer_engine_times_t s_times;
static bool     s_times_ok = false;
static bool     s_bad_payload_logged = false;

/* The local time-of-day the clock label last showed, and the card highlight
 * already applied: both are cached so the state machine only touches LVGL when
 * the answer moved. */
static uint32_t s_now_tod = 0;
static bool     s_now_ok = false;
static int      s_hl_active = -1;
static int      s_hl_next = -1;

/* Card order is svc_config_prayer_t's; the names are indexed by it. */
_Static_assert(SVC_CONFIG_PRAYER_COUNT == 5,
               "the card row is laid out for the five prayers");
_Static_assert(SVC_CONFIG_PRAYER_FAJR == 0 && SVC_CONFIG_PRAYER_DHUHR == 1 &&
               SVC_CONFIG_PRAYER_ASR == 2 && SVC_CONFIG_PRAYER_MAGHRIB == 3 &&
               SVC_CONFIG_PRAYER_ISHA == 4,
               "s_prayer_name[] is indexed by svc_config_prayer_t");
static const char *const s_prayer_name[SVC_CONFIG_PRAYER_COUNT] = {
    "Fajr", "Dhuhr", "Asr", "Maghrib", "Isha",
};

/* Lower-case prayer and window-end names for the jamat-rejection warnings, in
 * the same svc_config_prayer_t order, so the line reads as the sentence it is:
 * "fajr jamat 07:58 >= sunrise 07:52 - rejected (Qaza); showing adhan". The
 * end names are the ones face_adhan_and_end() assigns to each prayer. */
static const char *const s_prayer_key[SVC_CONFIG_PRAYER_COUNT] = {
    "fajr", "dhuhr", "asr", "maghrib", "isha",
};
static const char *const s_window_end_key[SVC_CONFIG_PRAYER_COUNT] = {
    "sunrise", "asr", "maghrib", "isha", "midnight",
};

/* "12:59:59 PM" is 11 characters plus the NUL; the buffer is one macro so the
 * assert and the declaration cannot drift. */
_Static_assert(FACE_CLOCK_TEXT_MAX >= 12,
               "the clock line needs 11 characters and the terminator");
_Static_assert(FACE_TIME_TEXT_MAX >= 9,
               "\"12:59 PM\" is 8 characters and the terminator");
_Static_assert(sizeof FACE_JAMAT_WORST_STR <= FACE_TIME_TEXT_MAX &&
               sizeof FACE_ADHAN_WORST_STR <= FACE_TIME_TEXT_MAX,
               "the worst-case time strings must fit the card buffer");
_Static_assert(FACE_DATE_TEXT_MAX >= 23,
               "\"17 Dhul Hijjah 1448 AH\" is 22 characters and the terminator");
_Static_assert(FACE_NEXT_NAME_MAX >= 8,
               "\"Maghrib\" is 7 characters and the terminator");
_Static_assert(FACE_TIME_TEXT_MAX >= 8,
               "\"10h 05m\" is 7 characters and the terminator");
_Static_assert(sizeof FACE_NEXT_PLACEHOLDER <= FACE_NEXT_NAME_MAX &&
               sizeof FACE_NEXT_PLACEHOLDER <= FACE_TIME_TEXT_MAX,
               "the next-prayer placeholder must fit both of its buffers");
_Static_assert(FACE_SYMBOL_TEXT_MAX >= 4,
               "a LV_SYMBOL_* glyph is 3 UTF-8 bytes and the terminator");

/* Placeholders: what the glass shows before the first valid value arrives.
 * Never a sentinel, never a zero that could be read as a measurement. */
#define FACE_DATE_PLACEHOLDER   "--- -- --- ----"
#define FACE_HIJRI_PLACEHOLDER  "--- --- ---- AH"
#define FACE_CARD_PLACEHOLDER   "--:--"
#define FACE_STATUS_PLACEHOLDER "Waiting for prayer times"

_Static_assert(sizeof FACE_DATE_PLACEHOLDER <= FACE_DATE_TEXT_MAX,
               "the Gregorian placeholder must fit its buffer");
_Static_assert(sizeof FACE_HIJRI_PLACEHOLDER <= FACE_DATE_TEXT_MAX,
               "the Hijri placeholder must fit its buffer");
_Static_assert(sizeof FACE_CARD_PLACEHOLDER <= FACE_TIME_TEXT_MAX,
               "the card placeholder must fit its buffer");
_Static_assert(sizeof FACE_STATUS_PLACEHOLDER <= FACE_STATUS_TEXT_MAX,
               "the status placeholder must fit its buffer");

/* --- Helpers -------------------------------------------------------------- */

/* Called at the top of every update: the write has to come from the task that
 * built the widget tree. Returns false for anyone else, with one warning per
 * boot -- a wrong-task caller is a wiring bug in the caller, not an event. */
static bool face_on_owner_task(const char *fn)
{
    if (xTaskGetCurrentTaskHandle() == s_owner) {
        return true;
    }
    if (!s_off_task_logged) {
        s_off_task_logged = true;
        ESP_LOGW(TAG, "%s called off the LVGL task: refused (logged once; "
                      "LVGL is single-owner, plan section 5)", fn);
    }
    return false;
}

/* LVGL's heap is 32 KB (CONFIG_LV_MEM_SIZE_KILOBYTES) and a label or a card is
 * a few hundred bytes: exhausting it means something else already owns it. A
 * half-built screen would be worse than none -- the update functions index
 * s_card[] -- so the screen's children are deleted (immediately, not
 * lv_obj_del_delayed) and the face stays unbuilt. */
static esp_err_t face_abort(lv_obj_t *scr, const char *what)
{
    ESP_LOGE(TAG, "not built: %s not created (LVGL heap exhausted, "
                  "CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
             what, (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
    lv_obj_clean(scr);
    s_screen = NULL;
    s_clock = NULL;
    s_status = NULL;
    s_date_greg = NULL;
    s_date_hijri = NULL;
    s_chip_temp = NULL;
    s_chip_hum = NULL;
    s_next_title = NULL;
    s_next_name = NULL;
    s_next_count = NULL;
    s_ind_audio = NULL;
    s_ind_lamp = NULL;
    s_ind_lamp_have = false;
    s_ind_lamp_on = false;
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        s_card[i] = NULL;
        s_card_name[i] = NULL;
        s_card_time[i] = NULL;
        s_card_sub[i] = NULL;
    }
    return ESP_ERR_NO_MEM;
}

/* The screen's background, read back from LVGL instead of assumed. The theme
 * resolves a screen's style too (the light theme's `styles->scr`: a light grey
 * at LV_OPA_COVER, lv_theme_default.c:251-256), so the readback is what the
 * renderer will use -- the local property when one is set, the theme's behind
 * it. Logged once at init: nothing here changes at run time.
 *
 * The compare is on the packed colour (.full): at LV_COLOR_DEPTH=16 the style
 * holds RGB565, so lv_color_hex(0x0B101B).full is 0x0883 and lv_color_to32()
 * expands that to 0x081018 -- the same navy rounded to 5-6-5, not a mismatch.
 * Against lv_color_hex() of the same literal the compare is exact at any depth;
 * the 24-bit expansion is logged beside it so the line can be read without
 * doing that arithmetic.
 *
 * Readback OK on a light panel would mean the object styled is not the object
 * painted; face_log_screen_identity() below is the block that answers that. */
static void face_log_screen_bg(lv_obj_t *scr)
{
    const lv_opa_t   opa  = lv_obj_get_style_bg_opa(scr, LV_PART_MAIN);
    const lv_color_t col  = lv_obj_get_style_bg_color(scr, LV_PART_MAIN);
    const lv_color_t want = lv_color_hex(FACE_COLOR_BG);
    const bool ok = (opa == LV_OPA_COVER) && (col.full == want.full);

    ESP_LOGI(TAG, "screen bg readback: bg_opa=%u (want %u), "
                  "bg_color.full=0x%04X (want 0x%04X), lv_color_to32=0x%06lX "
                  "(0x0B101B as RGB565) -> %s",
             (unsigned)opa, (unsigned)LV_OPA_COVER,
             (unsigned)col.full, (unsigned)want.full,
             (unsigned long)(lv_color_to32(col) & 0xFFFFFFu),
             ok ? "OK" : "MISMATCH");
    if (!ok) {
        ESP_LOGE(TAG, "the screen does not resolve to the navy: the glass will "
                      "be what this readback says, not #0B101B");
    }
}

/* Which object was styled, and is it the one the display paints? The screen is
 * the root of the tree, so its parent is NULL and every child's
 * lv_obj_get_screen() is the screen itself. Run at the end of init, when the
 * tree exists, so the child count is the real one. If face_log_screen_bg() read
 * back OK and the glass is still light, these lines decide whether `scr` is the
 * painted screen or a second screen nobody flushes. */
static void face_log_screen_identity(lv_obj_t *scr, lv_disp_t *disp,
                                     lv_obj_t *child)
{
    ESP_LOGI(TAG, "screen identity: scr=%p children=%u | disp=%p "
                  "lv_disp_get_scr_act(disp)=%p lv_disp_get_default()=%p "
                  "screen_of(%p)=%p",
             (void *)scr, (unsigned)lv_obj_get_child_cnt(scr), (void *)disp,
             (void *)lv_disp_get_scr_act(disp), (void *)lv_disp_get_default(),
             (void *)child, (void *)lv_obj_get_screen(child));

    unsigned depth = 0;
    for (lv_obj_t *o = child; o != NULL && depth < 8; o = lv_obj_get_parent(o)) {
        ESP_LOGI(TAG, "  parent chain[%u]: %p parent=%p%s", depth, (void *)o,
                 (void *)lv_obj_get_parent(o),
                 (o == scr) ? "  <- the styled screen" : "");
        depth++;
    }
}

/* --- Measured fit and heap: logged once at the end of init ----------------- */

/* The Montserrat 16 card row is the tightest text on the face: the widest
 * 12-hour string (FACE_JAMAT_WORST_STR) at Montserrat 16 against the content
 * width of the NARROWEST card WHEN IT IS HIGHLIGHTED. Since Phase 2c-2 that
 * row is the PRIMARY time row in BOTH layouts (the jamat in IQAMAH, the adhan
 * in ADHAN), so the "jamat fit:" line is the binding measurement for the adhan
 * card too; "adhan fit:" is the Montserrat 14 row (the IQAMAH sub-row, the
 * same string at the same font face_log_fit() measured before 2c-2).
 * face_apply_highlight() gives the active / next card a 2 px border where the
 * tree was built with 1 px, so the highlighted content width is what
 * lv_obj_get_content_width() reports here (width - pad_left - pad_right - 2*1)
 * minus the 2 px the wider border takes: 78/79 -> 76/77 px on the 84/85 px
 * flex cards (FACE_CARD_PAD_H). The line is ESP_LOGI with the numbers the
 * bench record quotes, and an ESP_LOGW below FACE_FIT_MARGIN_MIN -- a margin
 * under 2 px means a wider glyph in a future font subset (or a pad change)
 * would clip on the glass, so it must read as a warning, not an info. Both
 * strings are measured with lv_txt_get_size(), the same call
 * lv_label_refr_text() makes, at the fonts the rows use. Read after
 * lv_obj_update_layout(): the flex grow widths do not exist until the layout
 * has run, and a card read before it would not have its final width. */
static void face_log_fit(lv_obj_t *row)
{
    lv_obj_update_layout(row);

    lv_coord_t narrowest = LV_COORD_MAX;
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        if (s_card[i] == NULL) {
            continue;
        }
        const lv_coord_t hi = lv_obj_get_content_width(s_card[i]) - 2;
        if (hi < narrowest) {
            narrowest = hi;
        }
    }
    if (narrowest == LV_COORD_MAX) {
        return;
    }

    lv_point_t jamat;
    lv_txt_get_size(&jamat, FACE_JAMAT_WORST_STR, &lv_font_montserrat_16, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_point_t adhan;
    lv_txt_get_size(&adhan, FACE_ADHAN_WORST_STR, &lv_font_montserrat_14, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);

    const int jamat_margin = (int)narrowest - (int)jamat.x;
    const int adhan_margin = (int)narrowest - (int)adhan.x;

    ESP_LOGI(TAG, "jamat fit: worst %d px vs content %d px (margin %d)",
             (int)jamat.x, (int)narrowest, jamat_margin);
    if (jamat_margin < FACE_FIT_MARGIN_MIN) {
        ESP_LOGW(TAG, "jamat fit: margin %d px < %d px: \"%s\" at Montserrat 16 "
                      "will clip on the narrowest highlighted card (logged "
                      "once at init)", jamat_margin, FACE_FIT_MARGIN_MIN,
                 FACE_JAMAT_WORST_STR);
    }
    ESP_LOGI(TAG, "adhan fit: worst %d px vs content %d px (margin %d)",
             (int)adhan.x, (int)narrowest, adhan_margin);
    if (adhan_margin < FACE_FIT_MARGIN_MIN) {
        ESP_LOGW(TAG, "adhan fit: margin %d px < %d px: \"%s\" at Montserrat 14 "
                      "will clip on the narrowest highlighted card (logged "
                      "once at init)", adhan_margin, FACE_FIT_MARGIN_MIN,
                 FACE_ADHAN_WORST_STR);
    }
}

/* Free bytes left in the LVGL heap (CONFIG_LV_MEM_SIZE_KILOBYTES) after the
 * tree is built. Logged once, free first: Phase 2c-2's hot swap briefly holds
 * two faces' widgets before the old screen's children are deleted, and this is
 * the headroom that swap has to fit in. Read here, at the end of init, so the
 * figure is the settled tree's, not one taken mid-build. */
static void face_log_heap(void)
{
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    ESP_LOGI(TAG, "lvgl heap: free %lu B of %lu B (biggest block %lu B, "
                  "used %u%%, frag %u%%, %lu allocs)",
             (unsigned long)mon.free_size, (unsigned long)mon.total_size,
             (unsigned long)mon.free_biggest_size, (unsigned)mon.used_pct,
             (unsigned)mon.frag_pct, (unsigned long)mon.used_cnt);
}

/* --- Text helpers --------------------------------------------------------- */

/* Draw only when the text changed: lv_label_set_text() reallocates the label's
 * text and invalidates the object even when the new string is identical
 * (lv_label.c has no compare-and-return), so every write on this face goes
 * through here. The buffers are sized by the FACE_*_TEXT_MAX macros and asserted
 * against the formats that fill them, so a text that does not fit its cache is
 * a build error rather than a redraw on every poll. */
static void face_set_text(lv_obj_t *lbl, char *cache, size_t cache_sz,
                          const char *text)
{
    if (lbl == NULL || cache == NULL || cache_sz == 0 || text == NULL) {
        return;
    }
    if (strcmp(cache, text) == 0) {
        return;
    }
    lv_label_set_text(lbl, text);
    snprintf(cache, cache_sz, "%s", text);
}

/* --- Time helpers --------------------------------------------------------- */

#define FACE_DAY_SEC        86400u
#define FACE_TIME_MAX_SEC   (2u * FACE_DAY_SEC)   /* night times may pass midnight */

/* The range a reading has to fall in before a chip is drawn: the BME280's
 * -40..85 C, the narrower of the two parts the HAL drives (SHT4x: -45..125 C).
 * Humidity is 0..100 %RH by definition. See ui_prayer_face_update_sensors(). */
#define FACE_TEMP_MIN_C     (-40.0f)
#define FACE_TEMP_MAX_C      85.0f

/* UINT32_MAX is the payload's "unset" sentinel, and a night time can legitimately
 * run past midnight (isha and Islamic midnight reach 172799 s,
 * svc_prayer_engine.h:51-52), so "a usable time" is: not the sentinel and under
 * two days. Anything else is never rendered, never compared, never subtracted. */
static bool face_time_set(uint32_t t)
{
    return (t != UINT32_MAX) && (t < FACE_TIME_MAX_SEC);
}

/* 12-hour H:MM AM/PM from seconds since local midnight. The hour convention is
 * the clock's own (%I with the leading zero stripped, midnight and noon as 12),
 * so a card reads like the clock above it: no leading zero, a space before the
 * meridiem. Seconds are dropped: the engine ceils its instants
 * (hours_to_sec_start), so truncating shows the minute the adhan falls in. */
static void face_format_hhmm12(uint32_t sec_of_day, char *out, size_t out_sz)
{
    const unsigned tod = (unsigned)(sec_of_day % FACE_DAY_SEC);
    const unsigned h24 = tod / 3600u;
    unsigned       h12 = h24 % 12u;
    if (h12 == 0) {
        h12 = 12;
    }
    snprintf(out, out_sz, "%u:%02u %s", h12, (tod % 3600u) / 60u,
             (h24 < 12u) ? "AM" : "PM");
}

/* 24-hour HH:MM from seconds since local midnight -- the form the jamat
 * rejection warnings print (face_jamat_valid): zero-padded and unambiguous
 * without a meridiem. Nothing on the glass uses it; both card layouts are
 * 12-hour like the clock. Night times past midnight show their wall-clock
 * hour, as face_format_hhmm12() does. */
static void face_format_hhmm24(uint32_t sec_of_day, char *out, size_t out_sz)
{
    const unsigned tod = (unsigned)(sec_of_day % FACE_DAY_SEC);
    snprintf(out, out_sz, "%02u:%02u", tod / 3600u, (tod % 3600u) / 60u);
}

/* The latest a Fajr jamat may start, measured back from sunrise: the fard
 * must finish before the sun rises, because a Fajr jamat at or after sunrise
 * would lead a Qaza prayer as ada. 10 minutes (600 s) by default; override at
 * build time with -DFAJR_JAMAT_MARGIN_SEC=<seconds>. Not a Kconfig entry:
 * this is the rig-only face's fiqh margin, not a board or product knob. */
#ifndef FAJR_JAMAT_MARGIN_SEC
#define FAJR_JAMAT_MARGIN_SEC 600u
#endif

/* The adhan times and the window ends of the held snapshot, in
 * svc_config_prayer_t order, in ONE place so the status machine, the layout
 * choice and the jamat validation cannot disagree about where a window ends:
 *
 *   Fajr: sunrise, Dhuhr: asr, Asr: maghrib, Maghrib: isha, Isha: midnight_sec
 *
 * (midnight_sec is the Islamic midnight the engine computes; Isha's window is
 * [isha, midnight_sec), NOT the next day's Fajr.) These are the ends the
 * ADHAN layout's status machine has used since Phase 2b. */
static void face_adhan_and_end(uint32_t *adhan, uint32_t *end)
{
    adhan[SVC_CONFIG_PRAYER_FAJR]    = s_times.fajr_sec;
    adhan[SVC_CONFIG_PRAYER_DHUHR]   = s_times.dhuhr_sec;
    adhan[SVC_CONFIG_PRAYER_ASR]     = s_times.asr_sec;
    adhan[SVC_CONFIG_PRAYER_MAGHRIB] = s_times.maghrib_sec;
    adhan[SVC_CONFIG_PRAYER_ISHA]    = s_times.isha_sec;

    end[SVC_CONFIG_PRAYER_FAJR]    = s_times.sunrise_sec;
    end[SVC_CONFIG_PRAYER_DHUHR]   = s_times.asr_sec;
    end[SVC_CONFIG_PRAYER_ASR]     = s_times.maghrib_sec;
    end[SVC_CONFIG_PRAYER_MAGHRIB] = s_times.isha_sec;
    end[SVC_CONFIG_PRAYER_ISHA]    = s_times.midnight_sec;
}

/* Whether prayer `p`'s jamat in the held snapshot may be used as an anchor or
 * drawn as a time:
 *
 *   valid := jamat set && jamat >= adhan(p) && jamat < window_end(p)
 *   Fajr   := also jamat <= sunrise - FAJR_JAMAT_MARGIN_SEC
 *
 * window_end() is the end the ADHAN layout's status machine uses
 * (face_adhan_and_end). An unset sentinel and an invalid value are treated
 * IDENTICALLY: never an anchor, never a countdown target, never rendered --
 * the card shows the adhan in its primary row instead. A jamat is never
 * clamped or adjusted here: a value outside its window is a configuration
 * error and is reported once per boot per prayer with both times in 24-hour
 * HH:MM. The caller has checked s_times_ok, so adhan and end are real times
 * and end > adhan. */
static bool face_jamat_valid(unsigned p, const uint32_t *adhan,
                             const uint32_t *end)
{
    if (p >= (unsigned)SVC_CONFIG_PRAYER_COUNT) {
        return false;
    }
    const uint32_t jamat = s_times.jamat_sec[p];
    if (!face_time_set(jamat)) {
        return false;                        /* unset: silent */
    }
    const uint32_t a = adhan[p];
    const uint32_t e = end[p];
    bool ok = (jamat >= a) && (jamat < e);
    if (ok && p == (unsigned)SVC_CONFIG_PRAYER_FAJR) {
        ok = (e >= FAJR_JAMAT_MARGIN_SEC) &&
             (jamat <= e - FAJR_JAMAT_MARGIN_SEC);
    }
    if (!ok && !s_jamat_rejected_logged[p]) {
        s_jamat_rejected_logged[p] = true;
        char jb[8], ab[8], eb[8];
        face_format_hhmm24(jamat, jb, sizeof jb);
        face_format_hhmm24(a, ab, sizeof ab);
        face_format_hhmm24(e, eb, sizeof eb);
        if (jamat < a) {
            ESP_LOGW(TAG, "%s jamat %s < adhan %s - rejected; showing adhan",
                     s_prayer_key[p], jb, ab);
        } else if (jamat >= e) {
            if (p == (unsigned)SVC_CONFIG_PRAYER_FAJR) {
                ESP_LOGW(TAG, "fajr jamat %s >= sunrise %s - rejected "
                              "(Qaza); showing adhan", jb, eb);
            } else {
                ESP_LOGW(TAG, "%s jamat %s >= %s %s - rejected; showing "
                              "adhan", s_prayer_key[p], jb,
                         s_window_end_key[p], eb);
            }
        } else {
            ESP_LOGW(TAG, "fajr jamat %s within %u min of sunrise %s - "
                          "rejected (Qaza); showing adhan", jb,
                     (unsigned)(FAJR_JAMAT_MARGIN_SEC / 60u), eb);
        }
    }
    return ok;
}

/* One decimal, in integer arithmetic: no float formatter is assumed (the build
 * is picolibc with no CONFIG_LIBC_NEWLIB, and the legacy face never printed a
 * float either), and a tenth of a degree is the reading's own resolution. The
 * sign is taken off the magnitude so -0.4 prints "-0.4" and not "0.4"; NaN never
 * reaches here because ui_prayer_face_update_sensors() rejects it. */
static void face_format_temp(float c, char *out, size_t out_sz)
{
    const int t10 = (int)(c * 10.0f + ((c >= 0.0f) ? 0.5f : -0.5f));
    const int mag = (t10 < 0) ? -t10 : t10;

    snprintf(out, out_sz, "%s%d.%d\u00B0C", (t10 < 0) ? "-" : "", mag / 10,
             mag % 10);
}

/* --- The solar state machine ---------------------------------------------- */

/* The bare remaining time for the next-prayer block ("25m", "1h 59m",
 * "1d 23h"): round UP to the minute, one second of slack mapped to one minute
 * so a countdown that has not arrived never prints "0m", and no "Next <name>
 * in" prefix -- the block prints the name on its own row. This is the ONLY
 * countdown on the face (Phase 2c-2 moved it here from the status line). No
 * time arithmetic of its own: the seconds come from face_next_target(). */
static void face_format_remaining(uint32_t diff_sec, char *out, size_t out_sz)
{
    const uint32_t secs = (diff_sec == 0u) ? 1u : diff_sec;
    const unsigned mins = (unsigned)((secs + 59u) / 60u);

    if (mins < 60u) {
        snprintf(out, out_sz, "%um", mins);
    } else if (mins < 1440u) {
        snprintf(out, out_sz, "%uh %02um", mins / 60u, mins % 60u);
    } else {
        snprintf(out, out_sz, "%ud %uh", mins / 1440u, (mins % 1440u) / 60u);
    }
}

/* The next anchor strictly after `now`, and the seconds to it. Anchors are in
 * svc_config_prayer_t order; one whose anchor_ok[] is false (an unset or
 * invalid jamat, in UI_FACE_IQAMAH) is skipped. Once every set anchor of today
 * has passed the search wraps to the first set anchor + 24 h -- today's Fajr
 * in the adhan layout, and in the iqamah layout the first prayer with a valid
 * jamat, which is the earliest valid anchor tomorrow. Returns -1 only when NO
 * anchor is set at all, which the degrade in face_layout_choose() keeps the
 * IQAMAH layout from reaching; the check stays so no caller ever indexes -1. */
static int face_next_target(const uint32_t *anchor, const bool *anchor_ok,
                            uint32_t now, uint32_t *diff_out)
{
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        if (anchor_ok[i] && anchor[i] > now) {
            *diff_out = anchor[i] - now;
            return (int)i;
        }
    }
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        if (anchor_ok[i]) {
            *diff_out = (anchor[i] + FACE_DAY_SEC) - now;
            return (int)i;
        }
    }
    *diff_out = 0;
    return -1;
}

/* The status line, the card highlight and the next-prayer block's target, from
 * the snapshot and the local time-of-day. Five windows, in
 * svc_config_prayer_t order, opening at the layout's anchor -- the adhan in
 * UI_FACE_ADHAN, the jamat in UI_FACE_IQAMAH -- and ending at the next
 * prayer's adhan:
 *
 *   Fajr    [anchor_fajr,    sunrise_sec)   -- Fajr ends at sunrise
 *   Dhuhr   [anchor_dhuhr,   asr_sec)
 *   Asr     [anchor_asr,     maghrib_sec)
 *   Maghrib [anchor_maghrib, isha_sec)
 *   Isha    [anchor_isha,    midnight_sec)  -- Isha ends at Islamic midnight
 *
 * In UI_FACE_IQAMAH a prayer whose jamat is unset (jamat_sec == UINT32_MAX, or
 * a value face_time_set() rejects) or fails face_jamat_valid() -- outside
 * [adhan, window_end), or a Fajr jamat inside FAJR_JAMAT_MARGIN_SEC of sunrise
 * -- has no anchor: it is skipped -- never active, never a countdown target --
 * and the next target moves to the next prayer that has a valid one. A face
 * with no valid jamat at all is degraded to the ADHAN layout by
 * face_layout_choose(), so nothing usable is drawn and described as the adhan
 * face instead of empty jamat cards.
 *
 * What the STATUS LINE renders is the current state only (Phase 2c-2): inside
 * a window the elapsed time ("Dhuhr <dot> 15m elapsed"), through the window's
 * last 30 minutes too; inside the zawal band the zawal notice; in a gap -- no
 * window running -- NOTHING (the empty string; the label stays so nothing
 * moves); before the first usable snapshot the placeholder. The countdown to
 * the next anchor belongs to the next-prayer block alone, which is why a gap
 * no longer prints the same number twice on the glass. The answers this
 * function still hands out are the running window, the next target and the
 * seconds to it: the gold card, the cyan card and the block all read those.
 *
 * The zawal band [zawal_start_sec, dhuhr_sec) suspends all of it in both
 * layouts: the band is the sun's, and its upper bound stays the Dhuhr ADHAN so
 * an unset jamat cannot switch the guard off. Before Fajr and after Islamic
 * midnight the next anchor is the first set one -- Fajr in the adhan layout,
 * the first prayer with a valid jamat in the iqamah layout -- today's, or
 * today's + 24 h once it has passed, the same wrap the legacy face uses
 * (ui_producer.c:732-737), because the payload carries no tomorrow field.
 *
 * Two payload fields are used as the engine defines them, never recomputed:
 *   - midnight_sec IS the Islamic midnight: sunset + (fajr + 24 h - sunset) / 2,
 *     floored at Isha (PrayerTimes.cpp:379-391), expressed relative to the
 *     wrapped sunset so it may exceed 86400.
 *   - zawal_start_sec is the legal start of the band: the astronomical transit
 *     minus the configured zawal_buffer_min (svc_prayer_engine_service.c:408-418).
 *     The band ends where the Dhuhr adhan begins.
 *
 * The compare is local time-of-day, the value the clock label is formatted from.
 * The epoch-only rule (docs/prayer-times-model.md) is about FIRING an adhan --
 * svc_scheduler, once per prayer per day -- and does not apply to a label that is
 * re-derived from the clock on every poll: the worst a repeated DST hour can do
 * here is show the same window twice, on a clock that shows the repeated hour.
 */
static void face_status_compute(int *active_out, int *next_out,
                                uint32_t *next_diff_out,
                                char *out, size_t out_sz)
{
    *active_out = -1;
    *next_out = -1;
    *next_diff_out = 0;

    if (!s_times_ok || !s_now_ok) {
        snprintf(out, out_sz, FACE_STATUS_PLACEHOLDER);
        return;
    }

    const svc_prayer_engine_times_t *t = &s_times;
    uint32_t adhan[SVC_CONFIG_PRAYER_COUNT];
    uint32_t end[SVC_CONFIG_PRAYER_COUNT];
    face_adhan_and_end(adhan, end);
    const bool iqamah = (s_layout_mode == UI_FACE_IQAMAH);
    const uint32_t now = s_now_tod;

    /* The anchor each window and countdown is measured from: the adhan in the
       adhan layout, the jamat in the iqamah layout. A prayer whose jamat is
       unset or fails face_jamat_valid() has no anchor there -- never active,
       never a target. The window ENDS are the same in both layouts and in both
       are the ones face_adhan_and_end() names (next prayer's adhan, sunrise
       after Fajr, midnight_sec after Isha), so the ADHAN layout's windows are
       exactly Phase 2b's: Isha runs [isha, midnight_sec), never to Fajr+24h. */
    uint32_t anchor[SVC_CONFIG_PRAYER_COUNT];
    bool     anchor_ok[SVC_CONFIG_PRAYER_COUNT];
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        anchor[i]    = iqamah ? t->jamat_sec[i] : adhan[i];
        anchor_ok[i] = iqamah ? face_jamat_valid(i, adhan, end) : true;
    }

    /* Zawal first: it sits inside the Dhuhr window's approach and must not be
       reported as the running Dhuhr window. The band is the sun's: it is
       bounded by the Dhuhr ADHAN in both layouts, so an unset jamat cannot
       switch the guard off. An unset zawal_start_sec leaves the guard off
       rather than inventing a band. */
    if (face_time_set(t->zawal_start_sec) &&
        t->zawal_start_sec < adhan[SVC_CONFIG_PRAYER_DHUHR] &&
        now >= t->zawal_start_sec && now < adhan[SVC_CONFIG_PRAYER_DHUHR]) {
        uint32_t diff = 0;
        snprintf(out, out_sz, "Zawal \u2022 no prayer");
        *next_out = face_next_target(anchor, anchor_ok, now, &diff);
        *next_diff_out = diff;
        return;
    }

    int active = -1;
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        if (anchor_ok[i] && now >= anchor[i] && now < end[i]) {
            active = (int)i;
            break;
        }
    }

    uint32_t  diff = 0;
    const int next = face_next_target(anchor, anchor_ok, now, &diff);

    if (active >= 0) {
        const unsigned ai = (unsigned)active;
        *active_out = active;
        *next_out = next;
        *next_diff_out = diff;

        /* Current state only, through the window's last 30 minutes too: the
           countdown to the next anchor is the next-prayer block's row since
           Phase 2c-2 and is not repeated on this line. */
        const unsigned mins = (unsigned)((now - anchor[ai]) / 60u);
        if (mins < 60u) {
            snprintf(out, out_sz, "%s \u2022 %um elapsed",
                     s_prayer_name[ai], mins);
        } else {
            snprintf(out, out_sz, "%s \u2022 %uh %02um elapsed",
                     s_prayer_name[ai], mins / 60u, mins % 60u);
        }
        return;
    }

    /* Gap: the next anchor is the first set one that has not started yet, or
       (through the wrap in face_next_target) the first set one tomorrow. No
       window is running, so there is no current state to render and the line
       goes EMPTY -- the label object stays, so nothing moves. The target and
       its seconds still go out: the cyan card and the next-prayer block read
       them, and the block is the only place the countdown is printed. */
    if (next < 0) {
        snprintf(out, out_sz, FACE_STATUS_PLACEHOLDER);
        return;
    }
    *next_out = next;
    *next_diff_out = diff;
    out[0] = '\0';
}

/* Card highlight: the window that is running is gold, the prayer the status line
 * points at is cyan, neither is the base 1 px edge. Both at once is the normal
 * case inside a window, and the pair is tracked so a redraw happens only when the
 * state actually moved -- this runs on every clock poll. */
static void face_apply_highlight(int active, int next)
{
    if (active == s_hl_active && next == s_hl_next) {
        return;
    }
    s_hl_active = active;
    s_hl_next = next;

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        uint32_t   edge  = FACE_COLOR_CARD_EDGE;
        uint32_t   name  = FACE_COLOR_TEXT;
        int        width = 1;

        if ((int)i == active) {
            edge  = FACE_COLOR_ACCENT;
            name  = FACE_COLOR_ACCENT;
            width = 2;
        } else if ((int)i == next) {
            edge  = FACE_COLOR_NEXT;
            name  = FACE_COLOR_NEXT;
            width = 2;
        }
        lv_obj_set_style_border_color(s_card[i], lv_color_hex(edge), LV_PART_MAIN);
        lv_obj_set_style_border_width(s_card[i], width, LV_PART_MAIN);
        lv_obj_set_style_text_color(s_card_name[i], lv_color_hex(name), LV_PART_MAIN);
    }
}

/* Re-derive the status line, the highlight and the next-prayer block from what
 * the face holds. Called from both update paths: the clock supplies the time,
 * the payload supplies the rest, and either one arriving can change the
 * answer. The block's three rows are the answer the cyan card already uses --
 * the target face_next_target() picked and the seconds to it -- and the block
 * is the ONLY countdown on the face (Phase 2c-2: the status line renders the
 * current state only and is empty in a gap), so the block adds no time maths
 * of its own, and the same compare-and-return (face_set_text) keeps it off the
 * glass until it moves. */
static void face_refresh_status(void)
{
    int      active = -1;
    int      next   = -1;
    uint32_t diff   = 0;
    char     buf[FACE_STATUS_TEXT_MAX];

    face_status_compute(&active, &next, &diff, buf, sizeof buf);
    face_set_text(s_status, s_status_text, sizeof s_status_text, buf);
    face_apply_highlight(active, next);

    /* s_now_ok/s_times_ok gate the block as they gate the status line: with no
       clock or no usable snapshot the answer is a placeholder, never a
       sentinel rendered as a time. */
    const bool next_ok = s_times_ok && s_now_ok && (next >= 0);
    face_set_text(s_next_name, s_next_name_text, sizeof s_next_name_text,
                  next_ok ? s_prayer_name[next] : FACE_NEXT_PLACEHOLDER);
    char cbuf[FACE_TIME_TEXT_MAX];
    if (next_ok) {
        face_format_remaining(diff, cbuf, sizeof cbuf);
    } else {
        snprintf(cbuf, sizeof cbuf, FACE_NEXT_PLACEHOLDER);
    }
    face_set_text(s_next_count, s_next_count_text, sizeof s_next_count_text,
                  cbuf);
}

/* Which layout is actually drawn. The requested mode wins, except that an
 * IQAMAH request with a USABLE snapshot that has no VALID jamat for any prayer
 * (face_jamat_valid: unset and invalid count the same) degrades to the ADHAN
 * layout -- five jamat cards that can show nothing but the adhan would say
 * nothing the adhan face does not, and the status machine would have no anchor
 * at all -- with one warning per boot. Before the first snapshot, and for an
 * unusable one, the requested layout stands on its placeholders (no warning
 * here: a missing payload is already reported once by update_prayers). */
static ui_face_mode_t face_layout_choose(void)
{
    if (s_requested_mode != UI_FACE_IQAMAH) {
        return UI_FACE_ADHAN;
    }
    if (!s_times_ok) {
        return UI_FACE_IQAMAH;
    }
    uint32_t adhan[SVC_CONFIG_PRAYER_COUNT];
    uint32_t end[SVC_CONFIG_PRAYER_COUNT];
    face_adhan_and_end(adhan, end);
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        if (face_jamat_valid(i, adhan, end)) {
            return UI_FACE_IQAMAH;
        }
    }
    if (!s_iqamah_degraded_logged) {
        s_iqamah_degraded_logged = true;
        ESP_LOGW(TAG, "iqamah view degraded: no jamat configured");
    }
    return UI_FACE_ADHAN;
}

/* Restyle the five cards for `mode`. The widgets are the same in both layouts
 * -- name, primary time, secondary (adhan) line -- and since Phase 2c-2 the
 * primary row is Montserrat 16 in BOTH (the jamat in IQAMAH, the adhan in
 * ADHAN): what moves is the ROW GEOMETRY -- the adhan layout centres the name +
 * time block in the card (s_adhan_name_y / s_adhan_time_y, derived at init from
 * the real font line heights by face_card_adhan_rows()), the iqamah layout
 * keeps its own rows (name 2, jamat 20) -- and the secondary's visibility.
 * Called from init (to start in the requested layout) and from update_prayers
 * when a snapshot makes the effective layout differ (the degrade above and its
 * reverse). Label text is refreshed afterwards by face_apply_times(), which
 * compares against what is already cached. */
static void face_apply_layout_mode(ui_face_mode_t mode)
{
    if (mode == s_layout_mode) {
        return;
    }
    s_layout_mode = mode;
    const bool iqamah = (mode == UI_FACE_IQAMAH);

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        if (s_card_name[i] == NULL || s_card_time[i] == NULL ||
            s_card_sub[i] == NULL) {
            continue;
        }
        lv_obj_align(s_card_name[i], LV_ALIGN_TOP_MID, 0,
                     iqamah ? FACE_CARD_NAME_Y_IQAMAH : s_adhan_name_y);
        lv_obj_align(s_card_time[i], LV_ALIGN_TOP_MID, 0,
                     iqamah ? FACE_CARD_JAMAT_Y : s_adhan_time_y);
        if (iqamah) {
            lv_obj_clear_flag(s_card_sub[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_card_sub[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* The cards and the Hijri date, from the held snapshot. A sentinel anywhere
 * leaves that label on "--:--": the payload's UINT32_MAX is never rendered as a
 * time. Both layouts print 12-hour H:MM AM/PM, the clock's own convention:
 * UI_FACE_ADHAN the adhan (Montserrat 16, centred with the name), UI_FACE_IQAMAH
 * the jamat (Montserrat 16) over the adhan (Montserrat 14, dim). A jamat that is
 * unset or fails face_jamat_valid() is treated the same way -- never drawn,
 * never an anchor -- and the card falls back to the adhan in its primary row
 * with the secondary row hidden, so a rejected jamat can never read as a prayer
 * time. */
static void face_apply_times(void)
{
    uint32_t adhan[SVC_CONFIG_PRAYER_COUNT];
    uint32_t end[SVC_CONFIG_PRAYER_COUNT];
    face_adhan_and_end(adhan, end);
    const bool iqamah = (s_layout_mode == UI_FACE_IQAMAH);

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        char buf[FACE_TIME_TEXT_MAX];

        const bool jamat_ok = iqamah && s_times_ok &&
                              face_jamat_valid(i, adhan, end);
        const uint32_t primary = jamat_ok ? s_times.jamat_sec[i] : adhan[i];
        if (s_times_ok && face_time_set(primary)) {
            face_format_hhmm12(primary, buf, sizeof buf);
        } else {
            snprintf(buf, sizeof buf, FACE_CARD_PLACEHOLDER);
        }
        face_set_text(s_card_time[i], s_card_time_text[i],
                      sizeof s_card_time_text[i], buf);

        /* The small adhan line: in UI_FACE_IQAMAH it is shown only under a
           valid jamat (a fallback card already shows the adhan in its primary
           row, so the duplicate row is hidden). The text is kept in step with
           the snapshot even while hidden: a degrade and its reverse then show
           the current time at once, and the compare makes a hidden write cost
           nothing. */
        if (s_times_ok && face_time_set(adhan[i])) {
            face_format_hhmm12(adhan[i], buf, sizeof buf);
        } else {
            snprintf(buf, sizeof buf, FACE_CARD_PLACEHOLDER);
        }
        face_set_text(s_card_sub[i], s_card_sub_text[i],
                      sizeof s_card_sub_text[i], buf);
        if (iqamah) {
            if (jamat_ok) {
                lv_obj_clear_flag(s_card_sub[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_card_sub[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    /* Hijri date: "<day> <short month> <year> AH" from the payload's own
       fields -- the service fills them with svc_config_get_hijri_date() (offset
       and calculation method applied, svc_prayer_engine_service.c:440-461) and
       hijri_month_name_short() (svc_config/src/hijri_calendar.h) supplies
       "Jumada I", "Dhul Hijjah", so the face carries no calendar table and
       re-derives nothing. The name is copied into a NUL-terminated local first
       so a payload that ever arrived without its terminator cannot run past the
       16-byte field. An EMPTY name falls back to the numeric form
       "<day>/<month>/<year> AH" and is logged once -- never a name-less
       "17  1448 AH". A day/month outside its range, or year 0, leaves the
       placeholder rather than a partial date. hbuf is sized for the worst case
       of three unsigned ints and an unbounded name (10+1+15+1+10+3 = 40 bytes),
       so -Wformat-truncation stays quiet; the real string is at most 22
       characters ("17 Dhul Hijjah 1448 AH") and the numeric fallback at most 12
       ("30/12/1448 AH"), both inside FACE_DATE_TEXT_MAX (asserted at its
       declaration). */
    char hbuf[64];
    if (s_times_ok && s_times.hijri_year != 0 && s_times.hijri_day >= 1 &&
        s_times.hijri_day <= 30 && s_times.hijri_month >= 1 &&
        s_times.hijri_month <= 12) {
        char month[sizeof s_times.hijri_month_name_short];
        memcpy(month, s_times.hijri_month_name_short, sizeof month);
        month[sizeof month - 1] = '\0';
        if (month[0] != '\0') {
            snprintf(hbuf, sizeof hbuf, "%u %s %u AH",
                     (unsigned)s_times.hijri_day, month,
                     (unsigned)s_times.hijri_year);
        } else {
            snprintf(hbuf, sizeof hbuf, "%u/%u/%u AH",
                     (unsigned)s_times.hijri_day,
                     (unsigned)s_times.hijri_month,
                     (unsigned)s_times.hijri_year);
            if (!s_hijri_numeric_logged) {
                s_hijri_numeric_logged = true;
                ESP_LOGW(TAG, "hijri month name empty: showing numeric date "
                              "%s (logged once)", hbuf);
            }
        }
    } else {
        snprintf(hbuf, sizeof hbuf, FACE_HIJRI_PLACEHOLDER);
    }
    face_set_text(s_date_hijri, s_hijri_text, sizeof s_hijri_text, hbuf);
}

/* Show or hide one sensor chip. Hidden is the resting state for "no reading":
 * the chip is created hidden and only un-hidden by a value that passed the range
 * test, so an absent sensor draws nothing rather than a "0.0" or a "--". The
 * cache is cleared on every transition, so the first reading after a hidden
 * period is always drawn. */
static void face_update_chip(lv_obj_t *chip, char *cache, size_t cache_sz,
                             bool show, const char *text)
{
    if (chip == NULL) {
        return;
    }
    const bool hidden = lv_obj_has_flag(chip, LV_OBJ_FLAG_HIDDEN);

    if (!show) {
        if (!hidden) {
            lv_obj_add_flag(chip, LV_OBJ_FLAG_HIDDEN);
        }
        cache[0] = '\0';
        return;
    }
    if (hidden) {
        lv_obj_clear_flag(chip, LV_OBJ_FLAG_HIDDEN);
        cache[0] = '\0';
    }
    face_set_text(chip, cache, cache_sz, text);
}

/* Derive the ADHAN layout's two card rows from the REAL font line heights and
 * the resting card geometry (the block beside FACE_CARD_ROW_GAP has the
 * arithmetic): lv_font_get_line_height() is lv_font_t.line_height, 16 px for
 * Montserrat 14 and 18 px for Montserrat 16 on this tree, so the name row lands
 * at 16 and the time row at 36 inside the 70 px content box -- 16 px above the
 * block and 16 px below it at rest. Called once at the top of init; the two
 * answers are kept for face_apply_layout_mode(), which re-aligns the cards
 * whenever an IQAMAH boot degrades to ADHAN or returns. */
static void face_card_adhan_rows(void)
{
    const lv_coord_t lh_name = lv_font_get_line_height(&lv_font_montserrat_14);
    const lv_coord_t lh_time = lv_font_get_line_height(&lv_font_montserrat_16);
    const lv_coord_t inner   = (lv_coord_t)(FACE_CARD_ROW_H - 2 * FACE_CARD_PAD_V - 2);
    const lv_coord_t block   = (lv_coord_t)(lh_name + FACE_CARD_ROW_GAP + lh_time);
    lv_coord_t       top     = (lv_coord_t)((inner - block) / 2);

    if (top < 0) {
        top = 0;   /* a future font that outgrows the card: never above the box */
    }
    s_adhan_name_y = top;
    s_adhan_time_y = (lv_coord_t)(top + lh_name + FACE_CARD_ROW_GAP);
}

/* The night-lamp indicator (a drawn dot -- no moon glyph exists in the shipped
 * Montserrat subsets and no new font is added for one): HIDDEN when the lamp is
 * not configured on this board or svc_led has not started (have_lamp false --
 * "do not render an off state for a feature that does not exist"), a dim 2 px
 * outline when the lamp is configured and dark, filled gold when svc_led says
 * commanded_on. The caller passes the state; nothing here reads a service. The
 * pair is cached so a repeating 1 s poll restyles nothing. */
static void face_update_lamp(bool have_lamp, bool lamp_on)
{
    if (s_ind_lamp == NULL) {
        return;
    }
    if (!have_lamp) {
        if (!lv_obj_has_flag(s_ind_lamp, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(s_ind_lamp, LV_OBJ_FLAG_HIDDEN);
        }
        s_ind_lamp_have = false;
        s_ind_lamp_on = false;
        return;
    }
    if (!s_ind_lamp_have || s_ind_lamp_on != lamp_on) {
        if (lamp_on) {
            lv_obj_set_style_bg_opa(s_ind_lamp, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_bg_color(s_ind_lamp,
                                      lv_color_hex(FACE_COLOR_ACCENT),
                                      LV_PART_MAIN);
            lv_obj_set_style_border_color(s_ind_lamp,
                                          lv_color_hex(FACE_COLOR_ACCENT),
                                          LV_PART_MAIN);
        } else {
            lv_obj_set_style_bg_opa(s_ind_lamp, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_border_color(s_ind_lamp,
                                          lv_color_hex(FACE_COLOR_DIM),
                                          LV_PART_MAIN);
        }
        s_ind_lamp_have = true;
        s_ind_lamp_on = lamp_on;
    }
    if (lv_obj_has_flag(s_ind_lamp, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clear_flag(s_ind_lamp, LV_OBJ_FLAG_HIDDEN);
    }
}

/* --- Init ----------------------------------------------------------------- */

esp_err_t ui_prayer_face_init(lv_disp_t *disp, ui_face_mode_t mode)
{
    if (s_built) {
        ESP_LOGE(TAG, "ui_prayer_face_init() called twice");
        return ESP_ERR_INVALID_STATE;
    }
    if (disp == NULL) {
        ESP_LOGE(TAG, "ui_prayer_face_init(): no display registered");
        return ESP_ERR_INVALID_ARG;
    }
    if (mode != UI_FACE_ADHAN && mode != UI_FACE_IQAMAH) {
        ESP_LOGE(TAG, "ui_prayer_face_init(): unknown face mode %d", (int)mode);
        return ESP_ERR_INVALID_ARG;
    }
    s_requested_mode = mode;

    lv_obj_t *scr = lv_disp_get_scr_act(disp);
    if (scr == NULL) {
        ESP_LOGE(TAG, "ui_prayer_face_init(): the display has no screen");
        return ESP_ERR_INVALID_STATE;
    }

    /* The ADHAN layout's card rows, before anything is aligned with them: the
       name + time block is centred in the card's content box from the real
       font line heights (face_card_adhan_rows). */
    face_card_adhan_rows();

    /* The screen is the root of the tree, so the default theme's lv_obj
       defaults would offset every child placed from here: padding first, then
       the navy, no border, no radius, no scrollbar. bg_color, then bg_opa,
       then border_width, all on LV_PART_MAIN: the light theme paints the
       screen itself (styles->scr, lv_theme_default.c:251-256) in a light grey
       at LV_OPA_COVER, and a bg_opa below COVER would let that grey through
       the navy. The readback below is the proof, not the intent. */
    lv_obj_set_style_bg_color(scr, lv_color_hex(FACE_COLOR_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(scr, 0, LV_PART_MAIN);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    face_log_screen_bg(scr);

    /* --- Clock: the largest thing on the panel, top left ---------------- */
    s_clock = lv_label_create(scr);
    if (s_clock == NULL) {
        return face_abort(scr, "clock label");
    }
    lv_obj_set_style_text_font(s_clock, &lv_font_montserrat_40, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_clock, lv_color_hex(FACE_COLOR_CLOCK), LV_PART_MAIN);
    lv_label_set_text(s_clock, "--:--:--");
    lv_obj_align(s_clock, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_CLOCK_Y);
    snprintf(s_clock_text, sizeof s_clock_text, "--:--:--");

    /* --- Status line: under the clock, gold ----------------------------- */
    s_status = lv_label_create(scr);
    if (s_status == NULL) {
        return face_abort(scr, "status label");
    }
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_status, lv_color_hex(FACE_COLOR_ACCENT), LV_PART_MAIN);
    lv_label_set_text(s_status, FACE_STATUS_PLACEHOLDER);
    lv_obj_align(s_status, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_STATUS_Y);
    snprintf(s_status_text, sizeof s_status_text, FACE_STATUS_PLACEHOLDER);

    /* --- Dates: Gregorian over Hijri, right-aligned in the header -------- */
    s_date_greg = lv_label_create(scr);
    if (s_date_greg == NULL) {
        return face_abort(scr, "Gregorian date label");
    }
    lv_obj_set_style_text_font(s_date_greg, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_date_greg, lv_color_hex(FACE_COLOR_CLOCK), LV_PART_MAIN);
    lv_label_set_text(s_date_greg, FACE_DATE_PLACEHOLDER);
    lv_obj_align(s_date_greg, LV_ALIGN_TOP_RIGHT, -FACE_PAD_X, FACE_DATE_Y);
    snprintf(s_greg_text, sizeof s_greg_text, FACE_DATE_PLACEHOLDER);

    s_date_hijri = lv_label_create(scr);
    if (s_date_hijri == NULL) {
        return face_abort(scr, "Hijri date label");
    }
    lv_obj_set_style_text_font(s_date_hijri, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_date_hijri, lv_color_hex(FACE_COLOR_DIM), LV_PART_MAIN);
    lv_label_set_text(s_date_hijri, FACE_HIJRI_PLACEHOLDER);
    lv_obj_align(s_date_hijri, LV_ALIGN_TOP_RIGHT, -FACE_PAD_X, FACE_HIJRI_Y);
    snprintf(s_hijri_text, sizeof s_hijri_text, FACE_HIJRI_PLACEHOLDER);

    /* --- Sensor chips: right-aligned, HIDDEN until a valid reading ------- */
    s_chip_temp = lv_label_create(scr);
    if (s_chip_temp == NULL) {
        return face_abort(scr, "temperature chip");
    }
    lv_obj_set_style_text_font(s_chip_temp, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_chip_temp, lv_color_hex(FACE_COLOR_CLOCK), LV_PART_MAIN);
    lv_obj_align(s_chip_temp, LV_ALIGN_TOP_RIGHT, -FACE_PAD_X, FACE_CHIP_TEMP_Y);
    lv_obj_add_flag(s_chip_temp, LV_OBJ_FLAG_HIDDEN);
    s_temp_text[0] = '\0';

    s_chip_hum = lv_label_create(scr);
    if (s_chip_hum == NULL) {
        return face_abort(scr, "humidity chip");
    }
    lv_obj_set_style_text_font(s_chip_hum, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_chip_hum, lv_color_hex(FACE_COLOR_CLOCK), LV_PART_MAIN);
    lv_obj_align(s_chip_hum, LV_ALIGN_TOP_RIGHT, -FACE_PAD_X, FACE_CHIP_HUM_Y);
    lv_obj_add_flag(s_chip_hum, LV_OBJ_FLAG_HIDDEN);
    s_hum_text[0] = '\0';

    /* --- Next-prayer block: left of the middle band (Phase 2c-2) ---------
       Three rows: the static "NEXT" caption (Montserrat 14, dim), the target
       prayer's name (Montserrat 20, white) and the bare remaining time
       (Montserrat 40, gold). The target and the seconds are the ones the
       status machine already computed with face_next_target() (face_refresh_
       status writes them); with no clock or no usable snapshot every row keeps
       its "--" placeholder -- a sentinel is never rendered as a time. */
    s_next_title = lv_label_create(scr);
    if (s_next_title == NULL) {
        return face_abort(scr, "NEXT caption");
    }
    lv_obj_set_style_text_font(s_next_title, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_next_title, lv_color_hex(FACE_COLOR_DIM), LV_PART_MAIN);
    lv_label_set_text(s_next_title, FACE_NEXT_TITLE);
    lv_obj_align(s_next_title, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_NEXT_TITLE_Y);

    s_next_name = lv_label_create(scr);
    if (s_next_name == NULL) {
        return face_abort(scr, "next prayer name label");
    }
    lv_obj_set_style_text_font(s_next_name, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_next_name, lv_color_hex(FACE_COLOR_TEXT), LV_PART_MAIN);
    lv_label_set_text(s_next_name, FACE_NEXT_PLACEHOLDER);
    lv_obj_align(s_next_name, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_NEXT_NAME_Y);
    snprintf(s_next_name_text, sizeof s_next_name_text, FACE_NEXT_PLACEHOLDER);

    s_next_count = lv_label_create(scr);
    if (s_next_count == NULL) {
        return face_abort(scr, "next prayer countdown label");
    }
    lv_obj_set_style_text_font(s_next_count, &lv_font_montserrat_40, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_next_count, lv_color_hex(FACE_COLOR_ACCENT), LV_PART_MAIN);
    lv_label_set_text(s_next_count, FACE_NEXT_PLACEHOLDER);
    lv_obj_align(s_next_count, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_NEXT_COUNT_Y);
    snprintf(s_next_count_text, sizeof s_next_count_text, FACE_NEXT_PLACEHOLDER);
    /* The countdown is the longest string in the band at the largest font: one
       line and a visible cut at the object edge if a future locale needs more
       room, never the label default's wrap into the card row. No width is set,
       so the label sizes to its text and cannot clip today. */
    lv_label_set_long_mode(s_next_count, LV_LABEL_LONG_CLIP);

    /* --- Status indicators: under the chips, right-aligned (Phase 2c-2) ---
       Speaker: the adhan mute state (LV_SYMBOL_MUTE vs LV_SYMBOL_VOLUME_MAX,
       Montserrat 16 -- both glyphs are in the FontAwesome5 subset of the
       shipped Montserrat data). Night lamp: a drawn dot, gold when the lamp is
       commanded on, a dim outline when the lamp is configured and dark. Both
       are created HIDDEN: an indicator whose feature is absent or not yet
       reported draws NOTHING, never an "off" state for hardware that is not
       there. */
    s_ind_audio = lv_label_create(scr);
    if (s_ind_audio == NULL) {
        return face_abort(scr, "speaker indicator");
    }
    lv_obj_set_style_text_font(s_ind_audio, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ind_audio, lv_color_hex(FACE_COLOR_DIM), LV_PART_MAIN);
    lv_label_set_text(s_ind_audio, "");
    lv_obj_align(s_ind_audio, LV_ALIGN_TOP_RIGHT, -FACE_PAD_X, FACE_IND_Y);
    lv_obj_add_flag(s_ind_audio, LV_OBJ_FLAG_HIDDEN);
    s_ind_audio_text[0] = '\0';

    s_ind_lamp = lv_obj_create(scr);
    if (s_ind_lamp == NULL) {
        return face_abort(scr, "night-lamp indicator");
    }
    lv_obj_set_size(s_ind_lamp, FACE_IND_LAMP_D, FACE_IND_LAMP_D);
    /* Right-aligned in its own fixed slot to the left of the speaker's slot so
       the dot does not move when the glyph changes width (8 px mute, 18 px
       volume-max), and centred in the Montserrat 16 line box beside it from the
       real line height: FACE_IND_Y + (18 - 12) / 2 = 155. */
    const lv_coord_t ind_lamp_y =
        (lv_coord_t)(FACE_IND_Y +
                     (lv_font_get_line_height(&lv_font_montserrat_16) -
                      FACE_IND_LAMP_D) / 2);
    lv_obj_align(s_ind_lamp, LV_ALIGN_TOP_RIGHT,
                 -(FACE_PAD_X + FACE_IND_SPEAKER_SLOT + FACE_IND_GAP),
                 ind_lamp_y);
    lv_obj_set_style_radius(s_ind_lamp, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_ind_lamp, 2, LV_PART_MAIN);
    lv_obj_set_style_border_opa(s_ind_lamp, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_ind_lamp, lv_color_hex(FACE_COLOR_DIM), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_ind_lamp, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ind_lamp, lv_color_hex(FACE_COLOR_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_shadow_width(s_ind_lamp, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_ind_lamp, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_ind_lamp, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ind_lamp, LV_OBJ_FLAG_HIDDEN);
    s_ind_lamp_have = false;
    s_ind_lamp_on = false;

    /* --- Card row: five equal-width cards along the bottom -------------- */
    lv_obj_t *row = lv_obj_create(scr);
    if (row == NULL) {
        return face_abort(scr, "card row");
    }
    lv_obj_set_size(row, lv_pct(100), FACE_CARD_ROW_H);
    lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -FACE_CARD_ROW_BOTTOM);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(row, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(row, FACE_PAD_X, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(row, FACE_CARD_GAP, LV_PART_MAIN);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    /* Flex, not percentages: LV_FLEX_GROW splits what the row has left after
       the padding and the gaps, so the five cards stay equal at any width. */
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        lv_obj_t *card = lv_obj_create(row);
        if (card == NULL) {
            return face_abort(scr, "prayer card");
        }
        lv_obj_set_height(card, lv_pct(100));
        lv_obj_set_flex_grow(card, 1);
        /* bg_color, bg_opa, border_color, border_width, radius -- and the same
           LV_OPA_COVER reasoning as the screen: a card that let the theme show
           through would be grey, not #1F2C46. */
        lv_obj_set_style_bg_color(card, lv_color_hex(FACE_COLOR_CARD_BG), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_color(card, lv_color_hex(FACE_COLOR_CARD_EDGE),
                                      LV_PART_MAIN);
        lv_obj_set_style_border_opa(card, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(card, 10, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(card, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(card, FACE_CARD_PAD_H, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(card, FACE_CARD_PAD_V, LV_PART_MAIN);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        s_card[i] = card;

        /* The name, and under it the adhan time. The name is kept: the
           highlight in face_apply_highlight() recolours it. */
        s_card_name[i] = lv_label_create(card);
        if (s_card_name[i] == NULL) {
            return face_abort(scr, "card name label");
        }
        lv_obj_set_style_text_font(s_card_name[i], &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_style_text_color(s_card_name[i], lv_color_hex(FACE_COLOR_TEXT), LV_PART_MAIN);
        lv_label_set_text(s_card_name[i], s_prayer_name[i]);
        /* ADHAN layout row (derived, not literal): the name row of the centred
           name + time block (face_card_adhan_rows). The iqamah layout moves it
           to FACE_CARD_NAME_Y_IQAMAH in face_apply_layout_mode. */
        lv_obj_align(s_card_name[i], LV_ALIGN_TOP_MID, 0, s_adhan_name_y);

        /* The primary time row: Montserrat 16 in BOTH layouts since Phase
           2c-2 (the jamat in IQAMAH, the adhan in ADHAN). The measured content
           width of a card is 76-79 px (FACE_CARD_PAD_H above) and the worst
           12-hour string at 14 px ("10:48 AM") is only 63 px, so the row was
           promoted: the largest size that fits is 16 (74 px worst case,
           "10:00 AM"), which is why this row is Montserrat 16 everywhere and
           the 14 px face remains on the name and the IQAMAH sub-row. */
        s_card_time[i] = lv_label_create(card);
        if (s_card_time[i] == NULL) {
            return face_abort(scr, "card time label");
        }
        lv_obj_set_style_text_font(s_card_time[i], &lv_font_montserrat_16, LV_PART_MAIN);
        lv_obj_set_style_text_color(s_card_time[i], lv_color_hex(FACE_COLOR_TEXT), LV_PART_MAIN);
        /* pad_all 0 and CLIP, set here and on the adhan sub below, both
           explicit rather than left to the theme and to the label default.
           The label constructor sets LV_LABEL_LONG_WRAP (lv_label.c:717): if
           the label's width is ever constrained, a 1 px overshoot folds the
           time onto a second line inside the 70 px card, straight into the
           adhan row. LV_LABEL_LONG_DOT is not the answer either: it acts only
           once the text is taller than its box (it lets that wrap happen) and
           then writes '.' over the tail -- a truncated time shown as a time.
           CLIP keeps exactly one line and cuts at the object edge, a
           bench-visible defect rather than a misread time; face_log_fit() at
           the end of init measures the 74 px worst case against the narrowest
           highlighted card's content width and warns below 2 px. pad_all 0
           keeps the measured text width equal to the box the card gives it: a
           theme padding would move the text off the measured geometry without
           moving the measurement. */
        lv_obj_set_style_pad_all(s_card_time[i], 0, LV_PART_MAIN);
        lv_label_set_long_mode(s_card_time[i], LV_LABEL_LONG_CLIP);
        lv_label_set_text(s_card_time[i], FACE_CARD_PLACEHOLDER);
        /* ADHAN layout row (derived): the time row of the centred block. An
           iqamah boot moves it to FACE_CARD_JAMAT_Y (20) in
           face_apply_layout_mode. */
        lv_obj_align(s_card_time[i], LV_ALIGN_TOP_MID, 0, s_adhan_time_y);
        snprintf(s_card_time_text[i], sizeof s_card_time_text[i],
                 FACE_CARD_PLACEHOLDER);

        /* The secondary row: the adhan under the jamat in the iqamah layout.
           Created HIDDEN because the tree is built in the adhan geometry and
           restyled at the end of init when the requested mode is iqamah; the
           text is kept in step either way (face_apply_times). Dimmer than the
           jamat so the hierarchy reads at a glance. */
        s_card_sub[i] = lv_label_create(card);
        if (s_card_sub[i] == NULL) {
            return face_abort(scr, "card adhan label");
        }
        lv_obj_set_style_text_font(s_card_sub[i], &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_style_text_color(s_card_sub[i], lv_color_hex(FACE_COLOR_DIM), LV_PART_MAIN);
        /* Same pad_all 0 / CLIP as the primary row above: the adhan's worst
           string at 14 px ("10:48 AM") is 63 px against the same 76 px
           highlighted content width, and the WRAP default is the same second
           line into the card edge. Logged as "adhan fit" by face_log_fit(). */
        lv_obj_set_style_pad_all(s_card_sub[i], 0, LV_PART_MAIN);
        lv_label_set_long_mode(s_card_sub[i], LV_LABEL_LONG_CLIP);
        lv_label_set_text(s_card_sub[i], FACE_CARD_PLACEHOLDER);
        lv_obj_align(s_card_sub[i], LV_ALIGN_TOP_MID, 0, FACE_CARD_ADHAN_Y);
        lv_obj_add_flag(s_card_sub[i], LV_OBJ_FLAG_HIDDEN);
        snprintf(s_card_sub_text[i], sizeof s_card_sub_text[i],
                 FACE_CARD_PLACEHOLDER);
    }

    /* Start in the layout this boot asked for. The tree above was built in the
       adhan geometry, which an adhan boot keeps untouched, so the call is a
       no-op for it; an iqamah boot restyles the five cards here. The
       face_apply_times() call that follows syncs the per-card rows with the
       empty snapshot: before the first snapshot no jamat is valid, so in
       IQAMAH the secondary rows stay hidden (a placeholder pair of "--:--"
       rows would say nothing) until a snapshot brings a valid jamat. It writes
       nothing (every cache already holds its placeholder). */
    face_apply_layout_mode(mode);
    face_apply_times();

    s_screen = scr;
    s_owner = xTaskGetCurrentTaskHandle();
    s_built = true;
    /* The task-handle record is what makes the update functions safe: from
       here on a caller that is not lvgl_task is refused instead of writing
       into the tree (see face_on_owner_task). */
    face_log_screen_identity(scr, disp, s_clock);
    /* Which sensors this board advertises, so a bench log says why the chips
       stay hidden: the ES3C40P rig has no sensor fitted (PDL_HAS_SENSOR_* are
       all 0 in pdl_pins_es3c40p.h) and sensor_get_*() therefore answers false
       for ever -- hiding is the correct render, not a fault. */
    ESP_LOGI(TAG, "prayer face built: clock 40 px, status 20 px, %d cards, "
                  "Gregorian + Hijri dates, next-prayer block; sensor chips, "
                  "speaker and lamp indicators hidden until their source "
                  "reports (board: SHT4x=%d, BME280=%d, I2S DOUT=%d, "
                  "WS2812B DIN=%d)",
             (int)SVC_CONFIG_PRAYER_COUNT, (int)PDL_HAS_SENSOR_SHT4X,
             (int)PDL_HAS_SENSOR_BME280, (int)PDL_PIN_I2S_DOUT,
             (int)PDL_PIN_WS2812B_DIN);
    /* Which indicator rows this board can ever draw, and at which y: the same
       bench-log role the sensor line above has for the chips. The pin values
       are the board header's (pdl_pins.h): either at -1 means the feature is
       not fitted and lvgl_port.c never reports it, so the indicator stays
       hidden for ever -- by design, not a fault. */
    ESP_LOGI(TAG, "status indicators: speaker y=%d slot=%d (I2S DOUT pin %d), "
                  "lamp y=%d d=%d right offset=%d (WS2812B DIN pin %d); next "
                  "block y=%d/%d/%d",
             (int)FACE_IND_Y, (int)FACE_IND_SPEAKER_SLOT, (int)PDL_PIN_I2S_DOUT,
             (int)ind_lamp_y, (int)FACE_IND_LAMP_D,
             (int)(FACE_PAD_X + FACE_IND_SPEAKER_SLOT + FACE_IND_GAP),
             (int)PDL_PIN_WS2812B_DIN, (int)FACE_NEXT_TITLE_Y,
             (int)FACE_NEXT_NAME_Y, (int)FACE_NEXT_COUNT_Y);
    /* The layout actually drawn. On an iqamah boot the first usable snapshot
       with no jamat at all degrades it to adhan and logs why
       (face_layout_choose); this line is the pair to ui_face's "face mode:"
       line in ui_face_mode_load(). */
    ESP_LOGI(TAG, "face layout: requested %s, drawn %s",
             ui_face_mode_name(s_requested_mode),
             ui_face_mode_name(s_layout_mode));
    /* The two measured lines: the card fit against the real (laid-out) card
       widths, and the LVGL heap the tree leaves free for 2c-2's hot swap.
       Both after the tree exists -- the fit read needs the flex widths and the
       heap read the settled allocations -- and both logged once. */
    face_log_fit(row);
    face_log_heap();
    return ESP_OK;
}

/* --- Updates (called from the LVGL task only) ----------------------------- */

esp_err_t ui_prayer_face_update_time(uint32_t epoch_sec)
{
    if (!s_built) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!face_on_owner_task(__func__)) {
        return ESP_ERR_INVALID_STATE;
    }

    const time_t epoch = (time_t)epoch_sec;
    struct tm local;
    if (localtime_r(&epoch, &local) == NULL) {
        ESP_LOGE(TAG, "localtime_r(%lu) failed", (unsigned long)epoch_sec);
        return ESP_FAIL;
    }

    /* 12-hour with seconds: the legacy face's hour convention
       (ui_producer.c:1735-1741: hour % 12 with midnight/noon as 12, then
       AM/PM) plus the seconds a wall panel wants. Two deliberate differences
       from that line: no leading zero on the hour, and a space before the
       meridiem ("9:05:00 AM" here, "9:05AM" there). localtime_r, not gmtime_r
       -- svc_time installs the POSIX TZ, so the C library applies the local
       offset and DST, the one place that knows them. */

    /* The C library's own formatter rather than a printf of tm_min/tm_sec:
       they are ints with no range the compiler can see, so "%02d" of either is
       a -Wformat-truncation warning (up to 11 digits into a 16-byte line) even
       though the values are 0..59 by definition. %I is the 12-hour hour, %M
       the minute, %S the second, %p the locale's AM/PM. Returns 0 if the
       result does not fit. */
    char buf[sizeof s_clock_text];
    if (strftime(buf, sizeof buf, "%I:%M:%S %p", &local) == 0) {
        ESP_LOGE(TAG, "strftime could not format epoch %lu",
                 (unsigned long)epoch_sec);
        return ESP_FAIL;
    }
    /* "%I" zero-pads ("09:05:00 AM"); the legacy face does not ("9:05"). The
       move shifts the text left over its own terminator: strlen() counts the
       terminator's offset, so index 1..strlen() covers the NUL. */
    if (buf[0] == '0') {
        memmove(buf, buf + 1, strlen(buf));
    }

    face_set_text(s_clock, s_clock_text, sizeof s_clock_text, buf);

    /* The local time-of-day the state machine compares the prayer windows
       against, taken from the same broken-down value the clock was just
       formatted from, so the status line and the clock can never disagree about
       what time it is. */
    s_now_tod = (uint32_t)local.tm_hour * 3600u + (uint32_t)local.tm_min * 60u +
                (uint32_t)local.tm_sec;
    s_now_ok = true;

    /* The Gregorian date, the string the legacy face prints
       (ui_producer.c:1754: "%a %d %b %Y"), in the header's right column. */
    char dbuf[FACE_DATE_TEXT_MAX];
    if (strftime(dbuf, sizeof dbuf, "%a %d %b %Y", &local) == 0) {
        ESP_LOGE(TAG, "strftime could not format the date for epoch %lu",
                 (unsigned long)epoch_sec);
    } else {
        face_set_text(s_date_greg, s_greg_text, sizeof s_greg_text, dbuf);
    }

    /* Either the time or the payload arriving can change the answer, so the
       status line and the highlight are re-derived here, on every poll. */
    face_refresh_status();
    return ESP_OK;
}

esp_err_t ui_prayer_face_update_prayers(const svc_prayer_engine_times_t *times)
{
    if (!s_built) {
        return ESP_ERR_INVALID_STATE;
    }
    if (times == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!face_on_owner_task(__func__)) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Keep the snapshot: the status line is re-derived from it on every clock
       poll (5 a second) and the payload changes once a day. */
    s_times = *times;

    /* Usable = every adhan time and every window end is a real number, and each
       window ends after it starts. A sentinel anywhere means the payload cannot
       drive the cards or the state machine: the cards go to "--:--", the status
       line back to its placeholder, and the sentinel is never rendered. */
    const uint32_t starts[SVC_CONFIG_PRAYER_COUNT] = {
        s_times.fajr_sec, s_times.dhuhr_sec, s_times.asr_sec,
        s_times.maghrib_sec, s_times.isha_sec,
    };
    const uint32_t ends[SVC_CONFIG_PRAYER_COUNT] = {
        s_times.sunrise_sec, s_times.asr_sec, s_times.maghrib_sec,
        s_times.isha_sec, s_times.midnight_sec,
    };
    bool ok = s_times.valid;
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        ok = ok && face_time_set(starts[i]) && face_time_set(ends[i]) &&
             (ends[i] > starts[i]);
    }
    s_times_ok = ok;

    if (!ok && !s_bad_payload_logged) {
        s_bad_payload_logged = true;
        ESP_LOGW(TAG, "prayer snapshot unusable (valid=%d, a time unset or a "
                      "window empty): cards stay on %s (logged once)",
                 (int)s_times.valid, FACE_CARD_PLACEHOLDER);
    }

    /* The layout follows the snapshot: an iqamah boot degrades to adhan when
       no jamat is valid -- unset or rejected by face_jamat_valid() alike
       (face_layout_choose, one warning) -- and comes back when a later
       snapshot carries a valid jamat. Before face_apply_times() and
       face_refresh_status(), which both read s_layout_mode. */
    face_apply_layout_mode(face_layout_choose());

    face_apply_times();
    face_refresh_status();
    return ESP_OK;
}

esp_err_t ui_prayer_face_update_sensors(bool have_temp_c, float temp_c,
                                        bool have_humidity, float humidity_pct)
{
    if (!s_built) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!face_on_owner_task(__func__)) {
        return ESP_ERR_INVALID_STATE;
    }

    /* A reading the part cannot produce is not a reading. The range is the
       narrower of the two parts the HAL drives (BME280: -40..85 C; SHT4x:
       -45..125 C, 0..100 %RH; the SHT4x driver clamps humidity itself,
       hal_sensor_sht4x.c:56-57). NaN fails both comparisons, so it is rejected
       here too. sensor_get_*() answers false with *out left at 0.0f, which is
       why the bool -- not the value -- decides whether a chip is drawn: a chip
       reading "0.0 C" would be a lie about the room. */
    if (have_temp_c && !(temp_c >= FACE_TEMP_MIN_C && temp_c <= FACE_TEMP_MAX_C)) {
        have_temp_c = false;
    }
    if (have_humidity && !(humidity_pct >= 0.0f && humidity_pct <= 100.0f)) {
        have_humidity = false;
    }

    char buf[FACE_TIME_TEXT_MAX];

    if (have_temp_c) {
        face_format_temp(temp_c, buf, sizeof buf);
        face_update_chip(s_chip_temp, s_temp_text, sizeof s_temp_text, true, buf);
    } else {
        face_update_chip(s_chip_temp, s_temp_text, sizeof s_temp_text, false, "");
    }

    if (have_humidity) {
        /* Whole percent: the reading's useful resolution and the format the
           legacy face's contract used for the same quantity. */
        snprintf(buf, sizeof buf, "%u%% RH",
                 (unsigned)(humidity_pct + 0.5f));
        face_update_chip(s_chip_hum, s_hum_text, sizeof s_hum_text, true, buf);
    } else {
        face_update_chip(s_chip_hum, s_hum_text, sizeof s_hum_text, false, "");
    }

    return ESP_OK;
}

esp_err_t ui_prayer_face_update_indicators(bool have_audio, bool audio_muted,
                                           bool have_lamp, bool lamp_on)
{
    if (!s_built) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!face_on_owner_task(__func__)) {
        return ESP_ERR_INVALID_STATE;
    }

    /* The speaker: the glyph -- LV_SYMBOL_MUTE when the adhan is OFF, else
       LV_SYMBOL_VOLUME_MAX -- through the same show/hide + compare helper the
       sensor chips use, so a repeated poll invalidates nothing. `have_audio`
       is false when the board has no I2S output pin or svc_config has not
       started: the label is then HIDDEN, never an "off" speaker for audio the
       board does not have. The glyphs are UTF-8, which is what the Montserrat
       fonts carry them in. */
    face_update_chip(s_ind_audio, s_ind_audio_text, sizeof s_ind_audio_text,
                     have_audio,
                     audio_muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);

    /* The night lamp: a drawn dot, hidden when the lamp is not configured or
       svc_led has not started (see face_update_lamp). */
    face_update_lamp(have_lamp, lamp_on);

    return ESP_OK;
}

#else /* !defined(PDL_UI_BACKEND_LVGL) */

/* Every board except the one that sets PDL_UI_BACKEND_LVGL (today: only
 * pdl_pins_es3c40p.h). An empty translation unit -- the same shape as
 * lvgl_port.c's #else arm. The API is not defined here and nothing on such a
 * board references it, so neither this object nor any LVGL archive member is
 * linked: the V4 image stays the pre-LVGL image byte for byte. */

#endif /* PDL_UI_BACKEND_LVGL */




