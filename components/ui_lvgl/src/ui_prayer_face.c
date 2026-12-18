/* --------------------------------------------------------------------------
 * ui_prayer_face.c -- the product prayer face (LVGL v8). Rig only.
 *
 * LVGL_MIGRATION_PLAN.md P2, skeleton half (P2a): the panel is the product
 * screen -- deep navy background, a large clock, a status line, and a row of
 * five card stubs -- but it carries no data yet. The clock is written through
 * ui_prayer_face_update_time(); the cards and the status line wait for the
 * event-bus wiring of Phase 2b.
 *
 * The whole body sits under the same board guard lvgl_port.c uses, so on V4
 * this file is an empty translation unit and nothing here is linked: the V4
 * image does not move.
 *
 * Threading: everything in here runs on lvgl_task, the single owner of the
 * widget tree (plan section 5). LVGL is not thread-safe, so a Phase 2b event
 * subscriber on core 0 must hand its values to the LVGL task, not call these
 * functions itself: the init records the handle of the task that built the
 * face and every update refuses any other caller instead of corrupting the
 * tree.
 * -------------------------------------------------------------------------- */

#include "pdl_pins.h"

#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)

#include "ui_prayer_face.h"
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

/* Landscape 480x320: clock and status stacked top left, cards along the
 * bottom. All four are offsets from their anchor, so a different resolved
 * frame still lays out sensibly instead of clipping at a hard-coded size. */
#define FACE_PAD_X             20
#define FACE_CLOCK_Y           14
#define FACE_STATUS_Y          66
#define FACE_CARD_ROW_H        84
#define FACE_CARD_ROW_BOTTOM   14

/* --- Compile-time gates on the fonts this face names ---------------------- */

/* Three sizes, all from Kconfig (sdkconfig.defaults, LVGL's own entries):
 * 40 for the clock, 20 for the status line, 14 for the card names. LVGL's
 * Kconfig defaults only Montserrat 14, so naming a size that is off would be
 * an undeclared symbol; the error here says which CONFIG_ line is missing
 * instead of leaving a bare "lv_font_montserrat_40 undeclared". */
#if !LV_FONT_MONTSERRAT_14
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_14=y (card names)"
#endif
#if !LV_FONT_MONTSERRAT_20
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_20=y (status line)"
#endif
#if !LV_FONT_MONTSERRAT_40
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_40=y (clock)"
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
 * labels, and Phase 2b adds the card value labels beside them. */
static bool          s_built = false;
static TaskHandle_t  s_owner = NULL;
static lv_obj_t     *s_screen = NULL;
static lv_obj_t     *s_clock = NULL;
static lv_obj_t     *s_status = NULL;
static lv_obj_t     *s_card[SVC_CONFIG_PRAYER_COUNT];

/* The text already on the glass. lv_label_set_text() reallocates and
 * invalidates the object even when the new string is identical (lv_label.c
 * has no compare-and-return), so the face compares first: a repeated value
 * costs nothing and the 1 Hz clock tick redraws once a second, not once per
 * poll (plan section 3's dirty-zone floor). */
static char s_clock_text[16];
static char s_status_text[32];
static bool s_off_task_logged = false;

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

/* "12:59:59 PM" is 11 characters plus the NUL. */
_Static_assert(sizeof s_clock_text >= 12,
               "the clock line needs 11 characters and the terminator");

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
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        s_card[i] = NULL;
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

/* --- Init ----------------------------------------------------------------- */

esp_err_t ui_prayer_face_init(lv_disp_t *disp)
{
    if (s_built) {
        ESP_LOGE(TAG, "ui_prayer_face_init() called twice");
        return ESP_ERR_INVALID_STATE;
    }
    if (disp == NULL) {
        ESP_LOGE(TAG, "ui_prayer_face_init(): no display registered");
        return ESP_ERR_INVALID_ARG;
    }

    lv_obj_t *scr = lv_disp_get_scr_act(disp);
    if (scr == NULL) {
        ESP_LOGE(TAG, "ui_prayer_face_init(): the display has no screen");
        return ESP_ERR_INVALID_STATE;
    }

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
    lv_label_set_text(s_status, "Waiting for prayer times");
    lv_obj_align(s_status, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_STATUS_Y);
    snprintf(s_status_text, sizeof s_status_text, "Waiting for prayer times");

    /* --- Card row: five equal-width stubs along the bottom -------------- */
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
    lv_obj_set_style_pad_column(row, 8, LV_PART_MAIN);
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
        lv_obj_set_style_pad_all(card, 6, LV_PART_MAIN);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        s_card[i] = card;

        /* The name is the only content of a stub: the prayer time and the
           jamat line are Phase 2b (ui_prayer_face_update_prayers). */
        lv_obj_t *name = lv_label_create(card);
        if (name == NULL) {
            return face_abort(scr, "card name label");
        }
        lv_obj_set_style_text_font(name, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_style_text_color(name, lv_color_hex(FACE_COLOR_TEXT), LV_PART_MAIN);
        lv_label_set_text(name, s_prayer_name[i]);
        lv_obj_align(name, LV_ALIGN_TOP_MID, 0, 2);
    }

    s_screen = scr;
    s_owner = xTaskGetCurrentTaskHandle();
    s_built = true;
    /* The task-handle record is what makes the update functions safe: from
       here on a caller that is not lvgl_task is refused instead of writing
       into the tree (see face_on_owner_task). */
    face_log_screen_identity(scr, disp, s_clock);
    ESP_LOGI(TAG, "prayer face built: clock 40 px, status 20 px, %d cards "
                  "(placeholders; data arrives in Phase 2b)",
             (int)SVC_CONFIG_PRAYER_COUNT);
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

    if (strcmp(buf, s_clock_text) != 0) {
        lv_label_set_text(s_clock, buf);
        snprintf(s_clock_text, sizeof s_clock_text, "%s", buf);
    }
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

    /* Phase 2a: nothing is drawn from the payload yet, and the return says so.
       ESP_ERR_NOT_SUPPORTED rather than ESP_OK, so a caller cannot believe it
       put the times on the glass. Phase 2b replaces this body with the card and
       status-line writes from the same payload -- which already carries
       everything they need: fajr/dhuhr/asr/maghrib/isha_sec (the adhan times),
       jamat_sec[] / jamat_tomorrow_sec[] for the jamat lines, and sunrise_sec /
       sunset_sec for the Fajr-window rule (TASK 0 audit,
       svc_prayer_engine_service.h:80-81; both are raw engine output with no
       adhan offset applied). */
    static bool s_placeholder_logged = false;
    if (!s_placeholder_logged) {
        s_placeholder_logged = true;
        ESP_LOGW(TAG, "prayer payload not drawn yet (Phase 2b); sunrise_sec=%lu "
                      "sunset_sec=%lu (logged once)",
                 (unsigned long)times->sunrise_sec,
                 (unsigned long)times->sunset_sec);
    }
    return ESP_ERR_NOT_SUPPORTED;
}

#else /* !defined(PDL_UI_BACKEND_LVGL) */

/* Every board except the one that sets PDL_UI_BACKEND_LVGL (today: only
 * pdl_pins_es3c40p.h). An empty translation unit -- the same shape as
 * lvgl_port.c's #else arm. The API is not defined here and nothing on such a
 * board references it, so neither this object nor any LVGL archive member is
 * linked: the V4 image stays the pre-LVGL image byte for byte. */

#endif /* PDL_UI_BACKEND_LVGL */




