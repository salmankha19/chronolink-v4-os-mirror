/* --------------------------------------------------------------------------
 * ui_menu.c -- touch menu overlay + Device Info screen. Rig only
 * (`PDL_UI_BACKEND_LVGL`).
 *
 * App band (layer 6). The whole contract is in ui_menu.h: what opens and closes
 * the overlay, what each button calls, why the overlay is an object on LVGL's
 * top layer instead of a screen, and why every entry point must be called from
 * the LVGL task. This file is the implementation of that contract and the place
 * to look for the geometry.
 *
 * ONE SOURCE OF TRUTH PER BUTTON. Every control has a rect function
 * (menu_close_rect(), menu_step_rect(), menu_wide_rect(), ...) and the SAME
 * function gives the rectangle to lv_obj_set_pos()/lv_obj_set_size() AND to the
 * hit test (s_rect[]). The two can therefore never drift apart, the shape
 * ui_producer.c's Slice 2c control page uses (control_layout()).
 *
 * The whole body is under the board guard: on V4 this file is an empty
 * translation unit, lvgl_port.c never calls it there, and the link pulls no
 * member of this object -- `nm` on the V4 image carries no ui_menu symbol.
 * -------------------------------------------------------------------------- */

#include "pdl_pins.h"

#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)

#include "ui_menu.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"            /* esp_app_get_description(): version + build */
#include "esp_log.h"
#include "lvgl.h"
#include "svc_audio.h"               /* svc_audio_play_asset(): Test adhan */
#include "svc_backlight.h"           /* svc_backlight_get_percent/_set_percent */
#include "svc_config.h"              /* adhan_mode / adhan_volume / led_mode /
                                        hijri_offset_days + the Hijri date */
#include "svc_http.h"                /* svc_http_get_api_token(): the token */
#include "svc_led.h"                 /* svc_led_set_mode(): the night-lamp kick */
#include "svc_network.h"             /* svc_network_get_ip_str(): the IP */
#include "svc_time.h"                /* svc_time_get_snapshot(): the Hijri row's date */

static const char *TAG = "ui_menu";

/* --- Compile-time gates --------------------------------------------------- */

/* The four Montserrat sizes this file names. They are pinned in
 * sdkconfig.defaults (Phase 2a onwards); a missing line is a one-line fix, not
 * an undeclared-symbol puzzle in lvgl.h -- the same gate ui_prayer_face.c
 * applies to its own fonts. */
#if !LV_FONT_MONTSERRAT_12
#error "ui_menu.c needs CONFIG_LV_FONT_MONTSERRAT_12=y (captions, hints, status line)"
#endif
#if !LV_FONT_MONTSERRAT_14
#error "ui_menu.c needs CONFIG_LV_FONT_MONTSERRAT_14=y (row labels, button labels)"
#endif
#if !LV_FONT_MONTSERRAT_16
#error "ui_menu.c needs CONFIG_LV_FONT_MONTSERRAT_16=y (IP line, token, values)"
#endif
#if !LV_FONT_MONTSERRAT_20
#error "ui_menu.c needs CONFIG_LV_FONT_MONTSERRAT_20=y (page title, - / + glyphs)"
#endif

/* The Device Info QR is lv_qrcode (CONFIG_LV_USE_QRCODE). lvgl_port.c gates the
 * same symbol for its setup screen; it is gated here too so this file cannot be
 * the one that breaks the build if that screen is ever removed. */
#if !LV_USE_QRCODE
#error "ui_menu.c's Device Info QR needs CONFIG_LV_USE_QRCODE=y (LVGL's default is n -- add it to sdkconfig.defaults and delete the persisted sdkconfig.<env>)"
#endif

/* --- Palette -------------------------------------------------------------- */

/* The face's palette (ui_prayer_face.c FACE_COLOR_*, not exported by its
 * header), restated here and in lvgl_port.c's setup screen so the sheet and the
 * panel it opens over are the same instrument. */
#define UI_MENU_COLOR_BG          0x0B101Bu  /* --night    the sheet    */
#define UI_MENU_COLOR_SURFACE3    0x1F2C46u  /* --surface3 button face  */
#define UI_MENU_COLOR_LINE        0x26355Au  /* --line     button edge  */
#define UI_MENU_COLOR_LINE2       0x33456Fu  /* --line2    header button */
#define UI_MENU_COLOR_GOLD        0xF5B041u  /* --gold     accent, token */
#define UI_MENU_COLOR_CYAN        0x4CC9F0u  /* --cyan     the values    */
#define UI_MENU_COLOR_PAPER       0xF8FAFCu  /* --paper    primary text  */
#define UI_MENU_COLOR_MUTED       0x93A6C4u  /* --muted    secondary     */
#define UI_MENU_COLOR_SLATE       0x5F7398u  /* --slate    captions      */
#define UI_MENU_COLOR_QR_DARK     0x000000u  /* the QR's dark modules    */
#define UI_MENU_COLOR_QR_LIGHT    0xFFFFFFu  /* its light field + card   */

/* --- Gesture timing ------------------------------------------------------- */

#define UI_MENU_LONG_PRESS_MS      500u
#define UI_MENU_AUTOCLOSE_MS       10000u
#define UI_MENU_TAP_SLOP            24     /* px of MOVE that cancels a press */
#define UI_MENU_CORNER_W            50     /* top-right trigger: 50 x 50 px   */
#define UI_MENU_CORNER_H            50

/* One tap of a - / + button moves the value by this many percent: ten taps
 * across the whole 0..100 range, which is the coarsest step that still lets a
 * user reach any value in ten taps and the finest that does not need a slider
 * (no LVGL input device is registered, so a drag would be this file's job). */
#define UI_MENU_STEP_PCT            10

/* Both thresholds are FreeRTOS tick conversions, and pdMS_TO_TICKS() rounds
 * DOWN: at CONFIG_FREERTOS_HZ=100 a threshold below one tick would become 0 and
 * the comparison would fire on every iteration. Gate that, the way lvgl_port.c
 * gates its own periods. */
_Static_assert(pdMS_TO_TICKS(UI_MENU_LONG_PRESS_MS) > 0,
               "UI_MENU_LONG_PRESS_MS is 0 ticks at this configTICK_RATE_HZ");
_Static_assert(pdMS_TO_TICKS(UI_MENU_AUTOCLOSE_MS) > 0,
               "UI_MENU_AUTOCLOSE_MS is 0 ticks at this configTICK_RATE_HZ");

/* --- Layout --------------------------------------------------------------- */

/* The overlay root's background opacity, on LVGL's 0..255 scale: 240/255 is
 * 94 % opaque. It was 204 (LV_OPA_80, 80 %) and the rig bench found the clock
 * face still competing with the sheet -- the face's bright text read through
 * the rows and the buttons did not stand out. 240 leaves the face as a faint
 * background (6 % of it) and keeps the sheet an overlay rather than a screen:
 * below LV_OPA_COVER (255), so the clock is still visibly ticking behind it.
 * Named as a number, and asserted into the (LV_OPA_90, LV_OPA_COVER] band,
 * because the log prints the number: an LVGL "LV_OPA_80"-style name reads like
 * a percentage to anyone without lv_color.h open. */
#define UI_MENU_ROOT_OPA          240
_Static_assert(UI_MENU_ROOT_OPA > LV_OPA_90 && UI_MENU_ROOT_OPA <= LV_OPA_COVER,
               "UI_MENU_ROOT_OPA must be near-opaque (above LV_OPA_90) and "
               "never exceed LV_OPA_COVER");

/* The sheet is laid out for the rig's 480 x 320 frame, the frame the prayer
 * face is measured against (ui_prayer_face.c FACE_PANEL_W/H). The x of anything
 * right-aligned is derived from the frame the display actually reports
 * (lv_disp_get_hor_res), so a different width moves the right-hand column and
 * the corner trigger rather than cutting them off; the y column is fixed and
 * gated below. */
#define UI_MENU_PANEL_W           480
#define UI_MENU_PANEL_H           320

#define UI_MENU_MARGIN             16
#define UI_MENU_TITLE_Y             8
#define UI_MENU_CLOSE_Y             6
#define UI_MENU_CLOSE_W            88
#define UI_MENU_CLOSE_H            34

/* Main page: seven rows, 32 px high with 4 px of air. Labels in the left
 * column (x = 16), the controls from x = 180. Rows 0, 1 and 6 are a
 * -, value, + group; rows 2..5 are one wide button each. The air is what paid
 * for the seventh row (Hijri date, 2026-12-26): it was 6 px while there were
 * six rows, and 44 + 6 x 36 + 32 = 292 still clears the status line, which
 * moved down 24 px to 296 to keep every row 32 px tall (28 px rows would have
 * shrunk every touch target for 4 px of bottom margin). The frame, the header
 * and the Device Info page's own geometry are unchanged. */
#define UI_MENU_ROW_Y0             44
#define UI_MENU_ROW_H              32
#define UI_MENU_ROW_STEP           36     /* row height + 4 px air */
#define UI_MENU_ROW_COUNT           7
#define UI_MENU_ROW_HIJRI           6     /* the last row: the Hijri date */
#define UI_MENU_ROW_LABEL_X        16
#define UI_MENU_ROW_LABEL_DY        8     /* (32 - 16) / 2, the M14 line box */
#define UI_MENU_CTRL_X            180
#define UI_MENU_STEP_W             48
#define UI_MENU_VALUE_W            80
#define UI_MENU_VALUE_DY            8     /* (32 - 16) / 2, the M16 line box */
#define UI_MENU_WIDE_W            140

/* The Hijri row's value box. Its value is a DATE ("15 Dhul Hijjah 1448" is 19
 * characters), not a percentage, so the box is the wide-button width and the +
 * button moves right with it: 180 + 48 + 140 + 48 = 416, 48 px inside the
 * 464 px right margin (asserted below). Montserrat 14 is what makes 140
 * enough -- the same string at Montserrat 16 would not fit -- so this is the
 * one value in the sheet drawn at M14, and the label clips instead of wrapping
 * if a longer month name ever arrives. */
#define UI_MENU_HIJRI_VALUE_W     UI_MENU_WIDE_W

#define UI_MENU_STATUS_Y          296
#define UI_MENU_BTN_RADIUS          6

/* Device Info page. The full-width lines (IP, firmware, build) sit above the
 * QR card; the token block is the left column, 242 px wide, clear of the card
 * by 8 px (gated below). */
#define UI_MENU_INFO_IP_Y          44
#define UI_MENU_INFO_FW_Y          72
#define UI_MENU_INFO_BUILD_Y       92
#define UI_MENU_INFO_CAP_Y        120
#define UI_MENU_INFO_TOK_Y        138
#define UI_MENU_INFO_HINT_Y       168
#define UI_MENU_INFO_BACK_Y       262
#define UI_MENU_INFO_BACK_W       110
#define UI_MENU_INFO_BACK_H        32
#define UI_MENU_INFO_TEXT_W       242
#define UI_MENU_INFO_COL_GAP        8

/* The QR: 174 px is 29 modules (version 3, ECC M, byte mode holds 42 bytes and
 * "CHRONOLINK_TOKEN:" + 16 hex needs 33) at 6 px per module with no slack --
 * 174 / 29 = 6 exactly, so lv_qrcode_update() leaves no inner margin and the
 * white card around it (12 px each side) is the quiet zone a scanner wants. */
#define UI_MENU_QR_SIZE           174
#define UI_MENU_QR_PAD             12
#define UI_MENU_QR_BOX            (UI_MENU_QR_SIZE + 2 * UI_MENU_QR_PAD)
#define UI_MENU_QR_Y              108

/* The token buffer and the QR payload buffer. 64 leaves room for a future
 * longer token (today's accessor copies a 17-byte array: 16 hex + NUL); the
 * payload is the 17-byte prefix + the buffer's capacity and a snprintf() that
 * does not fit is refused rather than truncated -- a truncated QR would encode
 * a DIFFERENT token, which is worse than no QR. */
#define UI_MENU_TOKEN_CAP          64
#define UI_MENU_QR_PAYLOAD_CAP    (17 + UI_MENU_TOKEN_CAP)
#define UI_MENU_QR_PREFIX         "CHRONOLINK_TOKEN:"

_Static_assert(UI_MENU_ROW_Y0 + (UI_MENU_ROW_COUNT - 1) * UI_MENU_ROW_STEP +
                   UI_MENU_ROW_H <= UI_MENU_STATUS_Y,
               "the last menu row must clear the status line");
_Static_assert(UI_MENU_ROW_HIJRI == UI_MENU_ROW_COUNT - 1,
               "UI_MENU_ROW_HIJRI must be the last row: menu_hijri_rect() places "
               "the Hijri controls at that index and the row count is what "
               "gates the sheet's height");
_Static_assert(UI_MENU_CTRL_X + 2 * UI_MENU_STEP_W + UI_MENU_HIJRI_VALUE_W <=
                   UI_MENU_PANEL_W - UI_MENU_MARGIN,
               "the Hijri row's + button must end inside the right margin");
_Static_assert(UI_MENU_STATUS_Y + 16 <= UI_MENU_PANEL_H,
               "the status line must sit inside the 320 px panel");
_Static_assert(UI_MENU_QR_Y + UI_MENU_QR_BOX <= UI_MENU_PANEL_H,
               "the QR card must end inside the 320 px panel");
_Static_assert(UI_MENU_INFO_BACK_Y + UI_MENU_INFO_BACK_H <= UI_MENU_PANEL_H,
               "the Back button must sit inside the 320 px panel");
_Static_assert(UI_MENU_INFO_TEXT_W <= UI_MENU_PANEL_W - 2 * UI_MENU_MARGIN -
                                          UI_MENU_QR_BOX - UI_MENU_INFO_COL_GAP,
               "the token column must clear the QR card by UI_MENU_INFO_COL_GAP");
_Static_assert(UI_MENU_LONG_PRESS_MS < UI_MENU_AUTOCLOSE_MS,
               "a held press must open the menu long before the sheet could "
               "auto-dismiss");

/* The one asset Test adhan plays. svc_audio.h exports no path macro (the v1
 * asset is svc_audio.c's private AUDIO_ASSET_PATH, and audio_test.c restates
 * the same literal as AUDIO_TEST_ADHAN_ASSET); this is the third and last
 * restatement -- one literal, three callers, no second source for the fact. */
#define UI_MENU_ADHAN_ASSET       "/storage/adhan.mp3"

/* --- Buttons -------------------------------------------------------------- */

/* One id per control. The two Close buttons exist once per page (the header
 * button is rebuilt with each page), so each page's header Close has its own
 * id -- a hit test can never match a rect the page it is on does not own. */
typedef enum {
    UI_MENU_BTN_NONE = -1,
    UI_MENU_BTN_BL_DOWN = 0,
    UI_MENU_BTN_BL_UP,
    UI_MENU_BTN_VOL_DOWN,
    UI_MENU_BTN_VOL_UP,
    UI_MENU_BTN_MODE,
    UI_MENU_BTN_LAMP,
    UI_MENU_BTN_TEST,
    UI_MENU_BTN_INFO,
    UI_MENU_BTN_HIJRI_DOWN,
    UI_MENU_BTN_HIJRI_UP,
    UI_MENU_BTN_MAIN_CLOSE,
    UI_MENU_BTN_INFO_BACK,
    UI_MENU_BTN_INFO_CLOSE,
    UI_MENU_BTN_COUNT
} ui_menu_btn_t;

typedef enum {
    UI_MENU_PAGE_NONE = 0,   /* the overlay is not on the glass */
    UI_MENU_PAGE_MAIN,
    UI_MENU_PAGE_INFO,
} ui_menu_page_t;

typedef struct {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
} ui_menu_rect_t;

/* Half-open on every edge, so two buttons that share an edge can never both
 * claim a point -- the same rule ui_producer.c's rect_hit() uses. Compared as
 * int: the payload's coordinates are unsigned and a rect may start at 0. */
static bool menu_rect_hit(const ui_menu_rect_t *r, uint16_t x, uint16_t y)
{
    return (int)x >= (int)r->x && (int)x < (int)r->x + (int)r->w &&
           (int)y >= (int)r->y && (int)y < (int)r->y + (int)r->h;
}

/* --- Rect functions (the one source of truth per control) ----------------- */

static int menu_row_y(int row)
{
    return UI_MENU_ROW_Y0 + row * UI_MENU_ROW_STEP;
}

/* The header's Close button: pinned to the right edge of the frame the display
 * reports, so a different width moves it instead of clipping it. */
static ui_menu_rect_t menu_close_rect(lv_coord_t hor)
{
    const ui_menu_rect_t r = {
        .x = (int16_t)(hor - UI_MENU_MARGIN - UI_MENU_CLOSE_W),
        .y = UI_MENU_CLOSE_Y,
        .w = UI_MENU_CLOSE_W,
        .h = UI_MENU_CLOSE_H,
    };
    return r;
}

/* Row 0 (backlight) and row 1 (adhan volume): [ - ] [ value ] [ + ]. */
static ui_menu_rect_t menu_step_rect(int row, bool up)
{
    const ui_menu_rect_t r = {
        .x = (int16_t)(up ? (UI_MENU_CTRL_X + UI_MENU_STEP_W + UI_MENU_VALUE_W)
                          : UI_MENU_CTRL_X),
        .y = (int16_t)menu_row_y(row),
        .w = UI_MENU_STEP_W,
        .h = UI_MENU_ROW_H,
    };
    return r;
}

static ui_menu_rect_t menu_value_rect(int row)
{
    const ui_menu_rect_t r = {
        .x = (int16_t)(UI_MENU_CTRL_X + UI_MENU_STEP_W),
        .y = (int16_t)(menu_row_y(row) + UI_MENU_VALUE_DY),
        .w = UI_MENU_VALUE_W,
        .h = 16,
    };
    return r;
}

/* Rows 2..5: one wide button each (adhan mode, night lamp, test adhan,
 * device info). */
static ui_menu_rect_t menu_wide_rect(int row)
{
    const ui_menu_rect_t r = {
        .x = UI_MENU_CTRL_X,
        .y = (int16_t)menu_row_y(row),
        .w = UI_MENU_WIDE_W,
        .h = UI_MENU_ROW_H,
    };
    return r;
}

/* Row 6 (Hijri date): the step layout of rows 0 and 1 at the wide value width
 * -- [ - ] [ date ] [ + ]. Both the + button and the value box are derived
 * from UI_MENU_HIJRI_VALUE_W here, so neither is positioned twice. */
static ui_menu_rect_t menu_hijri_rect(bool up)
{
    const ui_menu_rect_t r = {
        .x = (int16_t)(up ? (UI_MENU_CTRL_X + UI_MENU_STEP_W + UI_MENU_HIJRI_VALUE_W)
                          : UI_MENU_CTRL_X),
        .y = (int16_t)menu_row_y(UI_MENU_ROW_HIJRI),
        .w = UI_MENU_STEP_W,
        .h = UI_MENU_ROW_H,
    };
    return r;
}

static ui_menu_rect_t menu_hijri_value_rect(void)
{
    const ui_menu_rect_t r = {
        .x = (int16_t)(UI_MENU_CTRL_X + UI_MENU_STEP_W),
        .y = (int16_t)(menu_row_y(UI_MENU_ROW_HIJRI) + UI_MENU_VALUE_DY),
        .w = UI_MENU_HIJRI_VALUE_W,
        .h = 16,
    };
    return r;
}

static ui_menu_rect_t menu_info_back_rect(void)
{
    const ui_menu_rect_t r = {
        .x = UI_MENU_MARGIN,
        .y = UI_MENU_INFO_BACK_Y,
        .w = UI_MENU_INFO_BACK_W,
        .h = UI_MENU_INFO_BACK_H,
    };
    return r;
}

static ui_menu_rect_t menu_qr_box_rect(lv_coord_t hor)
{
    const ui_menu_rect_t r = {
        .x = (int16_t)(hor - UI_MENU_MARGIN - UI_MENU_QR_BOX),
        .y = UI_MENU_QR_Y,
        .w = UI_MENU_QR_BOX,
        .h = UI_MENU_QR_BOX,
    };
    return r;
}

/* --- State ---------------------------------------------------------------- */

/* The task that owns the widget tree (ui_menu_init()). NULL until then, and a
 * NULL owner refuses every call: a menu that was never initialised is a wiring
 * bug in lvgl_port.c, not a menu to serve. */
static TaskHandle_t s_owner = NULL;
static bool s_off_task_logged = false;

static lv_obj_t *s_root = NULL;    /* the sheet on the top layer           */
static lv_obj_t *s_body = NULL;    /* s_root's one child; rebuilt per page */
static ui_menu_page_t s_page = UI_MENU_PAGE_NONE;

/* The hit rects of the page that is up. Zeroed for every button the page does
 * not build, and a zero rect can never be hit (w = h = 0). */
static ui_menu_rect_t s_rect[UI_MENU_BTN_COUNT];

/* The live handles the value refreshers write (main page only; NULL on the
 * info page, which is a still picture of the services). */
static lv_obj_t *s_lbl_bl = NULL;
static lv_obj_t *s_lbl_vol = NULL;
static lv_obj_t *s_lbl_mode = NULL;
static lv_obj_t *s_lbl_lamp = NULL;
static lv_obj_t *s_lbl_hijri = NULL;   /* the Hijri DATE, not an offset */
static lv_obj_t *s_lbl_status = NULL;

/* Gesture state, written and read only on the LVGL task. */
static bool       s_press = false;      /* a DOWN is tracked as a candidate  */
static bool       s_long_fired = false; /* this press already opened the menu */
static uint16_t   s_down_x = 0;
static uint16_t   s_down_y = 0;
static TickType_t s_down_tick = 0;
static TickType_t s_activity_tick = 0;  /* last touch event / open time      */

/* --- Owner-task check ------------------------------------------------------ */

/* The menu's copy of ui_prayer_face.c's face_on_owner_task(): one warning per
 * boot, because a wrong-task caller is a wiring bug in the caller and not an
 * event worth a log line per frame. */
static esp_err_t menu_off_task(const char *fn)
{
    if (!s_off_task_logged) {
        s_off_task_logged = true;
        ESP_LOGW(TAG, "%s called off the LVGL task: refused (logged once; "
                      "LVGL is single-owner, plan section 5)", fn);
    }
    return ESP_ERR_INVALID_STATE;
}

static bool menu_on_owner(const char *fn)
{
    if (s_owner != NULL && xTaskGetCurrentTaskHandle() == s_owner) {
        return true;
    }
    (void)menu_off_task(fn);
    return false;
}

/* --- Small helpers --------------------------------------------------------- */

/* Free bytes in the LVGL pool, logged at every open and close so the bench can
 * read the sheet's cost and its return (ui_menu.h, "LVGL HEAP"). Same format as
 * ui_prayer_face.c face_log_heap(). */
static void menu_log_heap(const char *what)
{
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    ESP_LOGI(TAG, "%s: lvgl heap free %lu B of %lu B (biggest block %lu B, "
                  "used %u%%, frag %u%%, %lu allocs)",
             what, (unsigned long)mon.free_size, (unsigned long)mon.total_size,
             (unsigned long)mon.free_biggest_size, (unsigned)mon.used_pct,
             (unsigned)mon.frag_pct, (unsigned long)mon.used_cnt);
}

/* A label with the sheet's own typography: the given font and colour, no pad,
 * no background, no shadow (the theme's label defaults are not relied on). The
 * same helper shape as ui_prayer_face.c face_make_label(). */
static lv_obj_t *menu_make_label(lv_obj_t *parent, const lv_font_t *font,
                                 uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    if (l == NULL) {
        return NULL;
    }
    lv_obj_set_style_text_font(l, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(l, lv_color_hex(color), LV_PART_MAIN);
    lv_obj_set_style_pad_all(l, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(l, 0, LV_PART_MAIN);
    lv_label_set_text(l, (text != NULL) ? text : "");
    return l;
}

/* A plain styled box at a rect: every theme style is stripped first (a theme
 * object would bring its own pad, radius and shadow), then the sheet's own
 * colours are applied. `border` 0 means no border -- the QR's white card has
 * none, the buttons do. Not scrollable: nothing on this sheet scrolls. */
static lv_obj_t *menu_make_box(lv_obj_t *parent, const ui_menu_rect_t *r,
                               uint32_t bg, uint32_t border, lv_coord_t radius)
{
    lv_obj_t *b = lv_obj_create(parent);
    if (b == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, r->w, r->h);
    lv_obj_set_pos(b, r->x, r->y);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(b, radius, LV_PART_MAIN);
    if (border != 0) {
        lv_obj_set_style_border_color(b, lv_color_hex(border), LV_PART_MAIN);
        lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
    }
    return b;
}

/* A button: a bordered box with one centred label. The label is handed back
 * when the caller needs to rewrite it (the adhan-mode button). On failure the
 * caller returns false and the page (and the overlay) is deleted -- a
 * half-built button is never left on the glass to be hit-tested. */
static lv_obj_t *menu_make_button(lv_obj_t *parent, const ui_menu_rect_t *r,
                                  uint32_t bg, const char *text,
                                  const lv_font_t *font, uint32_t fg,
                                  lv_obj_t **label_out)
{
    lv_obj_t *b = menu_make_box(parent, r, bg, UI_MENU_COLOR_LINE,
                                UI_MENU_BTN_RADIUS);
    if (b == NULL) {
        return NULL;
    }
    lv_obj_t *l = menu_make_label(b, font, fg, text);
    if (l == NULL) {
        return NULL;
    }
    lv_obj_center(l);
    if (label_out != NULL) {
        *label_out = l;
    }
    return b;
}

/* A one-line label with a fixed slot width. Anything longer than the slot is
 * DOTTED rather than wrapped: a wrapped firmware string would grow a second
 * line over the token block below it. */
static lv_obj_t *menu_make_line(lv_obj_t *parent, const lv_font_t *font,
                                uint32_t color, const char *text,
                                lv_coord_t w, lv_coord_t y)
{
    lv_obj_t *l = menu_make_label(parent, font, color, text);
    if (l == NULL) {
        return NULL;
    }
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(l, UI_MENU_MARGIN, y);
    return l;
}

/* --- Adhan mode names ------------------------------------------------------ */

/* Indexed by svc_config_adhan_mode_t. The order is the enum's, asserted, so a
 * new mode is a build error here instead of a wrong name on the glass. */
static const char *const s_adhan_mode_name[SVC_CONFIG_ADHAN_MODE_COUNT] = {
    "OFF", "FULL", "SHORT",
};
_Static_assert(SVC_CONFIG_ADHAN_MODE_COUNT == 3,
               "s_adhan_mode_name[] is indexed by svc_config_adhan_mode_t");
_Static_assert(SVC_CONFIG_ADHAN_OFF == 0 && SVC_CONFIG_ADHAN_FULL == 1 &&
                   SVC_CONFIG_ADHAN_SHORT == 2,
               "s_adhan_mode_name[] is indexed by svc_config_adhan_mode_t");

/* The mode button's label: "Adhan: SHORT". */
static void menu_mode_text(svc_config_adhan_mode_t mode, char *out,
                           size_t out_sz)
{
    const unsigned m = (unsigned)mode;
    snprintf(out, out_sz, "Adhan: %s",
             (m < (unsigned)SVC_CONFIG_ADHAN_MODE_COUNT) ? s_adhan_mode_name[m]
                                                         : "?");
}

/* --- Night lamp state names ------------------------------------------------ */

/* THE OFF / ON / AUTO MAPPING, in one place so it cannot drift. The three
 * states live in svc_config_led_mode_t and are stored in `led_mode`; the
 * getter is svc_config_get()->led_mode and the writer is svc_led_set_mode(),
 * which persists through svc_config_set_led_mode() and then wakes svc_led's
 * task (svc_led.c: set_mode() -> svc_config_set_led_mode() + wake_task()), so
 * a tap reaches the strip on the next iteration rather than on the service's
 * 30 s tick. There is no third route: the web UI's POST /api/config and
 * ui_producer.c's control page call the same svc_led_set_mode().
 *
 *   row OFF     = SVC_CONFIG_LED_MODE_OFF    (0)  factory default, strip black
 *   row ON      = SVC_CONFIG_LED_MODE_MANUAL (1)  lit inside the manual window
 *                 led_manual_on_min..led_manual_off_min local (default
 *                 20:00 -> 07:00, wraps midnight), lux ignored. The schema has
 *                 NO forced-on override, so the window is the whole rule: at
 *                 14:00 this state leaves the strip dark, which is why the
 *                 status line prints the window with the state.
 *   row AUTO    = SVC_CONFIG_LED_MODE_AUTO   (2)  lit inside Maghrib -> sunrise
 *                 AND when svc_led's lux hysteresis says dark (5 s dwell; falls
 *                 back to 18:00 -> 06:00 when no trusted prayer snapshot
 *                 exists). With no VEML7700 fitted -- the rig has none,
 *                 PDL_HAS_SENSOR_VEML7700 is 0 -- the lux read fails and
 *                 svc_led holds the lamp dark (a missing sensor is never read
 *                 as darkness, svc_led.c compute_want()), so MANUAL is the
 *                 state that lights the strip on the bench.
 *
 * The label prints the enum's own words -- MANUAL, not ON -- because
 * svc_led.c's mode_name(), ui_producer.c's lamp_mode_name(), the web UI and
 * GET /api/config all say OFF / MANUAL / AUTO; calling it ON here would be a
 * second vocabulary for one value and would promise a lit strip that MANUAL
 * does not give outside its window. (This is led_mode, the WS2812B strip; it
 * is NOT svc_config's night_lamp_enable, which is the LCD night mode.) */
static const char *const s_led_mode_name[SVC_CONFIG_LED_MODE_COUNT] = {
    "OFF", "MANUAL", "AUTO",
};
_Static_assert(SVC_CONFIG_LED_MODE_COUNT == 3,
               "s_led_mode_name[] is indexed by svc_config_led_mode_t");
_Static_assert(SVC_CONFIG_LED_MODE_OFF == 0 && SVC_CONFIG_LED_MODE_MANUAL == 1 &&
                   SVC_CONFIG_LED_MODE_AUTO == 2,
               "s_led_mode_name[] is indexed by svc_config_led_mode_t");

/* The night-lamp button's label: "Lamp: MANUAL". */
static void menu_lamp_text(uint8_t mode, char *out, size_t out_sz)
{
    const unsigned m = (unsigned)mode;
    snprintf(out, out_sz, "Lamp: %s",
             (m < (unsigned)SVC_CONFIG_LED_MODE_COUNT) ? s_led_mode_name[m]
                                                       : "?");
}

/* --- Hijri date text ------------------------------------------------------ */

/* The Hijri date the Hijri row shows: "15 Dhul Hijjah 1448", built the same way
 * the face's Hijri line is (lvgl_port.c lvgl_feed_hijri() ->
 * svc_config_get_hijri_date()) and from the same LOCAL date svc_time reports.
 *
 * Three things are deliberately NOT done here:
 *
 *   - no offset arithmetic. hijri_offset_days is added to the Julian day once,
 *     inside svc_config_get_hijri_date(), with the +-3 range enforced by
 *     svc_config_set_hijri_offset(); a sign flipped again here would be a second
 *     source for the same fact and a way for the row and the face to disagree.
 *   - no conversion of its own: hijri_calendar.c is the only converter in the
 *     build, so the sheet cannot show a different month from the glass behind it.
 *   - no date on an untrusted clock. The same `valid && !rtc_untrusted` gate
 *     lvgl_feed_hijri() applies is applied here: a DS3231M that lost oscillator
 *     state reports 2000-01-01, and a Hijri date converted from that would be a
 *     confident wrong answer. The caller prints its own placeholder instead.
 *
 * Returns false when there is no date to show. The month-name buffers are the
 * 16 bytes svc_config.h requires; the short form is what the row prints (the
 * long form's longest entry, "Jumada al-Thani", does not fit the 140 px box). */
static bool menu_hijri_text(const svc_config_t *cfg, char *out, size_t out_sz)
{
    if (cfg == NULL || out == NULL || out_sz == 0u) {
        return false;
    }

    svc_time_snapshot_t snap;
    if (svc_time_get_snapshot(&snap) != ESP_OK || !snap.valid ||
        snap.rtc_untrusted) {
        return false;
    }

    int  hy = 0;
    int  hm = 0;
    int  hd = 0;
    char month_full[16];
    char month_short[16];
    if (!svc_config_get_hijri_date(cfg, (int)snap.local.year,
                                   (int)snap.local.month, (int)snap.local.day,
                                   &hy, &hm, &hd, month_full, month_short)) {
        return false;
    }

    const int n = snprintf(out, out_sz, "%d %s %d", hd, month_short, hy);
    return n > 0 && (size_t)n < out_sz;
}

/* --- Pages ---------------------------------------------------------------- */

static void menu_close(const char *reason);

/* Drop every handle the current page owned. Called before a page is rebuilt and
 * on close, so a stale pointer can never be written into a freed object. */
static void menu_forget_page(void)
{
    s_lbl_bl = NULL;
    s_lbl_vol = NULL;
    s_lbl_mode = NULL;
    s_lbl_lamp = NULL;
    s_lbl_hijri = NULL;
    s_lbl_status = NULL;
    memset(s_rect, 0, sizeof s_rect);
}

/* The main page's five live values, read from the services every time they can
 * have changed (page build and after every action). Never cached here: the web
 * UI and the bench console write the same keys, so a value this file kept would
 * go stale behind them. */
static void menu_refresh_values(void)
{
    char buf[24];

    if (s_lbl_bl != NULL) {
        snprintf(buf, sizeof buf, "%u%%",
                 (unsigned)svc_backlight_get_percent());
        lv_label_set_text(s_lbl_bl, buf);
    }

    svc_config_t cfg;
    const bool have_cfg = (svc_config_get(&cfg) == ESP_OK);
    if (s_lbl_vol != NULL) {
        if (have_cfg) {
            snprintf(buf, sizeof buf, "%u%%", (unsigned)cfg.adhan_volume);
            lv_label_set_text(s_lbl_vol, buf);
        } else {
            lv_label_set_text(s_lbl_vol, "--");
        }
    }
    if (s_lbl_mode != NULL) {
        if (have_cfg) {
            menu_mode_text(cfg.adhan_mode, buf, sizeof buf);
            lv_label_set_text(s_lbl_mode, buf);
        } else {
            lv_label_set_text(s_lbl_mode, "Adhan: --");
        }
    }
    if (s_lbl_lamp != NULL) {
        if (have_cfg) {
            menu_lamp_text(cfg.led_mode, buf, sizeof buf);
            lv_label_set_text(s_lbl_lamp, buf);
        } else {
            lv_label_set_text(s_lbl_lamp, "Lamp: --");
        }
    }
    if (s_lbl_hijri != NULL) {
        /* "15 Dhul Hijjah 1448" is the longest form (19 characters + NUL), so
         * 24 bytes holds it; menu_hijri_text() refuses rather than truncates,
         * and the placeholder is what an untrusted clock or a failed
         * conversion draws. */
        char date[24];
        if (have_cfg && menu_hijri_text(&cfg, date, sizeof date)) {
            lv_label_set_text(s_lbl_hijri, date);
        } else {
            lv_label_set_text(s_lbl_hijri, "--");
        }
    }
}

/* The status line under the rows: the one place the sheet says what the last
 * tap did (an error code name, an AUTO-mode note, "audio busy"). The info page
 * has no status line, so a message there is dropped. */
static void menu_status(const char *msg)
{
    if (s_lbl_status != NULL && msg != NULL) {
        lv_label_set_text(s_lbl_status, msg);
    }
}

/* Build the main page inside s_body. Every rect comes from the same function
 * the hit test reads, so a control cannot be drawn in one place and tappable in
 * another. Returns false on the first LVGL allocation failure: the caller
 * aborts the page (and the overlay) rather than leave a half-built sheet. */
static bool menu_build_main(lv_coord_t hor)
{
    static const char *const row_label[4] = {
        "Backlight", "Adhan volume", "Adhan mode", "Night lamp",
    };

    lv_obj_t *title = menu_make_label(s_body, &lv_font_montserrat_20,
                                      UI_MENU_COLOR_GOLD, "Settings");
    if (title == NULL) {
        return false;
    }
    lv_obj_set_pos(title, UI_MENU_MARGIN, UI_MENU_TITLE_Y);

    const ui_menu_rect_t close = menu_close_rect(hor);
    s_rect[UI_MENU_BTN_MAIN_CLOSE] = close;
    if (menu_make_button(s_body, &close, UI_MENU_COLOR_LINE2, "Close",
                         &lv_font_montserrat_14, UI_MENU_COLOR_PAPER,
                         NULL) == NULL) {
        return false;
    }

    for (int row = 0; row < 4; row++) {
        lv_obj_t *l = menu_make_label(s_body, &lv_font_montserrat_14,
                                      UI_MENU_COLOR_PAPER, row_label[row]);
        if (l == NULL) {
            return false;
        }
        lv_obj_set_pos(l, UI_MENU_ROW_LABEL_X,
                       menu_row_y(row) + UI_MENU_ROW_LABEL_DY);
    }

    /* Rows 0 and 1: [ - ] [ value ] [ + ]. */
    for (int row = 0; row < 2; row++) {
        const ui_menu_rect_t dn = menu_step_rect(row, false);
        const ui_menu_rect_t up = menu_step_rect(row, true);
        s_rect[(row == 0) ? UI_MENU_BTN_BL_DOWN : UI_MENU_BTN_VOL_DOWN] = dn;
        s_rect[(row == 0) ? UI_MENU_BTN_BL_UP : UI_MENU_BTN_VOL_UP] = up;
        if (menu_make_button(s_body, &dn, UI_MENU_COLOR_SURFACE3, "-",
                             &lv_font_montserrat_20, UI_MENU_COLOR_PAPER,
                             NULL) == NULL) {
            return false;
        }
        if (menu_make_button(s_body, &up, UI_MENU_COLOR_SURFACE3, "+",
                             &lv_font_montserrat_20, UI_MENU_COLOR_PAPER,
                             NULL) == NULL) {
            return false;
        }

        const ui_menu_rect_t vr = menu_value_rect(row);
        lv_obj_t *v = menu_make_label(s_body, &lv_font_montserrat_16,
                                      UI_MENU_COLOR_CYAN, "--");
        if (v == NULL) {
            return false;
        }
        lv_obj_set_width(v, vr.w);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_pos(v, vr.x, vr.y);
        if (row == 0) {
            s_lbl_bl = v;
        } else {
            s_lbl_vol = v;
        }
    }

    /* Row 2: the adhan mode cycle. Its label is the value. */
    {
        const ui_menu_rect_t r = menu_wide_rect(2);
        s_rect[UI_MENU_BTN_MODE] = r;
        if (menu_make_button(s_body, &r, UI_MENU_COLOR_SURFACE3, "Adhan: --",
                             &lv_font_montserrat_14, UI_MENU_COLOR_PAPER,
                             &s_lbl_mode) == NULL) {
            return false;
        }
    }

    /* Row 3: the night lamp cycle, the adhan row's twin. Its label is the
     * state, so the whole off/on/auto mapping is one tap away from the clock. */
    {
        const ui_menu_rect_t r = menu_wide_rect(3);
        s_rect[UI_MENU_BTN_LAMP] = r;
        if (menu_make_button(s_body, &r, UI_MENU_COLOR_SURFACE3, "Lamp: --",
                             &lv_font_montserrat_14, UI_MENU_COLOR_PAPER,
                             &s_lbl_lamp) == NULL) {
            return false;
        }
    }

    /* Row 4: Test adhan. */
    {
        const ui_menu_rect_t r = menu_wide_rect(4);
        s_rect[UI_MENU_BTN_TEST] = r;
        if (menu_make_button(s_body, &r, UI_MENU_COLOR_SURFACE3, "Test adhan",
                             &lv_font_montserrat_14, UI_MENU_COLOR_GOLD,
                             NULL) == NULL) {
            return false;
        }
    }

    /* Row 5: Device info. */
    {
        const ui_menu_rect_t r = menu_wide_rect(5);
        s_rect[UI_MENU_BTN_INFO] = r;
        if (menu_make_button(s_body, &r, UI_MENU_COLOR_SURFACE3, "Device info",
                             &lv_font_montserrat_14, UI_MENU_COLOR_PAPER,
                             NULL) == NULL) {
            return false;
        }
    }

    /* Row 6: the Hijri date offset -- [ - ] [ date ] [ + ], the shape rows 0
     * and 1 use, at the wide value width because the value is a date and not a
     * number. Its left-column label is the only one outside the row_label[]
     * loop above (rows 4 and 5 carry their text inside their buttons), so it
     * is built here at the same x and dy as that loop's labels. */
    {
        lv_obj_t *hl = menu_make_label(s_body, &lv_font_montserrat_14,
                                       UI_MENU_COLOR_PAPER, "Hijri date");
        if (hl == NULL) {
            return false;
        }
        lv_obj_set_pos(hl, UI_MENU_ROW_LABEL_X,
                       menu_row_y(UI_MENU_ROW_HIJRI) + UI_MENU_ROW_LABEL_DY);

        const ui_menu_rect_t dn = menu_hijri_rect(false);
        const ui_menu_rect_t up = menu_hijri_rect(true);
        s_rect[UI_MENU_BTN_HIJRI_DOWN] = dn;
        s_rect[UI_MENU_BTN_HIJRI_UP] = up;
        if (menu_make_button(s_body, &dn, UI_MENU_COLOR_SURFACE3, "-",
                             &lv_font_montserrat_20, UI_MENU_COLOR_PAPER,
                             NULL) == NULL) {
            return false;
        }
        if (menu_make_button(s_body, &up, UI_MENU_COLOR_SURFACE3, "+",
                             &lv_font_montserrat_20, UI_MENU_COLOR_PAPER,
                             NULL) == NULL) {
            return false;
        }

        const ui_menu_rect_t vr = menu_hijri_value_rect();
        lv_obj_t *v = menu_make_label(s_body, &lv_font_montserrat_14,
                                      UI_MENU_COLOR_CYAN, "--");
        if (v == NULL) {
            return false;
        }
        lv_obj_set_width(v, vr.w);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        /* CLIP, not the default WRAP: the date fits 140 px at M14 with room to
         * spare, but a future longer month name must not grow a second line
         * over the status line below it. */
        lv_label_set_long_mode(v, LV_LABEL_LONG_CLIP);
        lv_obj_set_pos(v, vr.x, vr.y);
        s_lbl_hijri = v;
    }

    lv_obj_t *st = menu_make_label(s_body, &lv_font_montserrat_12,
                                   UI_MENU_COLOR_SLATE,
                                   "No touch for 10 s closes this menu");
    if (st == NULL) {
        return false;
    }
    lv_obj_set_pos(st, UI_MENU_MARGIN, UI_MENU_STATUS_Y);
    s_lbl_status = st;

    menu_refresh_values();
    return true;
}

/* Build the Device Info page inside s_body. Everything it shows is read from a
 * service on this task at build time (nothing here polls: the page is a still
 * picture of the device, rebuilt every time it is opened).
 *
 * The firmware line is esp_app_get_description(), i.e. the running image's own
 * descriptor -- the version string `git describe` stamped into the app, and the
 * compile date/time the linker recorded next to it. That is the same source
 * esp_ota_get_partition_description() answers from, so there is no second
 * version constant to keep in step. __DATE__ / __TIME__ are the fallback for
 * the build line only if that descriptor field is empty (it never is on a real
 * image). */
static bool menu_build_info(lv_coord_t hor)
{
    char line[96];
    const lv_coord_t full_w = (lv_coord_t)(hor - 2 * UI_MENU_MARGIN);

    lv_obj_t *title = menu_make_label(s_body, &lv_font_montserrat_20,
                                      UI_MENU_COLOR_GOLD, "Device Info");
    if (title == NULL) {
        return false;
    }
    lv_obj_set_pos(title, UI_MENU_MARGIN, UI_MENU_TITLE_Y);

    const ui_menu_rect_t close = menu_close_rect(hor);
    s_rect[UI_MENU_BTN_INFO_CLOSE] = close;
    if (menu_make_button(s_body, &close, UI_MENU_COLOR_LINE2, "Close",
                         &lv_font_montserrat_14, UI_MENU_COLOR_PAPER,
                         NULL) == NULL) {
        return false;
    }

    const ui_menu_rect_t back = menu_info_back_rect();
    s_rect[UI_MENU_BTN_INFO_BACK] = back;
    if (menu_make_button(s_body, &back, UI_MENU_COLOR_SURFACE3, "Back",
                         &lv_font_montserrat_14, UI_MENU_COLOR_PAPER,
                         NULL) == NULL) {
        return false;
    }

    /* IP: the service's own answer. NULL is "not connected" and is drawn as
     * that sentence, never as 0.0.0.0 (svc_network.h: "or NULL if not
     * connected"). The pointer is the service's; the text is copied into `line`
     * on this task and the widget owns its own copy from there. */
    const char *ip = svc_network_get_ip_str();
    if (ip != NULL && ip[0] != '\0') {
        snprintf(line, sizeof line, "IP: %s", ip);
    } else {
        snprintf(line, sizeof line, "IP: not connected");
    }
    if (menu_make_line(s_body, &lv_font_montserrat_16, UI_MENU_COLOR_PAPER,
                       line, full_w, UI_MENU_INFO_IP_Y) == NULL) {
        return false;
    }

    /* Firmware + build. `version` is char[32] in the descriptor (31 chars + NUL)
     * and full_w is 448 px, so the whole string fits at Montserrat 12 with room
     * to spare; LONG_DOT is the belt for a future longer stamp. */
    const esp_app_desc_t *desc = esp_app_get_description();
    const char *ver = (desc != NULL && desc->version[0] != '\0')
                          ? desc->version
                          : "unknown";
    snprintf(line, sizeof line, "Firmware: %s", ver);
    if (menu_make_line(s_body, &lv_font_montserrat_12, UI_MENU_COLOR_MUTED,
                       line, full_w, UI_MENU_INFO_FW_Y) == NULL) {
        return false;
    }

    if (desc != NULL && desc->date[0] != '\0') {
        snprintf(line, sizeof line, "Build: %s %s", desc->date, desc->time);
    } else {
        snprintf(line, sizeof line, "Build: %s %s", __DATE__, __TIME__);
    }
    if (menu_make_line(s_body, &lv_font_montserrat_12, UI_MENU_COLOR_SLATE,
                       line, full_w, UI_MENU_INFO_BUILD_Y) == NULL) {
        return false;
    }

    /* API token: the read-only accessor (svc_http.h). Its two error cases are
     * both "no token to show" -- INVALID_ARG cannot happen with a 64-byte
     * buffer (the token is 17 bytes today) and INVALID_STATE is the HTTP server
     * not being up. Either way the page says so and draws NO QR: a QR of an
     * empty or stale string would scan as a credential that is not the token. */
    lv_obj_t *cap = menu_make_line(s_body, &lv_font_montserrat_12,
                                   UI_MENU_COLOR_MUTED, "API token",
                                   UI_MENU_INFO_TEXT_W, UI_MENU_INFO_CAP_Y);
    if (cap == NULL) {
        return false;
    }

    char tok[UI_MENU_TOKEN_CAP] = {0};
    const esp_err_t terr = svc_http_get_api_token(tok, sizeof tok);
    if (terr != ESP_OK) {
        ESP_LOGW(TAG, "device info: svc_http_get_api_token() failed: %s -- "
                      "no token shown, no QR drawn", esp_err_to_name(terr));
        snprintf(line, sizeof line, "unavailable (%s)", esp_err_to_name(terr));
        return menu_make_line(s_body, &lv_font_montserrat_14,
                              UI_MENU_COLOR_MUTED, line, UI_MENU_INFO_TEXT_W,
                              UI_MENU_INFO_TOK_Y) != NULL;
    }

    if (menu_make_line(s_body, &lv_font_montserrat_16, UI_MENU_COLOR_GOLD,
                       tok, UI_MENU_INFO_TEXT_W, UI_MENU_INFO_TOK_Y) == NULL) {
        return false;
    }
    if (menu_make_line(s_body, &lv_font_montserrat_12, UI_MENU_COLOR_SLATE,
                       "Scan the QR to copy the token", UI_MENU_INFO_TEXT_W,
                       UI_MENU_INFO_HINT_Y) == NULL) {
        return false;
    }

    /* "CHRONOLINK_TOKEN:<token>" -- the payload an external app looks for. The
     * snprintf() result is checked: a payload that does not fit would be
     * truncated into a DIFFERENT string. */
    char payload[UI_MENU_QR_PAYLOAD_CAP];
    const int n = snprintf(payload, sizeof payload, "%s%s",
                           UI_MENU_QR_PREFIX, tok);
    if (n <= 0 || (size_t)n >= sizeof payload) {
        ESP_LOGW(TAG, "device info: QR payload does not fit %u B (token %u "
                      "chars) -- token shown as text only",
                 (unsigned)sizeof payload, (unsigned)strlen(tok));
        return true;
    }

    /* The white card IS the quiet zone: the QR canvas is 174 px and 29 modules
     * at 6 px leave no inner margin (lv_qrcode.c margin = (w - scaled) / 2 = 0),
     * so the card's 12 px border each side is what a scanner sees as light
     * space. A QR that cannot be created or encoded costs the page its picture,
     * never the page: the token text above is still the credential. */
    const ui_menu_rect_t qr_box = menu_qr_box_rect(hor);
    lv_obj_t *card = menu_make_box(s_body, &qr_box, UI_MENU_COLOR_QR_LIGHT, 0, 4);
    if (card == NULL) {
        return false;
    }
    lv_obj_t *qr = lv_qrcode_create(card, UI_MENU_QR_SIZE,
                                    lv_color_hex(UI_MENU_COLOR_QR_DARK),
                                    lv_color_hex(UI_MENU_COLOR_QR_LIGHT));
    if (qr == NULL) {
        ESP_LOGW(TAG, "device info: QR not created -- LVGL heap exhausted "
                      "(CONFIG_LV_MEM_SIZE_KILOBYTES=%d); token shown as text",
                 (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        return true;
    }
    if (lv_qrcode_update(qr, payload, (uint32_t)n) != LV_RES_OK) {
        lv_obj_del(qr);   /* frees the canvas buffer: no retry, no leak */
        ESP_LOGW(TAG, "device info: lv_qrcode_update() refused a %d-byte "
                      "payload; token shown as text", n);
        return true;
    }
    lv_obj_center(qr);
    ESP_LOGI(TAG, "device info: QR drawn for a %d-byte token payload (%u px, "
                  "%u modules)", n, (unsigned)UI_MENU_QR_SIZE,
             (unsigned)(UI_MENU_QR_SIZE / 6));
    return true;
}

/* --- Open / close --------------------------------------------------------- */

/* Build `page` into s_body, replacing whatever the body held. Returns false
 * when LVGL's heap refused an object; the body is left clean either way. */
static bool menu_build_page(ui_menu_page_t page, lv_coord_t hor)
{
    lv_obj_clean(s_body);
    menu_forget_page();

    bool ok = false;
    switch (page) {
    case UI_MENU_PAGE_MAIN:
        ok = menu_build_main(hor);
        break;
    case UI_MENU_PAGE_INFO:
        ok = menu_build_info(hor);
        break;
    default:
        return false;
    }

    if (!ok) {
        ESP_LOGE(TAG, "menu page %d not built: LVGL heap exhausted "
                      "(CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
                 (int)page, (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        lv_obj_clean(s_body);
        menu_forget_page();
        return false;
    }
    s_page = page;
    return true;
}

/* Delete the overlay. s_root is the only object this file ever deletes by hand:
 * lv_obj_del() takes s_body, the page, every label and the QR canvas with it,
 * and lv_qrcode.c's destructor releases the canvas buffer back to the LVGL
 * pool. The handles are cleared here, not in the destructor, so a refresh that
 * runs between the delete and the next build cannot write into freed memory. */
static void menu_close(const char *reason)
{
    if (s_root == NULL) {
        return;
    }
    lv_obj_del(s_root);
    s_root = NULL;
    s_body = NULL;
    s_page = UI_MENU_PAGE_NONE;
    menu_forget_page();
    ESP_LOGI(TAG, "menu closed (%s)", reason);
    menu_log_heap("menu closed");
}

/* Switch the open menu's page. The previous page's children are deleted before
 * the next page is built, so the two pages never share the heap and the close
 * of an open menu needs no per-page cleanup. A page that cannot be built closes
 * the overlay: an empty sheet over the clock would swallow every tap. */
static void menu_show_page(ui_menu_page_t page)
{
    if (s_root == NULL || s_body == NULL) {
        return;
    }
    if (!menu_build_page(page, lv_disp_get_hor_res(NULL))) {
        menu_close("page build failed");
        return;
    }
    ESP_LOGI(TAG, "menu page -> %s",
             (page == UI_MENU_PAGE_INFO) ? "device info" : "settings");
}

/* Put the sheet on the glass, on the top layer (ui_menu.h: "WHY THE TOP LAYER
 * AND NOT A SCREEN"). Everything the page shows is read from the services here,
 * on the LVGL task, at build time. */
static void menu_open(const char *reason)
{
    if (s_page != UI_MENU_PAGE_NONE) {
        return;   /* already open: a second press changes nothing */
    }
    lv_obj_t *top = lv_layer_top();
    if (top == NULL) {
        ESP_LOGW(TAG, "menu not opened: the display has no top layer");
        return;
    }
    const lv_coord_t hor = lv_disp_get_hor_res(NULL);
    const lv_coord_t ver = lv_disp_get_ver_res(NULL);

    lv_obj_t *root = lv_obj_create(top);
    if (root == NULL) {
        ESP_LOGE(TAG, "menu not opened: overlay not created (LVGL heap "
                      "exhausted, CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
                 (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        return;
    }
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, hor, ver);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root, lv_color_hex(UI_MENU_COLOR_BG), LV_PART_MAIN);
    /* 240 / 255 (94 %): the sheet is near-opaque, so the buttons read cleanly
     * and the clock face is only a faint background behind them -- but still
     * below LV_OPA_COVER, which is what makes this an overlay rather than a
     * screen (see UI_MENU_ROOT_OPA). */
    lv_obj_set_style_bg_opa(root, UI_MENU_ROOT_OPA, LV_PART_MAIN);

    /* The body is the page's parent. Rebuilding a page cleans this object only,
     * so switching pages never has to delete and re-create the sheet itself. */
    lv_obj_t *body = lv_obj_create(root);
    if (body == NULL) {
        lv_obj_del(root);
        ESP_LOGE(TAG, "menu not opened: page body not created (LVGL heap "
                      "exhausted, CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
                 (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        return;
    }
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, hor, ver);
    lv_obj_set_pos(body, 0, 0);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_SCROLLABLE);

    s_root = root;
    s_body = body;
    s_activity_tick = xTaskGetTickCount();

    if (!menu_build_page(UI_MENU_PAGE_MAIN, hor)) {
        lv_obj_del(root);
        s_root = NULL;
        s_body = NULL;
        return;
    }

    ESP_LOGI(TAG, "menu opened (%s): %dx%d, bg opa %u/255 (%u%%), %d rows",
             reason, (int)hor, (int)ver, (unsigned)UI_MENU_ROOT_OPA,
             (unsigned)(UI_MENU_ROOT_OPA * 100 / 255), (int)UI_MENU_ROW_COUNT);
    menu_log_heap("menu open");
}

/* --- Actions -------------------------------------------------------------- */

/* Every action is application -> service, never the HAL, and every service
 * return is checked; a failure lands on the status line with its code name so
 * the person at the panel sees it too, not only the serial log. */

/* Backlight +/- 10 %. The value is read from svc_backlight (the level the pad
 * is driven at), clamped, and written with svc_backlight_set_percent(), which
 * persists it in svc_config. In AUTO mode the setter stores the number and
 * leaves the pad to the ramp (svc_backlight.h), so the status line says that
 * instead of claiming a brightness change the user cannot see. */
static void menu_act_backlight(int delta)
{
    char buf[64];
    const uint8_t cur = svc_backlight_get_percent();
    int next = (int)cur + delta;
    if (next < 0) {
        next = 0;
    }
    if (next > (int)SVC_BACKLIGHT_PERCENT_MAX) {
        next = (int)SVC_BACKLIGHT_PERCENT_MAX;
    }
    if ((uint8_t)next == cur) {
        menu_status("backlight is already at its limit");
        return;
    }

    const esp_err_t err = svc_backlight_set_percent((uint8_t)next);
    menu_refresh_values();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "backlight %d%% refused: %s", next, esp_err_to_name(err));
        snprintf(buf, sizeof buf, "backlight failed: %s", esp_err_to_name(err));
        menu_status(buf);
        return;
    }
    if (svc_backlight_get_auto()) {
        menu_status("saved -- AUTO brightness owns the panel");
        ESP_LOGI(TAG, "backlight -> %d%% (stored; AUTO is driving the pad)",
                 next);
        return;
    }
    snprintf(buf, sizeof buf, "backlight %d%%", next);
    menu_status(buf);
    ESP_LOGI(TAG, "backlight -> %d%%", next);
}

/* Adhan volume +/- 10 %. svc_config_set_adhan_volume() rejects > 100 with
 * ESP_ERR_INVALID_ARG (svc_config.c), which is why the value is clamped here
 * rather than fed to the setter and refused. */
static void menu_act_volume(int delta)
{
    char buf[64];
    svc_config_t cfg;
    if (svc_config_get(&cfg) != ESP_OK) {
        menu_status("configuration unavailable");
        return;
    }
    int next = (int)cfg.adhan_volume + delta;
    if (next < 0) {
        next = 0;
    }
    if (next > 100) {
        next = 100;
    }
    if ((uint8_t)next == cfg.adhan_volume) {
        menu_status("adhan volume is already at its limit");
        return;
    }

    const esp_err_t err = svc_config_set_adhan_volume((uint8_t)next);
    menu_refresh_values();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "adhan volume %d%% refused: %s", next,
                 esp_err_to_name(err));
        snprintf(buf, sizeof buf, "adhan volume failed: %s",
                 esp_err_to_name(err));
        menu_status(buf);
        return;
    }
    snprintf(buf, sizeof buf, "adhan volume %d%%", next);
    menu_status(buf);
    ESP_LOGI(TAG, "adhan volume -> %d%%", next);
}

/* Adhan mode: OFF -> FULL -> SHORT -> OFF. The next state is computed from the
 * value read now (/api/config and the bench console write the same key), which
 * is why there is no local copy of the mode to spin against. */
static void menu_act_mode(void)
{
    char buf[64];
    svc_config_t cfg;
    if (svc_config_get(&cfg) != ESP_OK) {
        menu_status("configuration unavailable");
        return;
    }
    const unsigned cur = (unsigned)cfg.adhan_mode;
    const unsigned next =
        (cur + 1u) % (unsigned)SVC_CONFIG_ADHAN_MODE_COUNT;
    const esp_err_t err =
        svc_config_set_adhan_mode((svc_config_adhan_mode_t)next);
    menu_refresh_values();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "adhan mode %u refused: %s", next, esp_err_to_name(err));
        snprintf(buf, sizeof buf, "adhan mode failed: %s",
                 esp_err_to_name(err));
        menu_status(buf);
        return;
    }
    snprintf(buf, sizeof buf, "adhan mode %s", s_adhan_mode_name[next]);
    menu_status(buf);
    ESP_LOGI(TAG, "adhan mode -> %s", s_adhan_mode_name[next]);
}

/* Night lamp: OFF -> MANUAL -> AUTO -> OFF, the enum's own order and the same
 * cycle ui_producer.c's control page and the web UI's led_mode field run. The
 * next state is computed from the value read now (the web UI and the bench
 * console write the same key), and svc_led_set_mode() is the writer: it
 * persists through svc_config_set_led_mode() and then wakes svc_led's task
 * (svc_led.c), so the strip follows within one iteration of that task -- well
 * under a second -- instead of on the service's 30 s tick. A mode outside the
 * enum can only come from a hand-written NVS image and is treated as OFF
 * rather than letting the modulo land anywhere (ui_producer.c does the same).
 *
 * MANUAL is the state that is gated by the manual window, so the status line
 * names the window it is on in (both minutes come from the same snapshot); a
 * strip that stays dark at 14:00 is then explained on the panel itself. */
static void menu_act_lamp(void)
{
    char buf[64];
    svc_config_t cfg;
    if (svc_config_get(&cfg) != ESP_OK) {
        menu_status("configuration unavailable");
        return;
    }
    const unsigned cur = ((unsigned)cfg.led_mode < (unsigned)SVC_CONFIG_LED_MODE_COUNT)
                         ? (unsigned)cfg.led_mode
                         : (unsigned)SVC_CONFIG_LED_MODE_OFF;
    const unsigned next = (cur + 1u) % (unsigned)SVC_CONFIG_LED_MODE_COUNT;
    const esp_err_t err = svc_led_set_mode((svc_led_mode_t)next);
    menu_refresh_values();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "night lamp %s refused: %s", s_led_mode_name[next],
                 esp_err_to_name(err));
        snprintf(buf, sizeof buf, "night lamp failed: %s",
                 esp_err_to_name(err));
        menu_status(buf);
        return;
    }
    if (next == (unsigned)SVC_CONFIG_LED_MODE_MANUAL) {
        snprintf(buf, sizeof buf, "night lamp MANUAL: on %02u:%02u-%02u:%02u",
                 (unsigned)(cfg.led_manual_on_min / 60u),
                 (unsigned)(cfg.led_manual_on_min % 60u),
                 (unsigned)(cfg.led_manual_off_min / 60u),
                 (unsigned)(cfg.led_manual_off_min % 60u));
    } else if (next == (unsigned)SVC_CONFIG_LED_MODE_AUTO) {
        snprintf(buf, sizeof buf, "night lamp AUTO: Maghrib to sunrise");
    } else {
        snprintf(buf, sizeof buf, "night lamp OFF");
    }
    menu_status(buf);
    ESP_LOGI(TAG, "night lamp -> %s", s_led_mode_name[next]);
}

/* Hijri date +/- one day: the local-mosque correction the web portal already
 * exposes as hijri_offset_days. The row SHOWS the date and the buttons move the
 * OFFSET, so the person tapping sees the day change rather than a bare -3..+3
 * counter -- which is what the bench asked for (a date they can read off the
 * panel and nudge until it matches their mosque's calendar).
 *
 * The range is read from svc_config.h (SVC_CONFIG_HIJRI_OFFSET_MIN/MAX), the
 * same two numbers svc_config_set_hijri_offset() enforces and POST /api/config
 * validates, so the tap at the limit says so on the status line instead of
 * turning into ESP_ERR_INVALID_ARG. Nothing is cached: the value comes from
 * svc_config_get() on every tap, because the portal writes the same key.
 *
 * A successful tap reaches the face's Hijri line on lvgl_port.c's 10 s poll
 * (lvgl_feed_hijri() re-converts when the offset differs), so the sheet and the
 * glass behind it agree within one poll -- the row itself updates immediately.
 * hijri_calc_method is untouched: that is a method choice, not a +-1 day. */
static void menu_act_hijri(int delta)
{
    char buf[64];
    char date[24];
    svc_config_t cfg;
    if (svc_config_get(&cfg) != ESP_OK) {
        menu_status("configuration unavailable");
        return;
    }
    int next = (int)cfg.hijri_offset_days + delta;
    if (next < (int)SVC_CONFIG_HIJRI_OFFSET_MIN) {
        next = (int)SVC_CONFIG_HIJRI_OFFSET_MIN;
    }
    if (next > (int)SVC_CONFIG_HIJRI_OFFSET_MAX) {
        next = (int)SVC_CONFIG_HIJRI_OFFSET_MAX;
    }
    if ((int8_t)next == cfg.hijri_offset_days) {
        menu_status("Hijri offset is already at its limit");
        return;
    }

    const esp_err_t err = svc_config_set_hijri_offset((int8_t)next);
    menu_refresh_values();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "hijri offset %+d refused: %s", next,
                 esp_err_to_name(err));
        snprintf(buf, sizeof buf, "Hijri offset failed: %s",
                 esp_err_to_name(err));
        menu_status(buf);
        return;
    }

    /* The date the new offset produces, from a fresh snapshot: the row above
     * the status line was redrawn from the same call, so the two can never
     * print two different days. */
    if (svc_config_get(&cfg) == ESP_OK &&
        menu_hijri_text(&cfg, date, sizeof date)) {
        snprintf(buf, sizeof buf, "Hijri %s (offset %+d)", date, next);
    } else {
        snprintf(buf, sizeof buf, "Hijri offset %+d", next);
    }
    menu_status(buf);
    ESP_LOGI(TAG, "hijri offset -> %+d", next);
}

/* Test adhan: queue a FULL manual playback of the one v1 asset. Nothing about
 * the asset path is decided here (svc_audio owns that); this is the same call
 * the bench console's play_adhan makes. ESP_ERR_INVALID_STATE means the audio
 * service is not started, a playback is already running, or a request is
 * already queued -- v1 has no pre-emption, and the status line says so rather
 * than retrying on its own. */
static void menu_act_test(void)
{
    const esp_err_t err = svc_audio_play_asset(UI_MENU_ADHAN_ASSET);
    if (err == ESP_OK) {
        menu_status("test adhan queued (full)");
        ESP_LOGI(TAG, "test adhan queued: %s", UI_MENU_ADHAN_ASSET);
        return;
    }
    ESP_LOGW(TAG, "test adhan refused: %s", esp_err_to_name(err));
    if (err == ESP_ERR_INVALID_STATE) {
        menu_status("audio busy or not started");
        return;
    }
    char buf[64];
    snprintf(buf, sizeof buf, "test adhan refused: %s", esp_err_to_name(err));
    menu_status(buf);
}

/* The name a touch log line prints for a button id. One switch, no table, so a
 * button added to ui_menu_btn_t without a name is a -Wswitch warning instead of
 * a silent empty string in the log. UI_MENU_BTN_NONE is "background": the hit
 * test's answer for a point that is on no button of the open page. */
static const char *menu_btn_name(ui_menu_btn_t btn)
{
    switch (btn) {
    case UI_MENU_BTN_BL_DOWN:    return "backlight -";
    case UI_MENU_BTN_BL_UP:      return "backlight +";
    case UI_MENU_BTN_VOL_DOWN:   return "adhan volume -";
    case UI_MENU_BTN_VOL_UP:     return "adhan volume +";
    case UI_MENU_BTN_MODE:       return "adhan mode";
    case UI_MENU_BTN_LAMP:       return "night lamp";
    case UI_MENU_BTN_TEST:       return "test adhan";
    case UI_MENU_BTN_INFO:       return "device info";
    case UI_MENU_BTN_HIJRI_DOWN: return "hijri date -";
    case UI_MENU_BTN_HIJRI_UP:   return "hijri date +";
    case UI_MENU_BTN_MAIN_CLOSE: return "close";
    case UI_MENU_BTN_INFO_BACK:  return "back";
    case UI_MENU_BTN_INFO_CLOSE: return "close";
    case UI_MENU_BTN_NONE:
    default:                     return "background";
    }
}

/* The one hit test: the first rect of the page that is up that STRICTLY
 * contains the point. Three rules, and the bench's ghost taps are the reason
 * each of them is stated here rather than assumed:
 *
 *   1. menu_rect_hit() is half-open on every edge -- x in [r->x, r->x + r->w)
 *      and the same for y. A point on a button's right or bottom edge belongs
 *      to no button, and the 4 px of air between two rows (UI_MENU_ROW_STEP -
 *      UI_MENU_ROW_H; it was 6 px while there were six rows) belongs to no
 *      button at all: nothing is "near enough" to count as a hit.
 *   2. A control the page did not build has a zero rect (menu_forget_page()),
 *      which no point satisfies, so the table needs no per-page mask and a tap
 *      on the Device Info page can never reach a main-page button.
 *   3. A coordinate outside the frame the sheet was drawn in is not a hit.
 *      The touch frame and the display frame are two separate facts -- the HIL
 *      reports the panel's own 320x480 and `svc_touch` turns it by
 *      touch_rotation -- so a point off the sheet (a 320x480 published frame
 *      over this 480x320 display, or a mis-set rotation / mirror) cannot be on a
 *      button of the sheet. A zero hor/ver (no display registered yet) skips
 *      the check instead of rejecting every touch.
 *
 * The caller logs the answer either way, so a coordinate that misses and a
 * coordinate that arrived in the wrong frame are told apart on the bench
 * (docs/bringup.md, "Touch menu", item 2). */
static ui_menu_btn_t menu_hit_test(uint16_t x, uint16_t y)
{
    const lv_coord_t hor = lv_disp_get_hor_res(NULL);
    const lv_coord_t ver = lv_disp_get_ver_res(NULL);
    if (hor > 0 && ver > 0 && ((int)x >= (int)hor || (int)y >= (int)ver)) {
        return UI_MENU_BTN_NONE;
    }

    for (unsigned i = 0; i < (unsigned)UI_MENU_BTN_COUNT; i++) {
        if (menu_rect_hit(&s_rect[i], x, y)) {
            return (ui_menu_btn_t)i;
        }
    }
    return UI_MENU_BTN_NONE;
}

static void menu_run_action(ui_menu_btn_t btn)
{
    switch (btn) {
    case UI_MENU_BTN_BL_DOWN:
        menu_act_backlight(-UI_MENU_STEP_PCT);
        break;
    case UI_MENU_BTN_BL_UP:
        menu_act_backlight(+UI_MENU_STEP_PCT);
        break;
    case UI_MENU_BTN_VOL_DOWN:
        menu_act_volume(-UI_MENU_STEP_PCT);
        break;
    case UI_MENU_BTN_VOL_UP:
        menu_act_volume(+UI_MENU_STEP_PCT);
        break;
    case UI_MENU_BTN_MODE:
        menu_act_mode();
        break;
    case UI_MENU_BTN_LAMP:
        menu_act_lamp();
        break;
    case UI_MENU_BTN_TEST:
        menu_act_test();
        break;
    case UI_MENU_BTN_INFO:
        menu_show_page(UI_MENU_PAGE_INFO);
        break;
    case UI_MENU_BTN_HIJRI_DOWN:
        menu_act_hijri(-1);
        break;
    case UI_MENU_BTN_HIJRI_UP:
        menu_act_hijri(+1);
        break;
    case UI_MENU_BTN_INFO_BACK:
        menu_show_page(UI_MENU_PAGE_MAIN);
        break;
    case UI_MENU_BTN_MAIN_CLOSE:
    case UI_MENU_BTN_INFO_CLOSE:
        menu_close("close button");
        break;
    default:
        break;
    }
}

/* --- Gesture geometry ------------------------------------------------------ */

/* True when (x, y) has left the 24 px slop box around the DOWN point. A MOVE
 * that big is a drag, not a press: it abandons the long-press and the corner
 * tap rather than letting a finger dragged across the glass open the menu. */
static bool menu_moved_off(uint16_t x, uint16_t y)
{
    const int dx = (int)x - (int)s_down_x;
    const int dy = (int)y - (int)s_down_y;
    return (dx > UI_MENU_TAP_SLOP) || (dx < -UI_MENU_TAP_SLOP) ||
           (dy > UI_MENU_TAP_SLOP) || (dy < -UI_MENU_TAP_SLOP);
}

/* The trigger corner: the top-right UI_MENU_CORNER_W x UI_MENU_CORNER_H px of
 * the display the port registered. Derived from the frame rather than a literal
 * rect, so it stays in the corner at any width (svc_touch publishes in the same
 * display space). */
static bool menu_in_corner(uint16_t x, uint16_t y)
{
    const lv_coord_t hor = lv_disp_get_hor_res(NULL);
    const lv_coord_t ver = lv_disp_get_ver_res(NULL);
    if (hor <= 0 || ver <= 0) {
        return false;
    }
    int x0 = (int)hor - UI_MENU_CORNER_W;
    if (x0 < 0) {
        x0 = 0;
    }
    /* y is uint16_t, so "y >= 0" would be a tautology (and -Werror=type-limits
     * says so); the lower edge of the corner is the top of the frame. */
    return (int)x >= x0 && (int)x < (int)hor &&
           (int)y < UI_MENU_CORNER_H && (int)y < (int)ver;
}

/* --- Public API ------------------------------------------------------------ */

esp_err_t ui_menu_init(void)
{
    if (s_owner != NULL && xTaskGetCurrentTaskHandle() != s_owner) {
        return menu_off_task("ui_menu_init");
    }
    s_owner = xTaskGetCurrentTaskHandle();
    return ESP_OK;
}

esp_err_t ui_menu_on_touch(const touch_event_payload_t *touch)
{
    if (!menu_on_owner("ui_menu_on_touch")) {
        return ESP_ERR_INVALID_STATE;
    }
    if (touch == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const TickType_t now = xTaskGetTickCount();
    /* Any event at all -- down, move or up, on a button or on bare glass --
     * counts as a touch for the auto-dismiss. That is what makes "no touch for
     * 10 s" the actual condition instead of "no BUTTON pressed for 10 s". */
    s_activity_tick = now;

    switch (touch->event) {
    case HIL_TOUCH_EVENT_DOWN:
        s_down_x = touch->x;
        s_down_y = touch->y;
        s_down_tick = now;
        s_long_fired = false;
        if (s_page != UI_MENU_PAGE_NONE) {
            /* The open page consumes this press: an action runs on the DOWN,
             * and the press is marked spent before the action runs so a press
             * that closes the overlay cannot be re-read as a closed-menu
             * gesture (a held Close button would otherwise re-open it). */
            s_press = false;
            const ui_menu_btn_t btn = menu_hit_test(touch->x, touch->y);
            /* One line per press and the only instrument that tells "the tap
             * missed" from "the coordinate arrived in another frame": read the
             * pair back against where the finger was, with the page's frame in
             * the `menu opened` line above it. Printed before the action so the
             * two lines stay in order. A point on no button -- bare sheet, the
             * air between two rows, off the frame -- is "background" and runs
             * nothing: (btn != NONE) is the only way into menu_run_action(),
             * and UI_MENU_BTN_NONE is -1, not a switch arm of its own. */
            ESP_LOGI(TAG, "touch DOWN (%u,%u) -> %s (btn %d, %s page)",
                     (unsigned)touch->x, (unsigned)touch->y,
                     menu_btn_name(btn), (int)btn,
                     (s_page == UI_MENU_PAGE_INFO) ? "device info" : "settings");
            if (btn != UI_MENU_BTN_NONE) {
                menu_run_action(btn);
            }
        } else {
            s_press = true;
        }
        break;

    case HIL_TOUCH_EVENT_MOVE:
        if (s_press && s_page == UI_MENU_PAGE_NONE && !s_long_fired &&
            menu_moved_off(touch->x, touch->y)) {
            s_press = false;
        }
        break;

    case HIL_TOUCH_EVENT_UP:
        if (s_press && s_page == UI_MENU_PAGE_NONE && !s_long_fired) {
            const TickType_t held = now - s_down_tick;
            if (held >= pdMS_TO_TICKS(UI_MENU_LONG_PRESS_MS)) {
                /* The poll never got to it (a late iteration); the release is
                 * still a long press, so open here rather than drop it. */
                s_long_fired = true;
                menu_open("long-press");
            } else if (menu_in_corner(s_down_x, s_down_y) &&
                       menu_in_corner(touch->x, touch->y)) {
                menu_open("corner tap");
            }
        }
        s_press = false;
        break;

    default:
        /* HIL_TOUCH_EVENT_NONE is never published (svc_touch.h), and the other
         * svc_touch event codes do not exist: a code here is a wiring bug. */
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t ui_menu_poll(void)
{
    if (!menu_on_owner("ui_menu_poll")) {
        return ESP_ERR_INVALID_STATE;
    }

    const TickType_t now = xTaskGetTickCount();

    if (s_page == UI_MENU_PAGE_NONE) {
        /* A press still down after the threshold opens the menu right away, so
         * the sheet appears while the finger is on the glass -- no release
         * needed and no second lag the release would add. */
        if (s_press && !s_long_fired &&
            (now - s_down_tick) >= pdMS_TO_TICKS(UI_MENU_LONG_PRESS_MS)) {
            s_long_fired = true;
            menu_open("long-press");
        }
        return ESP_OK;
    }

    if ((now - s_activity_tick) >= pdMS_TO_TICKS(UI_MENU_AUTOCLOSE_MS)) {
        ESP_LOGI(TAG, "auto-dismiss: no touch for %u s", UI_MENU_AUTOCLOSE_MS / 1000u);
        menu_close("auto-dismiss");
    }
    return ESP_OK;
}

bool ui_menu_is_open(void)
{
    return s_page != UI_MENU_PAGE_NONE;
}

esp_err_t ui_menu_close(const char *reason)
{
    if (!menu_on_owner("ui_menu_close")) {
        return ESP_ERR_INVALID_STATE;
    }
    if (reason == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    menu_close(reason);
    return ESP_OK;
}

#else /* !defined(PDL_UI_BACKEND_LVGL) */

/* Every board except the one that sets PDL_UI_BACKEND_LVGL (today: only
 * pdl_pins_es3c40p.h). This file compiles to an empty translation unit -- the
 * same shape as lvgl_port.c, ui_prayer_face.c and ui_face_mode.c -- so
 * lvgl_port.c never calls ui_menu_* there, no LVGL header is included, and the
 * V4 image links no menu symbol. */

#endif /* PDL_UI_BACKEND_LVGL */
