/*
 * ui_producer.c
 *
 * ChronoLink V4 OS -- display faces + on-device control page
 *
 * Application band (layer 6, Constitution section 11): this file owns UI and
 * display logic, uses the svc_time / svc_led / svc_backlight / svc_config
 * services, and never calls the HAL directly.
 *
 * TWO FACES (components/display_faces)
 *
 *   face 1 CLASSIC    the layouts documented below: big H:MM AM/PM, the lamp
 *                     badge, the two date lines, the RTC-untrusted banner and
 *                     the SET button. Owned by this file.
 *   face 0 PARCHMENT  the parchment face, owned by display_faces. This
 *                     file maps svc_config to display_face_style_t /
 *                     display_face_data_t, submits the five bake pages when a
 *                     bake-time value changes, submits one tick frame when a
 *                     live value changes, and falls back to the classic layouts
 *                     when display_faces_is_implemented() says no for the
 *                     configured id or when the panel is below the face's
 *                     minimum. A style choice never leaves the panel blank.
 *
 * Design: poll, do not subscribe. The face is a consumer of the clock, so it
 * calls svc_time_get_snapshot() from its own task -- svc_time.h licenses the
 * getters from any task -- and renders only when the formatted local
 * H:MM AM/PM changes. See docs/pr6-preflight.md sections 1 and 3 for the full
 * reasoning.
 *
 *   - 250 ms poll. Bounds the display lag to <250 ms and removes the 1 Hz
 *     beat between two independent second boundaries (the same second shown
 *     twice, or skipped entirely) that a plain 1 Hz poll would produce. Four
 *     cheap getter calls per second cost nothing.
 *   - Render on change. An unchanged screen submits nothing, so roughly one
 *     frame per second reaches the 3-slot queue and it cannot fill.
 *   - Clear the screen on the first frame only. A full-screen DM_CMD_CLEAR
 *     costs ~15-20 ms of DMA and lazily allocates the driver's 8 kB fill
 *     buffer, so it happens once per screen entry. Each frame contains the
 *     clock string, the lamp badge and the SET button (two DM_CMD_DRAW_TEXT_SCALED
 *     plus one DM_CMD_DRAW_RECT each), the two date lines, plus an optional red
 *     banner (fill + 2 text commands) when the RTC is untrusted. No per-frame
 *     erase: each scaled glyph blit paints its full rect including background,
 *     which is also why every label is padded to a fixed column count. Maximum
 *     is 1 clear + 3 + 2 + 3 = 9 commands against DM_MAX_CMDS_PER_FRAME 16; the
 *     control page uses 1 clear + 1 title + 7 rects + 7 labels = 16 (exactly the
 *     budget, asserted below), a parchment bake page is at most 15 and a
 *     parchment tick frame at most 14 (DF_FACE0_TICK_MAX_CMDS 16).
 *
 * The submit runs in this task, never in an esp_timer callback or the kernel
 * dispatcher: display_manager_submit_frame() can block for up to 5 ms waiting
 * for queue space (one drop reason, a full queue). The task is pinned to core 0,
 * leaving core 1 to the display pump in core1_task, which blocks on the frame
 * queue and draws each frame as soon as it lands.
 *
 * The task owns four screens: the provisioning AP screen (one unified layout
 * for both entry scenarios -- no credentials stored, and credential lockout),
 * and the three screens painted below it (the classic clock face, the parchment
 * face and the control page). The clock face is whichever face svc_config
 * selects -- the classic layouts in this file or the parchment face in
 * display_faces.
 * While the AP screen is up the loop submits one self-contained layout
 * (leading DM_CMD_CLEAR) and skips the page work entirely.
 *
 * RENDER ON CHANGE, WITHOUT A RETAINED KEY. What the panel shows is recorded as
 * a (state, hash) pair: ui_state_t names the screen that owns the panel, and a
 * 32-bit FNV-1a over that screen's own inputs names which version of it is up
 * (see "Panel state" below). A screen repaints when either one differs, so an
 * AP re-entry, a page switch, a passphrase rotation, a style change and a
 * time/date change all force a re-render -- and no key string is built,
 * compared or kept. The state is checked first, so a hash collision can only
 * ever delay a redraw within one screen, never show the wrong one; and because
 * nothing is retained, the provisioning credential does not outlive the frame
 * that prints it. The passphrase enters the AP hash as bytes and is stored
 * nowhere; the SSID does the same, which is a change of its own: the old key
 * kept the SSID in clear for the whole run because the key itself was retained.
 *
 * Touch (Slice 2c of the night-lamp UI, see docs/night-lamp-design.md section
 * 3.1). The panel carries two pages, and both are owned by this one task:
 *
 *   FACE     the clock above, plus a small SET button in the top-left corner
 *            (UI_SET_* geometry) that opens the control page. A tap anywhere
 *            else on the face does nothing -- the provisional whole-screen
 *            lamp-cycle control from Slice 1 is gone. When the parchment face
 *            is selected this page is drawn by display_faces instead, and the
 *            SET button stays this file's: it is submitted as a two-command
 *            overlay frame on the poll after a bake completes, because the face
 *            owns the whole panel and knows nothing about touch.
 *   CONTROL  a six-row button page (mode, brightness -/+, cycle, face,
 *            backlight auto, back), laid out from the live display size so it
 *            fits 320x480 and 480x320 alike. Each button shows the value it acts
 *            on, read from svc_led_get_state() / svc_backlight_get_*() /
 *            svc_config_get(), so the page is a view of the services and never a
 *            second copy of the state.
 *
 * Touch arrives as EVENT_TOUCH_INPUT on an 8-deep subscriber queue that
 * ui_producer_start() creates and registers; the loop drains it non-blocking
 * once per poll, after the AP branch, so a tap is ignored while the
 * provisioning screen owns the panel and the queue is flushed when that screen
 * goes away. Only HIL_TOUCH_EVENT_DOWN is a tap (the service already collapses
 * a held finger into one DOWN), taps closer than 300 ms are dropped, and every
 * tap is hit-tested against rectangles expressed in the same display space
 * Slice 2a makes svc_touch publish -- exactly one action per tap. This is still
 * one producer and one task: the buttons are just more commands in the same
 * frame, and every call is application -> service, never the HAL.
 */
#include "ui_producer.h"
#include "display_manager.h"
#include "display_faces.h"   /* face 0 (parchment) geometry/bake/tick + assets */
#include "svc_time.h"
#include "svc_network.h"
#include "svc_prayer_engine_service.h"
#include "svc_config.h"      /* face_* keys: the face selection, style and weather chip */
#include "svc_led.h"
#include "svc_backlight.h"
#include "svc_touch.h"   /* touch_event_payload_t + the HIL_TOUCH_EVENT_* codes */
#include "event_bus.h"   /* EVENT_TOUCH_INPUT, event_bus_subscribe() */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "font_ui_sans.h"

static const char *TAG = "ui_producer";

/* Layout: portrait 320x480, font_id 1 (FONT_UI_SANS, RGB565); font_id 0
   (FONT_BUILTIN_8X8) remains the mono path for 1-bit panels.
   8 glyphs = 64 px wide. */
#define UI_CLOCK_X 128   /* (320 - 8*8) / 2 */
#define UI_CLOCK_Y 232

#define UI_POLL_PERIOD_MS 250

/* --------------------------------------------------------------------------
 * Pages (night-lamp Slice 2c)
 *
 * FACE is the clock. CONTROL is the on-device settings page. Only the producer
 * task touches s_page, and a tap is its only writer.
 * -------------------------------------------------------------------------- */
typedef enum {
    UI_PAGE_FACE = 0,
    UI_PAGE_CONTROL = 1,
} ui_page_t;

/* --------------------------------------------------------------------------
 * Panel state: what is on the glass, and which version of it
 *
 * Render-on-change has to answer two questions every poll: does the panel show
 * the screen this branch is about to draw, and does it show the same VERSION of
 * it? A retained key string answers both at once with one strcmp() over a
 * ~120-byte buffer, which is what this file used to do: every renderer built a
 * key ("AP_<ssid>_<8 hex>", "FACE_<clock>|<dates>|<banner>|<lamp>", "CTL_<7
 * labels>", or the face's own tick key) and a prefix test told you which screen
 * held the panel. The pair below answers the two questions separately, and
 * better:
 *
 *   s_panel_state  which screen owns the panel. An enum, so "does the panel
 *                  show the AP screen" is a comparison instead of a prefix test
 *                  on a string, and a mistyped state is a compile error instead
 *                  of a key that silently never matches.
 *   s_panel_hash   FNV-1a over that screen's own inputs. 32 bits, so a
 *                  collision is a 2^-32 miss on ONE poll of ONE screen -- and
 *                  because the state is compared first, a collision can only
 *                  delay a redraw, never swap two screens.
 *
 * UI_STATE_UNKNOWN means "the panel shows something this file did not record":
 * the startup splash, a bake page in flight, or a panel re-initialised under
 * us. It is the initial value and the value every invalidation path restores,
 * and it matches no renderer, so the next poll repaints -- exactly the
 * semantics of the empty key string it replaces.
 *
 * The pair replaces `char s_last_text[160]`, which held the key itself. The
 * buffer also had a coupling worth naming: display_face0_key()'s worst case is
 * 185 bytes (DF_KEY_FULL_MAX) and the widest configuration this file can
 * actually hand it measures 156, so the copy fit -- with three bytes to spare
 * and nothing in the type system saying so. Hashing the key in place removes
 * the copy, the bound and the coupling.
 * -------------------------------------------------------------------------- */
typedef enum {
    UI_STATE_UNKNOWN = 0,   /* nothing recorded: the panel is not ours to trust */
    UI_STATE_AP,            /* provisioning AP screen */
    UI_STATE_FACE,          /* classic clock face (this file) */
    UI_STATE_FACE0,         /* parchment face (display_faces) */
    UI_STATE_CONTROL,       /* control page */
} ui_state_t;

/* FNV-1a, 32-bit: one xor and one multiply per byte, no table, no allocation,
   no dependence on libc's locale. Three shapes of the same loop:
     ui_fnv1a32(s)       a whole string, seeded with the FNV offset basis
     ui_hash_str(h, s)   one string folded into a running hash
     ui_hash_mix(h, v)   one 32-bit word folded in, little-endian byte order
   and two composed ones, which are what the renderers use:
     ui_hash_begin(st)   seed a screen's hash with its own state tag mixed in,
                         so the same inputs on two screens cannot collide
     ui_hash_field(h,s)  fold one string field in as ONE word (its own
                         ui_fnv1a32()), which is what keeps the field boundaries
                         unambiguous: "AB" then "C" and "A" then "BC" are two
                         words either way, but different ones, instead of the
                         same five bytes through one loop.
   Folding each field whole also means a field can grow (the clock line gaining
   a suffix, a date line gaining a year digit) without widening anything here.

   No host test covers this: ui_producer needs ESP-IDF headers (FreeRTOS queues,
   esp_log, the svc_* APIs), so there is no host suite to run it in. What is
   checkable without one is checked here -- the _Static_asserts bound the
   strings that are DRAWN, which is the part a silent truncation would corrupt
   -- and the rest is argued by construction: every field a screen draws is
   folded in next to the snprintf() that produces it, so a new field is one line
   away from the hash that must include it. A field that is drawn but not folded
   would make the panel stale until the next change. */
#define UI_FNV_OFFSET 2166136261u
#define UI_FNV_PRIME  16777619u

static uint32_t ui_hash_str(uint32_t h, const char *s)
{
    for (; *s; ++s) {
        h ^= (uint8_t)*s;
        h *= UI_FNV_PRIME;
    }
    return h;
}

static uint32_t ui_hash_mix(uint32_t h, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        h ^= (uint8_t)(v >> (8 * i));
        h *= UI_FNV_PRIME;
    }
    return h;
}

static uint32_t ui_fnv1a32(const char *s)
{
    return ui_hash_str(UI_FNV_OFFSET, s);
}

static uint32_t ui_hash_begin(ui_state_t st)
{
    return ui_hash_mix(UI_FNV_OFFSET, (uint32_t)st);
}

static uint32_t ui_hash_field(uint32_t h, const char *s)
{
    return ui_hash_mix(h, ui_fnv1a32(s));
}

/* Corner button on the face that opens the control page. Top-LEFT on purpose:
   the lamp badge is centred at the top (x = 64..256 at 320 px wide) and the
   red time-invalid banner owns the bottom 60 px, so this corner is the only
   strip that no other element claims in every state. */
#define UI_SET_X 4
#define UI_SET_Y 4
#define UI_SET_W 50
#define UI_SET_H 30

/* Control page skeleton -- six rows, therefore seven buttons:
   MODE | BRI- BRI+ | CYCLE | FACE | BL AUTO | BACK. Every coordinate is derived
   from the live display size in control_layout(), so the page fits 320x480 and
   480x320 without a second table. */
#define UI_CTL_ROWS    6
#define UI_MARGIN      8   /* page margin: left, right, bottom */
#define UI_ROW_GAP     8   /* between rows, and between the two BRI buttons */
#define UI_LABEL_PAD   4   /* between a button edge and its label */
#define UI_LABEL_MIN_H 10
#define UI_LABEL_MAX_H 24  /* never taller than the clock's own 24 px face */

/* One label field, NUL included: 15 columns is the longest label
   ("MODE MANUAL OFF"), and "FACE PARCHMENT" fits in 14. */
#define UI_LABEL_MAX 16

/* Scratch for one unpadded label, before set_field() pads it. The widest forms
   this file builds are "MODE MANUAL OFF" and "LAMP MANUAL OFF": 5 ("MODE ") +
   6 ("MANUAL") + 1 + 3 ("OFF") + NUL = 16. Every other format is shorter
   ("CYCLE LAMP OFF" 15, "FACE PARCHMENT" 15, "BL MANUAL 100%" 13,
   "BRI+ 100%" 10), so 16 is the bound and 24 is the buffer both users declare. */
#define UI_RAW_MAX 24

_Static_assert(UI_RAW_MAX >= 5u + 6u + 1u + 3u + 1u,
               "the label scratch buffer must hold the widest control label "
               "and a NUL");

/* Lamp brightness step of the -/+ buttons, in percent. 10 % is one visible
   notch of the 0..100 range; a tap renders exactly one frame, so the step size
   costs nothing and never repeats. */
#define UI_LAMP_BRI_STEP 10

typedef enum {
    UI_BTN_MODE = 0,     /* cycle OFF -> MANUAL -> AUTO */
    UI_BTN_BRI_DOWN,     /* lamp brightness -10 % */
    UI_BTN_BRI_UP,       /* lamp brightness +10 % */
    UI_BTN_CYCLE,        /* palette cycle on/off */
    UI_BTN_FACE,         /* cycle the display face (display_faces) */
    UI_BTN_BL_AUTO,      /* LCD backlight AUTO on/off */
    UI_BTN_BACK,         /* return to the clock face */
    UI_BTN_COUNT
} ui_btn_t;

/* Fixed column count per label. The scaled-glyph blit paints its whole rect
   including background, so a shorter value drawn over a longer one would leave
   the tail of the old value visible. Each number is the exact length of the
   longest form of that label -- see build_control_labels(). */
static const uint8_t k_btn_cols[UI_BTN_COUNT] = { 15, 9, 9, 14, 14, 12, 4 };

/* The whole page must fit one frame: one clear (when the page changed), one
   title, and two commands (rect + label) per button. */
_Static_assert(2 * UI_BTN_COUNT + 2 <= DM_MAX_CMDS_PER_FRAME,
               "the control page (clear + title + rect+label per button) "
               "must fit in one display_manager frame");

/* Axis-aligned rectangle in display space: the frame svc_touch publishes
   (Slice 2a) and the frame HAL_GFX draws in, which is what lets one set of
   numbers be both drawn and hit-tested. */
typedef struct {
    int16_t x, y, w, h;
} ui_rect_t;


/* Lamp badge (Slice 1 touch feedback). Fixed column count on purpose: the
   scaled-glyph blit paints its whole rect including background, so a shorter
   string drawn over a longer one would leave the tail of the old one visible.
   16 columns covers the longest label, "LAMP MANUAL OFF" (15 chars), so the
   pad is always a pad and never a truncation; at h=18 a column is ~12 px, i.e.
   192 px of 320 -- centred, and clear of the red banner (H-70 .. H-10). */
#define UI_LAMP_LABEL_W 16
#define UI_LAMP_LABEL_Y 16   /* top of the face; the clock starts at y ~197 */

/* Touch input. 8 slots is ~2 s of MOVE traffic: the loop drains every 250 ms,
   and event_bus_dispatch() drops a copy rather than blocking when a subscriber
   queue is full, so the depth only has to survive one poll. */
#define UI_TOUCH_QUEUE_DEPTH 8

/* Minimum spacing between two accepted taps. A finger that taps twice inside
   300 ms is one gesture, not two mode changes; it also hides the contact
   bounce the controller reports as a DOWN/UP/DOWN burst. */
#define UI_TAP_DEBOUNCE_MS 300

/* hal_gfx_color_t is RGB565, so pack the channels instead of passing a 24-bit
   literal (0xFFFFFF would be truncated to 0xFFFF). */
#define UI_COLOR_BLACK HAL_GFX_ColorFromRGB(0x00, 0x00, 0x00)
#define UI_COLOR_WHITE HAL_GFX_ColorFromRGB(0xFF, 0xFF, 0xFF)

/* The payload is memcpy'd out of evt.data, so it must fit; event_init_payload()
   would otherwise truncate the edge silently. 6 bytes today, data[] is 32. */
_Static_assert(sizeof(touch_event_payload_t) <= sizeof(((event_t *)0)->data),
               "touch_event_payload_t exceeds event_t.data size");

static TaskHandle_t s_producer_task = NULL;

/* What the panel shows: which screen owns it, and which version of that screen.
   The pair replaces the retained draw-key string -- see "Panel state" above.
   Written only by the producer task, and only after a frame was accepted. */
static ui_state_t s_panel_state = UI_STATE_UNKNOWN;
static uint32_t   s_panel_hash  = 0;

/* The panel generation this task last acted on (display_manager's recovery
   counter). A change means the panel was re-initialised, which leaves it
   cleared -- see the poll in ui_producer_task(). */
static uint32_t s_panel_generation_seen = 0;

/* Touch subscription. Created and registered by ui_producer_start() before the
   task exists; only the producer task reads it afterwards. */
static QueueHandle_t s_touch_q = NULL;

/* Tap debounce, owned by the producer task. s_have_last_tap exists because
   tick 0 is a legal timestamp (right after boot): without the flag the first
   tap would be compared against an uninitialised baseline. */
static TickType_t s_last_tap_tick = 0;
static bool       s_have_last_tap = false;

/* Padded badge text, owned by the producer task. It is both drawn and folded
   into the draw key, so the rect can never shrink without a redraw. */
static char s_lamp_label[UI_LAMP_LABEL_W + 1] = {0};
static bool s_lamp_known = false;

/* Which page the panel should be showing. FACE at boot (the splash is a clock
   screen); the only writers are the SET tap and the BACK tap, both in the
   producer task, so there is nothing to lock. */
static ui_page_t s_page = UI_PAGE_FACE;

/* --------------------------------------------------------------------------
 * Display faces (components/display_faces)
 *
 * svc_config duplicates the face counts on purpose -- a layer-5 header must not
 * include a layer-6 one -- so the duplication is checked here, where both are in
 * scope, instead of trusted. If a face is added or a palette grows, this stops
 * the build rather than letting the modulo in control_action() address a face
 * that does not exist, or a style index address a colour that is out of range
 * (the face indexes its palette table directly, so an out-of-range value is an
 * out-of-bounds read, not a wrong colour).
 * -------------------------------------------------------------------------- */
_Static_assert(SVC_CONFIG_FACE_COUNT == DISPLAY_FACE_COUNT,
               "svc_config face count must match display_faces");
_Static_assert(SVC_CONFIG_FACE_PAPER_COUNT == DF_PAPER_COUNT,
               "svc_config paper count must match display_faces");
_Static_assert(SVC_CONFIG_FACE_HIGHLIGHT_COUNT == DF_HIGHLIGHT_COUNT,
               "svc_config highlight count must match display_faces");
_Static_assert(SVC_CONFIG_FACE_DIAL_COUNT == DF_DIAL_COUNT,
               "svc_config dial count must match display_faces");
_Static_assert(SVC_CONFIG_FACE_WEATHER_MAX == DF_CHIP_MAX,
               "the chip text svc_config accepts must be exactly what the face prints");
_Static_assert(SVC_CONFIG_FACE_MASJID_MAX == DF_MASJID_MAX,
               "the masjid label svc_config accepts must be exactly what the face prints");
_Static_assert(SVC_CONFIG_PRAYER_COUNT == DF_PRAYER_COUNT,
               "svc_config prayer count must match display_faces");
_Static_assert(SVC_CONFIG_FACE_BRIGHTNESS_MAX <= 100u,
               "display_face_style_t::brightness is documented as 0..100");
_Static_assert(SVC_CONFIG_FACE_BRIGHTNESS_PCT_MIN >= 1u,
               "the contract's floor must still be a visible paper");
_Static_assert(SVC_CONFIG_FACE_DIAL_MODE_COUNT == 2,
               "dial_mode is min|mmss -- the face reads exactly two forms");
_Static_assert(DF_FACE0_TICK_MAX_CMDS <= DM_MAX_CMDS_PER_FRAME,
               "a face tick frame must fit one display_manager frame");
/* The composed chip and the numeric Hijri line are built into fixed buffers, so
   their worst cases are asserted instead of trusted: an int8_t temperature
   bottoms out at -128, a uint8_t humidity tops out at 100, and the Hijri year
   is a uint16_t. */
_Static_assert(DF_CHIP_MAX >= sizeof("-128C 100%"),
               "the composed weather chip must fit the chip buffer");
_Static_assert(DF_LINE_MAX >= sizeof("00/00/00000"),
               "the numeric Hijri line must fit a date line");

/* Configuration snapshot, re-read once per poll. s_cfg_known exists because
   svc_config_get() can fail (ESP_ERR_INVALID_STATE before svc_config_start(),
   ESP_ERR_TIMEOUT if the snapshot lock stalls) and because a zeroed snapshot is
   not a usable default: brightness 0 would black the paper out. On failure the
   last good snapshot stays in place -- flapping the panel between two styles
   because a mutex stalled would be worse than one stale poll. main.c starts
   svc_config before this task, so in practice the flag is set on the first poll.
   svc_config_get() assigns *out only under the lock and only on success. */
static svc_config_t s_cfg;
static bool         s_cfg_known = false;

/* Two-tier render state for face 0, owned by the producer task.
     s_face0_key   the bake key of the picture on the panel ("" = none)
     s_face0_page  the bake page to submit next; DF_FACE0_BAKE_FRAMES = no bake
                   in flight (all pages submitted)
     s_face0_pending  the corner SET button still has to be painted over the
                   finished bake (it is this file's chrome, not the face's)
   The tick tier reuses s_panel_state / s_panel_hash: whatever the face last
   painted -- bake or tick -- is what is on the panel, and the recorded pair says
   so. A bake in flight leaves it UI_STATE_UNKNOWN, because the panel then holds
   a picture no tick has painted over. */
/* 256 bytes: display_face0_key()'s own worst case (the style block plus nine
   numerics and three text fields) is 185 and the bake key's is 156, so this
   buffer is never the reason a key comes back 0. The bake key stays an exact
   string compare on purpose -- both sides are built by the same function into
   this same-sized buffer, so exactness costs nothing here, and a false match
   would leave the wrong picture on the panel without ever re-baking it. The
   tick key needs no retained copy at all: it is hashed in place. */
static char    s_face0_key[256] = {0};
static uint8_t s_face0_page = DF_FACE0_BAKE_FRAMES;
static bool    s_face0_set_pending = false;

/* --------------------------------------------------------------------------
 * Lamp badge text + tap handling
 * -------------------------------------------------------------------------- */

static const char *lamp_mode_name(uint8_t mode)
{
    switch (mode) {
    case SVC_LED_MODE_OFF:    return "OFF";
    case SVC_LED_MODE_MANUAL: return "MANUAL";
    case SVC_LED_MODE_AUTO:   return "AUTO";
    default:                  return "?";
    }
}

/* Write `raw` into `dst` as exactly `cols` columns: padded with spaces, or cut
   if it were ever longer than the field. Explicit rather than snprintf("%-*s")
   so the width is a property of the caller, not of a format string, and so a
   longer label can never produce a wider rect than the one already on screen
   (which is what would leave glyph residue behind). */
static void set_field(char *dst, size_t cap, const char *raw, uint8_t cols)
{
    if (cap == 0) {
        return;
    }
    if ((size_t)cols + 1 > cap) {
        cols = (uint8_t)(cap - 1);   /* defensive: never write past the buffer */
    }

    size_t len = strlen(raw);
    if (len > (size_t)cols) {
        len = (size_t)cols;
    }

    memcpy(dst, raw, len);
    for (size_t i = len; i < (size_t)cols; i++) {
        dst[i] = ' ';
    }
    dst[cols] = '\0';
}

/* The lamp badge is just one field of UI_LAMP_LABEL_W columns. */
static void set_lamp_label(const char *raw)
{
    set_field(s_lamp_label, sizeof s_lamp_label, raw, UI_LAMP_LABEL_W);
}

/* Re-read the lamp state and rebuild the padded badge.

   Called on every poll, not only when a tap happens: svc_led decides on its own
   tick (window, lux dwell, brightness), so the badge can change with no event
   to tell us. svc_led_start() runs *after* this task in main.c and fails closed
   with ESP_ERR_INVALID_STATE until then, so the first polls get a placeholder;
   after one successful read a failed read (snapshot lock timeout) holds the
   last badge instead of flapping the panel between two states. */
static void refresh_lamp_label(void)
{
    svc_led_state_t led;

    if (svc_led_get_state(&led) == ESP_OK) {
        /* Longest form is "LAMP MANUAL OFF" (15 of the 16 columns). */
        char raw[UI_RAW_MAX];
        snprintf(raw, sizeof raw, "LAMP %s %s",
                 lamp_mode_name(led.mode), led.commanded_on ? "ON" : "OFF");
        set_lamp_label(raw);
        s_lamp_known = true;
        return;
    }

    if (!s_lamp_known) {
        set_lamp_label("LAMP --");
    }
}

/* --------------------------------------------------------------------------
 * Display face configuration (components/display_faces)
 * -------------------------------------------------------------------------- */

/* Re-read the configuration snapshot. svc_config_get() either fills the whole
   struct under its lock or fails without touching it, so writing straight into
   s_cfg is safe; a failure leaves the last good snapshot in place. */
static void refresh_config(void)
{
    if (svc_config_get(&s_cfg) == ESP_OK) {
        s_cfg_known = true;
    }
}

/* True when the configured face is one this build draws through display_faces.
   False for the classic face, for an unreadable config, and for an id that is
   out of range -- svc_config rejects those on load and in its setter, but NVS
   contents are not this file's to trust. */
static bool face0_selected(void)
{
    return s_cfg_known &&
           (uint8_t)s_cfg.face_id < (uint8_t)SVC_CONFIG_FACE_COUNT &&
           display_faces_is_implemented(s_cfg.face_id);
}

/* Short uppercase name for the FACE button. display_faces_name() returns the
   registry identifier ("parchment"), which is neither uppercase nor 14
   columns wide, and the placeholder UI font has no lowercase glyphs -- so the
   button gets its own table, keyed by index, with a "?" for an id that is out of
   range (never reached through the button, which only cycles valid ids, but this
   is also a view of what NVS holds). */
static const char *face_short_name(uint8_t id)
{
    switch (id) {
    case DISPLAY_FACE_PARCHMENT:          return "PARCHMENT";
    case DISPLAY_FACE_CLASSIC:            return "CLASSIC";
    default:                              return "?";
    }
}

/* Style from the snapshot. The indexes were range-checked on load and in their
   setters, and the counts are asserted equal above, so the casts are exact and
   the face never indexes outside its palette tables.

   Every field of display_face_style_t is written: a style is a whole picture,
   and a field left at zero would silently switch a gate off (see the struct's
   comment in display_faces.h). memset() first so no padding byte can make two
   otherwise-identical styles compare unequal in the face's draw key. */
static void face_style_from_config(display_face_style_t *s)
{
    memset(s, 0, sizeof *s);

    s->paper        = s_cfg.face_paper;
    s->highlight    = s_cfg.face_highlight;
    s->dial         = s_cfg.face_dial;
    s->brightness   = s_cfg.face_brightness;   /* also brightness_pct */
    s->hl_rgb565    = s_cfg.face_hl_rgb565;
    s->dial_rgb565  = s_cfg.face_dial_rgb565;
    s->clock_px     = s_cfg.face_clock_px;
    s->card_px      = s_cfg.face_card_px;
    s->time_24h     = (s_cfg.face_time_format == 24u);
    s->dial_mmss    = (s_cfg.face_dial_mode == (uint8_t)SVC_CONFIG_FACE_DIAL_MODE_MMSS);
    s->micro_labels = s_cfg.face_micro_labels;
    s->iqamah       = s_cfg.face_iqamah_enable;
    s->pills        = s_cfg.face_pills_enable;
    s->jumuah       = s_cfg.face_jumuah_enable;
    s->weather      = s_cfg.face_weather_enable;
    s->lattice      = s_cfg.face_lattice_enable;
    s->watermark    = s_cfg.face_watermark_enable;

    /* svc_config validated the label (printable, <= 26 characters), so this
       copy cannot truncate a legal value; the face uppercases it. */
    snprintf(s->masjid_label, sizeof s->masjid_label, "%s", s_cfg.face_masjid_label);
}

/* Seconds since local midnight -> minutes since midnight, or DF_TIME_NONE.
   UINT32_MAX is svc_prayer_engine_service_times_t's "no such prayer / no jamat
   this season" sentinel; anything at or past 24:00 is not a time the face can
   print. */
static uint16_t face_min_or_none(uint32_t sec)
{
    if (sec == UINT32_MAX || sec >= 24u * 3600u) {
        return (uint16_t)DF_TIME_NONE;
    }
    return (uint16_t)(sec / 60u);
}

/* Build the face's inputs from the services this task already polls: no new
   subscription, nothing on the per-frame path. `snap` is NULL when the time
   service cannot answer; the face then prints dashes rather than a guess, which
   is exactly what display_face_data_t::valid is for. */
static void face_fill_data(const svc_time_snapshot_t *snap, display_face_data_t *d)
{
    svc_prayer_engine_times_t times;
    const bool have_times =
        (svc_prayer_engine_service_get_times(&times) == ESP_OK) && times.valid;

    memset(d, 0, sizeof *d);
    d->next_idx = DF_NONE;
    for (int i = 0; i < DF_PRAYER_COUNT; i++) {
        d->adhan_min[i] = (uint16_t)DF_TIME_NONE;
        d->jamat_min[i] = (uint16_t)DF_TIME_NONE;
    }
    /* memset() zeroed these, and 0 is a legal minute (00:00), so "no sunrise"
       has to be written explicitly or the pill would claim midnight. The same
       holds for Islamic midnight: 0 would end Isha's interval at 00:00 and mute
       the bar for the rest of the night. */
    d->sunrise_min  = (uint16_t)DF_TIME_NONE;
    d->sunset_min   = (uint16_t)DF_TIME_NONE;
    d->midnight_min = (uint16_t)DF_TIME_NONE;

    if (snap) {
        d->valid         = snap->valid;
        d->rtc_untrusted = snap->rtc_untrusted;
        d->hour24        = snap->local.hours;
        d->minute        = snap->local.minutes;
        d->second        = snap->local.seconds;
    }

    if (have_times) {
        const uint32_t adhan[DF_PRAYER_COUNT] = {
            times.fajr_sec, times.dhuhr_sec, times.asr_sec,
            times.maghrib_sec, times.isha_sec,
        };

        for (int i = 0; i < DF_PRAYER_COUNT; i++) {
            d->adhan_min[i] = face_min_or_none(adhan[i]);
            d->jamat_min[i] = face_min_or_none(times.jamat_sec[i]);
        }

        /* The pills print these, so they are part of the bake key, not the
           per-second one. */
        d->sunrise_min = face_min_or_none(times.sunrise_sec);
        d->sunset_min  = face_min_or_none(times.sunset_sec);

        /* Tick-time, not printed: where Isha's interval ends (DEFERRED_WORK A1).
           Deliberately NOT face_min_or_none(): that clamps at 24:00, and the
           engine may legitimately place Islamic midnight after local midnight
           (25:30 at 51 N in December), which the face's window arithmetic below
           is written to handle. */
        d->midnight_min = (times.midnight_sec == UINT32_MAX)
                          ? (uint16_t)DF_TIME_NONE
                          : (uint16_t)(times.midnight_sec / 60u);
    }

    /* Both date lines need a trustworthy clock: an OSF-set RTC means the epoch
       (and therefore the date) is meaningless, so the face draws its dashes
       form instead -- the same rule the classic face follows. */
    if (snap && snap->valid && !snap->rtc_untrusted) {
        time_t    epoch = 0;
        struct tm tm_local;

        if (svc_time_get_epoch(&epoch) == ESP_OK &&
            localtime_r(&epoch, &tm_local) != NULL) {
            /* The same string the classic face prints; the face uppercases it
               again before drawing. */
            strftime(d->greg_line, sizeof d->greg_line, "%a %d %b %Y", &tm_local);
        }
    }

    if (have_times && times.hijri_year != 0) {
        /* DD/MM/YYYY rather than a month name: it is 10 columns, which is the
           width the line has, and it needs no month table on this side. */
        snprintf(d->hijri_line, sizeof d->hijri_line, "%02u/%02u/%u",
                 (unsigned)times.hijri_day, (unsigned)times.hijri_month,
                 (unsigned)times.hijri_year);
    }

    /* Countdown to the next adhan, INCLUDING the overnight one. When every adhan
       of today has already passed, the next one is tomorrow's Fajr: the line then
       counts across midnight, and the face marks that case with "+1d" inside its
       7-column name field so the hours it adds are visible instead of being a
       quiet lie about today. Before Fajr this is simply today's first adhan. */
    if (d->valid && !d->rtc_untrusted) {
        const int now_min = (int)d->hour24 * 60 + (int)d->minute;
        int       next    = -1;

        for (int i = 0; i < DF_PRAYER_COUNT; i++) {
            if (d->adhan_min[i] != (uint16_t)DF_TIME_NONE &&
                (int)d->adhan_min[i] > now_min) {
                next = i;
                break;
            }
        }

        if (next < 0 && d->adhan_min[0] != (uint16_t)DF_TIME_NONE) {
            next = 0;   /* nothing left today: the next adhan is tomorrow's Fajr */
        }

        if (next >= 0) {
            int span = 0;
            int in;

            if (next > 0 && d->adhan_min[next - 1] != (uint16_t)DF_TIME_NONE) {
                span = (int)d->adhan_min[next] - (int)d->adhan_min[next - 1];
            } else if (next == 0 &&
                       d->adhan_min[DF_PRAYER_COUNT - 1] != (uint16_t)DF_TIME_NONE) {
                /* The bar has been filling since yesterday's Isha. */
                span = 24 * 60 - (int)d->adhan_min[DF_PRAYER_COUNT - 1] +
                       (int)d->adhan_min[0];
            }

            /* Fajr behind us means tomorrow's: that is the only wrap, and it is
               also the only case where the bar crosses midnight. */
            in = (int)d->adhan_min[next] - now_min;
            if (in <= 0) {
                in += 24 * 60;
            }

            d->next_idx      = (uint8_t)next;
            d->next_in_min   = (uint16_t)in;
            d->next_span_min = (uint16_t)(span > 0 ? span : 0);
        }
    }

    /* The chip is configuration, not a sensor: this build has no weather
       service. Two sources, in that order of precedence:
         1. face_weather, the free-text override ("12C CLEAR") when it is set;
         2. temperature and humidity from the contract (temp_c / humidity_pct),
            composed the way the preview does ("17C 93%").
       weather_enable=false leaves the line empty, which the face paints as
       nothing at all (the bake draws no chip pill either). A fail-closed
       svc_config leaves the field empty, which the face paints as blanks over
       the old reading. */
    if (s_cfg.face_weather_enable) {
        if (s_cfg.face_weather[0] != '\0') {
            snprintf(d->weather_line, sizeof d->weather_line, "%s", s_cfg.face_weather);
        } else {
            snprintf(d->weather_line, sizeof d->weather_line, "%dC %u%%",
                     (int)s_cfg.face_temp_c, (unsigned)s_cfg.face_humidity_pct);
        }
    }
}

/* The panel no longer belongs to face 0, so drop the bake key: the next
   selection must re-bake instead of trusting a key that describes a picture the
   panel no longer shows. Three callers, and each one is a panel the face did
   not paint:
     - the CONTROL page opens (a tap on the SET button). The control page always
       begins with a clear, so returning with BACK has to re-bake.
     - the AP screen ends (provisioning finished). The AP screen owned the panel
       from y = 0 to y = 235 and its key never matched a face key, so the stale
       bake key would skip the re-bake and leave the AP screen's lines in place.
     - the face renders and does not own the panel: the classic face was
       selected, or the panel is below face 0's minimum. A later switch back to
       face 0 must re-bake.
   A bake's own page 0 also wipes whatever is on the panel. That is not a
   caller, for the opposite reason: page 0 is the start of the picture that IS
   wanted, so it re-requests the SET overlay instead of forgetting anything (see
   s_face0_set_pending and the completion path in render_face0()). */
static void face0_forget(void)
{
    s_face0_page        = DF_FACE0_BAKE_FRAMES;
    s_face0_key[0]      = '\0';
    /* Whatever the next selection bakes, its page 0 clear wipes the overlay, so
       the request has to be re-issued by that bake -- not carried over from the
       bake that painted the picture the panel no longer shows. */
    s_face0_set_pending = false;
}

/* --------------------------------------------------------------------------
 * Hit-test geometry (night-lamp Slice 2c)
 *
 * One source of truth per control: the same functions return the rectangles the
 * renderer draws and the rectangles the tap handler tests, so the two can never
 * drift apart. Everything is in display space -- svc_touch already applied
 * touch_rotation / touch_mirror_* (Slice 2a) -- and in the same frame that
 * HAL_GFX_GetDisplayWidth() / Height() report, which is the frame drawn in.
 * -------------------------------------------------------------------------- */

/* Is (x, y) inside `r`? Half-open on every edge, so two buttons that share an
   edge can never both claim a point. Compared as int: the payload's coordinates
   are unsigned and a rect may legitimately sit at 0. */
static bool rect_hit(const ui_rect_t *r, uint16_t x, uint16_t y)
{
    return (int)x >= (int)r->x && (int)x < (int)r->x + (int)r->w &&
           (int)y >= (int)r->y && (int)y < (int)r->y + (int)r->h;
}

/* The face's SET button: a fixed-size corner zone, so nothing else on the clock
   face has to move and the rect is stable at every panel size. */
static void face_set_rect(ui_rect_t *r)
{
    r->x = UI_SET_X;
    r->y = UI_SET_Y;
    r->w = UI_SET_W;
    r->h = UI_SET_H;
}

/* Height reserved above the first control row, for the "CONTROL" title. */
static int control_head_h(int H)
{
    int h = H / 12;
    if (h < 16) h = 16;
    if (h > 40) h = 40;
    return h;
}

/* Lay the control page out for a W x H display. Six equal rows: row 0 full
   width (MODE), row 1 split in two (BRI- / BRI+), rows 2..5 full width (CYCLE,
   FACE, BL AUTO, BACK). A very short panel keeps a 24 px floor per row instead
   of shrinking the labels into illegibility; the bottom row then runs past the
   edge and is clipped, which is a better failure than an unreadable button.
   320x480 gives rows at y = 48, 120, 192, 264, 336, 408 (h = 64); 480x320 gives
   y = 34, 81, 128, 175, 222, 269 (h = 39). */
static void control_layout(int W, int H, ui_rect_t out[UI_BTN_COUNT])
{
    const int m      = UI_MARGIN;
    const int head_h = control_head_h(H);
    const int y0     = head_h + UI_ROW_GAP;
    int       avail  = H - y0 - m;
    int       row_h  = (avail - (UI_CTL_ROWS - 1) * UI_ROW_GAP) / UI_CTL_ROWS;
    int       y      = y0;
    int       full_w;
    int       half_w;

    if (row_h < 24) {
        row_h = 24;
    }

    full_w = W - 2 * m;
    half_w = (full_w - UI_ROW_GAP) / 2;

    out[UI_BTN_MODE] = (ui_rect_t){ .x = (int16_t)m,
                                    .y = (int16_t)y,
                                    .w = (int16_t)full_w,
                                    .h = (int16_t)row_h };
    y += row_h + UI_ROW_GAP;

    out[UI_BTN_BRI_DOWN] = (ui_rect_t){ .x = (int16_t)m,
                                        .y = (int16_t)y,
                                        .w = (int16_t)half_w,
                                        .h = (int16_t)row_h };
    out[UI_BTN_BRI_UP] = (ui_rect_t){ .x = (int16_t)(m + half_w + UI_ROW_GAP),
                                      .y = (int16_t)y,
                                      .w = (int16_t)half_w,
                                      .h = (int16_t)row_h };
    y += row_h + UI_ROW_GAP;

    out[UI_BTN_CYCLE] = (ui_rect_t){ .x = (int16_t)m,
                                     .y = (int16_t)y,
                                     .w = (int16_t)full_w,
                                     .h = (int16_t)row_h };
    y += row_h + UI_ROW_GAP;

    out[UI_BTN_FACE] = (ui_rect_t){ .x = (int16_t)m,
                                    .y = (int16_t)y,
                                    .w = (int16_t)full_w,
                                    .h = (int16_t)row_h };
    y += row_h + UI_ROW_GAP;

    out[UI_BTN_BL_AUTO] = (ui_rect_t){ .x = (int16_t)m,
                                       .y = (int16_t)y,
                                       .w = (int16_t)full_w,
                                       .h = (int16_t)row_h };
    y += row_h + UI_ROW_GAP;

    out[UI_BTN_BACK] = (ui_rect_t){ .x = (int16_t)m,
                                    .y = (int16_t)y,
                                    .w = (int16_t)full_w,
                                    .h = (int16_t)row_h };
}

/* Build the seven control labels from the services.
 *
 * Every field is padded to k_btn_cols, so a value that gets shorter can never
 * leave residue, and the draw key changes only when a displayed value changes.
 * svc_led and svc_backlight both start *after* this task in main.c, so the
 * first polls see "not answered yet" and draw dashes instead of a guess; the
 * buttons stay tappable and a tap on a value nobody can read is dropped by
 * control_action(). svc_config starts *before* this task, but the same
 * s_cfg_known rule is kept for it so a failed read has one shape everywhere.
 * The whole set is re-read on every poll: svc_led decides on its own tick
 * (window open/closed, lux dwell) and svc_backlight's AUTO ramp moves the live
 * percent every second, so neither has an event to tell us -- and a face change
 * can arrive from the web portal, i.e. from another task entirely.
 */
static void build_control_labels(char labels[UI_BTN_COUNT][UI_LABEL_MAX])
{
    char raw[UI_RAW_MAX];
    svc_led_state_t led;

    if (svc_led_get_state(&led) == ESP_OK) {
        /* Longest form "MODE MANUAL OFF" = 15 columns. */
        snprintf(raw, sizeof raw, "MODE %-6s %-3s", lamp_mode_name(led.mode),
                 led.commanded_on ? "ON" : "OFF");
        set_field(labels[UI_BTN_MODE], UI_LABEL_MAX, raw, k_btn_cols[UI_BTN_MODE]);

        snprintf(raw, sizeof raw, "BRI- %3u%%", (unsigned)led.brightness);
        set_field(labels[UI_BTN_BRI_DOWN], UI_LABEL_MAX, raw,
                  k_btn_cols[UI_BTN_BRI_DOWN]);
        snprintf(raw, sizeof raw, "BRI+ %3u%%", (unsigned)led.brightness);
        set_field(labels[UI_BTN_BRI_UP], UI_LABEL_MAX, raw,
                  k_btn_cols[UI_BTN_BRI_UP]);

        /* "CYCLE LAMP ON" is 13 columns, the OFF form is 14: padded to 14. */
        snprintf(raw, sizeof raw, "CYCLE LAMP %s", led.cycle_enable ? "ON" : "OFF");
        set_field(labels[UI_BTN_CYCLE], UI_LABEL_MAX, raw, k_btn_cols[UI_BTN_CYCLE]);
    } else {
        set_field(labels[UI_BTN_MODE], UI_LABEL_MAX, "MODE ------ ---",
                  k_btn_cols[UI_BTN_MODE]);
        set_field(labels[UI_BTN_BRI_DOWN], UI_LABEL_MAX, "BRI-  --%",
                  k_btn_cols[UI_BTN_BRI_DOWN]);
        set_field(labels[UI_BTN_BRI_UP], UI_LABEL_MAX, "BRI+  --%",
                  k_btn_cols[UI_BTN_BRI_UP]);
        set_field(labels[UI_BTN_CYCLE], UI_LABEL_MAX, "CYCLE LAMP --",
                  k_btn_cols[UI_BTN_CYCLE]);
    }

    /* Face selection (components/display_faces). display_faces_name() returns
       the persisted identifier, so the button shows a short uppercase name
       instead -- see face_short_name(). "FACE PARCHMENT" is the longest form at
       14 columns, which is why k_btn_cols says 14. */
    if (s_cfg_known) {
        snprintf(raw, sizeof raw, "FACE %s", face_short_name(s_cfg.face_id));
        set_field(labels[UI_BTN_FACE], UI_LABEL_MAX, raw, k_btn_cols[UI_BTN_FACE]);
    } else {
        set_field(labels[UI_BTN_FACE], UI_LABEL_MAX, "FACE ------",
                  k_btn_cols[UI_BTN_FACE]);
    }

    /* svc_backlight fails closed with a value rather than an error: the getters
       report the persisted mode before start and 0 % until the first level is
       applied, so there is nothing to distinguish "not up yet" from "0 %". */
    snprintf(raw, sizeof raw, "BL %-4s %3u%%",
             svc_backlight_get_auto() ? "AUTO" : "MAN",
             (unsigned)svc_backlight_get_percent());
    set_field(labels[UI_BTN_BL_AUTO], UI_LABEL_MAX, raw, k_btn_cols[UI_BTN_BL_AUTO]);

    set_field(labels[UI_BTN_BACK], UI_LABEL_MAX, "BACK", k_btn_cols[UI_BTN_BACK]);
}

/* One button press on the control page. The caller passes the button the
   hit-test selected, so exactly one action runs per tap.

   BACK, BL AUTO and FACE commit without reading svc_led; the lamp buttons are
   all "current value +/- one step", so they need the snapshot and a missing
   snapshot is dropped rather than guessed -- the rule Slice 1 already used for
   its mode tap. */
static void control_action(ui_btn_t btn, uint16_t x, uint16_t y)
{
    esp_err_t err;

    switch (btn) {
    case UI_BTN_BACK:
        s_page = UI_PAGE_FACE;
        ESP_LOGI(TAG, "tap (%u,%u): back to the clock face",
                 (unsigned)x, (unsigned)y);
        return;

    case UI_BTN_BL_AUTO: {
        bool next = !svc_backlight_get_auto();
        err = svc_backlight_set_auto(next);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "tap (%u,%u): set_auto(%d) failed: %s",
                     (unsigned)x, (unsigned)y, (int)next, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "tap (%u,%u): backlight auto -> %s",
                     (unsigned)x, (unsigned)y, next ? "on" : "off");
        }
        return;
    }

    case UI_BTN_FACE: {
        /* Cycle the display face. One button instead of a menu keeps the page to
           one row per setting; the web portal lists them all by name. The
           modulo runs over SVC_CONFIG_FACE_COUNT, and a corrupt id (only a
           hand-edited NVS image can produce one: svc_config validates on load
           and in this setter) is treated as 0 rather than allowed to land
           anywhere. */
        if (!s_cfg_known) {
            ESP_LOGD(TAG, "tap (%u,%u) dropped: configuration unavailable",
                     (unsigned)x, (unsigned)y);
            return;
        }

        const unsigned cur = ((unsigned)s_cfg.face_id < (unsigned)SVC_CONFIG_FACE_COUNT)
                             ? (unsigned)s_cfg.face_id
                             : 0u;
        const uint8_t next = (uint8_t)((cur + 1u) % (unsigned)SVC_CONFIG_FACE_COUNT);

        err = svc_config_set_face_id(next);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "tap (%u,%u): set_face_id(%u) failed: %s",
                     (unsigned)x, (unsigned)y, (unsigned)next, esp_err_to_name(err));
        } else {
            /* Refresh now, so the label this tap causes to be drawn shows the
               new face instead of the old one for one poll. */
            refresh_config();
            ESP_LOGI(TAG, "tap (%u,%u): display face %u -> %u",
                     (unsigned)x, (unsigned)y, cur, (unsigned)next);
        }
        return;
    }

    default:
        break;
    }

    svc_led_state_t led;
    if (svc_led_get_state(&led) != ESP_OK) {
        /* svc_led is not up yet (main.c starts it after this task) or its
           snapshot lock timed out. Without the current value there is nothing
           to step, and assuming one would silently change the lamp. */
        ESP_LOGD(TAG, "tap at (%u,%u) dropped: lamp state unavailable",
                 (unsigned)x, (unsigned)y);
        return;
    }

    switch (btn) {
    case UI_BTN_MODE: {
        /* A mode outside the enum can only come from a corrupted NVS image
           (svc_config validates on load as well); treat it as OFF instead of
           letting the modulo land anywhere. */
        unsigned cur = ((unsigned)led.mode < (unsigned)SVC_LED_MODE_COUNT)
                       ? (unsigned)led.mode
                       : (unsigned)SVC_LED_MODE_OFF;
        svc_led_mode_t next =
            (svc_led_mode_t)((cur + 1u) % (unsigned)SVC_LED_MODE_COUNT);

        err = svc_led_set_mode(next);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "tap (%u,%u): set_mode(%u) failed: %s",
                     (unsigned)x, (unsigned)y, (unsigned)next, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "tap (%u,%u): lamp mode %u -> %u",
                     (unsigned)x, (unsigned)y, cur, (unsigned)next);
        }
        return;
    }

    case UI_BTN_BRI_DOWN:
    case UI_BTN_BRI_UP: {
        int cur  = (int)led.brightness;
        int next = (btn == UI_BTN_BRI_UP) ? cur + UI_LAMP_BRI_STEP
                                          : cur - UI_LAMP_BRI_STEP;
        if (next < 0) {
            next = 0;
        }
        if (next > 100) {
            next = 100;
        }

        err = svc_led_set_brightness((uint8_t)next);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "tap (%u,%u): set_brightness(%d) failed: %s",
                     (unsigned)x, (unsigned)y, next, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "tap (%u,%u): lamp brightness %d -> %d %%",
                     (unsigned)x, (unsigned)y, cur, next);
        }
        return;
    }

    case UI_BTN_CYCLE: {
        bool next = !led.cycle_enable;
        err = svc_led_set_cycle_enable(next);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "tap (%u,%u): set_cycle_enable(%d) failed: %s",
                     (unsigned)x, (unsigned)y, (int)next, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "tap (%u,%u): lamp cycle -> %s",
                     (unsigned)x, (unsigned)y, next ? "on" : "off");
        }
        return;
    }

    default:
        return;   /* unreachable: the caller only passes the seven above */
    }
}

/* Drain the touch queue without blocking and route press edges to the page that
   is on the panel.

   Slice 2c replaced Slice 1's provisional whole-screen tap. A tap is now
   hit-tested against the rectangles the current page draws, in display space
   (svc_touch publishes the frame the panel shows, Slice 2a), so one set of
   numbers both draws and tests. FACE accepts only its corner SET button --
   everywhere else on the clock face a tap does nothing -- and CONTROL accepts
   the first button whose rect contains the point, so one tap is one action.

   Only HIL_TOUCH_EVENT_DOWN is accepted. svc_touch emits exactly one DOWN per
   press (the controller repeats DOWN while a finger rests) and pairs it with a
   synthetic UP, so acting on DOWN makes the response immediate instead of
   waiting for the lift while a held finger still acts only once. The UP that
   follows is drained and ignored: acting on it would double-count the tap, and
   a drag (DOWN, MOVE, MOVE, UP) must still be one action, not four. */
static void poll_touch_taps(void)
{
    if (!s_touch_q) {
        return;   /* the queue could not be allocated at start */
    }

    event_t evt;
    touch_event_payload_t touch;

    while (xQueueReceive(s_touch_q, &evt, 0) == pdTRUE) {
        if (evt.type != EVENT_TOUCH_INPUT) {
            continue;   /* one subscription, one type: defensive only */
        }
        /* memcpy, not a cast: evt.data is a uint8_t[] and the payload holds
           uint16_t members, so its natural offset inside the struct is not
           something this file should assume. The compiler folds this to two
           loads anyway. */
        memcpy(&touch, evt.data, sizeof touch);

        if (touch.event != HIL_TOUCH_EVENT_DOWN) {
            continue;
        }

        TickType_t now = xTaskGetTickCount();
        if (s_have_last_tap &&
            (now - s_last_tap_tick) < pdMS_TO_TICKS(UI_TAP_DEBOUNCE_MS)) {
            ESP_LOGD(TAG, "tap at (%u,%u) ignored: within %d ms debounce",
                     (unsigned)touch.x, (unsigned)touch.y, UI_TAP_DEBOUNCE_MS);
            continue;
        }
        s_last_tap_tick = now;
        s_have_last_tap = true;

        if (s_page == UI_PAGE_FACE) {
            ui_rect_t set;

            face_set_rect(&set);
            if (!rect_hit(&set, touch.x, touch.y)) {
                /* A face tap outside the corner button is not a control. Log
                   it at DEBUG -- that line is how the touch mapping is tuned
                   on real hardware -- and let nothing happen. */
                ESP_LOGD(TAG, "face tap at (%u,%u): outside the SET button",
                         (unsigned)touch.x, (unsigned)touch.y);
                continue;
            }

            s_page = UI_PAGE_CONTROL;
            /* The control page repaints the whole panel (it always opens with a
               clear), so face 0's picture -- and the SET overlay painted on it --
               is gone. Drop the bake key here, at the transition, or the poll that
               returns to the face would see an unchanged bake key and paint a
               tick frame over the control page instead of re-baking. */
            face0_forget();
            ESP_LOGI(TAG, "tap (%u,%u): open the control page",
                     (unsigned)touch.x, (unsigned)touch.y);
            continue;
        }

        /* CONTROL: rebuild the same rects the renderer used and take the first
           hit. control_layout() is a pure function of W and H, so this is
           exactly the geometry that is on the panel. */
        ui_rect_t btn[UI_BTN_COUNT];
        control_layout(HAL_GFX_GetDisplayWidth(), HAL_GFX_GetDisplayHeight(), btn);

        for (int i = 0; i < (int)UI_BTN_COUNT; i++) {
            if (rect_hit(&btn[i], touch.x, touch.y)) {
                control_action((ui_btn_t)i, touch.x, touch.y);
                break;   /* one action per tap */
            }
        }
    }
}

/* --------------------------------------------------------------------------
 * Control page renderer
 * -------------------------------------------------------------------------- */

/* Label height for a button: as tall as the row allows, but never taller than
   UI_LABEL_MAX_H and never wide enough to leave the button.

   The scaled path advances by each glyph's own width, and the shipped
   FONT_UI_SANS placeholder is 8x8 -- square -- so `cols` glyphs are up to
   `cols * h` pixels wide. Sizing against that worst case keeps a label inside
   its rect with the placeholder *and* with the real Inter face (~2/3 of it),
   instead of clipping into the neighbouring button. */
static uint16_t control_label_h(const ui_rect_t *r, int cols)
{
    const int inner_w  = (int)r->w - 2 * UI_LABEL_PAD;
    const int h_by_row = (int)r->h - 2 * UI_LABEL_PAD;
    int       h        = h_by_row;

    if (cols > 0 && inner_w / cols < h) {
        h = inner_w / cols;
    }
    if (h < UI_LABEL_MIN_H) h = UI_LABEL_MIN_H;
    if (h > UI_LABEL_MAX_H) h = UI_LABEL_MAX_H;

    return (uint16_t)h;
}

/* One button: outline plus a centred, fixed-width label. Two commands, so the
   seven buttons, the title and the clear come to exactly DM_MAX_CMDS_PER_FRAME's
   16 (asserted above; a clear-less repaint uses 15). The outline is drawn rather
   than a fill because a fill would have to be repainted on every value change
   anyway, and an outline leaves the label's own (black) background alone --
   which is what the space padding relies on to erase the glyphs of the previous
   value. */
static void draw_control_button(dm_frame_t *frame, uint8_t *n,
                                const ui_rect_t *r, const char *text)
{
    const int      cols = (int)strlen(text);
    const uint16_t h    = control_label_h(r, cols);
    const int16_t  tw   = (int16_t)(cols * (int)h);   /* square-glyph worst case */
    const int16_t  tx   = (int16_t)(r->x + ((int)r->w - tw) / 2);
    const int16_t  ty   = (int16_t)(r->y + ((int)r->h - (int)h) / 2);

    dm_cmd_draw_rect(&frame->cmds[(*n)++], r->x, r->y, r->w, r->h, UI_COLOR_WHITE);
    dm_cmd_draw_text_scaled(&frame->cmds[(*n)++], tx, ty, /* font_id */ 1, h, text);
}

/* Build and submit the control page. Returns true when a frame was accepted, so
   the caller knows the panel shows this page now (and can drop first_frame).

   The hash covers every label the page displays, so a tap, an svc_led decision
   (AUTO switching the lamp at Maghrib) and an svc_backlight AUTO ramp all reach
   the panel through the same render-on-change path -- there is no per-frame
   repaint and no second producer. */
static bool render_control_page(bool need_clear)
{
    char labels[UI_BTN_COUNT][UI_LABEL_MAX];

    build_control_labels(labels);

    uint32_t hash = ui_hash_begin(UI_STATE_CONTROL);
    for (int i = 0; i < (int)UI_BTN_COUNT; i++) {
        hash = ui_hash_field(hash, labels[i]);
    }

    if (s_panel_state == UI_STATE_CONTROL && s_panel_hash == hash) {
        return false;   /* nothing the page shows has changed */
    }

    const int W = HAL_GFX_GetDisplayWidth();
    const int H = HAL_GFX_GetDisplayHeight();

    ui_rect_t btn[UI_BTN_COUNT];
    control_layout(W, H, btn);

    dm_frame_t frame;
    memset(&frame, 0, sizeof frame);
    frame.flags = DM_FRAME_FLAG_NONE;

    uint8_t n = 0;

    if (need_clear) {
        /* Entering the page always repaints the whole panel: the clock face
           owns rects this layout does not, and only a clear (or a blit over
           each of them) takes those glyphs away. */
        dm_cmd_clear(&frame.cmds[n++], UI_COLOR_BLACK);
    }

    /* Title. 7 glyphs is 168 px at UI_LABEL_MAX_H, so it fits any panel. */
    {
        const int head_h = control_head_h(H);
        int       h      = head_h - 8;

        if (h < UI_LABEL_MIN_H) h = UI_LABEL_MIN_H;
        if (h > UI_LABEL_MAX_H) h = UI_LABEL_MAX_H;

        dm_cmd_draw_text_scaled(&frame.cmds[n++],
                                (int16_t)((W - 7 * h) / 2),
                                (int16_t)((head_h - h) / 2),
                                /* font_id */ 1, (uint16_t)h, "CONTROL");
    }

    for (int i = 0; i < (int)UI_BTN_COUNT; i++) {
        draw_control_button(&frame, &n, &btn[i], labels[i]);
    }

    frame.cmd_count = n;

    if (!display_manager_submit_frame(&frame)) {
        ESP_LOGW(TAG, "control frame submit failed");
        return false;
    }

    s_panel_state = UI_STATE_CONTROL;
    s_panel_hash  = hash;
    return true;
}

/* --------------------------------------------------------------------------
 * Display face renderer (components/display_faces)
 * -------------------------------------------------------------------------- */

/* Paint this file's corner SET button over the face's own picture.
 *
 * The face owns the whole panel, so the SET button cannot be one of its commands
 * (display_faces knows nothing about touch and must stay host-testable), and it
 * cannot be skipped either: an invisible tap target is not an affordance. It is
 * therefore the same two-command button the classic face draws, submitted as a
 * frame of its own -- on an opaque black plate, because the parchment sheet is
 * cream and the lattice band (gold, rows 0..10) runs under the top of this rect:
 * a white outline straight onto the face would be invisible on one and busy on
 * the other. The plate makes the button look exactly like the classic face's,
 * which sits on the same black. draw_control_button() is reused for the outline
 * and the label, and face_set_rect() is the rect poll_touch_taps() hit-tests --
 * picture and target cannot disagree.
 *
 * The corner is the only part of the parchment layout no tick paints (every tick
 * command lands in the hero, which starts at y = band + pad/2, or on the dial, the
 * bar, the chip or a card accent -- all x >= 18), so one overlay survives until
 * the next bake, whose page 0 clear wipes it and whose completion asks for it
 * again. */
static bool render_set_overlay(void)
{
    dm_frame_t frame;
    ui_rect_t  set;
    char       label[8];
    uint8_t    n = 0;

    memset(&frame, 0, sizeof frame);
    frame.flags = DM_FRAME_FLAG_NONE;

    face_set_rect(&set);
    dm_cmd_fill_rect(&frame.cmds[n++], set.x, set.y, set.w, set.h, UI_COLOR_BLACK);
    set_field(label, sizeof label, "SET", 3);
    draw_control_button(&frame, &n, &set, label);
    frame.cmd_count = n;

    if (!display_manager_submit_frame(&frame)) {
        ESP_LOGW(TAG, "SET overlay submit failed");
        return false;
    }
    return true;
}

/* Render the configured display_faces face.
 *
 * Returns false when this file does not own the panel -- the classic face is
 * selected, the configuration cannot be read yet, or the panel is below the
 * face's minimum -- so the caller falls through to the classic layouts and a
 * style choice never leaves the panel blank. Returns true when the face owns the
 * panel, including when a frame could not be submitted: overdrawing it with the
 * classic face would mix two designs.
 *
 * Two tiers, two keys:
 *
 *   bake  a changed bake key (the style, or a time PRINTED ON A CARD or a pill)
 *         re-submits DF_FACE0_BAKE_FRAMES static pages, ONE PER POLL. One per
 *         poll and not five back to back: the manager's queue holds three
 *         frames, so filling it would silently drop the tick frame that
 *         follows. 250 ms per page is invisible -- each page paints over part
 *         of the previous picture, and page 0 (which clears) goes first. Five
 *         pages is what the 16-command frame limit costs (see
 *         DF_FACE0_BAKE_FRAMES): a re-bake takes ~1.2 s, and only a style or
 *         data change starts one.
 *
 *   tick  a changed tick key submits exactly one frame: the clock, the dial, the
 *         countdown, the chip and the highlight. One frame per second at worst,
 *         nothing at all for an unchanged second.
 *
 *   set   the corner SET button, one frame, one poll after the last bake page.
 *         It is this file's chrome, so it is not part of either face tier; no
 *         tick paints over it, only a bake does.
 *
 * Both keys are built by display_faces (it owns the format and therefore knows
 * which field belongs to which tier); this file only compares them -- the bake
 * key exactly, the tick key by folding it into the panel state, which is what
 * tells the tick whether it still owns the glass (the classic face, the AP
 * screen and the control page all record a different state).
 */
static bool render_face0(void)
{
    display_face_geom_t  g;
    display_face_style_t style;
    display_face_data_t  data;
    char                 key[256];

    if (!face0_selected()) {
        return false;
    }

    if (!display_face0_geom((int16_t)HAL_GFX_GetDisplayWidth(),
                            (int16_t)HAL_GFX_GetDisplayHeight(), &g)) {
        return false;   /* below DF_MIN_PANEL_*: the classic face is the answer */
    }

    svc_time_snapshot_t        snap;
    const svc_time_snapshot_t *snap_p =
        (svc_time_get_snapshot(&snap) == ESP_OK) ? &snap : NULL;

    face_style_from_config(&style);
    face_fill_data(snap_p, &data);

    /* A key that does not fit means this file and the face disagree about how
       long a key is -- a bug in a signed-off constant rather than a runtime
       condition. Log it and draw nothing, instead of guessing which half of the
       picture changed. */
    if (display_face0_bake_key(&style, &data, key, sizeof key) == 0) {
        ESP_LOGW(TAG, "face 0 bake key does not fit %u bytes; not drawing",
                 (unsigned)sizeof key);
        return true;
    }

    if (s_face0_page >= DF_FACE0_BAKE_FRAMES && strcmp(key, s_face0_key) != 0) {
        s_face0_page = 0;   /* start (or restart) the bake from page 0 */
    }

    if (s_face0_page < DF_FACE0_BAKE_FRAMES) {
        dm_frame_t frame;

        if (!display_face0_bake(&g, &style, &data, s_face0_page, &frame) ||
            !display_manager_submit_frame(&frame)) {
            /* Retry the SAME page next poll: a dropped frame must not leave the
               panel half-baked, nor the key claiming a picture that never
               arrived. */
            ESP_LOGW(TAG, "face 0 bake page %u not submitted", (unsigned)s_face0_page);
            return true;
        }

        if (++s_face0_page == DF_FACE0_BAKE_FRAMES) {
            strncpy(s_face0_key, key, sizeof s_face0_key - 1);
            s_face0_key[sizeof s_face0_key - 1] = '\0';
            /* Page 0 cleared the panel and no tick has painted over the bake
               yet, so forget the last tick state: otherwise the first tick after
               a bake would be skipped as "already on the panel". UI_STATE_UNKNOWN
               says exactly that -- the panel holds the bake, which no tick
               recorded here painted. */
            s_panel_state = UI_STATE_UNKNOWN;
            s_panel_hash  = 0;
            /* Page 0 also wiped the SET overlay, which the face does not draw.
               It goes out on the next poll: one frame per poll is the rule. */
            s_face0_set_pending = true;
        }
        return true;
    }

    /* Corner chrome, one poll after the bake finished. Submitted before the tick
       so a tap target is never drawn a frame late; a failed submit just retries,
       because the flag is cleared only on success. */
    if (s_face0_set_pending) {
        if (render_set_overlay()) {
            s_face0_set_pending = false;
        }
        return true;
    }

    if (display_face0_key(&style, &data, key, sizeof key) == 0) {
        ESP_LOGW(TAG, "face 0 tick key does not fit %u bytes; skipping the tick",
                 (unsigned)sizeof key);
        return true;
    }

    /* The face owns the key format, so the hash is taken over the key rather
       than over this file's idea of the fields -- and it is taken in place,
       with no copy of a key that can be up to 185 bytes long. */
    const uint32_t h = ui_hash_field(ui_hash_begin(UI_STATE_FACE0), key);

    if (s_panel_state == UI_STATE_FACE0 && s_panel_hash == h) {
        return true;   /* nothing the face shows has changed */
    }

    {
        dm_frame_t frame;

        if (!display_face0_tick(&g, &style, &data, &frame)) {
            ESP_LOGW(TAG, "face 0 tick frame not built; skipping this poll");
            return true;
        }
        if (!display_manager_submit_frame(&frame)) {
            /* The recorded state is left alone, so the same tick is retried
               next poll. */
            ESP_LOGW(TAG, "face 0 tick submit failed");
            return true;
        }
    }

    s_panel_state = UI_STATE_FACE0;
    s_panel_hash  = h;
    return true;
}

/* --------------------------------------------------------------------------
 * Provisioning AP screen
 * -------------------------------------------------------------------------- */

/* Draw the provisioning screen when svc_network is in AP mode. Returns true when
   AP mode owns the panel this poll -- including the poll where the identity is
   not ready yet and nothing is drawn -- so the caller skips the page work either
   way.

   CR #4: one screen for both entry scenarios (no credentials stored at boot, and
   credential lockout). svc_network_is_ap_mode() covers both and the identity is
   "ChronoLink-<MAC4>" either way, so there is one branch, not two. */
static bool render_ap_screen(void)
{
    if (!svc_network_is_ap_mode()) {
        return false;
    }

    /* 33 = worst-case 802.11 SSID (32) + NUL; 17 = the 16-char passphrase + NUL.
       Both getters fail closed on a too-small buffer and while the identity is
       not ready, so a partial identity can never be drawn. */
    char ssid[33] = {0};
    char pass[17] = {0};

    /* AP mode can end between the predicate above and these calls (recovery
       idle/absolute timeout, stop from a worker); both then return
       ESP_ERR_INVALID_STATE. Skip the frame and retry next poll -- never draw
       stale or empty strings, and never hash half an identity. */
    if (svc_network_get_ap_ssid(ssid, sizeof(ssid)) != ESP_OK ||
        svc_network_get_ap_passphrase(pass, sizeof(pass)) != ESP_OK) {
        return true;
    }

    /* Both identity strings enter the hash and neither is retained: there is no
       key buffer and no copy of the credential anywhere in this file. A rotation
       cannot go unnoticed -- svc_network gives the AP a new random passphrase
       every time it starts, so the bytes folded in here change with it, the hash
       changes, the comparison below fails and the screen repaints. A 32-bit
       collision (2^-32) would leave the previous passphrase on the panel until
       the next change; retaining the plaintext for the whole run, which is what
       the draw key did before it started hashing the credential, is a certainty
       rather than a probability. */
    uint32_t h = ui_hash_begin(UI_STATE_AP);
    h = ui_hash_field(h, ssid);
    h = ui_hash_field(h, pass);

    if (s_panel_state == UI_STATE_AP && s_panel_hash == h) {
        return true;   /* the panel already shows this identity */
    }

    dm_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.flags = DM_FRAME_FLAG_NONE;

    /* 9 commands (1 clear + 8 text) against DM_MAX_CMDS_PER_FRAME 16. Longest
       string is the 15-char SSID; DM_MAX_TEXT_LEN is 32, i.e. 31 usable chars. */
    uint8_t n = 0;
    dm_cmd_clear(&frame.cmds[n++], UI_COLOR_BLACK);
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 30, 1, 24,
                            "WiFi Provisioning Mode");
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 70, 1, 18,
                            "Connect to:");
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 95, 1, 18, ssid);
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 125, 1, 18,
                            "Password:");
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 150, 1, 18, pass);
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 180, 1, 18,
                            "Open Browser:");
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 205, 1, 18,
                            "192.168.4.1");
    dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 235, 1, 16,
                            "Auto-exits when idle");
    frame.cmd_count = n;

    if (!display_manager_submit_frame(&frame)) {
        ESP_LOGW(TAG, "AP frame submit failed");
        return true;
    }

    /* Record the state only after a successful submit, so a dropped frame is
       retried on the next poll (same as the clock path). */
    s_panel_state = UI_STATE_AP;
    s_panel_hash  = h;
    return true;
}

/* --------------------------------------------------------------------------
 * Producer task (core 0)
 * -------------------------------------------------------------------------- */

static void ui_producer_task(void *arg)
{
    (void)arg;

    bool first_frame = true;
    bool was_valid = false;
    TickType_t boot_tick = xTaskGetTickCount();
    s_panel_generation_seen = display_manager_get_panel_generation();

    /* Startup splash: immediate feedback before time is ready. */
    {
        dm_frame_t splash;
        memset(&splash, 0, sizeof splash);
        splash.flags = DM_FRAME_FLAG_NONE;
        uint8_t n = 0;
        dm_cmd_clear(&splash.cmds[n++], UI_COLOR_BLACK);
        dm_cmd_draw_text_scaled(&splash.cmds[n++], 80, 200, 1, 24, "Starting...");
        splash.cmd_count = n;
        display_manager_submit_frame(&splash);
    }

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(UI_POLL_PERIOD_MS));

        /* Panel recovery invalidation. display_manager re-initialises the panel
           after DM_RECOVERY_FAIL_THRESHOLD consecutive router failures, and the
           ST7796S init sequence it runs ends with a full-screen clear: the panel
           comes back blank. Its generation counter is how this task learns that.
           THIS IS REQUIRED, not tidiness -- without it the recorded state and
           hash still describe the picture that was on the panel before the
           re-init, every render path below sees "already drawn", submits
           nothing, and the clock stays blank for ever. UI_STATE_UNKNOWN is that
           invalidation: it matches no renderer, so the next poll repaints from
           scratch. face0_forget() drops the bake key for the same reason (its
           key describes a picture the re-init erased, and a stale key would skip
           the re-bake); first_frame makes the clock path emit the DM_CMD_CLEAR
           that wipes whatever the init sequence left. */
        uint32_t panel_gen = display_manager_get_panel_generation();
        if (panel_gen != s_panel_generation_seen) {
            s_panel_generation_seen = panel_gen;
            s_panel_state = UI_STATE_UNKNOWN;
            s_panel_hash  = 0;
            face0_forget();
            first_frame = true;
        }

        /* Provisioning AP screen (see render_ap_screen()): while AP mode owns
           the panel the loop does no page work at all. */
        if (render_ap_screen()) {
            continue; /* Skip the clock logic below */
        }

        /* If we just left AP mode, force a full redraw. first_frame matters
           here: it is what emits the DM_CMD_CLEAR, and the AP screen paints
           outside the clock's own rects (down to y=235), so without the clear
           its lines would survive underneath the clock. The state says whether
           the panel still holds the AP screen, and resetting it to
           UI_STATE_UNKNOWN is what makes the next render repaint. The page is
           left alone: whatever was up before provisioning comes back, and its
           state (FACE / FACE0 / CONTROL) differs from UNKNOWN, so the clear
           happens either way. */
        if (s_panel_state == UI_STATE_AP) {
            s_panel_state = UI_STATE_UNKNOWN;
            s_panel_hash  = 0;
            first_frame = true;
            /* Taps made at the provisioning screen are not commands to the
               clock: drop whatever queued while the AP screen owned the panel
               (at most UI_TOUCH_QUEUE_DEPTH stale presses) instead of replaying
               them here and changing the lamp on the way out. xQueueReset()
               never blocks. */
            if (s_touch_q) {
                xQueueReset(s_touch_q);
            }
            /* A display face never painted under the AP screen, so drop its bake
               too -- last, once the stale taps are gone, so the whole AP exit
               leaves no state behind: the next face-0 poll re-bakes from page 0
               (which clears) instead of trusting a key from before
               provisioning. */
            face0_forget();
        }

        /* Configuration snapshot, once per poll: the face selection, its style
           and the weather chip all live in svc_config, and the FACE row of the
           control page is a view of it. Read before the tap handler (whose FACE
           button writes it and refreshes again) and before the renderers. A face
           change from the web portal lands here on the next poll. */
        refresh_config();

        /* Touch (Slice 2c): a tap either opens the control page (the face's
           corner SET button) or activates one button on it. Drained after the
           AP handling so a tap never acts while provisioning is on screen, and
           so the flush above always wins on the transition poll. Non-blocking:
           no event means the queue is empty and the poll continues immediately. */
        poll_touch_taps();

        /* Control page: a view of svc_led and svc_backlight only, so it needs
           no clock and is drawn even before the time is valid -- the lamp and
           the panel should be reachable from the first frame, which is the
           point of an on-device control page. */
        if (s_page == UI_PAGE_CONTROL) {
            const bool need_clear =
                first_frame || (s_panel_state != UI_STATE_CONTROL);

            if (render_control_page(need_clear)) {
                first_frame = false;
            }
            continue;
        }

        /* Display faces (components/display_faces): when svc_config selects one
           that this build renders, the face owns the whole panel -- chrome and
           live values alike -- so it runs before the classic layouts. A false
           return means the classic face owns the panel (or the config is
           unreadable, or the panel is below the face's minimum), and everything
           below draws the classic face unchanged. */
        if (render_face0()) {
            continue;
        }
        face0_forget();   /* not face 0's panel: a later switch must re-bake */

        svc_time_snapshot_t snap;
        if (svc_time_get_snapshot(&snap) != ESP_OK || !snap.valid) {
            /* Tolerated, not fatal: svc_time_start() runs after
               ui_producer_start(), and the clock is unset until an RTC read
               or an NTP sync lands. Log the transition, not every poll. */
            if (was_valid) {
                ESP_LOGW(TAG, "time not yet valid");
                was_valid = false;
            }
            continue;
        }
        if (!was_valid) {
            ESP_LOGI(TAG, "time valid, producing");
            was_valid = true;
        }

        bool regen = svc_prayer_engine_service_is_regenerating();
        bool untrusted = snap.rtc_untrusted;
        bool show_banner = untrusted && ((xTaskGetTickCount() - boot_tick) > pdMS_TO_TICKS(60000));

        char buf[48];
        if (untrusted) {
            snprintf(buf, sizeof buf, "--:--%s", regen ? " *upd" : "");
        } else {
            int h12 = snap.local.hours % 12;
            if (h12 == 0) h12 = 12;
            const char *mer = (snap.local.hours < 12) ? "AM" : "PM";
            const char *sync = (snap.state != SVC_TIME_STATE_NTP_SYNCED) ? " *no sync" : "";
            snprintf(buf, sizeof buf, "%d:%02d%s%s%s",
                     h12, (unsigned)snap.local.minutes, mer,
                     sync, regen ? " *upd" : "");
        }

        /* Gregorian and Hijri date strings for the two lines below the
           clock. Both empty when untrusted — the red banner covers that
           state. */
        char greg_date[24]  = {0};
        char hijri_date[32] = {0};
        if (!untrusted) {
            time_t epoch = 0;
            struct tm tm_local;
            if (svc_time_get_epoch(&epoch) == ESP_OK &&
                localtime_r(&epoch, &tm_local) != NULL) {
                strftime(greg_date, sizeof(greg_date), "%a %d %b %Y", &tm_local);
            }
            svc_prayer_engine_times_t times;
            if (svc_prayer_engine_service_get_times(&times) == ESP_OK &&
                times.hijri_year != 0) {
                /* Numeric DD/MM/YYYY, all digits. Uniform 10 chars
                   regardless of month name; language-agnostic (05 is 05
                   in every script); keeps the panel's date line the
                   same width every month. Web UI keeps the word form
                   from the API's full `month_name` field. */
                snprintf(hijri_date, sizeof(hijri_date), "%02u/%02u/%u",
                         (unsigned)times.hijri_day,
                         (unsigned)times.hijri_month,
                         (unsigned)times.hijri_year);
            }
        }

        /* Lamp badge text: refreshed every poll because svc_led changes state on
           its own tick with no event to announce it. */
        refresh_lamp_label();

        /* Every value this face draws enters the hash -- the clock line, both
           dates, the banner state and the lamp badge -- so the panel repaints on
           exactly the transitions that change it: a new minute, midnight, an RTC
           trust change, the banner appearing or expiring, and svc_led switching
           the lamp on or off. The asserts below bound the strings that are DRAWN
           (they are what keeps snprintf() from truncating text that reaches the
           panel); the 160-byte key buffer that used to be sized here, and its
           headroom arithmetic, are gone. */
        _Static_assert(sizeof buf >= 31u + 1u,
                       "the 12-hour clock line must hold AM/PM, the sync "
                       "suffix and the regeneration marker");
        _Static_assert(sizeof greg_date >= 11u + 1u,
                       "the Gregorian date line must hold \"%a %d %b %Y\"");
        _Static_assert(sizeof hijri_date >= 11u + 1u,
                       "the Hijri date line must hold a uint16_t year");

        uint32_t h = ui_hash_begin(UI_STATE_FACE);
        h = ui_hash_field(h, buf);
        h = ui_hash_field(h, greg_date);
        h = ui_hash_field(h, hijri_date);
        h = ui_hash_mix(h, show_banner ? 1u : 0u);
        h = ui_hash_field(h, s_lamp_label);

        if (s_panel_state == UI_STATE_FACE && s_panel_hash == h) {
            continue;
        }

        int W = HAL_GFX_GetDisplayWidth();
        int H = HAL_GFX_GetDisplayHeight();
        /* Fit H:MM within 80% of panel width. The real (Inter SemiBold)
           font's digits are ~2:3 (w:h) and the colon ~1:3, so H:MM
           spans about 3 × target_h. Panel height bounds the size too:
           5/16 of H is the designed proportion. Take the smaller.
           The RGB565 placeholder's glyphs are square (8x8 native), so
           they overflow this box until the real font is generated;
           the pipeline still executes and clips cleanly. */
        uint16_t target_h_by_h = (uint16_t)(H * 5 / 16);
        uint16_t target_h_by_w = (uint16_t)((W * 8 / 10) / 3);
        uint16_t target_h = (target_h_by_h < target_h_by_w)
                            ? target_h_by_h : target_h_by_w;

        dm_frame_t frame;
        memset(&frame, 0, sizeof frame);
        frame.flags = DM_FRAME_FLAG_NONE;

        uint8_t n = 0;

        /* A clear is needed whenever the panel is not already showing THIS
           face: first_frame covers the splash and the return from the AP screen,
           and the state covers every other handover -- the control page, the
           parchment face (UI_STATE_FACE0) and the unknown state a finished bake
           leaves behind. first_frame is dropped only after a successful submit
           below, so a dropped frame retries the clear instead of leaving the
           splash text underneath. */
        const bool face_clear =
            first_frame || (s_panel_state != UI_STATE_FACE);

        if (face_clear) {
            dm_cmd_clear(&frame.cmds[n++], UI_COLOR_BLACK);
        }

        /* Center the clock string based on its actual width. */
        int16_t glyph_w = (int16_t)(target_h * 2 / 3);
        int16_t time_w  = (int16_t)(strlen(buf) * glyph_w);
        int16_t x0 = (int16_t)((W - time_w) / 2);
        int16_t y0 = (int16_t)((H - target_h) / 2);

        if (show_banner) {
            y0 -= (int16_t)(target_h / 3); /* shift time up to make room */
        }

        dm_cmd_draw_text_scaled(&frame.cmds[n++], x0, y0,
                                /* font_id */ 1, target_h, buf);

        /* Lamp badge: fixed 16 columns at h=18, centred at the top of the face
           (UI_LAMP_LABEL_Y). That strip is the only one no other element uses
           -- the date lines start below the clock, and the red banner owns the
           bottom 60 px at H-70, so the badge stays visible in every state,
           including untrusted-time. Same 2:3 glyph aspect as the clock and the
           dates; the string is padded to full width, so the rect never shrinks
           and no residue is left behind. */
        {
            const uint16_t lamp_h  = 18;
            const int16_t  lamp_gw = (int16_t)(lamp_h * 2 / 3);   /* 12 px */
            int16_t lamp_x = (int16_t)((W - (int)(UI_LAMP_LABEL_W * lamp_gw)) / 2);

            if (lamp_x < 0) {
                lamp_x = 0;
            }
            dm_cmd_draw_text_scaled(&frame.cmds[n++], lamp_x, UI_LAMP_LABEL_Y,
                                    /* font_id */ 1, lamp_h, s_lamp_label);
        }

        /* SET button: the only interactive part of the face. An outlined corner
           zone with a fixed-width label, drawn exactly where face_set_rect()
           hit-tests (UI_SET_X/Y/W/H), so the picture and the tap target cannot
           disagree. Its label is 3 columns, i.e. 42 px at h=14 -- inside the
           50 px zone even with the square placeholder glyphs. */
        {
            ui_rect_t set;
            char      set_label[8];

            face_set_rect(&set);
            set_field(set_label, sizeof set_label, "SET", 3);
            draw_control_button(&frame, &n, &set, set_label);
        }

        /* Two lines below the clock: Gregorian, then Hijri. Both at h=22,
           centred. 14 px/glyph at h=22 matches the 2:3 aspect used for
           the clock. Skipped entirely when untrusted — the banner covers
           that state. */
        if (greg_date[0] || hijri_date[0]) {
            const uint16_t small_h  = 22;
            const int16_t  small_gw = 14;
            int16_t y_dates = y0 + (int16_t)target_h + 8;

            if (greg_date[0]) {
                int16_t g_w = (int16_t)(strlen(greg_date) * small_gw);
                int16_t g_x = (int16_t)((W - g_w) / 2);
                dm_cmd_draw_text_scaled(&frame.cmds[n++], g_x, y_dates,
                                        /* font_id */ 1, small_h, greg_date);
                y_dates += 26;
            }
            if (hijri_date[0]) {
                int16_t h_w = (int16_t)(strlen(hijri_date) * small_gw);
                int16_t h_x = (int16_t)((W - h_w) / 2);
                dm_cmd_draw_text_scaled(&frame.cmds[n++], h_x, y_dates,
                                        /* font_id */ 1, small_h, hijri_date);
            }
        }

        if (show_banner) {
            /* Two-line red banner at the bottom. */
            int16_t banner_y = (int16_t)(H - 70);
            dm_cmd_fill_rect(&frame.cmds[n++], 0, banner_y, (int16_t)W, 60,
                             HAL_GFX_ColorFromRGB(0xC0, 0x39, 0x2B));
            dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, (int16_t)(banner_y + 6),
                                    /* font_id */ 1, 22, "Time invalid");
            dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, (int16_t)(banner_y + 32),
                                    /* font_id */ 1, 16, "Check internet");
        }

        frame.cmd_count = n;

        if (!display_manager_submit_frame(&frame)) {
            ESP_LOGW(TAG, "frame submit failed");
        } else {
            /* first_frame is cleared here, not when the clear was queued: a
               dropped frame must retry the clear, or the splash text survives
               underneath the clock. */
            first_frame = false;
            s_panel_state = UI_STATE_FACE;
            s_panel_hash  = h;
        }
    }
}

void ui_producer_start(void)
{
    if (s_producer_task) {
        return;   /* idempotent */
    }

    /* display_manager_init() is deliberately NOT called here: core_os_init()
       already initialised it, and the second call only logs "Already
       initialized". */

    /* Register the scalable UI font (id 1) before the task can
       submit any frame. font_engine_register() is idempotent on
       a given id; a second call after a soft restart harmlessly
       fails and is ignored. */
    if (!font_engine_register(&FONT_UI_SANS)) {
        ESP_LOGD(TAG, "scalable font register skipped (already registered or invalid)");
    }

    /* Register the parchment face's generated lattice bands before the task can
       submit any frame, so a DM_CMD_BLIT_ICON of an unregistered id can never
       reach the pump. The bitmaps live in flash (components/display_faces/src/
       face_assets.c) and display_faces deliberately does not link
       display_manager, so it exports them and this file registers them; the ids
       are fixed in display_faces.h (DF_ICON_LATTICE_*), clear of the 1-based
       range an icon set would use.

       Both widths are registered regardless of the live panel size: only the one
       matching the panel is ever blitted, and a registration is two pointers.
       A width the generator was not run for returns NULL -- that is not an error,
       the face simply draws no band at that width (see display_face0_geom()). */
    {
        static const int16_t k_band_w[] = { 480, 320 };
        static const uint16_t k_band_id[] = { DF_ICON_LATTICE_LANDSCAPE,
                                              DF_ICON_LATTICE_PORTRAIT };

        for (int i = 0; i < 2; i++) {
            int16_t w = 0;
            int16_t h = 0;
            const hal_gfx_color_t *band =
                display_face_asset_lattice(k_band_w[i], &w, &h);

            if (!band) {
                ESP_LOGW(TAG, "no lattice band generated for %d px", (int)k_band_w[i]);
                continue;
            }
            if (!display_manager_register_icon(k_band_id[i], band, w, h)) {
                ESP_LOGE(TAG, "lattice band %u not registered -- the face draws no band",
                         (unsigned)k_band_id[i]);
            }
        }
    }

    /* Touch subscription. Created and registered here, before the task exists,
       for two reasons: only the task drains it afterwards (one writer, no
       lock), and event_bus_subscribe() is documented as init-time only -- it is
       not safe against event_bus_dispatch(). svc_touch_start() runs much later
       in main.c, so no EVENT_TOUCH_INPUT can be in flight for the queue to be
       registered against; a failed queue leaves the clock running without touch
       control, exactly as if the panel were absent. */
    s_touch_q = xQueueCreate(UI_TOUCH_QUEUE_DEPTH, sizeof(event_t));
    if (!s_touch_q) {
        ESP_LOGE(TAG, "touch queue allocation failed -- no tap control");
    } else if (!event_bus_subscribe(s_touch_q, EVENT_TOUCH_INPUT)) {
        ESP_LOGE(TAG, "event_bus_subscribe(EVENT_TOUCH_INPUT) failed -- no tap control");
        vQueueDelete(s_touch_q);
        s_touch_q = NULL;
    }

    /* 7168 B, not the original 3072 (4096 since Slice 1, 5120 since Slice 2c,
       6144 since the parchment face, 7168 since the face-0 config contract):
       the task holds a whole dm_frame_t (~700 B) plus the label/date strings,
       drains an event_t and a svc_led_state_t snapshot, the control-page path
       builds a second frame (a button rect + label per row) inside
       render_control_page(), and render_face0() adds a display_face_geom_t
       (~400 B), a display_face_data_t, a 256-byte key, the wider
       display_face_style_t (~50 B) and, inside the face, a df_hero_layout_t with
       the pill rects. The three draw-key buffers this used to list (48 + 160 +
       160 B) are gone -- the screens are hashed in place now -- and the 7168 is
       kept as margin rather than shaved to a number nobody has measured.
       Nothing measures the high-water mark and an overflow here reboots the
       clock, so the margin is deliberate. */
    if (xTaskCreatePinnedToCore(ui_producer_task, "ui_prod", 7168, NULL,
                                tskIDLE_PRIORITY + 2, &s_producer_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "failed to create producer task");
        s_producer_task = NULL;
        return;
    }

    ESP_LOGI(TAG, "UI producer started (poll %d ms, touch %s)",
             UI_POLL_PERIOD_MS, s_touch_q ? "subscribed" : "unavailable");
}
