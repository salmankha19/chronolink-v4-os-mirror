/* --------------------------------------------------------------------------
 * ui_prayer_face.c -- the Solar Prayer Panel face (LVGL v8.3, rig only).
 *
 * The layout, the colours, the arc geometry and the state rules are the spec
 * in tools/face1.html ("ChronoLink - Solar Prayer Panel 480x320", 2026-12-20):
 * panel markup :427-511, geometry constants :746, arc point/path :947-955,
 * deck layout :958-961, status/segment rules :865-890 and :1221-1244, card
 * states :1308-1324, C hand-off :1071-1182, rules :578-589. This file is the
 * port of that spec onto the rig's 480x320 glass.
 *
 * Where the HTML/CSS says X, this file does:
 *
 *   absolute top/left/height    lv_obj_align(..., LV_ALIGN_TOP_LEFT, x, y) /
 *                               lv_obj_set_size() with the spec's pixels
 *   display:flex row, gap N     lv_obj_set_flex_flow(LV_FLEX_FLOW_ROW) with
 *                               style pad_column = N, flex_grow 1 on the cards
 *   margin-left:auto            LV_FLEX_ALIGN_SPACE_BETWEEN, or an explicit
 *                               LV_ALIGN_RIGHT_MID on the right-hand group
 *   align-items:baseline        the base_line arithmetic in face_clock_layout()
 *                               (LVGL v8 has NO LV_ALIGN_BASELINE)
 *   rgba(...) on a background   alpha blended ONCE here into a literal
 *                               FACE_COLOR_* (LVGL v8 object backgrounds are
 *                               either opaque or per-object alpha; the
 *                               literals keep the glass byte-exact)
 *   CSS gradient                bg_color + bg_grad_color + bg_grad_dir
 *   SVG arc (Fajr -> Isha)      face_arc_draw(): a custom-drawn lv_draw_line
 *                               polyline -- NOT lv_arc: the spec's arc is a
 *                               432 x 40 ellipse inside a 66 px strip and
 *                               lv_arc is a circle with no scale, so a
 *                               semicircle would be 216 px tall
 *   SVG dashes (3 3)            lv_draw_line_dsc_t dash_width / dash_gap
 *   SVG 6-11 px captions        lv_draw_label() from the same draw callback
 *                               (no widget per caption: LVGL's heap is 32 KB)
 *   SVG moon disc               face_moon_draw(): a filled #16203A disc with
 *                               its 1 px rim, then the lit region painted row
 *                               by row between the terminator half-ellipse
 *                               and the limb (no lv_arc ring, no canvas, no
 *                               mask; see face_moon_draw() for the math)
 *   Roboto / Roboto Mono        LVGL Montserrat placeholders, see FACE_FONT_*
 *
 * Deliberate deviations from the spec, each because the firmware input does
 * not exist or the geometry cannot hold it:
 *
 *  1. The header's place name is svc_config's `location_name` rendered
 *     VERBATIM (fed by ui_prayer_face_update_place() from lvgl_port.c): the
 *     spec shows the city only (".pLoc = place.name.split(',')[0]") and the
 *     CSS uppercases the header, neither of which a view may do to the
 *     string. The Zawal pill follows the brand + place group.
 *  2. The "tabular hijri . sighting +0 d" micro-line is omitted. The offset is
 *     known here (ui_prayer_face_set_hijri_offset()), but only as the gate of
 *     the offset-0 consistency check: it is already baked into the two
 *     variants the Hijri line is rendered from (deviation 10).
 *  3. The moon disc omits the spec's outer glow (a CSS drop-shadow) and its
 *     three faint crater circles.
 *  4. The zawal band is a translucent magenta box + outline, not the SVG
 *     hatch pattern. The band's opening instant (zawal_start_sec) is printed
 *     as a magenta caption under the band, on the tick-caption row; the spec
 *     labels the band not at all. Its centre is the band's centre, nudged to
 *     clear the tick captions (and the TWILIGHT label's two possible boxes);
 *     when no 4 px-clear gap exists the time moves into the header caption
 *     ("ZAWAL 12:04 PM • NO PRAYER") and the under-arc caption is skipped.
 *     Decided once per snapshot in face_arc_prepare(), logged once.
 *  5. The arc apex is placed at zawal_start_sec (the transit minus the
 *     engine's zawal buffer): the snapshot carries no bare transit instant.
 *     The same field feeds the caption under the band (deviation 4), so the
 *     label and the rectangle's x can never disagree.
 *  6. The deck is start-only / iqamah by the boot mode (ui_face_mode.h) with
 *     the no-jamat degrade, not by jamat presence alone -- an ADHAN boot must
 *     stay reachable (ui_face_cmd()).
 *  7. LVGL's font sizes stand in for Roboto's: 44 px -> Montserrat 40 (the
 *     largest compiled), 6-7 px captions -> Montserrat 8.
 *  8. The header's gold-tinted gradient background is omitted (transparent
 *     over the navy; the gold .22 rule is kept), and the footer progress bar
 *     is a two-stop twilight -> gold gradient (lv_bar carries two stops, not
 *     the spec's three).
 *  9. The clock's three columns and the status pill's two labels are FIXED
 *     SLOTS, each as wide as the widest string it can hold, measured once at
 *     init (face_clock_measure(), face_pill_measure()). The spec's flex rows
 *     are content-sized, which on this glass means the seconds and the
 *     meridiem slide sideways whenever the hour changes width (the M40 hour
 *     field runs 54 px for "1:11" up to 105 px for "10:00": 51 px of travel)
 *     and the pill resizes with every state word and countdown. Fixed slots
 *     cost trailing air inside the pill; they buy a clock and a pill that
 *     never move. The right-hand group holding the pill, the speaker glyph and
 *     the lamp dot is sized the same fixed way: its width is computed from
 *     those slots (face_sens_group_size()), never LV_SIZE_CONTENT, because
 *     LVGL 8.3's calc_content_width() cannot grow a content-sized flex box
 *     whose children are pinned to the row's right edge -- it left the group
 *     at 245 px for 268 px of children and clipped the pill's left 23 px off
 *     the glass (rig photo, 2026-12-28).
 * 10. The Hijri line is drawn from two precomputed days pushed by lvgl_port.c
 *     (ui_prayer_face_update_hijri()) instead of the prayer snapshot's own
 *     hijri_* fields: the Islamic day turns at sunset, not at the civil
 *     midnight those fields are computed for. See the header's note on the
 *     consistency check.
 * 11. The status word lives ONLY in the coloured badge; the sentence beside it
 *     drops the duplicated word. The spec prints the state twice: badge "NEXT"
 *     beside "Next %s in %s" (:1065, :1242), badge "IQAMAH" beside "%s iqamah
 *     in %s" (:1063, :1231) and badge "ELAPSED" beside "<prayer> • 12m
 *     elapsed" (:904, :1234). Here the four sentences are "Maghrib in
 *     00:00:00" (NEXT and IQAMAH), "Maghrib • 12h 59m" / "Maghrib • just
 *     started" (ELAPSED) and "No prayer for 59m" (ZAWAL, unchanged -- the spec
 *     does not repeat "zawal" there either); the countdown in the last 60 s
 *     before the adhan ([adhan - 60 s, adhan)) is "<prayer> Now", not
 *     "<prayer> in now". Display only: the scheduler fires on the same adhan
 *     field the card prints, so the trigger instant does not move.
 * 12. The footer's "Sehri end" prints s_times.fajr_sec -- the Fajr card's own
 *     value (the adhan tier: ceil-to-minute astronomical Fajr plus
 *     adhan_offset_min[Fajr], or an uploaded timetable's Fajr), not the
 *     snapshot's sehri_end_sec, which the engine floors to the safe side for
 *     fasting (docs/prayer-times-model.md: sehri_end_sec). The glass shows one
 *     Fajr minute in two places; the API (/api/prayers) and the generated
 *     timetable keep the floor. Owner's ruling, recorded in
 *     docs/prayer-times-model.md.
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
#include "ui_face_mode.h"  /* ui_face_mode_t: the deck this boot asked for */
#include "svc_config.h"    /* SVC_CONFIG_PRAYER_*: the card order */

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <math.h>          /* sin/cos, fabs, sqrt, floor, lround, fmod */
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "ui_prayer";

/* --- Palette: tools/face1.html :root (:11-20), verbatim ------------------- */

#define FACE_COLOR_BG            0x0B101Bu  /* --night    the screen */
#define FACE_COLOR_DEEP          0x070B14u  /* --deep     the footer base */
#define FACE_COLOR_SURFACE3      0x1F2C46u  /* --surface3 cards */
#define FACE_COLOR_LINE          0x26355Au  /* --line     resting edges */
#define FACE_COLOR_LINE2         0x33456Fu  /* --line2    the arc drops */
#define FACE_COLOR_GOLD          0xF5B041u  /* --gold     accent */
#define FACE_COLOR_AMBER         0xFFA23Au  /* --amber    sunset, iftar */
#define FACE_COLOR_DAWN          0xFF7A6Bu  /* --dawn     the arc's first stop */
#define FACE_COLOR_CYAN          0x4CC9F0u  /* --cyan     jamat, humidity */
#define FACE_COLOR_GREEN         0x7BE495u  /* --green    elapsed */
#define FACE_COLOR_MAGENTA       0xF72585u  /* --magenta  zawal */
#define FACE_COLOR_TWILIGHT      0xEAF2FFu  /* --twilight the pale arc ends */
#define FACE_COLOR_PAPER         0xF8FAFCu  /* --paper    the clock */
#define FACE_COLOR_MUTED         0x93A6C4u  /* --muted    secondary text */
#define FACE_COLOR_SLATE         0x5F7398u  /* --slate    captions */
#define FACE_COLOR_DARK_TEXT     0x241703u  /* text on gold (.pcard.active) */
#define FACE_COLOR_WARN          0xFF8FC0u  /* zawal / no-prayer pink */
#define FACE_COLOR_SUN_WARM      0xFFF3D0u  /* #sunDot daylight fill */
#define FACE_COLOR_SUNSET_STOP   0xFF9E7Au  /* the arc's 0.18 stop */

/* The moon disc (.p-moon, tools/face1.html:479-480): the SVG's own fills. */
#define FACE_COLOR_MOON_DARK     0x16203Au  /* the disc's unlit fill (r=27) */
#define FACE_COLOR_MOON_EDGE     0x2C3C60u  /* its 1 px rim stroke */
#define FACE_COLOR_MOON_LIT      0xE8F0FFu  /* #moonLit */

/* Alpha composited once, over the opaque #0B101B screen, because LVGL v8 has
 * no per-pixel alpha on an object background: each literal is the spec's
 * rgba() evaluated against the navy (the same arithmetic the CSS does). */
#define FACE_COLOR_HEAD_RULE     0x3E3323u  /* gold .22 rule        */
#define FACE_COLOR_CARD_BG       0x151E30u  /* surface3 .50         */
#define FACE_COLOR_CARD_NEXT_BG  0x292B32u  /* gold .09 over card   */
#define FACE_COLOR_FOOT_BG       0x090D17u  /* deep .62             */
#define FACE_COLOR_PROG_BG       0x1F2533u  /* slate .16 over foot  */
#define FACE_COLOR_CHIP_TEMP_BG  0x122230u  /* cyan .10             */
#define FACE_COLOR_CHIP_HUM_BG   0x162527u  /* green .10            */
#define FACE_COLOR_PILL_BG       0x161F33u  /* surface3 .55         */
#define FACE_COLOR_PILL_ELAPSED_BG   0x18292Au
#define FACE_COLOR_PILL_ELAPSED_EDGE 0x3A694Eu
#define FACE_COLOR_PILL_COUNT_BG     0x292520u
#define FACE_COLOR_PILL_COUNT_EDGE   0x74582Cu
#define FACE_COLOR_PILL_ZAWAL_BG     0x31132Cu
#define FACE_COLOR_PILL_ZAWAL_EDGE   0x811A50u
#define FACE_COLOR_PILL_IQAMAH_BG    0x132837u
#define FACE_COLOR_PILL_IQAMAH_EDGE  0x28637Bu
#define FACE_COLOR_BADGE_BG          0x202836u  /* muted .16   */
#define FACE_COLOR_BADGE_ELAPSED_BG  0x213A33u  /* green .20   */
#define FACE_COLOR_BADGE_COUNT_BG    0x3E3323u  /* gold .22    */
#define FACE_COLOR_BADGE_ZAWAL_BG    0x441534u  /* magenta .24 */
#define FACE_COLOR_BADGE_IQAMAH_BG   0x19394Au  /* cyan .22    */

/* --- Geometry: tools/face1.html :746 and the .p-* rules ------------------- */

#define FACE_PANEL_W          480
#define FACE_PANEL_H          320
#define FACE_PAD_X             11
#define FACE_CONTENT_W        (FACE_PANEL_W - 2 * FACE_PAD_X)  /* 458 */

#define FACE_HEAD_H            22
#define FACE_ARC_TOP           FACE_HEAD_H                     /*  22 */
#define FACE_ARC_H             66
#define FACE_CLOCK_TOP        (FACE_ARC_TOP + FACE_ARC_H)      /*  88 */
#define FACE_CLOCK_H           84
#define FACE_SENS_TOP         (FACE_CLOCK_TOP + FACE_CLOCK_H)  /* 172 */
#define FACE_SENS_H            22
#define FACE_SUB_TOP          (FACE_SENS_TOP + FACE_SENS_H)    /* 194 */
#define FACE_SUB_H             14
#define FACE_DECK_GAP           6  /* --gap, the air above the deck */
#define FACE_DECK_TOP         (FACE_SUB_TOP + FACE_SUB_H + FACE_DECK_GAP)
#define FACE_DECK_H_START      54  /* --deckh, start-only */
#define FACE_DECK_H_IQ         62  /* --deckh, iqamah */
#define FACE_FOOT_TOP         288
#define FACE_FOOT_H            32
#define FACE_DECK_LIMIT       (FACE_FOOT_TOP - 2)  /* the spec's assert */

#define FACE_CARD_GAP           5  /* .p-cards gap */
#define FACE_CARD_RADIUS        8  /* .pcard border-radius */
#define FACE_CARD_BORDER_REST   1
#define FACE_CARD_BORDER_HI     2  /* .pcard.next / .iqsoon 1.5 px -> 2 px */

/* The spec's own budget assert (tools/face1.html:1129-1130) as a build gate:
 * the deck must clear the footer top at 288 px by at least 2 px. */
_Static_assert(FACE_FOOT_TOP + FACE_FOOT_H == FACE_PANEL_H,
               "the footer ends the 320 px column");
_Static_assert(FACE_DECK_TOP == 214, "detail row ends at 208, gap 6");
_Static_assert(FACE_DECK_TOP + FACE_DECK_H_START <= FACE_DECK_LIMIT,
               "start-only deck (214..268) clears the footer top at 288");
_Static_assert(FACE_DECK_TOP + FACE_DECK_H_IQ <= FACE_DECK_LIMIT,
               "iqamah deck (214..276) clears the footer top at 288");

/* Solar arc strip (tools/face1.html:746-747): baseline y=52, 40 px rise,
 * x from 24 to 456, Fajr at t=0 and Isha at t=1. */
#define FACE_ARC_X0            24
#define FACE_ARC_X1           456
#define FACE_ARC_BASE          52
#define FACE_ARC_AMP           40
#define FACE_ARC_BAND_Y         9  /* #zawalBand y */
#define FACE_ARC_BAND_H        43  /* #zawalBand height */
#define FACE_ARC_STEPS         44  /* the SVG's default polyline steps */

/* Clock block rows, from the real Montserrat line boxes (base_line is the
 * distance from the BOTTOM of the line box to the baseline, lv_font.h):
 *   HH:MM   M40 line 44, base 8 -> baseline at top + 36
 *   SS      M20 line 22, base 4 -> baseline at top + 18 -> top + 18
 *   AM/PM   M14 line 16, base 3 -> baseline at top + 13 -> top + 23
 * The stack (44 + 5 + 16 = 65 px) is centred in the 84 px row: HM top = 90.
 *
 * The three columns are FIXED SLOTS, measured once at init from the widest
 * string each can hold (face_clock_measure(), placed by face_clock_layout()):
 * HH:MM at the row's left edge, then the seconds and the meridiem each after
 * the previous SLOT plus the spec's gap. Fixed slots, not content-sized
 * labels: the spec's flex row lets the seconds slide sideways every time
 * "9:05" becomes "10:05" (the M40 digits are 27 px for '0' and 15 px for '1',
 * and the formatter prints a single-digit hour without a leading zero, so the
 * hour field travels 51 px -- the widest legal string "10:00" at 105 px, the
 * narrowest "1:11" at 54 px), which reads as the clock wobbling. The air
 * between the HH:MM text and the seconds therefore varies by that same 51 px,
 * while the seconds and the meridiem never move: the text is left-aligned
 * inside `width = slot` with LV_LABEL_LONG_CLIP, and no update re-measures or
 * re-aligns. Slot widths with the shipped Montserrat (kerning on): HH:MM
 * 105, seconds 27, meridiem 23 -- 11 + 105 + 5 + 27 + 6 + 23 = 177 px, clear
 * of the moon block at 315 by 138 px. */
#define FACE_CLOCK_X           FACE_PAD_X
#define FACE_CLOCK_HM_Y       (FACE_CLOCK_TOP + 2)
#define FACE_CLOCK_SS_DY       18  /* 36 - (22 - 4) */
#define FACE_CLOCK_AP_DY       23  /* 36 - (16 - 3) */
#define FACE_CLOCK_SS_GAP       5  /* .p-clock gap */
#define FACE_CLOCK_AP_GAP       6
#define FACE_HIJRI_DY          49  /* 44 (HM line) + 5 (gap) */
#define FACE_HIJRI_GAP          5

/* Moon block (.p-moonblk): 154 px on the right of the clock row, 50 px dial,
 * 9 px gap; the three text lines stacked beside it. It is vertically centred
 * in the 84 px row: (84 - 50) / 2 = 17. */
#define FACE_MOON_BLOCK_W     154
#define FACE_MOON_SIZE         50
#define FACE_MOON_GAP           9
#define FACE_MOON_TOP         (FACE_CLOCK_TOP + (FACE_CLOCK_H - FACE_MOON_SIZE) / 2)
#define FACE_MOON_X           (FACE_PANEL_W - FACE_PAD_X - FACE_MOON_BLOCK_W)
#define FACE_MOON_TEXT_X      (FACE_MOON_X + FACE_MOON_SIZE + FACE_MOON_GAP)
#define FACE_MOON_TEXT_W      (FACE_MOON_BLOCK_W - FACE_MOON_SIZE - FACE_MOON_GAP)
#define FACE_MOON_L1_DY         7  /* the 36 px text stack centred in 50 px */
#define FACE_MOON_L2_DY        23  /* l1 15 + 1 */
#define FACE_MOON_L3_DY        35  /* l2 10 + 2 */

/* The disc itself: the SVG's 64 px viewBox scaled to the 50 px dial --
 * r = 27 * 50 / 64 = 21.09 -> 21 px, centred at (25, 25) in the object
 * (.p-moon: 50x50 flex item; the remaining 4 px per side is the CSS
 * drop-shadow glow, deviation 3). */
#define FACE_MOON_R            21
#define FACE_MOON_C           (FACE_MOON_SIZE / 2)

/* Footer rows (.p-foot): .p-meals at the top, 4 px gap, the 4 px progress bar.
 * Content box starts 1 px below the top border: meals at 5, bar at 20. */
#define FACE_FOOT_MEALS_Y       5
#define FACE_FOOT_BAR_Y        20
#define FACE_FOOT_BAR_H         4

/* Card content rows. The card content box is height - 2 (1 px border) and,
 * for the highlighted card, height - 4 (2 px border); labels are aligned to
 * the TOP_MID of the content box, so these offsets are relative to it.
 *   start-only (54 px -> 52): name 10, primary 27, state 10 = 47 + 2 gaps
 *                              -> top (52 - 49) / 2 = 1: 1 / 12 / 40
 *   iqamah     (62 px -> 60): name 10, primary 18, start 16 = 44 + 4 gaps
 *                              -> top (60 - 48) / 2 = 6: 6 / 18 / 38 */
#define FACE_CARD_NAME_Y_START   1
#define FACE_CARD_PRIM_Y_START  12
#define FACE_CARD_SEC_Y_START   40
#define FACE_CARD_NAME_Y_IQ      6
#define FACE_CARD_PRIM_Y_IQ     18
#define FACE_CARD_SEC_Y_IQ      38

/* Sensor row internals: chip padding 3/7, radius 5 (.chip); pill padding 2/8,
 * radius 6 (.p-status); badge padding 2/6, radius 4 (.p-badge -- the spec's
 * 2/5 raised to 6 after the badge's left edge read as cut on glass: the badge
 * has NO border (spec .p-badge has none), so its box edge is the background
 * fill and the glyphs need more air than 5 px to sit clear of it; the pill's
 * own 8 px left pad keeps that edge clear of the pill's border so both draw
 * whole); column gaps 6 px (.p-sensrow gap, .p-status gap); lamp dot 12 px.
 *
 * Box model, both slots: badge_w = text_w + 2 * FACE_BADGE_PAD_H + 2 *
 * FACE_BADGE_BORDER_W (border 0), pill_w = 2 * FACE_PILL_BORDER_W + 2 *
 * FACE_PILL_PAD_H + badge_w + gap + sentence_w. Every term is in the sum --
 * nothing is left to the flex engine to discover, which is what keeps the
 * pill at one size for the whole boot (deviation 9).
 * The pill's vertical padding is 2, not the spec's 3: the row is 22 px
 * (.p-sensrow height), the pill's content is the status label at Montserrat 12
 * (line height 15, the badge is 10 + 2*2 = 14) and the pill carries a 1 px
 * border, so 3 would make it 15 + 6 + 2 = 23 px -- 1 px taller than the row it
 * sits in, over the detail line below. 2 gives 21 px, 1 px inside the row
 * (0.5 px each side, and the row's own flex centring rounds that). The spec's
 * 7 px badge font has an 8 px line box (8 + 4 + 2 = 14), which is why 3 fits
 * there and not here (deviation 7). */
#define FACE_CHIP_PAD_H          7
#define FACE_CHIP_PAD_V          3
#define FACE_CHIP_RADIUS         5
#define FACE_CHIP_GAP            6
#define FACE_PILL_PAD_H          8
#define FACE_PILL_PAD_V          2
#define FACE_PILL_RADIUS         6
#define FACE_PILL_BORDER_W       1
#define FACE_BADGE_PAD_H         6
#define FACE_BADGE_PAD_V         2
#define FACE_BADGE_BORDER_W      0  /* .p-badge has no border: the fill is the box */
#define FACE_BADGE_RADIUS        4
#define FACE_SENS_GAP            6
#define FACE_IND_LAMP_D         12
/* Row budget: the px the worst-case sensor row keeps free between the chips
 * and the pill so the two never touch. It is folded into the sentence slot's
 * budget in face_pill_measure(), so the pill's width already accounts for it
 * -- the row's spare is this reserve PLUS the 6 px pill gap. */
#define FACE_ROW_RESERVE         6

/* Header internals (.p-head padding 0 11, gap 7; .p-zawal pill 5/1). */
#define FACE_HEAD_GAP            7
#define FACE_HEAD_DATE_GAP       8  /* the border-left + padding-left */
#define FACE_SUN_GAP             7

/* --- Fonts: the spec's Roboto sizes, stood in by Montserrat ---------------
 * TODO: Swap to Roboto (the spec's typeface, Apache 2.0 -- ship the licence
 * with the converted glyph bitmaps; subset "0-9 : A P M . C %" + labels).
 * Each row maps one CSS size from tools/face1.html to the Montserrat size
 * that stands in for it. Sizes 8, 10, 12 and 24 are NOT in sdkconfig.defaults
 * yet: the gates below name the CONFIG line to add. */
#define FACE_FONT_TINY   (&lv_font_montserrat_8)   /* TODO: Roboto  6-8 px  */
#define FACE_FONT_SMALL  (&lv_font_montserrat_10)  /* TODO: Roboto  8.5-9 px */
#define FACE_FONT_MED    (&lv_font_montserrat_12)  /* TODO: Roboto  11 px   */
#define FACE_FONT_BODY   (&lv_font_montserrat_14)  /* TODO: Roboto  13-14 px */
#define FACE_FONT_HIJRI  (&lv_font_montserrat_14)  /* TODO: Roboto  13 px   */
#define FACE_FONT_TIME   (&lv_font_montserrat_16)  /* TODO: Roboto  15 px   */
#define FACE_FONT_SEC    (&lv_font_montserrat_20)  /* TODO: Roboto  20 px   */
#define FACE_FONT_CARD   (&lv_font_montserrat_24)  /* TODO: Roboto  24 px   */
#define FACE_FONT_CLOCK  (&lv_font_montserrat_40)  /* TODO: Roboto  44 px   */
#define FACE_FONT_SYMBOL (&lv_font_montserrat_16)  /* FontAwesome5 subset  */

#if !LV_FONT_MONTSERRAT_8
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_8=y (card name, card keys, arc captions)"
#endif
#if !LV_FONT_MONTSERRAT_10
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_10=y (header, chips, footer, detail line)"
#endif
#if !LV_FONT_MONTSERRAT_12
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_12=y (status sentence, moon line 1)"
#endif
#if !LV_FONT_MONTSERRAT_14
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_14=y (Hijri line, card start row, AM/PM)"
#endif
#if !LV_FONT_MONTSERRAT_16
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_16=y (iqamah row, speaker glyph)"
#endif
#if !LV_FONT_MONTSERRAT_20
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_20=y (seconds)"
#endif
#if !LV_FONT_MONTSERRAT_24
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_24=y (start-only card time)"
#endif
#if !LV_FONT_MONTSERRAT_40
#error "ui_prayer_face.c needs CONFIG_LV_FONT_MONTSERRAT_40=y (clock)"
#endif

/* The deck is a flex row: a correctness dependency, so a Kconfig default
 * flip is a build error here. (The moon disc and the sun arc are both custom
 * draw callbacks on plain lv_obj: no LV_USE_ARC dependency any more.) */
#if !LV_USE_FLEX
#error "ui_prayer_face.c needs CONFIG_LV_USE_FLEX=y (the card row is a flex row)"
#endif

/* --- Text buffers and placeholders ---------------------------------------- */

#define FACE_CLOCK_HM_MAX      10  /* "12:59" + NUL */
#define FACE_CLOCK_SS_MAX       4  /* "59" + NUL */
#define FACE_CLOCK_AP_MAX       4  /* "AM" + NUL */
#define FACE_DATE_MAX          24  /* "Wed 30 Sep 2026" + slack */
#define FACE_HIJRI_MAX         48  /* "19 Dhul Hijjah #F5B041 1448 AH#" */
#define FACE_BADGE_MAX         12  /* "ELAPSED" + NUL */
#define FACE_STATUS_MAX       112  /* recolor markup + "Maghrib in 00:12:05" */
#define FACE_SUB_MAX          112  /* "Ends 16:44 (sunset) • then Maghrib 16:45" */
#define FACE_TIME_MAX          16  /* "12:59 PM", "10h 05m", "-12.3°C" */
#define FACE_CHIP_TEXT_MAX     40  /* "#93A6C4 TEMP# -12.3°C" + NUL */
#define FACE_MEALS_MAX         96  /* recolor markup + "Sehri end 05:12 • Iftar 16:44" */
#define FACE_FOOT_ST_MAX       28  /* "After midnight 100%" + NUL */
#define FACE_MOON_PCT_MAX      24  /* "Moon: #F5B041 100%#" */
#define FACE_MOON_NAME_MAX     24  /* "WANING CRESCENT" + NUL */
#define FACE_MOON_DAY_MAX      24  /* "Day 29 of 29" + NUL */
#define FACE_SUN_MAX           20  /* LV_SYMBOL_UP " 12:59 PM" + NUL */
#define FACE_PLACE_MAX   SVC_CONFIG_NAME_MAX  /* svc_config location_name */
#define FACE_SYMBOL_MAX         8  /* a LV_SYMBOL_* UTF-8 glyph + NUL */
#define FACE_CARD_TEXT_MAX     24  /* "start #5F7398 12:59#" + NUL */
#define FACE_DECK_FIT_MAX      16

#define FACE_TIME_PLACEHOLDER  "--:--"
#define FACE_HM_PLACEHOLDER    "--"
#define FACE_DATE_PLACEHOLDER  "--- -- ----"
#define FACE_HIJRI_PLACEHOLDER "--- --- ---- AH"
#define FACE_STATUS_PLACEHOLDER "Waiting for prayer times"
#define FACE_BADGE_PLACEHOLDER "--"
#define FACE_MOON_PLACEHOLDER  "--"
#define FACE_SEHRI_PLACEHOLDER "Sehri end --:--"
#define FACE_IFTAR_PLACEHOLDER "Iftar --:--"

_Static_assert(FACE_CLOCK_HM_MAX >= 9, "\"12:59\" is 5 + slack");
_Static_assert(FACE_DATE_MAX >= 16, "\"Wed 30 Sep 2026\" is 15 + NUL");
_Static_assert(FACE_HIJRI_MAX >= 24, "\"19 Dhul Hijjah 1448 AH\" is 22 + NUL");
_Static_assert(FACE_PLACE_MAX >= 32, "a place name needs its own room");
_Static_assert(FACE_STATUS_MAX >= 64, "the longest status sentence + markup");
_Static_assert(FACE_SUB_MAX >= 64, "the longest sub-line + markup");
_Static_assert(sizeof FACE_TIME_PLACEHOLDER <= FACE_TIME_MAX, "placeholder");
_Static_assert(sizeof FACE_DATE_PLACEHOLDER <= FACE_DATE_MAX, "placeholder");
_Static_assert(sizeof FACE_HIJRI_PLACEHOLDER <= FACE_HIJRI_MAX, "placeholder");
_Static_assert(sizeof FACE_STATUS_PLACEHOLDER <= FACE_STATUS_MAX, "placeholder");
_Static_assert(sizeof FACE_BADGE_PLACEHOLDER <= FACE_BADGE_MAX, "placeholder");
_Static_assert(sizeof FACE_HM_PLACEHOLDER <= FACE_CLOCK_HM_MAX, "placeholder");

/* --- Types ---------------------------------------------------------------- */

/* The four states of the spec's status rule (tools/face1.html:1145-1177). */
typedef enum {
    FACE_ST_NONE = 0,    /* no clock or no usable snapshot: placeholder */
    FACE_ST_ELAPSED,     /* a window is open with more than LEAD left */
    FACE_ST_COUNTDOWN,   /* gap, or the last LEAD seconds of a window */
    FACE_ST_ZAWAL,       /* inside the zawal guard: no prayer */
    FACE_ST_IQAMAH,      /* a window is open and the jamat is pending */
} face_status_mode_t;

/* One adhan window or gap of the day (tools/face1.html:865-878). `end` and
 * `next_at` are local seconds and may pass 86400 (Isha -> Islamic midnight,
 * Fajr tomorrow). active / next are svc_config_prayer_t indices or -1. */
typedef struct {
    uint32_t    start;
    uint32_t    end;
    uint32_t    next_at;
    int8_t      active;
    int8_t      next;
    const char *label;
    const char *end_label;
} face_seg_t;

#define FACE_SEG_MAX 8

/* The derived status: what the pill, the badge, the cards and the footer
 * progress bar are written from. */
typedef struct {
    face_status_mode_t mode;
    int8_t             subject;       /* prayer the status names, or -1 */
    uint8_t            seg_idx;
    uint32_t           seg_start;
    uint32_t           seg_end;
    uint32_t           seg_next_at;
    int8_t             seg_active;
    int8_t             seg_next;
    const char        *seg_label;
    const char        *seg_end_label;
    uint32_t           seconds;       /* to the badge's target */
    int8_t             pending_p;     /* prayer with a pending jamat, or -1 */
} face_status_t;

/* --- Widget handles ------------------------------------------------------- */

static bool          s_built = false;
static TaskHandle_t  s_owner = NULL;
static lv_obj_t     *s_screen = NULL;

/* Header. */
static lv_obj_t     *s_head = NULL;
static lv_obj_t     *s_brand = NULL;
static lv_obj_t     *s_place = NULL;
static lv_obj_t     *s_zawal_pill = NULL;
static lv_obj_t     *s_sun_up = NULL;
static lv_obj_t     *s_sun_down = NULL;
static lv_obj_t     *s_date_greg = NULL;
static lv_coord_t    s_brand_w = 0;
static lv_coord_t    s_date_w = 0;
static lv_coord_t    s_sun_dn_w = 0;
static lv_coord_t    s_sun_up_w = 0;
static lv_coord_t    s_zawal_w = 0;      /* the pill: text + 2 * pad_hor */
static lv_coord_t    s_place_slot_w = 0; /* brand right edge -> sunrise */
static lv_coord_t    s_place_w = 0;      /* rendered place text width */
static bool          s_place_shown = false;

/* Arc strip: one object, drawn by face_arc_draw(). */
static lv_obj_t     *s_arc = NULL;

/* Clock block. The three columns are fixed slots (face_clock_measure() fills
 * these, face_clock_layout() uses them as the labels' widths and as the x
 * advance); s_clock_*_slot is the width, never less than the placeholder. */
static lv_obj_t     *s_clock_hm = NULL;
static lv_obj_t     *s_clock_ss = NULL;
static lv_obj_t     *s_clock_ap = NULL;
static lv_coord_t    s_clock_hm_slot = 0;
static lv_coord_t    s_clock_ss_slot = 0;
static lv_coord_t    s_clock_ap_slot = 0;
static lv_coord_t    s_clock_hm_min = 0;   /* narrowest HH:MM: the log's travel */
static lv_coord_t    s_clock_ss_min = 0;
static lv_coord_t    s_clock_end_x = 0;    /* right edge of the meridiem slot */
static lv_obj_t     *s_hijri = NULL;

/* Hijri line (deviation 10). lvgl_port.c pushes the TWO precomputed Islamic
 * days of the local date; each is rendered here once per push into
 * s_hijri_str[] (0 = the day of the civil date, 1 = the day that begins at
 * sunset) and the clock only picks between those two strings. s_hijri_shown is
 * the variant on the glass (-1 before the first push).
 *
 * s_hijri_fb_ymd / s_hijri_civil_turned are the civil-date FALLBACK's state,
 * used only when the snapshot carries no usable sunset: s_hijri_fb_ymd is the
 * local date the clock had last printed when the pair was pushed, and
 * s_hijri_civil_turned latches the one turn when the clock leaves that date. */
static ui_prayer_face_hijri_t s_hijri_day[2];
static char     s_hijri_str[2][FACE_HIJRI_MAX];
static bool     s_hijri_pair_set = false;
static uint32_t s_hijri_fb_ymd = 0;
static bool     s_hijri_civil_turned = false;
static int      s_hijri_shown = -1;
static int8_t   s_hijri_offset = 0;        /* display only: the skew check's gate */
static bool     s_hijri_offset_set = false;

/* Moon block. */
static lv_obj_t     *s_moon_dial = NULL;
static lv_obj_t     *s_moon_l1 = NULL;
static lv_obj_t     *s_moon_l2 = NULL;
static lv_obj_t     *s_moon_l3 = NULL;

/* Sensor row: chips on the left, pill + indicators on the right. */
static lv_obj_t     *s_sens_row = NULL;
static lv_obj_t     *s_chip_temp = NULL;
static lv_obj_t     *s_chip_hum = NULL;
static lv_obj_t     *s_sens_right = NULL;
static lv_obj_t     *s_pill = NULL;
static lv_obj_t     *s_badge = NULL;
static lv_obj_t     *s_status = NULL;
static lv_obj_t     *s_sub = NULL;
static lv_obj_t     *s_ind_audio = NULL;
static lv_obj_t     *s_ind_lamp = NULL;
static lv_coord_t    s_badge_slot_w = 0;  /* widest badge + 2 * pad_hor + 2 * border */
static lv_coord_t    s_status_slot_w = 0; /* widest status sentence, markup off */
static lv_coord_t    s_pill_w = 0;        /* 2*border + 2*pad_hor + badge + gap + status */
static lv_coord_t    s_spk_w = 0;         /* widest speaker glyph (VOLUME_MAX / MUTE) */

/* Deck. */
static lv_obj_t     *s_deck = NULL;
static lv_obj_t     *s_card[SVC_CONFIG_PRAYER_COUNT];
static lv_obj_t     *s_card_name[SVC_CONFIG_PRAYER_COUNT];
static lv_obj_t     *s_card_prim[SVC_CONFIG_PRAYER_COUNT];
static lv_obj_t     *s_card_sec[SVC_CONFIG_PRAYER_COUNT];

/* Footer. */
static lv_obj_t     *s_foot = NULL;
static lv_obj_t     *s_meals = NULL;
static lv_obj_t     *s_foot_st = NULL;
static lv_obj_t     *s_bar = NULL;

/* --- Text caches: the text already on the glass --------------------------- */

static char s_hm_text[FACE_CLOCK_HM_MAX];
static char s_ss_text[FACE_CLOCK_SS_MAX];
static char s_ap_text[FACE_CLOCK_AP_MAX];
static char s_greg_text[FACE_DATE_MAX];
static char s_place_text[FACE_PLACE_MAX];
static char s_hijri_text[FACE_HIJRI_MAX];
static char s_sun_up_text[FACE_SUN_MAX];
static char s_sun_down_text[FACE_SUN_MAX];
static char s_badge_text[FACE_BADGE_MAX];
static char s_status_text[FACE_STATUS_MAX];
static char s_sub_text[FACE_SUB_MAX];
static char s_meals_text[FACE_MEALS_MAX];
static char s_foot_st_text[FACE_FOOT_ST_MAX];
static char s_moon_l1_text[FACE_MOON_PCT_MAX];
static char s_moon_l2_text[FACE_MOON_NAME_MAX];
static char s_moon_l3_text[FACE_MOON_DAY_MAX];
static char s_temp_text[FACE_CHIP_TEXT_MAX];
static char s_hum_text[FACE_CHIP_TEXT_MAX];
static char s_ind_audio_text[FACE_SYMBOL_MAX];
static char s_card_prim_text[SVC_CONFIG_PRAYER_COUNT][FACE_CARD_TEXT_MAX];
static char s_card_sec_text[SVC_CONFIG_PRAYER_COUNT][FACE_CARD_TEXT_MAX];

/* --- Snapshot, clock and derived state ------------------------------------ */

static svc_prayer_engine_times_t s_times;
static bool     s_times_ok = false;
static uint32_t s_now_tod = 0;
static bool     s_now_ok = false;
static uint32_t s_now_ymd = 0;   /* the local date the clock last printed, 0 = none */
static ui_face_mode_t s_requested_mode = UI_FACE_ADHAN;
static ui_face_mode_t s_layout_mode = UI_FACE_ADHAN;
static bool     s_jamat_ok[SVC_CONFIG_PRAYER_COUNT];
static bool     s_lamp_have = false;
static bool     s_lamp_on = false;
static bool     s_temp_shown = false;
static bool     s_hum_shown = false;

/* Cached restyle answers: the pill state, the zawal pill and the five cards
 * are only restyled when the answer moved (this runs on every clock poll). */
static face_status_mode_t s_pill_mode = FACE_ST_NONE;
static bool     s_pill_mode_set = false;
static bool     s_zawal_shown = false;
static uint8_t  s_card_state[SVC_CONFIG_PRAYER_COUNT];
static bool     s_card_state_set = false;

/* Moon cache: the local date the block was last computed for, and the shape
 * the disc's draw callback reads (k = illuminated fraction, wax = lit on the
 * right). */
static uint32_t s_moon_ymd = 0;
static float    s_moon_k = 0.0f;
static bool     s_moon_wax = true;
static bool     s_moon_valid = false;

/* Arc geometry derived from the snapshot, read by the draw callback. */
static bool     s_arc_ok = false;
static bool     s_arc_zawal_ok = false;
static uint32_t s_arc_fajr = 0;
static uint32_t s_arc_isha = 0;
static uint32_t s_arc_apex = 0;
static uint32_t s_arc_sunrise = 0;
static uint32_t s_arc_sunset = 0;
static uint32_t s_arc_zawal = 0;
static uint32_t s_arc_dhuhr = 0;

/* The zawal caption under the band (deviation 4): its text, its planned
 * centre x, and which of the two placements the snapshot chose. All three are
 * decided once per snapshot in face_arc_prepare() (face_arc_zawal_label_plan)
 * so the draw callback only paints and the plan can be logged. */
static char       s_arc_zawal_txt[FACE_TIME_MAX] = FACE_TIME_PLACEHOLDER;
static lv_coord_t s_arc_zawal_x = 0;
static bool       s_arc_zawal_lbl = false;  /* under-arc caption drawn */
static bool       s_arc_zawal_hdr = false;  /* time in the header caption */

/* One-shot log flags (one line per boot per condition). */
static bool s_off_task_logged = false;
static bool s_iqamah_degraded_logged = false;
static bool s_hijri_numeric_logged = false;
static bool s_bad_payload_logged = false;
static bool s_meals_logged = false;
static bool s_hijri_src_logged = false;
static bool s_hijri_skew_logged = false;
static bool s_hijri_nosun_logged = false;
static bool s_hijri_clamp_logged = false;
static bool s_jamat_rejected_logged[SVC_CONFIG_PRAYER_COUNT];

/* The lead time of the spec's status rule (tools/face1.html:767: 30 min). */
#ifndef FACE_STATUS_LEAD_SEC
#define FACE_STATUS_LEAD_SEC 1800u
#endif

#define FACE_DAY_SEC        86400u
#define FACE_TIME_MAX_SEC   (2u * FACE_DAY_SEC)  /* night times pass midnight */
#define FACE_TEMP_MIN_C     (-40.0f)             /* the BME280's range  */
#define FACE_TEMP_MAX_C      85.0f

/* Card state bits, cached in s_card_state[]. */
#define FACE_CARD_BIT_ACTIVE  0x01u
#define FACE_CARD_BIT_NEXT    0x02u
#define FACE_CARD_BIT_PAST    0x04u
#define FACE_CARD_BIT_IQAMAH  0x08u
#define FACE_CARD_BIT_IQSOON  0x10u
#define FACE_CARD_BIT_JAMAT   0x20u  /* iqamah card with a valid jamat */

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
static const char *const s_prayer_key[SVC_CONFIG_PRAYER_COUNT] = {
    "fajr", "dhuhr", "asr", "maghrib", "isha",
};
static const char *const s_window_end_key[SVC_CONFIG_PRAYER_COUNT] = {
    "sunrise", "asr", "maghrib", "isha", "midnight",
};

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

/* Draw only when the text changed: lv_label_set_text() reallocates the label's
 * text and invalidates the object even when the new string is identical, so
 * every write on this face goes through here. */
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

/* UINT32_MAX is the payload's "unset" sentinel, and a night time can
 * legitimately run past midnight (isha and Islamic midnight reach 172799 s),
 * so "a usable time" is: not the sentinel and under two days. Anything else
 * is never rendered, never compared, never subtracted. */
static bool face_time_set(uint32_t t)
{
    return (t != UINT32_MAX) && (t < FACE_TIME_MAX_SEC);
}

/* --- Time formatting ------------------------------------------------------ */

/* 12-hour H:MM (no meridiem), the form the spec's cards print ("10:45"). */
static void face_format_hm12(uint32_t sec_of_day, char *out, size_t out_sz)
{
    const unsigned tod = (unsigned)(sec_of_day % FACE_DAY_SEC);
    const unsigned h24 = tod / 3600u;
    unsigned       h12 = h24 % 12u;
    if (h12 == 0u) {
        h12 = 12u;
    }
    snprintf(out, out_sz, "%u:%02u", h12, (tod % 3600u) / 60u);
}

/* 12-hour H:MM AM/PM from seconds since local midnight (the header's sunrise /
 * sunset lines and the sub-line's times): the clock's own convention, no
 * leading zero on the hour, a space before the meridiem. */
static void face_format_hhmm12(uint32_t sec_of_day, char *out, size_t out_sz)
{
    const unsigned tod = (unsigned)(sec_of_day % FACE_DAY_SEC);
    const unsigned h24 = tod / 3600u;
    unsigned       h12 = h24 % 12u;
    if (h12 == 0u) {
        h12 = 12u;
    }
    snprintf(out, out_sz, "%u:%02u %s", h12, (tod % 3600u) / 60u,
             (h24 < 12u) ? "AM" : "PM");
}

/* 24-hour HH:MM -- the form the jamat rejection warnings print. */
static void face_format_hhmm24(uint32_t sec_of_day, char *out, size_t out_sz)
{
    const unsigned tod = (unsigned)(sec_of_day % FACE_DAY_SEC);
    snprintf(out, out_sz, "%02u:%02u", tod / 3600u, (tod % 3600u) / 60u);
}

/* The spec's dur(sec) (tools/face1.html:893-894): "<1m", "12m", "1h 05m".
 * Used by the zawal and elapsed sentences. Never negative. */
static void face_format_dur(uint32_t sec, char *out, size_t out_sz)
{
    if (sec < 60u) {
        snprintf(out, out_sz, "<1m");
        return;
    }
    const unsigned mins = (unsigned)(sec / 60u);
    if (mins < 60u) {
        snprintf(out, out_sz, "%um", mins);
    } else {
        snprintf(out, out_sz, "%uh %02um", mins / 60u, mins % 60u);
    }
}

/* The spec's durHMS(sec) (tools/face1.html:895-896): "HH:MM:SS". Used by the
 * iqamah-pending and next-prayer countdowns. `out` must hold 12 bytes. */
static void face_format_hms(uint32_t sec, char *out, size_t out_sz)
{
    const unsigned h = (unsigned)(sec / 3600u);
    const unsigned m = (unsigned)((sec % 3600u) / 60u);
    const unsigned s = (unsigned)(sec % 60u);
    snprintf(out, out_sz, "%02u:%02u:%02u", h, m, s);
}

/* One decimal, in integer arithmetic: no float formatter is assumed (the
 * build is picolibc), and a tenth of a degree is the reading's resolution.
 * NaN never reaches here because ui_prayer_face_update_sensors() rejects it. */
static void face_format_temp(float c, char *out, size_t out_sz)
{
    const int t10 = (int)(c * 10.0f + ((c >= 0.0f) ? 0.5f : -0.5f));
    const int mag = (t10 < 0) ? -t10 : t10;

    snprintf(out, out_sz, "%s%d.%d\u00B0C", (t10 < 0) ? "-" : "", mag / 10,
             mag % 10);
}

/* --- The adhan windows and the jamat validity rule ------------------------ */

/* The latest a Fajr jamat may start, measured back from sunrise: the fard
 * must finish before the sun rises, because a Fajr jamat at or after sunrise
 * would lead a Qaza prayer as ada. 10 minutes (600 s) by default; override at
 * build time with -DFAJR_JAMAT_MARGIN_SEC=<seconds>. Not a Kconfig entry:
 * this is the rig-only face's fiqh margin, not a board or product knob. */
#ifndef FAJR_JAMAT_MARGIN_SEC
#define FAJR_JAMAT_MARGIN_SEC 600u
#endif

/* The adhan times and the window ends of the held snapshot, in
 * svc_config_prayer_t order, in ONE place so the status machine, the deck
 * choice and the jamat validation cannot disagree about where a window ends:
 *
 *   Fajr: sunrise, Dhuhr: asr, Asr: maghrib, Maghrib: isha, Isha: midnight_sec
 *
 * (midnight_sec is the Islamic midnight the engine computes; Isha's window is
 * [isha, midnight_sec), NOT the next day's Fajr.) */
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
 * An unset sentinel and an invalid value are treated IDENTICALLY: never an
 * anchor, never a countdown target, never rendered -- the iqamah card shows
 * "--" in the primary row instead. A jamat is never clamped or adjusted here:
 * a value outside its window is a configuration error and is reported once
 * per boot per prayer with both times in 24-hour HH:MM. The caller has
 * checked s_times_ok, so adhan and end are real times and end > adhan. */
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
            ESP_LOGW(TAG, "%s jamat %s < adhan %s - rejected; showing \"--\"",
                     s_prayer_key[p], jb, ab);
        } else if (jamat >= e) {
            if (p == (unsigned)SVC_CONFIG_PRAYER_FAJR) {
                ESP_LOGW(TAG, "fajr jamat %s >= sunrise %s - rejected "
                              "(Qaza); showing \"--\"", jb, eb);
            } else {
                ESP_LOGW(TAG, "%s jamat %s >= %s %s - rejected; showing \"--\"",
                         s_prayer_key[p], jb, s_window_end_key[p], eb);
            }
        } else {
            ESP_LOGW(TAG, "fajr jamat %s within %u min of sunrise %s - "
                          "rejected (Qaza); showing \"--\"", jb,
                     (unsigned)(FAJR_JAMAT_MARGIN_SEC / 60u), eb);
        }
    }
    return ok;
}

/* Which deck is actually drawn. The requested mode wins, except that an
 * IQAMAH request with a USABLE snapshot that has no VALID jamat for any prayer
 * (face_jamat_valid: unset and invalid count the same) degrades to the
 * start-only deck -- five jamat cards that can show nothing but "--" would say
 * nothing the start-only deck does not -- with one warning per boot. Before
 * the first snapshot, and for an unusable one, the requested layout stands on
 * its placeholders. An ADHAN request never upgrades (ui_face_mode.h: the deck
 * is a boot-time choice). */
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

/* --- The status machine: the spec's segments and rule --------------------- */

/* The spec's eight segments (tools/face1.html:865-878). Built from the five
 * adhan windows and the Islamic midnight: a night time past 86400 keeps its
 * value (Isha ends at midnight_sec, which the engine may place past 24:00),
 * and the next Fajr of the Isha / after-midnight segments is today's Fajr
 * + 24 h (the payload carries no tomorrow field -- the same wrap the previous
 * face used). Empty segments (end <= start) are dropped, exactly as the
 * spec's buildSegments() does. */
static unsigned face_segments(face_seg_t *out)
{
    const uint32_t fajr = s_times.fajr_sec;
    const uint32_t sunrise = s_times.sunrise_sec;
    const uint32_t dhuhr = s_times.dhuhr_sec;
    const uint32_t asr = s_times.asr_sec;
    const uint32_t maghrib = s_times.maghrib_sec;
    const uint32_t isha = s_times.isha_sec;
    const uint32_t midnight = s_times.midnight_sec;
    const uint32_t next_fajr = fajr + FACE_DAY_SEC;

    const face_seg_t raw[FACE_SEG_MAX] = {
        {0u,      fajr,    fajr,      -1,
         SVC_CONFIG_PRAYER_FAJR,     "Late night",           "Fajr"},
        {fajr,    sunrise, dhuhr,     SVC_CONFIG_PRAYER_FAJR,
         SVC_CONFIG_PRAYER_DHUHR,    "Fajr",                 "sunrise"},
        {sunrise, dhuhr,   dhuhr,     -1,
         SVC_CONFIG_PRAYER_DHUHR,    "Morning \u2022 Duha", "Dhuhr"},
        {dhuhr,   asr,     asr,       SVC_CONFIG_PRAYER_DHUHR,
         SVC_CONFIG_PRAYER_ASR,      "Dhuhr",                "Asr"},
        {asr,     maghrib, maghrib,   SVC_CONFIG_PRAYER_ASR,
         SVC_CONFIG_PRAYER_MAGHRIB,  "Asr",                  "Maghrib"},
        {maghrib, isha,    isha,      SVC_CONFIG_PRAYER_MAGHRIB,
         SVC_CONFIG_PRAYER_ISHA,     "Maghrib",              "Isha"},
        {isha,    midnight, next_fajr, SVC_CONFIG_PRAYER_ISHA,
         SVC_CONFIG_PRAYER_FAJR,     "Isha",                 "Islamic midnight"},
        {midnight, FACE_DAY_SEC, next_fajr, -1,
         SVC_CONFIG_PRAYER_FAJR,     "After midnight",       "Fajr"},
    };
    unsigned n = 0;
    for (unsigned i = 0; i < FACE_SEG_MAX; i++) {
        if (raw[i].end > raw[i].start) {
            out[n++] = raw[i];
        }
    }
    return n;
}

/* The spec's locate(t) (tools/face1.html:879): the first segment holding
 * `now`, or the last one when none does. */
static const face_seg_t *face_seg_locate(const face_seg_t *segs, unsigned n,
                                         uint32_t now)
{
    for (unsigned i = 0; i < n; i++) {
        if (now >= segs[i].start && now < segs[i].end) {
            return &segs[i];
        }
    }
    return &segs[n - 1u];
}

/* Whether `now` is inside the zawal guard: [zawal_start_sec, dhuhr_sec), the
 * engine's own band (svc_prayer_engine_service.c:408-418). An unset
 * zawal_start_sec leaves the guard off rather than inventing a band. */
static bool face_in_zawal(uint32_t now)
{
    return face_time_set(s_times.zawal_start_sec) &&
           s_times.zawal_start_sec < s_times.dhuhr_sec &&
           now >= s_times.zawal_start_sec && now < s_times.dhuhr_sec;
}

/* The spec's pendingIqamah(t) (tools/face1.html:882-884): the first prayer
 * whose window is open (at its adhan) and whose VALID jamat has not arrived.
 * The unset / invalid jamat rule is face_jamat_valid()'s. */
static int face_pending_iqamah(uint32_t now, const uint32_t *adhan,
                               const uint32_t *end, uint32_t *left_out)
{
    for (unsigned p = 0; p < (unsigned)SVC_CONFIG_PRAYER_COUNT; p++) {
        if (!face_jamat_valid(p, adhan, end)) {
            continue;
        }
        const uint32_t j = s_times.jamat_sec[p];
        if (now >= adhan[p] && now < j) {
            *left_out = j - now;
            return (int)p;
        }
    }
    return -1;
}

/* The spec's status rule (tools/face1.html:1061-1065, :1163-1177,
 * :1221-1244), in the spec's order: zawal -> iqamah pending -> elapsed ->
 * countdown. Writes the badge text, the recoloured status sentence, the
 * sub-line and the face_status_t the pill, cards and footer read. Colours are
 * the spec's (#FF8FC0 warn, #F5B041 gold, #93A6C4 muted, #F8FAFC paper) as
 * LVGL recolor commands (#RRGGBB text#). */
static void face_status_compute(face_status_t *st,
                                char *text, size_t text_sz,
                                char *sub, size_t sub_sz,
                                char *badge, size_t badge_sz)
{
    memset(st, 0, sizeof *st);
    st->subject = -1;
    st->seg_active = -1;
    st->seg_next = -1;
    st->pending_p = -1;
    st->seg_label = "";
    st->seg_end_label = "";
    snprintf(badge, badge_sz, FACE_BADGE_PLACEHOLDER);

    if (!s_times_ok || !s_now_ok) {
        st->mode = FACE_ST_NONE;
        snprintf(text, text_sz, "%s", FACE_STATUS_PLACEHOLDER);
        sub[0] = '\0';
        return;
    }

    const uint32_t now = s_now_tod;
    face_seg_t segs[FACE_SEG_MAX];
    const unsigned n = face_segments(segs);
    if (n == 0u) {
        st->mode = FACE_ST_NONE;
        snprintf(text, text_sz, "%s", FACE_STATUS_PLACEHOLDER);
        sub[0] = '\0';
        return;
    }
    const face_seg_t *seg = face_seg_locate(segs, n, now);

    st->seg_idx       = (uint8_t)(seg - segs);
    st->seg_start     = seg->start;
    st->seg_end       = seg->end;
    st->seg_next_at   = seg->next_at;
    st->seg_active    = seg->active;
    st->seg_next      = seg->next;
    st->seg_label     = seg->label;
    st->seg_end_label = seg->end_label;

    char t_end[16], t_next[16];
    face_format_hhmm12(seg->end, t_end, sizeof t_end);
    face_format_hhmm12(seg->next_at, t_next, sizeof t_next);

    /* 1. Zawal guard: nothing is offered at the apex, so the normal status
     *    is suspended until the band clears. */
    if (face_in_zawal(now)) {
        st->mode = FACE_ST_ZAWAL;
        st->seconds = s_times.dhuhr_sec - now;
        char d[32], td[16], tz[16];
        face_format_dur(st->seconds, d, sizeof d);
        face_format_hhmm12(s_times.dhuhr_sec, td, sizeof td);
        face_format_hhmm12(s_times.zawal_start_sec, tz, sizeof tz);
        snprintf(badge, badge_sz, "ZAWAL");
        snprintf(text, text_sz, "#%06X No prayer# #%06X for# #%06X %s#",
                 (unsigned)FACE_COLOR_WARN, (unsigned)FACE_COLOR_MUTED,
                 (unsigned)FACE_COLOR_PAPER, d);
        snprintf(sub, sub_sz, "Dhuhr %s \u2022 zawal guard from %s", td, tz);
        return;
    }

    /* 2. Iqamah pending: the window is open and congregation has not
     *    started. The badge carries IQAMAH, so the sentence drops the word
     *    (deviation 11): "<prayer> in <hh:mm:ss>". */
    uint32_t adhan[SVC_CONFIG_PRAYER_COUNT];
    uint32_t end[SVC_CONFIG_PRAYER_COUNT];
    face_adhan_and_end(adhan, end);
    uint32_t iq_left = 0;
    const int pend = face_pending_iqamah(now, adhan, end, &iq_left);
    if (pend >= 0) {
        st->mode = FACE_ST_IQAMAH;
        st->subject = (int8_t)pend;
        st->pending_p = (int8_t)pend;
        st->seconds = iq_left;
        char d[32], ts[16], tj[16];
        face_format_hms(iq_left, d, sizeof d);
        face_format_hhmm12(adhan[pend], ts, sizeof ts);
        face_format_hhmm12(s_times.jamat_sec[pend], tj, sizeof tj);
        snprintf(badge, badge_sz, "IQAMAH");
        snprintf(text, text_sz, "#%06X %s# #%06X in# #%06X %s#",
                 (unsigned)FACE_COLOR_GOLD, s_prayer_name[pend],
                 (unsigned)FACE_COLOR_MUTED, (unsigned)FACE_COLOR_PAPER, d);
        snprintf(sub, sub_sz, "Started %s \u2022 congregation %s", ts, tj);
        return;
    }

    /* 3. Window open with more than LEAD left: count up. The badge carries
     *    ELAPSED, so the sentence drops the word (deviation 11):
     *    "<prayer> • <dur>" / "<prayer> • just started". */
    if (seg->active >= 0 && (seg->end - now) > FACE_STATUS_LEAD_SEC) {
        st->mode = FACE_ST_ELAPSED;
        st->subject = seg->active;
        st->seconds = now - seg->start;
        char d[40];
        if (st->seconds < 60u) {
            snprintf(d, sizeof d, "just started");
        } else {
            face_format_dur(st->seconds, d, sizeof d);
        }
        snprintf(badge, badge_sz, "ELAPSED");
        snprintf(text, text_sz, "#%06X %s# #%06X \u2022# #%06X %s#",
                 (unsigned)FACE_COLOR_GOLD, s_prayer_name[seg->active],
                 (unsigned)FACE_COLOR_MUTED, (unsigned)FACE_COLOR_PAPER, d);
        snprintf(sub, sub_sz, "Ends %s (%s) \u2022 then %s %s", t_end,
                 seg->end_label, s_prayer_name[seg->next], t_next);
        return;
    }

    /* 4. Otherwise count down: a gap always, a window in its last LEAD
     *    seconds. The badge carries NEXT, so the sentence drops the word
     *    (deviation 11): "<prayer> in <hh:mm:ss>" and, in the last 60 s
     *    before the adhan ([adhan - 60 s, adhan)), "<prayer> Now" -- capital
     *    N, no "in". At the adhan itself the segment flips, so the window is
     *    seconds 1..60 inclusive. Display only: the scheduler fires on the
     *    same adhan field the card prints. */
    st->mode = FACE_ST_COUNTDOWN;
    st->subject = seg->next;
    st->seconds = (seg->next_at > now) ? (seg->next_at - now) : 0u;
    snprintf(badge, badge_sz, "NEXT");
    if (st->seconds <= 60u) {
        snprintf(text, text_sz, "#%06X %s# #%06X Now#",
                 (unsigned)FACE_COLOR_GOLD, s_prayer_name[seg->next],
                 (unsigned)FACE_COLOR_PAPER);
    } else {
        char ds[32];
        face_format_hms(st->seconds, ds, sizeof ds);
        snprintf(text, text_sz, "#%06X %s# #%06X in# #%06X %s#",
                 (unsigned)FACE_COLOR_GOLD, s_prayer_name[seg->next],
                 (unsigned)FACE_COLOR_MUTED, (unsigned)FACE_COLOR_PAPER, ds);
    }
    if (seg->active >= 0) {
        snprintf(sub, sub_sz, "%s at %s \u2022 %s until %s",
                 s_prayer_name[seg->next], t_next,
                 s_prayer_name[seg->active], seg->end_label);
    } else {
        snprintf(sub, sub_sz, "%s at %s \u2022 %s",
                 s_prayer_name[seg->next], t_next, seg->label);
    }
}

/* --- The solar arc strip: geometry, gradient, draw callback --------------- */

/* Defined after the caption helpers (it measures M8 strings and needs
 * face_arc_point()), called from face_arc_prepare() below. */
static void face_arc_zawal_label_plan(void);

/* Derive the arc span and anchors from the snapshot. Fajr at t=0, Isha at
 * t=1, apex at zawal_start_sec (deviation 5: the snapshot has no bare
 * transit). */
static void face_arc_prepare(void)
{
    s_arc_ok = s_times_ok && face_time_set(s_times.fajr_sec) &&
               face_time_set(s_times.sunrise_sec) &&
               face_time_set(s_times.sunset_sec) &&
               face_time_set(s_times.isha_sec) &&
               (s_times.isha_sec > s_times.fajr_sec);
    s_arc_zawal_ok = s_arc_ok && face_time_set(s_times.zawal_start_sec) &&
                     face_time_set(s_times.dhuhr_sec) &&
                     s_times.zawal_start_sec > s_times.fajr_sec &&
                     s_times.dhuhr_sec > s_times.zawal_start_sec &&
                     s_times.dhuhr_sec < s_times.isha_sec;
    if (!s_arc_ok) {
        s_arc_zawal_lbl = false;
        s_arc_zawal_hdr = false;
        return;
    }
    s_arc_fajr = s_times.fajr_sec;
    s_arc_isha = s_times.isha_sec;
    s_arc_sunrise = s_times.sunrise_sec;
    s_arc_sunset = s_times.sunset_sec;
    s_arc_dhuhr = s_times.dhuhr_sec;
    s_arc_zawal = s_times.zawal_start_sec;
    s_arc_apex = (face_time_set(s_times.zawal_start_sec) &&
                  s_times.zawal_start_sec > s_arc_fajr &&
                  s_times.zawal_start_sec < s_arc_isha)
                     ? s_times.zawal_start_sec
                     : (uint32_t)(s_arc_fajr + (s_arc_isha - s_arc_fajr) / 2u);
    face_arc_zawal_label_plan();
}

/* The spec's arcT(t) (tools/face1.html:947): clamp((t - fajr) / (isha -
 * fajr), 0, 1). */
static float face_arc_t(uint32_t sec)
{
    const float span = (float)(s_arc_isha - s_arc_fajr);
    float t = ((float)sec - (float)s_arc_fajr) / span;
    if (t < 0.0f) {
        t = 0.0f;
    }
    if (t > 1.0f) {
        t = 1.0f;
    }
    return t;
}

/* The spec's arcPoint(t) (tools/face1.html:948-953): x = 24 + 432 t; the
 * apex at zawal (clamped 0.05..0.95 of the span); a sine rise before it and a
 * cosine fall after it, 40 px above the baseline. */
static void face_arc_point(float t, lv_coord_t *x_out, lv_coord_t *y_out)
{
    float tz = (float)(s_arc_apex - s_arc_fajr) /
               (float)(s_arc_isha - s_arc_fajr);
    if (tz < 0.05f) {
        tz = 0.05f;
    }
    if (tz > 0.95f) {
        tz = 0.95f;
    }
    const float px = (float)FACE_ARC_X0 +
                     (float)(FACE_ARC_X1 - FACE_ARC_X0) * t;
    float py;
    if (t <= tz) {
        py = (float)FACE_ARC_BASE -
             (float)FACE_ARC_AMP * sinf(1.5707963f * (t / tz));
    } else {
        py = (float)FACE_ARC_BASE -
             (float)FACE_ARC_AMP *
                 cosf(1.5707963f * ((t - tz) / (1.0f - tz)));
    }
    *x_out = (lv_coord_t)(px + 0.5f);
    *y_out = (lv_coord_t)(py + 0.5f);
}

/* The zawal band's x span: from arc_x(zawal_start_sec) to arc_x(dhuhr_sec),
 * clamped to the 4 px minimum the band itself draws. Shared by the draw
 * callback and the label plan so the caption's centre is always the band's. */
static void face_arc_band_span(lv_coord_t *xa_out, lv_coord_t *w_out)
{
    lv_coord_t xa, ya, xb, yb;
    face_arc_point(face_arc_t(s_arc_zawal), &xa, &ya);
    face_arc_point(face_arc_t(s_arc_dhuhr), &xb, &yb);
    (void)ya;
    (void)yb;
    lv_coord_t w = xb - xa;
    if (w < 4) {
        w = 4;
    }
    if (xa_out != NULL) {
        *xa_out = xa;
    }
    if (w_out != NULL) {
        *w_out = w;
    }
}

/* The arc's linearGradient (#arcG, tools/face1.html:441-445): five stops
 * from pale twilight through dawn and gold to magenta and back to pale. */
static lv_color_t face_arc_grad(float t, lv_opa_t *opa_out)
{
    static const float    stop_t[5] = {0.0f, 0.18f, 0.50f, 0.82f, 1.0f};
    static const uint32_t stop_c[5] = {
        FACE_COLOR_TWILIGHT, FACE_COLOR_SUNSET_STOP, FACE_COLOR_GOLD,
        FACE_COLOR_MAGENTA,  FACE_COLOR_TWILIGHT,
    };
    static const uint8_t  stop_o[5] = {140u, 255u, 255u, 255u, 140u};

    unsigned i = 0;
    while (i < 3u && t > stop_t[i + 1u]) {
        i++;
    }
    const float k = (t - stop_t[i]) / (stop_t[i + 1u] - stop_t[i]);
    const uint32_t a = stop_c[i];
    const uint32_t b = stop_c[i + 1u];
    const float r = (float)((a >> 16) & 0xFFu) +
                    k * ((float)((b >> 16) & 0xFFu) -
                         (float)((a >> 16) & 0xFFu));
    const float g = (float)((a >> 8) & 0xFFu) +
                    k * ((float)((b >> 8) & 0xFFu) -
                         (float)((a >> 8) & 0xFFu));
    const float bl = (float)(a & 0xFFu) +
                     k * ((float)(b & 0xFFu) - (float)(a & 0xFFu));
    *opa_out = (lv_opa_t)((float)stop_o[i] +
                          k * ((float)stop_o[i + 1u] - (float)stop_o[i]) +
                          0.5f);
    return lv_color_make((uint8_t)(r + 0.5f), (uint8_t)(g + 0.5f),
                         (uint8_t)(bl + 0.5f));
}

static void face_arc_line(lv_draw_ctx_t *ctx, const lv_point_t *p1,
                          const lv_point_t *p2, lv_color_t color,
                          lv_coord_t width, lv_opa_t opa, lv_coord_t dash_w,
                          lv_coord_t dash_gap)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = color;
    d.width = width;
    d.opa = opa;
    d.dash_width = dash_w;
    d.dash_gap = dash_gap;
    d.round_start = 0;
    d.round_end = 0;
    lv_draw_line(ctx, &d, p1, p2);
}

/* A polyline between two arc parameters, in strip-local coordinates offset by
 * (ox, oy). `dash` 0 = solid, 3 = the SVG's "3 3". */
static void face_arc_polyline(lv_draw_ctx_t *ctx, lv_coord_t ox, lv_coord_t oy,
                              float t0, float t1, unsigned steps,
                              lv_color_t color, lv_coord_t width, lv_opa_t opa,
                              lv_coord_t dash)
{
    lv_coord_t x, y;
    face_arc_point(t0, &x, &y);
    lv_point_t prev;
    prev.x = ox + x;
    prev.y = oy + y;
    for (unsigned i = 1; i <= steps; i++) {
        const float t = t0 + (t1 - t0) * ((float)i / (float)steps);
        face_arc_point(t, &x, &y);
        lv_point_t cur;
        cur.x = ox + x;
        cur.y = oy + y;
        face_arc_line(ctx, &prev, &cur, color, width, opa, dash, dash);
        prev = cur;
    }
}

/* One caption drawn straight by the callback (no widget per caption: the
 * LVGL heap is 32 KB). `align` centres or left-aligns inside the box. */
static void face_arc_caption(lv_draw_ctx_t *ctx, lv_coord_t x1, lv_coord_t y1,
                             lv_coord_t x2, lv_coord_t y2, const char *txt,
                             lv_text_align_t align, uint32_t color)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = FACE_FONT_TINY;
    d.color = lv_color_hex(color);
    d.align = align;
    lv_area_t a;
    a.x1 = x1;
    a.y1 = y1;
    a.x2 = x2;
    a.y2 = y2;
    lv_draw_label(ctx, &d, &a, txt, NULL);
}

/* A caption's centre on the caption row: centred on `x`, clamped to the panel
 * with the measured width plus a 4 px margin (the spec clamps to [26, 454] on
 * a 6 px font), its measured width in *w_out. Panel coordinates -- the strip
 * spans the panel's width, so ox is 0 for every clamping caller. Both the draw
 * callback and the zawal label plan use this, so the boxes a plan avoids are
 * the ones painted. */
static lv_coord_t face_arc_caption_cx(lv_coord_t x, const char *txt,
                                      lv_coord_t *w_out)
{
    lv_point_t sz;
    lv_txt_get_size(&sz, txt, FACE_FONT_TINY, 0, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    if (w_out != NULL) {
        *w_out = sz.x;
    }
    lv_coord_t cx = x;
    if (cx < sz.x / 2 + 4) {
        cx = sz.x / 2 + 4;
    }
    if (cx > FACE_PANEL_W - sz.x / 2 - 4) {
        cx = FACE_PANEL_W - sz.x / 2 - 4;
    }
    return cx;
}

/* A tick caption centred on its tick, clamped inside the panel. The spec's
 * baseline is y=62: the M8 base_line is 2 from the bottom of its 10 px line
 * box, so the box top is 52 + 2 = 54. */
static void face_arc_tick_label(lv_draw_ctx_t *ctx, lv_coord_t ox,
                                lv_coord_t oy, lv_coord_t x, const char *txt,
                                uint32_t color)
{
    lv_coord_t w = 0;
    const lv_coord_t cx = face_arc_caption_cx(x, txt, &w) + ox;
    face_arc_caption(ctx, cx - w / 2 - 2, oy + FACE_ARC_BASE + 2,
                     cx + w / 2 + 2, oy + FACE_ARC_BASE + 12, txt,
                     LV_TEXT_ALIGN_CENTER, color);
}

/* The gap the under-arc zawal caption keeps from every other caption on its
 * row, and the margin it keeps from the panel edge. */
#define FACE_ARC_LABEL_GAP 4

/* Place the zawal caption under the band (deviation 4): its centre is the
 * band's centre, clamped inside the panel, and it must keep
 * FACE_ARC_LABEL_GAP px from the four tick captions and from the TWILIGHT
 * label. The blocker boxes are the same arithmetic the draw callback paints
 * (face_arc_caption_cx + the tick label's 2 px air), so a plan and a paint
 * cannot disagree.
 *
 * The TWILIGHT label is drawn at the sun's x + 9 (face_arc_draw) and the sun
 * is only below the horizon at or outside the sunrise / sunset tick, so its
 * two possible boxes are derived from those two ticks and NOT from `now`: the
 * plan stays stable for the whole snapshot instead of shifting when twilight
 * begins. That over-blocks up to 56 px beside a tick -- the safe direction.
 *
 * Free intervals are the complement of the expanded blocker boxes on the
 * caption row; the label goes in the interval nearest the band centre that can
 * hold it. If none can, the header caption carries the time instead
 * (s_arc_zawal_hdr) and the under-arc caption is skipped. Runs once per
 * snapshot from face_arc_prepare(); logged once. */
static void face_arc_zawal_label_plan(void)
{
    s_arc_zawal_lbl = false;
    s_arc_zawal_hdr = false;
    if (!s_arc_zawal_ok) {
        return;
    }
    face_format_hhmm12(s_arc_zawal, s_arc_zawal_txt, sizeof s_arc_zawal_txt);

    lv_coord_t xa = 0;
    lv_coord_t bw = 0;
    face_arc_band_span(&xa, &bw);
    const lv_coord_t cx0 = xa + bw / 2;
    lv_coord_t tw = 0;
    (void)face_arc_caption_cx(cx0, s_arc_zawal_txt, &tw);

    const struct {
        uint32_t    at;
        const char *label;
    } ticks[4] = {
        {s_arc_fajr,    "FAJR"},
        {s_arc_sunrise, "SUNRISE"},
        {s_arc_sunset,  "SUNSET"},
        {s_arc_isha,    "ISHA"},
    };
    lv_coord_t b1[6];
    lv_coord_t b2[6];
    unsigned nb = 0;
    for (unsigned i = 0; i < 4u; i++) {
        lv_coord_t x, y, w = 0;
        face_arc_point(face_arc_t(ticks[i].at), &x, &y);
        (void)y;
        const lv_coord_t cx = face_arc_caption_cx(x, ticks[i].label, &w);
        b1[nb] = cx - w / 2 - 2;
        b2[nb] = cx + w / 2 + 2;
        nb++;
    }
    /* TWILIGHT: box [tx, tx + 56] at the sun, tx clamped 10..410. */
    const uint32_t twi_at[2] = {s_arc_sunrise, s_arc_sunset};
    for (unsigned i = 0; i < 2u; i++) {
        lv_coord_t x, y;
        face_arc_point(face_arc_t(twi_at[i]), &x, &y);
        (void)y;
        lv_coord_t tx = x + 9;
        if (tx < 10) {
            tx = 10;
        }
        if (tx > 410) {
            tx = 410;
        }
        b1[nb] = tx;
        b2[nb] = tx + 56;
        nb++;
    }

    /* Expand by the gap and sort by left edge (insertion; nb <= 6). */
    for (unsigned i = 0; i < nb; i++) {
        b1[i] -= FACE_ARC_LABEL_GAP;
        b2[i] += FACE_ARC_LABEL_GAP;
        unsigned j = i;
        while (j > 0u && b1[j - 1u] > b1[j]) {
            const lv_coord_t s1 = b1[j - 1u];
            const lv_coord_t s2 = b2[j - 1u];
            b1[j - 1u] = b1[j];
            b2[j - 1u] = b2[j];
            b1[j] = s1;
            b2[j] = s2;
            j--;
        }
    }

    /* The label's own box is [cx - half, cx + half] (2 px of air, as the tick
     * label); walk the free intervals and take the one nearest the band. */
    const lv_coord_t half = tw / 2 + 2;
    lv_coord_t cursor = FACE_ARC_LABEL_GAP;
    bool fit = false;
    lv_coord_t best = 0;
    lv_coord_t best_d = LV_COORD_MAX;
    for (unsigned i = 0; i <= nb; i++) {
        const lv_coord_t iv1 = cursor;
        const lv_coord_t iv2 = (i < nb)
                                   ? (b1[i] - 1)
                                   : (FACE_PANEL_W - 1 - FACE_ARC_LABEL_GAP);
        if (iv2 - iv1 + 1 >= 2 * half) {
            lv_coord_t cx = cx0;
            if (cx < iv1 + half) {
                cx = iv1 + half;
            }
            if (cx > iv2 - half) {
                cx = iv2 - half;
            }
            const lv_coord_t d = (cx >= cx0) ? (cx - cx0) : (cx0 - cx);
            if (d < best_d) {
                best_d = d;
                best = cx;
                fit = true;
            }
        }
        if (i < nb && b2[i] + 1 > cursor) {
            cursor = b2[i] + 1;
        }
    }

    if (fit) {
        s_arc_zawal_lbl = true;
        s_arc_zawal_x = best;
        ESP_LOGI(TAG, "arc zawal label: \"%s\" centred x=%d (box %d..%d), "
                      "band x=%d..%d (w=%d), %d px off the band centre to "
                      "clear the tick captions", s_arc_zawal_txt,
                 (int)s_arc_zawal_x, (int)(s_arc_zawal_x - half),
                 (int)(s_arc_zawal_x + half), (int)xa, (int)(xa + bw - 1),
                 (int)bw, (int)best_d);
    } else {
        s_arc_zawal_hdr = true;
        ESP_LOGW(TAG, "arc zawal label: \"%s\" needs %d px on the caption row "
                      "and no free gap fits (band x=%d..%d): the header "
                      "caption carries the time instead", s_arc_zawal_txt,
                 (int)(2 * half), (int)xa, (int)(xa + bw - 1));
    }
}

/* A filled circle with an optional border (the sun glow, the sun dot, the
 * tick dots). */
static void face_arc_disc(lv_draw_ctx_t *ctx, lv_coord_t cx, lv_coord_t cy,
                          lv_coord_t r, lv_color_t bg, lv_opa_t opa,
                          lv_color_t border, lv_coord_t border_w)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_color = bg;
    d.bg_opa = opa;
    d.border_color = border;
    d.border_width = border_w;
    d.border_opa = (border_w > 0) ? LV_OPA_COVER : LV_OPA_TRANSP;
    lv_area_t a;
    a.x1 = cx - r;
    a.y1 = cy - r;
    a.x2 = cx + r;
    a.y2 = cy + r;
    lv_draw_rect(ctx, &d, &a);
}

/* Whether `now` is on the visible part of the arc: [Fajr, Isha]. */
static bool face_sun_visible(uint32_t now)
{
    return s_arc_ok && now >= s_arc_fajr && now <= s_arc_isha;
}

/* The arc strip's LV_EVENT_DRAW_MAIN: everything the spec draws inside the
 * 480x66 SVG (tools/face1.html:439-464), in paint order. */
static void face_arc_draw(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_obj_t *obj = lv_event_get_target(e);
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);
    const lv_coord_t ox = coords.x1;
    const lv_coord_t oy = coords.y1;

    /* The horizon line: x 12..468 at y=52, 1 px #26355A. */
    {
        lv_point_t a, b;
        a.x = ox + 12;
        a.y = oy + FACE_ARC_BASE;
        b.x = ox + FACE_PANEL_W - 12;
        b.y = oy + FACE_ARC_BASE;
        face_arc_line(ctx, &a, &b, lv_color_hex(FACE_COLOR_LINE), 1,
                      LV_OPA_COVER, 0, 0);
    }

    if (!s_arc_ok) {
        face_arc_caption(ctx, ox + 20, oy + 30, ox + FACE_PANEL_W - 20,
                         oy + 40, "NIGHT \u2022 SUN BELOW HORIZON",
                         LV_TEXT_ALIGN_CENTER, FACE_COLOR_SLATE);
        return;
    }

    /* Zawal guard band (#zawalBand): y 9..52, magenta, behind the arc. The
     * SVG's diagonal hatch is not expressible here: a translucent tint with a
     * 1 px magenta outline (deviation 4). */
    if (s_arc_zawal_ok) {
        lv_coord_t xa = 0;
        lv_coord_t w = 0;
        face_arc_band_span(&xa, &w);
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius = 2;
        d.bg_color = lv_color_hex(FACE_COLOR_MAGENTA);
        d.bg_opa = 40;
        d.border_color = lv_color_hex(FACE_COLOR_MAGENTA);
        d.border_width = 1;
        d.border_opa = 110;
        lv_area_t a;
        a.x1 = ox + xa;
        a.y1 = oy + FACE_ARC_BAND_Y;
        a.x2 = ox + xa + w - 1;
        a.y2 = oy + FACE_ARC_BAND_Y + FACE_ARC_BAND_H - 1;
        lv_draw_rect(ctx, &d, &a);
    }

    /* #arcBase: the full Fajr -> Isha arc, 2 px, the five-stop gradient. */
    {
        lv_coord_t x, y;
        face_arc_point(0.0f, &x, &y);
        lv_point_t prev;
        prev.x = ox + x;
        prev.y = oy + y;
        for (unsigned i = 1; i <= FACE_ARC_STEPS; i++) {
            const float t = (float)i / (float)FACE_ARC_STEPS;
            face_arc_point(t, &x, &y);
            lv_point_t cur;
            cur.x = ox + x;
            cur.y = oy + y;
            lv_opa_t opa;
            const lv_color_t col =
                face_arc_grad(t - 0.5f / (float)FACE_ARC_STEPS, &opa);
            face_arc_line(ctx, &prev, &cur, col, 2, opa, 0, 0);
            prev = cur;
        }
    }

    /* #arcTwiL / #arcTwiR: Fajr -> sunrise and sunset -> Isha, pale, 2 px,
     * "3 3" dashes at .7 opacity. */
    face_arc_polyline(ctx, ox, oy, 0.0f, face_arc_t(s_arc_sunrise), 16,
                      lv_color_hex(FACE_COLOR_TWILIGHT), 2, 178, 3);
    face_arc_polyline(ctx, ox, oy, face_arc_t(s_arc_sunset), 1.0f, 16,
                      lv_color_hex(FACE_COLOR_TWILIGHT), 2, 178, 3);

    /* #arcDone: the part of the arc the sun has passed, white at .45. */
    const bool vis = face_sun_visible(s_now_tod);
    if (vis) {
        face_arc_polyline(ctx, ox, oy, 0.0f, face_arc_t(s_now_tod), 20,
                          lv_color_hex(FACE_COLOR_PAPER), 2, 115, 0);
    }

    /* The four ticks: drop line, dot, caption. */
    {
        const struct {
            uint32_t    at;
            const char *label;
            uint32_t    color;
        } ticks[4] = {
            {s_arc_fajr,    "FAJR",    FACE_COLOR_TWILIGHT},
            {s_arc_sunrise, "SUNRISE", FACE_COLOR_SUNSET_STOP},
            {s_arc_sunset,  "SUNSET",  FACE_COLOR_MAGENTA},
            {s_arc_isha,    "ISHA",    FACE_COLOR_TWILIGHT},
        };
        for (unsigned i = 0; i < 4u; i++) {
            lv_coord_t x, y;
            face_arc_point(face_arc_t(ticks[i].at), &x, &y);
            lv_point_t a, b;
            a.x = ox + x;
            a.y = oy + y + 4;
            b.x = ox + x;
            b.y = oy + FACE_ARC_BASE;
            face_arc_line(ctx, &a, &b, lv_color_hex(FACE_COLOR_LINE2), 1,
                          LV_OPA_COVER, 2, 2);
            face_arc_disc(ctx, ox + x, oy + y, 2, lv_color_hex(FACE_COLOR_BG),
                          LV_OPA_COVER, lv_color_hex(ticks[i].color), 1);
            face_arc_tick_label(ctx, ox, oy, x, ticks[i].label,
                                ticks[i].color);
        }
    }

    /* The band's opening time under the band, on the tick-caption row
     * (deviation 4): magenta, the band's own colour, box and centre decided
     * per snapshot by face_arc_zawal_label_plan(). The row is local y 54..64
     * (abs 76..86): 3 px below the band's bottom (local 51) and 2 px above
     * the clock row (abs 88). Painted only when the plan found a free gap. */
    if (s_arc_zawal_lbl) {
        lv_coord_t zw = 0;
        const lv_coord_t zx = face_arc_caption_cx(s_arc_zawal_x,
                                                  s_arc_zawal_txt, &zw);
        face_arc_caption(ctx, ox + zx - zw / 2 - 2, oy + FACE_ARC_BASE + 2,
                         ox + zx + zw / 2 + 2, oy + FACE_ARC_BASE + 12,
                         s_arc_zawal_txt, LV_TEXT_ALIGN_CENTER,
                         FACE_COLOR_MAGENTA);
    }

    /* #zawalLab: the permanent caption at the top centre, #FF8FC0. When the
     * band's time could not sit under the arc (deviation 4 fallback) it is
     * appended here instead. */
    if (s_arc_zawal_hdr) {
        char z[40];
        snprintf(z, sizeof z, "ZAWAL %s \u2022 NO PRAYER", s_arc_zawal_txt);
        face_arc_caption(ctx, ox, oy, ox + FACE_PANEL_W - 1, oy + 11, z,
                         LV_TEXT_ALIGN_CENTER, FACE_COLOR_WARN);
    } else {
        face_arc_caption(ctx, ox, oy, ox + FACE_PANEL_W - 1, oy + 11,
                         "ZAWAL \u2022 NO PRAYER", LV_TEXT_ALIGN_CENTER,
                         FACE_COLOR_WARN);
    }

    if (vis) {
        lv_coord_t sx, sy;
        face_arc_point(face_arc_t(s_now_tod), &sx, &sy);
        const bool below = (s_now_tod < s_arc_sunrise) ||
                           (s_now_tod > s_arc_sunset);
        /* #sunGlow (r=14, pale in twilight, warm in daylight) and #sunDot
         * (r=5, white in twilight, #FFF3D0 in daylight). */
        face_arc_disc(ctx, ox + sx, oy + sy, 14,
                      lv_color_hex(below ? FACE_COLOR_TWILIGHT
                                         : FACE_COLOR_GOLD),
                      (lv_opa_t)(below ? 48 : 96), lv_color_hex(FACE_COLOR_BG),
                      0);
        face_arc_disc(ctx, ox + sx, oy + sy, 5,
                      lv_color_hex(below ? 0xFFFFFFu : FACE_COLOR_SUN_WARM),
                      LV_OPA_COVER,
                      lv_color_hex(below ? FACE_COLOR_TWILIGHT
                                         : FACE_COLOR_GOLD), 2);
        if (below) {
            /* #twiLab: "TWILIGHT" beside the sun, clamped like the spec
             * (x 10..410, y 11..50). */
            lv_coord_t tx = sx + 9;
            lv_coord_t ty = sy - 8;
            if (tx < 10) {
                tx = 10;
            }
            if (tx > 410) {
                tx = 410;
            }
            if (ty < 11) {
                ty = 11;
            }
            if (ty > 50) {
                ty = 50;
            }
            face_arc_caption(ctx, ox + tx, oy + ty, ox + tx + 56,
                             oy + ty + 10, "TWILIGHT", LV_TEXT_ALIGN_LEFT,
                             FACE_COLOR_TWILIGHT);
        }
    } else {
        /* #nightLab: centred at x=240, y=34 (the box 30..40 for M8). */
        face_arc_caption(ctx, ox + 20, oy + 30, ox + FACE_PANEL_W - 20,
                         oy + 40, "NIGHT \u2022 SUN BELOW HORIZON",
                         LV_TEXT_ALIGN_CENTER, FACE_COLOR_SLATE);
    }
}

/* --- The moon block ------------------------------------------------------- */

/* The moon disc's LV_EVENT_DRAW_MAIN (tools/face1.html:478-484), the same
 * custom-draw pattern as the sun arc: one object, no canvas, no mask.
 *
 * Paint order: the SVG's dark disc (#16203A, 1 px #2C3C60 rim), then the lit
 * region #E8F0FF row by row.
 *
 * TERMINATOR MATH. The spec's moonPath(k, wax) is two elliptical arcs: the
 * outer limb on the lit side (radius r) and the terminator, a half-ellipse of
 * vertical radius r and horizontal semi-axis a = |2k - 1| * r, whose sweep
 * flag flips at k = 0.5. |2k - 1| is |cos(theta)|: theta = 2 pi age / syn is
 * the phase angle and k = (1 - cos theta) / 2. In closed form, for scanline
 * dy (u = dy / r):
 *
 *   limb(dy)     = r * sqrt(1 - u^2)              the lit side's outer edge
 *   xoff(dy)     = sgn * a * sqrt(1 - u^2)        the terminator, from cx
 *   sgn          = +1 while k <= 0.5 (the ellipse bulges TOWARDS the lit side,
 *                  so the lit region is the thin crescent between the two)
 *                  -1 while k > 0.5  (it bulges AWAY: gibbous, lit region is
 *                  the limb plus that bulge)
 *   k = 0.5 -> a = 0 -> xoff = 0: the straight diameter (first/last quarter)
 *   k = 1   -> a = r, sgn = -1 -> xoff = -limb: the full row, a full disc
 *
 * SIDE RULE: waxing (age < syn / 2) is lit on the RIGHT, waning on the LEFT;
 * the waning disc is the waxing one mirrored about the vertical axis.
 *
 *   waxing   lit span = [cx + xoff(dy) , cx + limb(dy)]
 *   waning   lit span = [cx - limb(dy) , cx - xoff(dy)]
 *
 * A whole lit circle with a background-coloured ellipse punched out of it --
 * the obvious reading of "filled disc + terminator ellipse" -- is NOT this
 * shape: it leaves a lit sliver on BOTH limbs at every phase. Drawing the lit
 * span per row is exact for crescent, quarter, gibbous and full, costs
 * 2 * FACE_MOON_R + 1 = 43 one-pixel lv_draw_rect calls on the stack and
 * allocates nothing. It runs only when the object is invalidated, and
 * face_moon_update() invalidates it only when the local date moves. */
static void face_moon_draw(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_obj_t *obj = lv_event_get_target(e);
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);
    const lv_coord_t cx = coords.x1 + FACE_MOON_C;
    const lv_coord_t cy = coords.y1 + FACE_MOON_C;

    /* The disc: dark fill with the 1 px rim (reuses the arc's disc helper). */
    face_arc_disc(ctx, cx, cy, FACE_MOON_R,
                  lv_color_hex(FACE_COLOR_MOON_DARK), LV_OPA_COVER,
                  lv_color_hex(FACE_COLOR_MOON_EDGE), 1);

    if (!s_moon_valid) {
        return;  /* before the first date: the dark disc alone, no lit part */
    }

    const double r = (double)FACE_MOON_R;
    const double a = fabs(2.0 * (double)s_moon_k - 1.0) * r;
    const double sgn = (s_moon_k > 0.5f) ? -1.0 : 1.0;

    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = 0;
    d.bg_color = lv_color_hex(FACE_COLOR_MOON_LIT);
    d.bg_opa = LV_OPA_COVER;
    d.border_width = 0;

    for (lv_coord_t dy = -FACE_MOON_R; dy <= FACE_MOON_R; dy++) {
        const double u = (double)dy / r;
        const double f = sqrt(1.0 - u * u);   /* both axes share this factor */
        const lv_coord_t limb = (lv_coord_t)floor(r * f);
        const lv_coord_t off = (lv_coord_t)lround(sgn * a * f);
        lv_coord_t x1, x2;
        if (s_moon_wax) {
            x1 = cx + off;
            x2 = cx + limb;
        } else {
            x1 = cx - limb;
            x2 = cx - off;
        }
        if (x1 < cx - FACE_MOON_R) {
            x1 = cx - FACE_MOON_R;
        }
        if (x2 > cx + FACE_MOON_R) {
            x2 = cx + FACE_MOON_R;
        }
        if (x2 <= x1) {
            continue;  /* new moon (and the clamped rim): nothing to light */
        }
        lv_area_t row;
        row.x1 = x1;
        row.y1 = cy + dy;
        row.x2 = x2;
        row.y2 = cy + dy;
        lv_draw_rect(ctx, &d, &row);
    }
}

/* The spec's moonInfo(iso) (tools/face1.html:938-942): synodic age from a
 * Julian day number, illuminated fraction k = (1 - cos(2 pi age / syn)) / 2,
 * waxing while age < syn / 2, eight phase names, "Day <n> of 29". The spec's
 * julian() is the JD at 0h UT; the integer JDN here is the JD at noon UT --
 * half a day of phase, invisible on a percentage and a day counter. Static
 * (not a service): this is a dial, not an astronomy claim; the Hijri date
 * still comes from the snapshot. Recomputed only when the local date moves. */
static void face_moon_update(int year, int month, int day)
{
    if (year < 1900 || year > 2200 || month < 1 || month > 12 ||
        day < 1 || day > 31) {
        return;
    }
    const uint32_t ymd = (uint32_t)year * 10000u + (uint32_t)month * 100u +
                         (uint32_t)day;
    if (ymd == s_moon_ymd) {
        return;
    }
    s_moon_ymd = ymd;

    static const char *const names[8] = {
        "NEW MOON", "WAXING CRESCENT", "FIRST QUARTER", "WAXING GIBBOUS",
        "FULL MOON", "WANING GIBBOUS", "LAST QUARTER", "WANING CRESCENT",
    };
    const int a = (14 - month) / 12;
    const int yy = year + 4800 - a;
    const int mm = month + 12 * a - 3;
    const long jdn = (long)day + (153L * (long)mm + 2L) / 5L + 365L * (long)yy +
                     (long)yy / 4L - (long)yy / 100L + (long)yy / 400L -
                     32045L;
    const double syn = 29.530588853;
    double age = fmod((double)jdn - 2451550.1, syn);
    if (age < 0.0) {
        age += syn;
    }
    const double k = (1.0 - cos(2.0 * 3.14159265358979 * age / syn)) / 2.0;
    const int pct = (int)(k * 100.0 + 0.5);
    const unsigned idx = (unsigned)((age / syn) * 8.0 + 0.5) % 8u;
    const int mday = (int)age + 1;

    /* The disc's shape, for face_moon_draw(): the illuminated fraction and the
     * spec's side rule (waxing = lit on the right, age < syn / 2). */
    s_moon_k = (float)k;
    s_moon_wax = (age < syn / 2.0);
    s_moon_valid = true;

    char buf[FACE_MOON_PCT_MAX];
    snprintf(buf, sizeof buf, "Moon: #%06X %d%%#",
             (unsigned)FACE_COLOR_GOLD, pct);
    face_set_text(s_moon_l1, s_moon_l1_text, sizeof s_moon_l1_text, buf);
    face_set_text(s_moon_l2, s_moon_l2_text, sizeof s_moon_l2_text,
                  names[idx]);
    snprintf(buf, sizeof buf, "Day %d of 29", mday);
    face_set_text(s_moon_l3, s_moon_l3_text, sizeof s_moon_l3_text, buf);
    /* No widget state to set: the disc is drawn by its own callback, so one
     * invalidation repaints it with the new k / wax. */
    if (s_moon_dial != NULL) {
        lv_obj_invalidate(s_moon_dial);
    }
}

/* --- The clock block ------------------------------------------------------ */

/* Measure the clock's three fixed slots, once, before the labels exist: the
 * widest string each column can hold at its own font, over the WHOLE range the
 * formatter can produce -- every hour 1..12 with every minute 00..59 for
 * HH:MM (720 strings; no assumption about which digit is widest), every second
 * 00..59 (60) and both meridiems. No slot is ever narrower than the
 * placeholder the label starts on. The narrowest of each is kept only for the
 * init log, where it shows how far the text travels inside its slot.
 * Measured with lv_txt_get_size() -- the call lv_label_refr_text() makes, with
 * the same flags (none: the clock labels carry no recolor markup). */
static void face_clock_measure(void)
{
    lv_point_t p;

    lv_coord_t hm_max = 0;
    lv_coord_t hm_min = LV_COORD_MAX;
    for (unsigned h = 1; h <= 12; h++) {
        for (unsigned m = 0; m < 60; m++) {
            char s[8];
            snprintf(s, sizeof s, "%u:%02u", h, m);
            lv_txt_get_size(&p, s, FACE_FONT_CLOCK, 0, 0, LV_COORD_MAX,
                            LV_TEXT_FLAG_NONE);
            if (p.x > hm_max) {
                hm_max = p.x;
            }
            if (p.x < hm_min) {
                hm_min = p.x;
            }
        }
    }
    lv_txt_get_size(&p, FACE_TIME_PLACEHOLDER, FACE_FONT_CLOCK, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (p.x > hm_max) {
        hm_max = p.x;
    }
    s_clock_hm_min = hm_min;
    s_clock_hm_slot = hm_max;

    lv_coord_t ss_max = 0;
    lv_coord_t ss_min = LV_COORD_MAX;
    for (unsigned sec = 0; sec < 60; sec++) {
        char s[4];
        snprintf(s, sizeof s, "%02u", sec);
        lv_txt_get_size(&p, s, FACE_FONT_SEC, 0, 0, LV_COORD_MAX,
                        LV_TEXT_FLAG_NONE);
        if (p.x > ss_max) {
            ss_max = p.x;
        }
        if (p.x < ss_min) {
            ss_min = p.x;
        }
    }
    s_clock_ss_min = ss_min;
    s_clock_ss_slot = ss_max;

    lv_txt_get_size(&p, "AM", FACE_FONT_BODY, 0, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    s_clock_ap_slot = p.x;
    lv_txt_get_size(&p, "PM", FACE_FONT_BODY, 0, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    if (p.x > s_clock_ap_slot) {
        s_clock_ap_slot = p.x;
    }
}

/* Place the three clock labels, ONCE, at init: HH:MM at the row's left edge,
 * the seconds after the HH:MM SLOT plus .p-clock's 5 px gap, the meridiem
 * after the seconds SLOT plus .p-clock's 6 px gap, each on the HH:MM baseline
 * (FACE_CLOCK_*_DY, from the font tables).
 *
 * Each label is given its slot as its WIDTH (a style: lv_obj_refr_size() takes
 * the style width whenever it is not LV_SIZE_CONTENT, lv_obj_pos.c:99-100) and
 * its own line height as its HEIGHT, with LV_LABEL_LONG_CLIP and text_align
 * LEFT. CLIP is what keeps the text on one line: it sets the label's `expand`
 * flag (lv_label.c:205-206), so the string is measured unwrapped instead of
 * being wrapped at the slot width; it does NOT widen the object -- the box is
 * the slot, and the object's own draw clip is its coords (lv_refr.c:140-145),
 * so a glyph past the slot's right edge is simply not painted. The text starts
 * at the slot's left edge whatever its width (align LEFT). Both dimensions are
 * explicit for a second reason: lv_obj_refresh_self_size() returns early only
 * when width AND height are set (lv_obj_pos.c:621-623), so a SIZE_CONTENT
 * height would mark the screen dirty for re-layout on every text change --
 * once a second, forever, for a clock whose geometry never moves.
 *
 * Nothing re-measures or re-aligns after this: the 5 Hz clock poll writes text
 * only (face_set_text()). */
static void face_clock_layout(void)
{
    const lv_coord_t hm_x = FACE_CLOCK_X;
    const lv_coord_t ss_x = hm_x + s_clock_hm_slot + FACE_CLOCK_SS_GAP;
    const lv_coord_t ap_x = ss_x + s_clock_ss_slot + FACE_CLOCK_AP_GAP;

    lv_obj_set_style_text_align(s_clock_hm, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_obj_set_size(s_clock_hm, s_clock_hm_slot, FACE_FONT_CLOCK->line_height);
    lv_label_set_long_mode(s_clock_hm, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_clock_hm, LV_ALIGN_TOP_LEFT, hm_x, FACE_CLOCK_HM_Y);

    lv_obj_set_style_text_align(s_clock_ss, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_obj_set_size(s_clock_ss, s_clock_ss_slot, FACE_FONT_SEC->line_height);
    lv_label_set_long_mode(s_clock_ss, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_clock_ss, LV_ALIGN_TOP_LEFT, ss_x,
                 FACE_CLOCK_HM_Y + FACE_CLOCK_SS_DY);

    lv_obj_set_style_text_align(s_clock_ap, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_obj_set_size(s_clock_ap, s_clock_ap_slot, FACE_FONT_BODY->line_height);
    lv_label_set_long_mode(s_clock_ap, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_clock_ap, LV_ALIGN_TOP_LEFT, ap_x,
                 FACE_CLOCK_HM_Y + FACE_CLOCK_AP_DY);

    s_clock_end_x = ap_x + s_clock_ap_slot;
    ESP_LOGI(TAG, "clock plan: slots HH:MM %d (narrowest %d, travel %d), "
                  "SS %d (narrowest %d), AP %d -> x %d..%d, %d px clear of the "
                  "moon block at x=%d",
             (int)s_clock_hm_slot, (int)s_clock_hm_min,
             (int)(s_clock_hm_slot - s_clock_hm_min), (int)s_clock_ss_slot,
             (int)s_clock_ss_min, (int)s_clock_ap_slot, (int)hm_x,
             (int)s_clock_end_x, (int)(FACE_MOON_X - s_clock_end_x),
             (int)FACE_MOON_X);
    if (s_clock_end_x > FACE_MOON_X - 6) {
        ESP_LOGW(TAG, "clock slots end at x=%d, the moon block starts at %d: "
                      "the meridiem slot would touch the moon block",
                 (int)s_clock_end_x, (int)FACE_MOON_X);
    }
}

/* The clock's own formatting (tools/face1.html:899-901): 12-hour hour
 * without a leading zero, %02u minutes, %02u seconds, AM/PM. strftime is
 * used -- not a printf of the struct tm fields -- because the C library's
 * own formatter is the one that knows the ranges (%I is the 12-hour hour,
 * %p the locale's AM/PM) and it keeps -Wformat-truncation quiet. */
static bool face_clock_format(const struct tm *local, char *hm, size_t hm_sz,
                              char *ss, size_t ss_sz, char *ap, size_t ap_sz)
{
    if (strftime(hm, hm_sz, "%I:%M", local) == 0 ||
        strftime(ss, ss_sz, "%S", local) == 0 ||
        strftime(ap, ap_sz, "%p", local) == 0) {
        return false;
    }
    if (hm[0] == '0') {          /* "%I" zero-pads; the spec does not */
        memmove(hm, hm + 1, strlen(hm));
    }
    return true;
}

/* --- Applying the derived state to the widgets ---------------------------- */

/* The status pill's state colours (.p-status.elapsed / .countdown / .zawal /
 * .iqamah and the badge's), from the spec's rgba() values blended over the
 * navy (see the FACE_COLOR_PILL_* table). Restyled only when the state moved. */
static void face_apply_pill(face_status_mode_t mode)
{
    if (s_pill_mode_set && mode == s_pill_mode) {
        return;
    }
    s_pill_mode = mode;
    s_pill_mode_set = true;

    uint32_t bg = FACE_COLOR_PILL_BG;
    uint32_t edge = FACE_COLOR_LINE;
    uint32_t bbg = FACE_COLOR_BADGE_BG;
    uint32_t bfg = FACE_COLOR_MUTED;
    switch (mode) {
    case FACE_ST_ELAPSED:
        bg = FACE_COLOR_PILL_ELAPSED_BG;
        edge = FACE_COLOR_PILL_ELAPSED_EDGE;
        bbg = FACE_COLOR_BADGE_ELAPSED_BG;
        bfg = FACE_COLOR_GREEN;
        break;
    case FACE_ST_COUNTDOWN:
        bg = FACE_COLOR_PILL_COUNT_BG;
        edge = FACE_COLOR_PILL_COUNT_EDGE;
        bbg = FACE_COLOR_BADGE_COUNT_BG;
        bfg = FACE_COLOR_GOLD;
        break;
    case FACE_ST_ZAWAL:
        bg = FACE_COLOR_PILL_ZAWAL_BG;
        edge = FACE_COLOR_PILL_ZAWAL_EDGE;
        bbg = FACE_COLOR_BADGE_ZAWAL_BG;
        bfg = FACE_COLOR_WARN;
        break;
    case FACE_ST_IQAMAH:
        bg = FACE_COLOR_PILL_IQAMAH_BG;
        edge = FACE_COLOR_PILL_IQAMAH_EDGE;
        bbg = FACE_COLOR_BADGE_IQAMAH_BG;
        bfg = FACE_COLOR_CYAN;
        break;
    default:
        break;
    }
    lv_obj_set_style_bg_color(s_pill, lv_color_hex(bg), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_pill, lv_color_hex(edge), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_badge, lv_color_hex(bbg), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_badge, lv_color_hex(bfg), LV_PART_MAIN);
}

/* The Zawal pill sits after the header's left group (.p-head gap 7), which is
 * the brand and -- when a location is configured -- the place name. Clamped so
 * its right edge never crosses the slot's end (7 px before the measured
 * sunrise label): a long place name cannot push the pill over the sun times. */
static void face_header_pill_place(void)
{
    if (s_zawal_pill == NULL) {
        return;
    }
    const lv_coord_t place_x = FACE_PAD_X + s_brand_w + FACE_HEAD_GAP;
    lv_coord_t x = place_x;
    if (s_place_shown && s_place_w > 0) {
        x += s_place_w + FACE_HEAD_GAP;
    }
    const lv_coord_t limit = place_x + s_place_slot_w;
    if (x + s_zawal_w > limit) {
        x = limit - s_zawal_w;
    }
    if (x < place_x) {
        x = place_x;
    }
    lv_obj_align(s_zawal_pill, LV_ALIGN_TOP_LEFT, x, 5);
}

/* Show or hide the header's Zawal pill (.p-zawal, shown only while the
 * zawal guard is open). */
static void face_apply_zawal_pill(bool show)
{
    if (s_zawal_pill == NULL || show == s_zawal_shown) {
        return;
    }
    s_zawal_shown = show;
    if (show) {
        face_header_pill_place();
        lv_obj_clear_flag(s_zawal_pill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_zawal_pill, LV_OBJ_FLAG_HIDDEN);
    }
}

/* The five cards, from the derived status (tools/face1.html:1308-1324):
 *   active  the running prayer (gold -> amber gradient, dark text)
 *   next    the segment's next prayer (gold edge, gold name)
 *   past    the window has ended (dimmed)
 *   iqsoon  a pending jamat's card (cyan edge)
 * In the start-only deck the secondary label carries the state word
 * (now / next / done / later). Restyled only when a card's bits moved. */
static void face_apply_cards(const face_status_t *st)
{
    uint32_t adhan[SVC_CONFIG_PRAYER_COUNT];
    uint32_t end[SVC_CONFIG_PRAYER_COUNT];
    face_adhan_and_end(adhan, end);
    const bool zawal = (st->mode == FACE_ST_ZAWAL);
    const bool none = (st->mode == FACE_ST_NONE);
    const bool iqamah = (s_layout_mode == UI_FACE_IQAMAH);

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        const bool active = !none && !zawal && (st->seg_active == (int)i);
        const bool nextp  = !none && !zawal && (st->seg_next == (int)i) &&
                            !active;
        const bool past   = !none && s_now_ok && s_times_ok &&
                            (s_now_tod >= end[i]);
        const bool iqsoon = (st->mode == FACE_ST_IQAMAH) &&
                            (st->pending_p == (int)i);

        uint8_t bits = 0;
        if (active) {
            bits |= FACE_CARD_BIT_ACTIVE;
        }
        if (nextp) {
            bits |= FACE_CARD_BIT_NEXT;
        }
        if (past && !active) {
            bits |= FACE_CARD_BIT_PAST;
        }
        if (iqamah) {
            bits |= FACE_CARD_BIT_IQAMAH;
        }
        if (iqsoon) {
            bits |= FACE_CARD_BIT_IQSOON;
        }
        if (iqamah && s_jamat_ok[i]) {
            bits |= FACE_CARD_BIT_JAMAT;
        }
        if (s_card_state_set && s_card_state[i] == bits) {
            continue;
        }
        s_card_state[i] = bits;

        uint32_t bg = FACE_COLOR_CARD_BG;
        uint32_t grad = FACE_COLOR_CARD_BG;
        uint32_t edge = FACE_COLOR_LINE;
        uint32_t name_col = FACE_COLOR_MUTED;
        uint32_t prim_col = FACE_COLOR_PAPER;
        uint32_t sec_col = FACE_COLOR_SLATE;
        lv_coord_t bw = FACE_CARD_BORDER_REST;
        bool is_grad = false;

        if (active) {
            bg = FACE_COLOR_GOLD;
            grad = FACE_COLOR_AMBER;
            edge = FACE_COLOR_GOLD;
            name_col = FACE_COLOR_DARK_TEXT;
            prim_col = FACE_COLOR_DARK_TEXT;
            sec_col = FACE_COLOR_DARK_TEXT;
            is_grad = true;
        } else if (nextp) {
            bg = FACE_COLOR_CARD_NEXT_BG;
            edge = FACE_COLOR_GOLD;
            name_col = FACE_COLOR_GOLD;
            bw = FACE_CARD_BORDER_HI;
        } else if (past) {
            name_col = FACE_COLOR_SLATE;
            prim_col = FACE_COLOR_MUTED;
            sec_col = FACE_COLOR_SLATE;
        }
        if (iqamah) {
            /* The jamat is the primary row: cyan when set, slate when unset
             * or rejected (the spec's .iq .v.unset). */
            prim_col = active ? FACE_COLOR_DARK_TEXT
                              : (s_jamat_ok[i] ? FACE_COLOR_CYAN
                                               : FACE_COLOR_SLATE);
            sec_col = active ? FACE_COLOR_DARK_TEXT : FACE_COLOR_MUTED;
        }
        if (iqsoon && !active) {
            edge = FACE_COLOR_CYAN;
            bw = FACE_CARD_BORDER_HI;
        }

        lv_obj_set_style_bg_color(s_card[i], lv_color_hex(bg), LV_PART_MAIN);
        lv_obj_set_style_bg_grad_color(s_card[i], lv_color_hex(grad),
                                       LV_PART_MAIN);
        lv_obj_set_style_bg_grad_dir(s_card[i],
                                     is_grad ? LV_GRAD_DIR_VER
                                             : LV_GRAD_DIR_NONE,
                                     LV_PART_MAIN);
        lv_obj_set_style_border_color(s_card[i], lv_color_hex(edge),
                                      LV_PART_MAIN);
        lv_obj_set_style_border_width(s_card[i], bw, LV_PART_MAIN);
        lv_obj_set_style_text_color(s_card_name[i], lv_color_hex(name_col),
                                    LV_PART_MAIN);
        lv_obj_set_style_text_color(s_card_prim[i], lv_color_hex(prim_col),
                                    LV_PART_MAIN);
        lv_obj_set_style_text_color(s_card_sec[i], lv_color_hex(sec_col),
                                    LV_PART_MAIN);

        if (!iqamah) {
            const char *word;
            if (none) {
                word = FACE_BADGE_PLACEHOLDER;
            } else if (active) {
                word = "now";
            } else if (nextp) {
                word = "next";
            } else if (past) {
                word = "done";
            } else {
                word = "later";
            }
            face_set_text(s_card_sec[i], s_card_sec_text[i],
                          sizeof s_card_sec_text[i], word);
        }
    }
    s_card_state_set = true;
}

/* Restyle the deck for `mode`: the deck height (54 start-only / 62 iqamah,
 * tools/face1.html:958-961), the primary label's font (M24 / M16), the
 * secondary label's font (M8 state word / M14 start row) and the three row
 * offsets inside a card. The card text caches are cleared so the next
 * face_apply_times() / face_apply_cards() writes through, and the card-state
 * cache is cleared so every card is restyled. Called from init (an iqamah
 * boot) and from update_prayers when the degrade flips the deck. */
static void face_apply_layout_mode(ui_face_mode_t mode)
{
    if (mode == s_layout_mode) {
        return;
    }
    s_layout_mode = mode;
    const bool iq = (mode == UI_FACE_IQAMAH);

    lv_obj_set_height(s_deck, iq ? FACE_DECK_H_IQ : FACE_DECK_H_START);

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        lv_obj_set_style_text_font(s_card_prim[i],
                                   iq ? FACE_FONT_TIME : FACE_FONT_CARD,
                                   LV_PART_MAIN);
        lv_obj_set_style_text_font(s_card_sec[i],
                                   iq ? FACE_FONT_BODY : FACE_FONT_TINY,
                                   LV_PART_MAIN);
        lv_obj_align(s_card_name[i], LV_ALIGN_TOP_MID, 0,
                     iq ? FACE_CARD_NAME_Y_IQ : FACE_CARD_NAME_Y_START);
        lv_obj_align(s_card_prim[i], LV_ALIGN_TOP_MID, 0,
                     iq ? FACE_CARD_PRIM_Y_IQ : FACE_CARD_PRIM_Y_START);
        lv_obj_align(s_card_sec[i], LV_ALIGN_TOP_MID, 0,
                     iq ? FACE_CARD_SEC_Y_IQ : FACE_CARD_SEC_Y_START);
        s_card_prim_text[i][0] = '\0';
        s_card_sec_text[i][0] = '\0';
    }
    s_card_state_set = false;
}

/* --- Hijri line (deviation 10) -------------------------------------------- */

/* Render ONE precomputed Islamic day as "<day> <month> <year> AH" with the
 * year and "AH" in gold, or the placeholder when the variant is not valid or a
 * field is out of range -- never a partial date. The month is the service's
 * short name when non-empty ("Jumada II", "Dhul Hijjah" both fit the 16-byte
 * field whole), the full name when the short one is empty, and the numeric
 * "19/6/1448 AH" when both are (logged once). The offset is ALREADY in these
 * fields (svc_config_get_hijri_date applies hijri_offset_days on the JDN side,
 * once); nothing here re-applies it. */
static void face_hijri_render(const ui_prayer_face_hijri_t *h, char *out,
                              size_t out_sz)
{
    if (h == NULL || !h->valid || h->year == 0 || h->day < 1 || h->day > 30 ||
        h->month < 1 || h->month > 12) {
        snprintf(out, out_sz, FACE_HIJRI_PLACEHOLDER);
        return;
    }
    char month[sizeof h->month_short];
    memcpy(month, h->month_short, sizeof month);
    month[sizeof month - 1] = '\0';
    if (month[0] == '\0') {
        char mfull[sizeof h->month_full];
        memcpy(mfull, h->month_full, sizeof mfull);
        mfull[sizeof mfull - 1] = '\0';
        memcpy(month, mfull, sizeof month);
    }
    if (month[0] != '\0') {
        snprintf(out, out_sz, "%u %s #%06X %u AH#", (unsigned)h->day, month,
                 (unsigned)FACE_COLOR_GOLD, (unsigned)h->year);
        return;
    }
    snprintf(out, out_sz, "%u/%u/%u #%06X AH#", (unsigned)h->day,
             (unsigned)h->month, (unsigned)h->year,
             (unsigned)FACE_COLOR_GOLD);
    if (!s_hijri_numeric_logged) {
        s_hijri_numeric_logged = true;
        ESP_LOGW(TAG, "hijri month name empty: showing numeric date \"%s\" "
                      "(logged once)", out);
    }
}

/* Which of the two pushed variants the clock selects: 0 = the Islamic day of
 * the civil date (before sunset), 1 = the day that begins at sunset. ONE
 * compare against the snapshot's ASTRONOMICAL sunset and the local
 * time-of-day -- no conversion, no date math, no allocation: this runs on the
 * 5 Hz clock path.
 *
 * With no usable sunset (no snapshot yet, a polar day, a sentinel) the face
 * cannot know the boundary and turns on the CIVIL date instead: the pair was
 * pushed while the clock printed s_hijri_fb_ymd, so leaving that date (the
 * clock is now on a later one) is the turn -- latched in
 * s_hijri_civil_turned so the label turns ONCE, not back and forth, and so a
 * pair pushed a beat before the clock itself crossed midnight (the push reads
 * svc_time, the clock last printed 200 ms ago) still settles on the civil-day
 * variant at the next push. Logged once. */
static int face_hijri_pick(bool *has_sun)
{
    const bool sun = s_times_ok && face_time_set(s_times.sunset_sec) &&
                     s_times.sunset_sec < FACE_DAY_SEC;
    if (has_sun != NULL) {
        *has_sun = sun;
    }
    if (sun) {
        return (s_now_tod >= s_times.sunset_sec) ? 1 : 0;
    }
    if (!s_hijri_nosun_logged) {
        s_hijri_nosun_logged = true;
        ESP_LOGW(TAG, "no usable sunset_sec in the snapshot: the Hijri line "
                      "turns on the CIVIL date, not at sunset (logged once)");
    }
    if (!s_hijri_civil_turned && s_now_ymd != 0 && s_hijri_fb_ymd != 0 &&
        s_now_ymd > s_hijri_fb_ymd) {
        s_hijri_civil_turned = true;
    }
    return s_hijri_civil_turned ? 1 : 0;
}

/* Put the selected variant on the glass. face_set_text() is the write, so an
 * unchanged string costs one strcmp and an invalidate only on a real change:
 * the 5 Hz poll does nothing until the boundary is crossed. s_hijri_pair_set
 * false means no pair has been pushed yet -- the placeholder written at init
 * stands. */
static void face_hijri_apply(void)
{
    if (!s_hijri_pair_set || s_hijri == NULL) {
        return;
    }
    bool has_sun = false;
    const int v = face_hijri_pick(&has_sun);
    face_set_text(s_hijri, s_hijri_text, sizeof s_hijri_text, s_hijri_str[v]);
    if (v == s_hijri_shown) {
        return;
    }
    if (!s_hijri_src_logged) {
        s_hijri_src_logged = true;
        if (has_sun) {
            ESP_LOGI(TAG, "hijri line \"%s\": %s variant of the pushed pair "
                          "(offset %+d, sunset_sec %lu, tod %lu)",
                     s_hijri_str[v], v ? "after-sunset" : "civil-date",
                     (int)s_hijri_offset, (unsigned long)s_times.sunset_sec,
                     (unsigned long)s_now_tod);
        } else {
            ESP_LOGI(TAG, "hijri line \"%s\": %s variant of the pushed pair "
                          "(offset %+d, NO usable sunset_sec: turned on the "
                          "civil date, tod %lu)",
                     s_hijri_str[v], v ? "after-sunset" : "civil-date",
                     (int)s_hijri_offset, (unsigned long)s_now_tod);
        }
    } else if (s_hijri_shown >= 0) {
        if (has_sun) {
            ESP_LOGI(TAG, "hijri line rolls %s -> %s at tod %lu (sunset %lu): "
                          "\"%s\"",
                     s_hijri_shown ? "after-sunset" : "civil-date",
                     v ? "after-sunset" : "civil-date",
                     (unsigned long)s_now_tod,
                     (unsigned long)s_times.sunset_sec, s_hijri_str[v]);
        } else {
            ESP_LOGI(TAG, "hijri line turns %s -> %s at the civil date change "
                          "(no usable sunset_sec): \"%s\"",
                     s_hijri_shown ? "after-sunset" : "civil-date",
                     v ? "after-sunset" : "civil-date", s_hijri_str[v]);
        }
    }
    s_hijri_shown = v;
}

/* The consistency check ui_prayer_face_update_prayers() documents: at offset 0
 * the snapshot's own hijri_* fields and the first pushed variant are the same
 * conversion of the same local date, so a disagreement is a stale snapshot or
 * a date that has moved -- logged once, and the pushed variant stays on the
 * glass. At a non-zero offset the two sides differ legitimately (the snapshot
 * bakes the offset in, and it can lag a svc_config edit), so nothing is
 * checked. A side with no date at all (untrusted RTC, first snapshot) is not a
 * disagreement. */
static void face_hijri_check_skew(void)
{
    if (s_hijri_skew_logged || !s_hijri_pair_set || !s_times_ok ||
        !s_hijri_offset_set || s_hijri_offset != 0) {
        return;
    }
    const ui_prayer_face_hijri_t *a = &s_hijri_day[0];
    if (!a->valid || s_times.hijri_year == 0) {
        return;
    }
    if (a->year == s_times.hijri_year && a->month == s_times.hijri_month &&
        a->day == s_times.hijri_day) {
        return;
    }
    s_hijri_skew_logged = true;
    ESP_LOGW(TAG, "hijri skew at offset 0: snapshot %u/%u/%u != pushed "
                  "%u/%u/%u (same local date, same conversion) -- the snapshot "
                  "is stale; the pushed variant stays on the glass (logged "
                  "once)", (unsigned)s_times.hijri_year,
             (unsigned)s_times.hijri_month, (unsigned)s_times.hijri_day,
             (unsigned)a->year, (unsigned)a->month, (unsigned)a->day);
}

/* Write the snapshot's own values onto the widgets: the card times, the
 * header's sunrise / sunset lines, the footer's Sehri end / Iftar, and the arc
 * geometry. Nothing is re-derived here: a sentinel or an empty window leaves
 * the "--" / placeholder text. The Hijri line is NOT written here -- it comes
 * from ui_prayer_face_update_hijri() (see face_hijri_apply()); the snapshot
 * only supplies the sunset boundary the line rolls on and the hijri_* fields
 * the offset-0 consistency check reads. */
static void face_apply_times(void)
{
    uint32_t adhan[SVC_CONFIG_PRAYER_COUNT];
    uint32_t end[SVC_CONFIG_PRAYER_COUNT];
    face_adhan_and_end(adhan, end);
    const bool iq = (s_layout_mode == UI_FACE_IQAMAH);

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        s_jamat_ok[i] = iq && s_times_ok && face_jamat_valid(i, adhan, end);

        char buf[FACE_CARD_TEXT_MAX];
        if (iq) {
            /* Iqamah deck: the jamat is the primary row ("--" when unset or
             * rejected), the adhan the "start <t>" row beneath it. */
            if (s_jamat_ok[i]) {
                face_format_hm12(s_times.jamat_sec[i], buf, sizeof buf);
            } else {
                snprintf(buf, sizeof buf, FACE_HM_PLACEHOLDER);
            }
            face_set_text(s_card_prim[i], s_card_prim_text[i],
                          sizeof s_card_prim_text[i], buf);
            if (s_times_ok && face_time_set(adhan[i])) {
                char t[16];
                face_format_hm12(adhan[i], t, sizeof t);
                snprintf(buf, sizeof buf, "start %s", t);
            } else {
                snprintf(buf, sizeof buf, "start %s", FACE_HM_PLACEHOLDER);
            }
            face_set_text(s_card_sec[i], s_card_sec_text[i],
                          sizeof s_card_sec_text[i], buf);
        } else {
            /* Start-only deck: the adhan is the big row; the secondary label
             * is the state word, written by face_apply_cards(). */
            if (s_times_ok && face_time_set(adhan[i])) {
                face_format_hm12(adhan[i], buf, sizeof buf);
            } else {
                snprintf(buf, sizeof buf, FACE_HM_PLACEHOLDER);
            }
            face_set_text(s_card_prim[i], s_card_prim_text[i],
                          sizeof s_card_prim_text[i], buf);
        }
    }

    /* Header: sunrise up, sunset down, 12-hour (tools/face1.html:1208-1210). */
    char sbuf[32];
    if (s_times_ok && face_time_set(s_times.sunrise_sec)) {
        char t[16];
        face_format_hhmm12(s_times.sunrise_sec, t, sizeof t);
        snprintf(sbuf, sizeof sbuf, LV_SYMBOL_UP " %s", t);
    } else {
        snprintf(sbuf, sizeof sbuf, LV_SYMBOL_UP " %s", FACE_TIME_PLACEHOLDER);
    }
    face_set_text(s_sun_up, s_sun_up_text, sizeof s_sun_up_text, sbuf);
    if (s_times_ok && face_time_set(s_times.sunset_sec)) {
        char t[16];
        face_format_hhmm12(s_times.sunset_sec, t, sizeof t);
        snprintf(sbuf, sizeof sbuf, LV_SYMBOL_DOWN " %s", t);
    } else {
        snprintf(sbuf, sizeof sbuf, LV_SYMBOL_DOWN " %s",
                 FACE_TIME_PLACEHOLDER);
    }
    face_set_text(s_sun_down, s_sun_down_text, sizeof s_sun_down_text, sbuf);

    /* Footer: Sehri end (cyan) and Iftar = the ASTRONOMICAL sunset (amber)
     * (tools/face1.html:197-200, :1275). Iftar's source is s_times.sunset_sec
     * and not the two other candidates in the snapshot:
     *   - maghrib_sec is the ADHAN prayer (the engine's maghrib with the
     *     committee rule / maghrib_angle and the adhan offset, and any
     *     uploaded timetable's maghrib). maghrib_adjust_min and maghrib_angle
     *     never touch sunset_sec, so using it would print the mosque's minute
     *     as the fast's end -- not the religious boundary;
     *   - iftar_sec is a timetable OVERRIDE of the same instant (merge_adhan
     *     over raw sunset), i.e. a custom mosque schedule, not the astronomy;
     *   - sunset_sec is the raw engine sunset with no merge and no offset: the
     *     same instant the header's sun-down glyph prints (above), so the
     *     header and the footer can never disagree about when the sun sets.
     * docs/prayer-times-model.md: Iftar is the astronomical sunset, no
     * adhan_offset. Logged once per snapshot with all three, so a bench log
     * shows which field the footer used and where the prayer differs.
     *
     * Sehri end prints s_times.fajr_sec -- the Fajr card's own value
     * (deviation 12): the adhan tier (ceil-to-minute astronomical Fajr plus
     * adhan_offset_min[Fajr], or an uploaded timetable's Fajr). The snapshot's
     * sehri_end_sec is the engine's FLOOR of the same instant, kept for
     * fasting on the safe side (docs/prayer-times-model.md: sehri_end_sec) and
     * one minute earlier than the card on almost every day -- the "-1 min" the
     * owner saw on the glass. The owner's ruling: one Fajr minute on the
     * glass; the API and the generated timetable keep the floor. Both fields
     * are logged, so a bench log shows the choice and the gap. */
    char sehri[16];
    char iftar[16];
    if (s_times_ok && face_time_set(s_times.fajr_sec)) {
        face_format_hhmm12(s_times.fajr_sec, sehri, sizeof sehri);
    } else {
        snprintf(sehri, sizeof sehri, FACE_TIME_PLACEHOLDER);
    }
    if (s_times_ok && face_time_set(s_times.sunset_sec)) {
        face_format_hhmm12(s_times.sunset_sec, iftar, sizeof iftar);
    } else {
        snprintf(iftar, sizeof iftar, FACE_TIME_PLACEHOLDER);
    }
    if (!s_meals_logged && s_times_ok) {
        s_meals_logged = true;
        ESP_LOGI(TAG, "iftar footer: sunset_sec=%lu (\"%s\", astronomical) "
                      "iftar_sec=%lu%s maghrib_sec=%lu%s",
                 (unsigned long)s_times.sunset_sec, iftar,
                 (unsigned long)s_times.iftar_sec,
                 (s_times.iftar_sec == s_times.sunset_sec) ? " =sunset"
                                                           : " (override)",
                 (unsigned long)s_times.maghrib_sec,
                 (s_times.maghrib_sec == s_times.sunset_sec) ? " =sunset"
                                                             : " (adhan)");
        ESP_LOGI(TAG, "sehri footer: fajr_sec=%lu (\"%s\", the Fajr card's "
                      "adhan minute) sehri_end_sec=%lu%s",
                 (unsigned long)s_times.fajr_sec, sehri,
                 (unsigned long)s_times.sehri_end_sec,
                 (s_times.sehri_end_sec == s_times.fajr_sec)
                     ? " =fajr"
                     : " (engine floor, safe side -- not on the glass)");
    }
    char mbuf[FACE_MEALS_MAX];
    snprintf(mbuf, sizeof mbuf,
             "Sehri end #%06X %s#  #%06X \u2022#  Iftar #%06X %s#",
             (unsigned)FACE_COLOR_CYAN, sehri, (unsigned)FACE_COLOR_LINE2,
             (unsigned)FACE_COLOR_AMBER, iftar);
    face_set_text(s_meals, s_meals_text, sizeof s_meals_text, mbuf);

    /* The Hijri line is NOT written here: the snapshot's hijri_* fields are
     * computed for the civil midnight, and the Islamic day turns at sunset
     * (deviation 10). It comes from ui_prayer_face_update_hijri(), and the
     * snapshot's own fields are only the offset-0 consistency check's second
     * opinion (face_hijri_check_skew()). The sunset just copied above is the
     * boundary the line rolls on, so the caller re-selects the variant. */

    face_arc_prepare();
    if (s_arc != NULL) {
        lv_obj_invalidate(s_arc);
    }
}

/* Re-derive the status pill, badge, sub-line, card states, header Zawal pill
 * and footer progress from what the face holds. Called from both update
 * paths: the clock supplies the time, the payload supplies the rest, and
 * either one arriving can change the answer. */
static void face_refresh(void)
{
    face_status_t st;
    char text[FACE_STATUS_MAX];
    char sub[FACE_SUB_MAX];
    char badge[FACE_BADGE_MAX];

    face_status_compute(&st, text, sizeof text, sub, sizeof sub, badge,
                        sizeof badge);

    face_set_text(s_badge, s_badge_text, sizeof s_badge_text, badge);
    face_set_text(s_status, s_status_text, sizeof s_status_text, text);
    face_set_text(s_sub, s_sub_text, sizeof s_sub_text, sub);
    face_apply_pill(st.mode);
    face_apply_zawal_pill(st.mode == FACE_ST_ZAWAL);
    face_apply_cards(&st);

    /* Footer: the running segment's progress and "<segment> <pct>%"
     * (tools/face1.html:1276-1278). */
    char fst[FACE_FOOT_ST_MAX];
    if (st.mode != FACE_ST_NONE && s_now_ok && st.seg_end > st.seg_start) {
        const uint32_t span = st.seg_end - st.seg_start;
        uint32_t rel = (s_now_tod > st.seg_start)
                           ? (s_now_tod - st.seg_start)
                           : 0u;
        if (rel > span) {
            rel = span;
        }
        const unsigned permille = (unsigned)((rel * 1000u) / span);
        lv_bar_set_value(s_bar, (int16_t)permille, LV_ANIM_OFF);
        snprintf(fst, sizeof fst, "%s %u%%", st.seg_label, permille / 10u);
    } else {
        lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
        snprintf(fst, sizeof fst, "%s", FACE_BADGE_PLACEHOLDER);
    }
    face_set_text(s_foot_st, s_foot_st_text, sizeof s_foot_st_text, fst);

    if (s_arc != NULL) {
        lv_obj_invalidate(s_arc);
    }
}

/* --- Widget construction helpers ------------------------------------------ */

/* A label with the face's own typography: the given font and colour, no pad,
 * no background, no shadow (the theme's label defaults are not relied on). */
static lv_obj_t *face_make_label(lv_obj_t *parent, const lv_font_t *font,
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

/* A plain transparent box: no background, border, radius, shadow or pad, not
 * scrollable. The caller styles what it needs on top. */
static lv_obj_t *face_make_box(lv_obj_t *parent, lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *b = lv_obj_create(parent);
    if (b == NULL) {
        return NULL;
    }
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(b, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(b, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(b, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(b, 0, LV_PART_MAIN);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

/* The header's fixed slots, measured once with the shipped font data: the
 * brand ("ChronoLink" at M8), the Zawal pill (text + its 5 px horizontal pad
 * each side), the Gregorian date (worst case "Wed 30 Sep 2026" at M10) and the
 * two sun lines (symbol + "12:59 PM"), so the date never nudges the sun times
 * when its text changes and the right-hand three never overlap. The left
 * group's width (brand + gap + place slot + gap + pill) is whatever the right
 * group leaves: see the slot arithmetic in ui_prayer_face_init(). */
static void face_header_measure(void)
{
    lv_point_t p;

    lv_txt_get_size(&p, "ChronoLink", FACE_FONT_TINY, 0, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    s_brand_w = p.x;
    lv_txt_get_size(&p, "Zawal \u2022 no prayer", FACE_FONT_TINY, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    s_zawal_w = p.x + 2 * 5;   /* .p-zawal padding: 1px 5px */
    lv_txt_get_size(&p, "Wed 30 Sep 2026", FACE_FONT_SMALL, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    s_date_w = p.x;
    lv_txt_get_size(&p, LV_SYMBOL_DOWN " 12:59 PM", FACE_FONT_SMALL, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    s_sun_dn_w = p.x;
    lv_txt_get_size(&p, LV_SYMBOL_UP " 12:59 PM", FACE_FONT_SMALL, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    s_sun_up_w = p.x;
}

/* The sensor row's fixed slots, measured once with the shipped font data: the
 * badge (the widest state word, "ELAPSED", plus its 2 x 6 px pad and its 0 px
 * border: badge_w = text_w + 2 * pad_h + 2 * border) and the status sentence
 * (the widest sentence the rules in face_status_compute() can produce -- the
 * wording forms, ELAPSED having two and the countdown two ("<prayer> in
 * hh:mm:ss" and "<prayer> Now"), plus the placeholder -- at Montserrat 12,
 * recolor markup parsed exactly as the draw does -- LV_TEXT_FLAG_RECOLOR).
 * Since the sentence no longer repeats the badge word (deviation 11) the
 * widest string is the idle placeholder rather than a state sentence. With
 * the badge fixed and the sentence slot fixed, the pill has one width and one
 * height for the whole boot: the state changing from "ELAPSED • 00:00:41" to
 * "IQAMAH in 00:00:07" no longer resizes it and slides the speaker and the
 * lamp dot sideways (deviation 9).
 *
 * The sentence slot is BUDGET-sized, not sentence-sized: the pill's right edge
 * is pinned 6 px before the speaker, so the slot takes everything the row can
 * spare (see the budget below) and the pill grows leftward into the row's
 * empty space. That keeps the widest sentence clear of the slot's right edge
 * with room to spare instead of ending in trailing air. The pill is checked
 * against the room it has beside the speaker and the WORST CASE row against
 * FACE_CONTENT_W, so a wider font or a longer prayer name is a warning at boot
 * rather than a collision on the glass. The log line prints the slots, the
 * headroom, the worst row and the pill's predicted x with and without the lamp
 * dot. What the widget tree actually does with those numbers is set and
 * checked by face_sens_group_size(), which logs the group's and the pill's
 * computed vs measured geometry at build and on every indicator toggle. */
static void face_pill_measure(void)
{
    static const char *const badges[] = {
        FACE_BADGE_PLACEHOLDER, "NEXT", "ZAWAL", "IQAMAH", "ELAPSED",
    };
    /* The widest sentence per rule, built with the longest prayer name and the
     * widest digits: M12's '0' is its widest digit and the countdowns print a
     * zero-padded HH:MM:SS, so "00:00:00" is the widest hms() and "12h 59m"
     * the widest dur(); the zawal sentence's duration is under an hour
     * (svc_config_set_zawal_buffer() caps zawal_buffer_min at 30, so "59m"
     * covers it). NEXT and IQAMAH draw the same sentence now that the badge
     * carries the state word, so they share one entry; the countdown's last
     * 60 s draw "<prayer> Now" (capital N, deviation 11), shorter than
     * "<prayer> in 00:00:00" and listed anyway so the slot is measured against
     * every sentence the machine can emit. */
    static const char *const statuses[] = {
        FACE_STATUS_PLACEHOLDER,
        "#F5B041 Maghrib# #93A6C4 in# #F8FAFC 00:00:00#",
        "#F5B041 Maghrib# #F8FAFC Now#",
        "#F5B041 Maghrib# #93A6C4 \u2022# #F8FAFC just started#",
        "#F5B041 Maghrib# #93A6C4 \u2022# #F8FAFC 12h 59m#",
        "#FF8FC0 No prayer# #93A6C4 for# #F8FAFC 59m#",
    };
    lv_point_t p;
    lv_coord_t badge_max = 0;
    for (unsigned i = 0; i < sizeof badges / sizeof badges[0]; i++) {
        lv_txt_get_size(&p, badges[i], FACE_FONT_TINY, 0, 0, LV_COORD_MAX,
                        LV_TEXT_FLAG_NONE);
        if (p.x > badge_max) {
            badge_max = p.x;
        }
    }
    s_badge_slot_w = badge_max + 2 * FACE_BADGE_PAD_H + 2 * FACE_BADGE_BORDER_W;

    lv_coord_t status_max = 0;
    for (unsigned i = 0; i < sizeof statuses / sizeof statuses[0]; i++) {
        lv_txt_get_size(&p, statuses[i], FACE_FONT_MED, 0, 0, LV_COORD_MAX,
                        LV_TEXT_FLAG_RECOLOR);
        if (p.x > status_max) {
            status_max = p.x;
        }
    }
    /* The row's worst case: both chips at their widest reading, the speaker on
     * its wider glyph, the lamp dot. These three, the badge slot and the row's
     * own width set the sentence slot's budget below. */
    lv_txt_get_size(&p, "#93A6C4 TEMP# -40.0\u00B0C", FACE_FONT_SMALL, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_RECOLOR);
    const lv_coord_t chip_t = p.x + 2 * FACE_CHIP_PAD_H;
    lv_txt_get_size(&p, "#93A6C4 HUM# 100%", FACE_FONT_SMALL, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_RECOLOR);
    const lv_coord_t chip_h = p.x + 2 * FACE_CHIP_PAD_H;
    lv_txt_get_size(&p, LV_SYMBOL_VOLUME_MAX, FACE_FONT_SYMBOL, 0, 0,
                    LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_coord_t spk_w = p.x;
    lv_txt_get_size(&p, LV_SYMBOL_MUTE, FACE_FONT_SYMBOL, 0, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    if (p.x > spk_w) {
        spk_w = p.x;
    }
    /* Kept for the build: the speaker label gets this one fixed slot whatever
     * glyph it holds, so the right-hand group's width is a number this file
     * can compute before the label exists (face_sens_group_size()). */
    s_spk_w = spk_w;

    /* The pill's right edge is pinned FACE_SENS_GAP (6 px) before the speaker
     * glyph by the flex END group, so -- with the group right-aligned -- the
     * pill's right edge can never pass speaker x - 6, and the speaker and the
     * lamp dot hold one x for the whole boot whatever the pill does. What a
     * wider pill moves is its LEFT edge, so everything the row can spare goes
     * into the pill: the sentence slot is sized to the row's BUDGET, not to
     * the widest sentence, and the pill grows leftward into the row's empty
     * space (146 -> 169 px on this build). The budget keeps FACE_ROW_RESERVE
     * px free between the chips and the pill in the worst case, so the two
     * never touch while both are shown:
     *
     *   budget = row - chips - speaker - lamp - 4 gaps - reserve - pill_fixed
     *
     * with pill_fixed = both borders + both pads + badge slot + the
     * badge->sentence gap (the pill's 8 px left pad is what keeps the badge's
     * box edge, its fill with no border, clear of the pill's 1 px border --
     * both draw whole). The slot is never SMALLER than the widest sentence:
     * fixed slots are not clipped to make room. If the budget cannot hold that
     * sentence it is a boot warning (the worst-row warning below fires too)
     * and the slot keeps the sentence's own width. */
    const lv_coord_t pill_fixed = 2 * FACE_PILL_BORDER_W + 2 * FACE_PILL_PAD_H +
                                  s_badge_slot_w + FACE_SENS_GAP;
    const lv_coord_t slot_budget = FACE_CONTENT_W - chip_t - chip_h - spk_w -
                                   FACE_IND_LAMP_D - 4 * FACE_SENS_GAP -
                                   FACE_ROW_RESERVE - pill_fixed;
    s_status_slot_w = (slot_budget > status_max) ? slot_budget : status_max;
    s_pill_w = pill_fixed + s_status_slot_w;
    if (slot_budget < status_max) {
        ESP_LOGW(TAG, "sensor row: sentence slot short by %d px -- the widest "
                      "sentence (%d px) cannot fit the %d px budget; the slot "
                      "keeps %d px and the worst row overflows",
                 (int)(status_max - slot_budget), (int)status_max,
                 (int)slot_budget, (int)s_status_slot_w);
    }

    const lv_coord_t pill_limit = FACE_CONTENT_W - FACE_SENS_GAP - spk_w;
    if (s_pill_w > pill_limit) {
        ESP_LOGW(TAG, "sensor row: pill %d px over its %d px limit (right edge "
                      "is speaker x - %d): badge slot %d + sentence slot %d "
                      "will not fit unclipped", (int)(s_pill_w - pill_limit),
                 (int)pill_limit, (int)FACE_SENS_GAP, (int)s_badge_slot_w,
                 (int)s_status_slot_w);
    }

    const int worst = (int)chip_t + FACE_SENS_GAP + (int)chip_h +
                      FACE_SENS_GAP + (int)s_pill_w + FACE_SENS_GAP +
                      (int)spk_w + FACE_SENS_GAP + FACE_IND_LAMP_D;
    const int pill_h = (int)FACE_FONT_MED->line_height + 2 * FACE_PILL_PAD_V +
                       2 * FACE_PILL_BORDER_W;
    /* The pill's left edge in the row (row-local, absolute x = +11), speaker
     * shown: the group is right-aligned and the chips sit on the far left, so
     * only the lamp dot moves the pill -- the chips' state never does. These
     * are PREDICTIONS for the widest realistic group; the laid-out truth is
     * logged per state by face_sens_group_size(). */
    const int pill_x_lamp = (int)FACE_CONTENT_W - (int)s_pill_w -
                            FACE_SENS_GAP - (int)spk_w - FACE_SENS_GAP -
                            FACE_IND_LAMP_D;
    const int pill_x_nolamp = (int)FACE_CONTENT_W - (int)s_pill_w -
                              FACE_SENS_GAP - (int)spk_w;
    ESP_LOGI(TAG, "sensor row slots: badge slot %d, status slot %d (widest "
                  "sentence %d, headroom %d, budget %d) -> pill %d x %d in a "
                  "%d px row; worst row %d of %d px (chips %d+%d, pill %d, "
                  "speaker %d, lamp %d); pill x %d..%d (speaker+lamp shown) / "
                  "%d..%d (speaker shown, lamp hidden), pill-to-speaker gap %d",
             (int)s_badge_slot_w, (int)s_status_slot_w, (int)status_max,
             (int)(s_status_slot_w - status_max), (int)slot_budget,
             (int)s_pill_w, pill_h, (int)FACE_SENS_H, worst,
             (int)FACE_CONTENT_W, (int)chip_t, (int)chip_h, (int)s_pill_w,
             (int)spk_w, (int)FACE_IND_LAMP_D, pill_x_lamp,
             pill_x_lamp + (int)s_pill_w - 1, pill_x_nolamp,
             pill_x_nolamp + (int)s_pill_w - 1, (int)FACE_SENS_GAP);
    if (worst > (int)FACE_CONTENT_W) {
        ESP_LOGW(TAG, "sensor row: the worst case is %d px in a %d px row "
                      "(%d px over): the pill meets the chips while both are "
                      "shown", worst, (int)FACE_CONTENT_W,
                 worst - (int)FACE_CONTENT_W);
    }
    if (pill_h > (int)FACE_SENS_H) {
        ESP_LOGW(TAG, "status pill: %d px tall in a %d px row", pill_h,
                 (int)FACE_SENS_H);
    }
}

/* The right-hand group's width, set EXPLICITLY -- never LV_SIZE_CONTENT -- and
 * then checked against a layout pass.
 *
 * Why not content-sized: LVGL 8.3 sizes a LV_SIZE_CONTENT flex container from
 * its children's LAID-OUT coords, not from their style widths
 * (calc_content_width(), lv_obj_pos.c:1065: child->coords.x2 - obj->coords.x1
 * + 1). With this group right-aligned and flex END, every visible child's
 * right edge sits on the row's right edge, so that expression returns the
 * group's CURRENT width -- a self-consistent fixpoint. The group therefore
 * stays at the width the first layout pass gave it (245 px: the 221 px pill
 * plus the gap and the speaker slot it was measured with) while the children
 * need 244 + 6 + 18 = 268. Flex END then starts them at 245 - 268 = -23, so
 * the pill's left 23 px (1 px border + 8 px pad + the first 14 px of the
 * 51 px badge slot) lie LEFT of the group's own box, and LVGL clips children
 * to the parent: the left cap and the left of "NEXT" disappeared on the glass
 * even though the pill's absolute x was right (rig photo, 2026-12-28).
 *
 * So the width is arithmetic here: the pill (fixed for the whole boot) plus,
 * for each indicator that is shown, FACE_SENS_GAP and its own fixed slot (the
 * speaker glyph s_spk_w, the lamp dot FACE_IND_LAMP_D).
 * LV_OBJ_FLAG_OVERFLOW_VISIBLE is added as belt and braces ONLY -- the box
 * itself has to be right for hit-testing and for any future child.
 * lv_obj_update_layout() makes the coordinates real before they are read back,
 * and they are compared with the arithmetic: ESP_LOGW when they disagree or
 * when any part of the pill starts left of the group (clip > 0), so this bug
 * class can never hide again.
 *
 * Every change of the group's children goes through face_sens_visibility(), so
 * no show/hide call site can forget to re-size it. */
static void face_sens_group_size(const char *why)
{
    if (s_sens_right == NULL) {
        return;
    }
    const char *const call = (why != NULL) ? why : "?";

    /* Which indicators are on the glass -- the same test the flex layout makes:
     * a HIDDEN child takes no space. */
    const bool spk_on = (s_ind_audio != NULL) &&
                        !lv_obj_has_flag(s_ind_audio, LV_OBJ_FLAG_HIDDEN);
    const bool lamp_on = (s_ind_lamp != NULL) &&
                         !lv_obj_has_flag(s_ind_lamp, LV_OBJ_FLAG_HIDDEN);

    /* Computed: the pill, then each shown indicator with its gap before it.
     * The pill is the group's first child, so the group's left edge IS the
     * pill's left edge. */
    const lv_coord_t w = s_pill_w + (spk_on ? FACE_SENS_GAP + s_spk_w : 0) +
                         (lamp_on ? FACE_SENS_GAP + FACE_IND_LAMP_D : 0);
    const lv_coord_t exp_gx = FACE_CONTENT_W - w;  /* right-aligned in the row */
    const lv_coord_t exp_px = exp_gx;              /* first child, flex END */

    lv_obj_set_width(s_sens_right, w);
    lv_obj_align(s_sens_right, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_flag(s_sens_right, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    /* The box and its children hold their coordinates only after a pass. */
    lv_obj_update_layout(s_sens_row);

    /* Measured, row-local. Neither s_sens_row nor s_sens_right has a pad or a
     * border, so lv_obj_get_x() is the x in the 458 px row for the group and
     * the group-relative x for the pill. */
    const lv_coord_t gx = lv_obj_get_x(s_sens_right);
    const lv_coord_t gw = lv_obj_get_width(s_sens_right);
    const lv_coord_t px = gx + lv_obj_get_x(s_pill);
    const lv_coord_t pw = lv_obj_get_width(s_pill);
    const int clip = ((int)gx > (int)px) ? ((int)gx - (int)px) : 0;

    ESP_LOGI(TAG, "sensor row plan (%s): group computed x=%d w=%d, measured "
                  "x=%d w=%d; pill computed x=%d w=%d, measured x=%d w=%d; "
                  "clip %d (must be 0); speaker %d, lamp %d",
             call, (int)exp_gx, (int)w, (int)gx, (int)gw, (int)exp_px,
             (int)s_pill_w, (int)px, (int)pw, clip, (int)spk_on, (int)lamp_on);
    if (gw != w || gx != exp_gx || pw != s_pill_w || px != exp_px ||
        clip > 0) {
        ESP_LOGW(TAG, "sensor row plan (%s): the laid-out row disagrees with "
                      "the arithmetic -- group is %d px at x=%d (expected %d "
                      "at x=%d), pill is %d px at x=%d (expected %d at x=%d), "
                      "%d px of the pill left of the group's clip box",
                 call, (int)gw, (int)gx, (int)w, (int)exp_gx, (int)pw,
                 (int)px, (int)s_pill_w, (int)exp_px, clip);
    }
}

/* A half-built tree is worse than none: the update functions index the
 * handles, so the screen's children are deleted (immediately) and the face
 * stays unbuilt.
 *
 * Only the widget handles are cleared. The value / cache statics (s_times_ok,
 * s_now_ymd, s_hijri_shown, the clock and pill slot widths, the slot texts and
 * the once-flags) keep their initialisers: there is no second init path --
 * ui_prayer_face_init() refuses a face that is already built, and a failed
 * build leaves the face dark for the rest of the boot (lvgl_build_face() runs
 * once). Resetting the newer statics here and not the ~30 older ones would
 * suggest this is a full reset, which it is not. */
static esp_err_t face_abort(lv_obj_t *scr, const char *what)
{
    ESP_LOGE(TAG, "not built: %s not created (LVGL heap exhausted, "
                  "CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
             what, (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
    lv_obj_clean(scr);
    s_screen = NULL;
    s_head = NULL;
    s_brand = NULL;
    s_place = NULL;
    s_zawal_pill = NULL;
    s_sun_up = NULL;
    s_sun_down = NULL;
    s_date_greg = NULL;
    s_arc = NULL;
    s_clock_hm = NULL;
    s_clock_ss = NULL;
    s_clock_ap = NULL;
    s_hijri = NULL;
    s_moon_dial = NULL;
    s_moon_l1 = NULL;
    s_moon_l2 = NULL;
    s_moon_l3 = NULL;
    s_sens_row = NULL;
    s_chip_temp = NULL;
    s_chip_hum = NULL;
    s_sens_right = NULL;
    s_pill = NULL;
    s_badge = NULL;
    s_status = NULL;
    s_sub = NULL;
    s_ind_audio = NULL;
    s_ind_lamp = NULL;
    s_deck = NULL;
    s_meals = NULL;
    s_foot_st = NULL;
    s_bar = NULL;
    s_foot = NULL;
    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        s_card[i] = NULL;
        s_card_name[i] = NULL;
        s_card_prim[i] = NULL;
        s_card_sec[i] = NULL;
    }
    return ESP_ERR_NO_MEM;
}

/* The screen's background, read back from LVGL instead of assumed (the light
 * theme paints the screen itself, lv_theme_default.c:251-256, so a
 * translucent screen would show grey through the navy). Logged once. */
static void face_log_screen_bg(lv_obj_t *scr)
{
    const lv_opa_t   opa  = lv_obj_get_style_bg_opa(scr, LV_PART_MAIN);
    const lv_color_t col  = lv_obj_get_style_bg_color(scr, LV_PART_MAIN);
    const lv_color_t want = lv_color_hex(FACE_COLOR_BG);
    const bool ok = (opa == LV_OPA_COVER) && (col.full == want.full);

    ESP_LOGI(TAG, "screen bg readback: bg_opa=%u (want %u), "
                  "bg_color.full=0x%04X (want 0x%04X), lv_color_to32=0x%06lX "
                  "-> %s",
             (unsigned)opa, (unsigned)LV_OPA_COVER,
             (unsigned)col.full, (unsigned)want.full,
             (unsigned long)(lv_color_to32(col) & 0xFFFFFFu),
             ok ? "OK" : "MISMATCH");
    if (!ok) {
        ESP_LOGE(TAG, "the screen does not resolve to the navy: the glass will "
                      "be what this readback says, not #0B101B");
    }
}

/* Free bytes left in the LVGL heap after the tree is built, logged once. */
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

/* Which object was styled, and is it the one the display paints? Run at the
 * end of init, when the tree exists. */
static void face_log_screen_identity(lv_obj_t *scr, lv_disp_t *disp,
                                     lv_obj_t *child)
{
    ESP_LOGI(TAG, "screen identity: scr=%p children=%u | disp=%p "
                  "lv_disp_get_scr_act(disp)=%p lv_disp_get_default()=%p "
                  "screen_of(%p)=%p",
             (void *)scr, (unsigned)lv_obj_get_child_cnt(scr), (void *)disp,
             (void *)lv_disp_get_scr_act(disp), (void *)lv_disp_get_default(),
             (void *)child, (void *)lv_obj_get_screen(child));
}

/* The card fit against the real (laid-out) card widths: the worst string each
 * row can print against the content width of the NARROWEST card WHEN IT IS
 * HIGHLIGHTED (a 2 px border where the resting card has 1 px, so the content
 * width loses 2 px). Measured with lv_txt_get_size(), the call
 * lv_label_refr_text() makes, at the fonts the rows use; ESP_LOGW below the
 * 2 px margin (a wider glyph or a pad change would clip on the glass). Read
 * after lv_obj_update_layout(): the flex grow widths do not exist before it.
 *   Montserrat 24 "12:48"        = 59 px  (start-only big row)
 *   Montserrat 16 "12:48"        = 40 px  (iqamah jamat row)
 *   Montserrat 14 "start 12:48"  = 71 px  (iqamah start row, widest at 14)
 * against 83/84 px of content (87/88 px card - 2 * 1 px border - 2 px for the
 * highlighted border). */
static void face_log_fit(void)
{
    lv_obj_update_layout(s_deck);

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

    const struct {
        const char      *what;
        const lv_font_t *font;
        const char      *str;
    } rows[3] = {
        {"card start-only", FACE_FONT_CARD, "12:48"},
        {"card iqamah jamat", FACE_FONT_TIME, "12:48"},
        {"card iqamah start row", FACE_FONT_BODY, "start 12:48"},
    };
    for (unsigned r = 0; r < 3u; r++) {
        lv_point_t sz;
        lv_txt_get_size(&sz, rows[r].str, rows[r].font, 0, 0, LV_COORD_MAX,
                        LV_TEXT_FLAG_NONE);
        const int margin = (int)narrowest - (int)sz.x;
        ESP_LOGI(TAG, "%s fit: worst %d px vs content %d px (margin %d)",
                 rows[r].what, (int)sz.x, (int)narrowest, margin);
        if (margin < 2) {
            ESP_LOGW(TAG, "%s fit: margin %d px < 2 px: \"%s\" will clip on "
                          "the narrowest highlighted card (logged once at "
                          "init)", rows[r].what, margin, rows[r].str);
        }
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

    /* The header's fixed slots, before anything is aligned with them. */
    face_header_measure();
    /* The clock's and the sensor row's fixed slots, likewise measured from the
     * fonts before a single label exists (deviation 9). */
    face_clock_measure();
    face_pill_measure();

    /* The screen is the root of the tree: navy at LV_OPA_COVER (the light
     * theme paints the screen itself, so a transparent one would be grey),
     * no border, radius, pad or shadow, not scrollable. */
    lv_obj_set_style_bg_color(scr, lv_color_hex(FACE_COLOR_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(scr, 0, LV_PART_MAIN);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    face_log_screen_bg(scr);

    /* --- Header strip: y=0, 22 px, gold .22 bottom rule (.p-head) -------- */
    s_head = face_make_box(scr, FACE_PANEL_W, FACE_HEAD_H);
    if (s_head == NULL) {
        return face_abort(scr, "header strip");
    }
    lv_obj_align(s_head, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_border_side(s_head, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_head, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_head, lv_color_hex(FACE_COLOR_HEAD_RULE),
                                  LV_PART_MAIN);
    lv_obj_set_style_border_opa(s_head, LV_OPA_COVER, LV_PART_MAIN);

    s_brand = face_make_label(s_head, FACE_FONT_TINY, FACE_COLOR_GOLD,
                              "ChronoLink");
    if (s_brand == NULL) {
        return face_abort(scr, "header brand");
    }
    /* Centre the M8 line (10 px) in the 21 px content box below the rule. */
    lv_obj_align(s_brand, LV_ALIGN_TOP_LEFT, FACE_PAD_X, 6);

    /* .p-loc: the place name, immediately after the brand (.p-head gap 7), in
     * the spec's muted colour at the header's own M8. Its slot runs from the
     * brand's right edge to 7 px before the measured sunrise label:
     *
     *   sun_up_x  = 480 - (11 pad + date_w + 8 + sun_dn_w + 7 + sun_up_w)
     *   place_x   = 11 + brand_w + 7
     *   slot_w    = sun_up_x - 7 - place_x
     *
     * With the shipped Montserrat 8/10 (adv_w sums from the font data, not
     * guessed): brand "ChronoLink" 47.4, date "Wed 30 Sep 2026" 88.2, sun
     * "<LV_SYMBOL_UP/DOWN> 12:59 PM" 54.6 each -> sun_up_x = 480 - (11 + 88 +
     * 8 + 55 + 7 + 55) = 256, place_x = 11 + 47 + 7 = 65 and the slot is
     * 256 - 7 - 65 = 184 px. The exact lv_txt_get_size() figures (kerning
     * included) are what the code uses and are logged at init (`place=<w>/<slot>`
     * in the "solar prayer panel built" line). The label is created EMPTY and
     * HIDDEN: ui_prayer_face_update_place() shows it with svc_config's
     * location_name VERBATIM (no case fold, no trimming) and a longer string
     * clips at the slot (LV_LABEL_LONG_CLIP). An unset location leaves the
     * label hidden -- never a blank or "--". */
    const lv_coord_t sun_up_x =
        FACE_PANEL_W - (FACE_PAD_X + s_date_w + FACE_HEAD_DATE_GAP +
                        s_sun_dn_w + FACE_SUN_GAP + s_sun_up_w);
    const lv_coord_t place_x = FACE_PAD_X + s_brand_w + FACE_HEAD_GAP;
    s_place_slot_w = sun_up_x - FACE_HEAD_GAP - place_x;
    if (s_place_slot_w < 0) {
        s_place_slot_w = 0;
    }
    s_place = face_make_label(s_head, FACE_FONT_TINY, FACE_COLOR_MUTED, "");
    if (s_place == NULL) {
        return face_abort(scr, "header place");
    }
    lv_label_set_long_mode(s_place, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_place, s_place_slot_w);
    lv_obj_align(s_place, LV_ALIGN_TOP_LEFT, place_x, 6);
    lv_obj_add_flag(s_place, LV_OBJ_FLAG_HIDDEN);
    s_place_shown = false;
    s_place_w = 0;
    s_place_text[0] = '\0';

    /* .p-zawal: the magenta pill, created HIDDEN, shown only by
     * face_apply_zawal_pill() while the zawal guard is open. It follows the
     * brand + place group (face_header_pill_place()). */
    s_zawal_pill = face_make_label(s_head, FACE_FONT_TINY, 0x2A0714u,
                                   "Zawal \u2022 no prayer");
    if (s_zawal_pill == NULL) {
        return face_abort(scr, "zawal pill");
    }
    lv_obj_set_style_bg_color(s_zawal_pill, lv_color_hex(FACE_COLOR_MAGENTA),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_zawal_pill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_zawal_pill, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_zawal_pill, 5, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_zawal_pill, 1, LV_PART_MAIN);
    lv_obj_add_flag(s_zawal_pill, LV_OBJ_FLAG_HIDDEN);
    s_zawal_shown = false;
    face_header_pill_place();

    /* Right-hand slots, right-aligned: the Gregorian date, then sunset and
     * sunrise to its left, each in the slot measured by face_header_measure()
     * so the three never collide. */
    s_date_greg = face_make_label(s_head, FACE_FONT_SMALL, FACE_COLOR_PAPER,
                                  FACE_DATE_PLACEHOLDER);
    if (s_date_greg == NULL) {
        return face_abort(scr, "Gregorian date label");
    }
    lv_obj_align(s_date_greg, LV_ALIGN_TOP_RIGHT, -FACE_PAD_X, 5);

    s_sun_down = face_make_label(s_head, FACE_FONT_SMALL, FACE_COLOR_AMBER,
                                 LV_SYMBOL_DOWN " " FACE_TIME_PLACEHOLDER);
    if (s_sun_down == NULL) {
        return face_abort(scr, "sunset label");
    }
    lv_obj_align(s_sun_down, LV_ALIGN_TOP_RIGHT,
                 -(FACE_PAD_X + s_date_w + FACE_HEAD_DATE_GAP), 5);

    s_sun_up = face_make_label(s_head, FACE_FONT_SMALL, FACE_COLOR_TWILIGHT,
                               LV_SYMBOL_UP " " FACE_TIME_PLACEHOLDER);
    if (s_sun_up == NULL) {
        return face_abort(scr, "sunrise label");
    }
    lv_obj_align(s_sun_up, LV_ALIGN_TOP_RIGHT,
                 -(FACE_PAD_X + s_date_w + FACE_HEAD_DATE_GAP + s_sun_dn_w +
                   FACE_SUN_GAP), 5);

    /* --- Solar arc strip: y=22, 480x66, ONE custom-drawn object ---------- */
    s_arc = face_make_box(scr, FACE_PANEL_W, FACE_ARC_H);
    if (s_arc == NULL) {
        return face_abort(scr, "solar arc strip");
    }
    lv_obj_align(s_arc, LV_ALIGN_TOP_LEFT, 0, FACE_ARC_TOP);
    lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_arc, face_arc_draw, LV_EVENT_DRAW_MAIN, NULL);

    /* --- Clock block: y=88, 84 px ---------------------------------------- */
    s_clock_hm = face_make_label(scr, FACE_FONT_CLOCK, FACE_COLOR_PAPER,
                                 "--:--");
    if (s_clock_hm == NULL) {
        return face_abort(scr, "clock label");
    }
    s_clock_ss = face_make_label(scr, FACE_FONT_SEC, FACE_COLOR_GOLD, "--");
    if (s_clock_ss == NULL) {
        return face_abort(scr, "seconds label");
    }
    s_clock_ap = face_make_label(scr, FACE_FONT_BODY, FACE_COLOR_MUTED, "AM");
    if (s_clock_ap == NULL) {
        return face_abort(scr, "meridiem label");
    }
    snprintf(s_hm_text, sizeof s_hm_text, "--:--");
    snprintf(s_ss_text, sizeof s_ss_text, "--");
    snprintf(s_ap_text, sizeof s_ap_text, "AM");
    /* The three columns get their fixed slots here and never move again. */
    face_clock_layout();

    /* Hijri line directly under the clock (tools/face1.html:471-474): its own
     * line, the year and "AH" in gold -- the spec's headline. The label is
     * clipped at the moon block's left edge so a long month name cannot run
     * under the dial. */
    s_hijri = face_make_label(scr, FACE_FONT_HIJRI, FACE_COLOR_PAPER,
                              FACE_HIJRI_PLACEHOLDER);
    if (s_hijri == NULL) {
        return face_abort(scr, "Hijri date label");
    }
    lv_label_set_recolor(s_hijri, true);
    lv_obj_set_width(s_hijri, FACE_MOON_X - FACE_CLOCK_X - 6);
    lv_label_set_long_mode(s_hijri, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_hijri, LV_ALIGN_TOP_LEFT, FACE_CLOCK_X,
                 FACE_CLOCK_HM_Y + FACE_HIJRI_DY);
    snprintf(s_hijri_text, sizeof s_hijri_text, FACE_HIJRI_PLACEHOLDER);

    /* --- Moon block: 154 px on the right of the clock row ---------------- */
    /* The disc is ONE plain transparent box painted by face_moon_draw() on
     * LV_EVENT_DRAW_MAIN -- the same custom-draw pattern as the solar arc
     * strip. No lv_arc (the ring read as a sliver at high illumination), no
     * lv_canvas, no image, no new font: the callback draws the dark disc with
     * its rim and then the lit region. 50x50 at the strip's own position, so
     * the strip height and the three text lines do not move. */
    s_moon_dial = face_make_box(scr, FACE_MOON_SIZE, FACE_MOON_SIZE);
    if (s_moon_dial == NULL) {
        return face_abort(scr, "moon dial");
    }
    lv_obj_align(s_moon_dial, LV_ALIGN_TOP_LEFT, FACE_MOON_X, FACE_MOON_TOP);
    lv_obj_clear_flag(s_moon_dial, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_moon_dial, face_moon_draw, LV_EVENT_DRAW_MAIN, NULL);

    s_moon_l1 = face_make_label(scr, FACE_FONT_MED, FACE_COLOR_PAPER,
                                "Moon: --");
    if (s_moon_l1 == NULL) {
        return face_abort(scr, "moon percent label");
    }
    lv_label_set_recolor(s_moon_l1, true);
    lv_obj_set_width(s_moon_l1, FACE_MOON_TEXT_W);
    lv_label_set_long_mode(s_moon_l1, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_moon_l1, LV_ALIGN_TOP_LEFT, FACE_MOON_TEXT_X,
                 FACE_MOON_TOP + FACE_MOON_L1_DY);

    s_moon_l2 = face_make_label(scr, FACE_FONT_TINY, FACE_COLOR_MUTED, "--");
    if (s_moon_l2 == NULL) {
        return face_abort(scr, "moon phase label");
    }
    lv_obj_set_width(s_moon_l2, FACE_MOON_TEXT_W);
    lv_label_set_long_mode(s_moon_l2, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_moon_l2, LV_ALIGN_TOP_LEFT, FACE_MOON_TEXT_X,
                 FACE_MOON_TOP + FACE_MOON_L2_DY);

    s_moon_l3 = face_make_label(scr, FACE_FONT_TINY, FACE_COLOR_SLATE, "--");
    if (s_moon_l3 == NULL) {
        return face_abort(scr, "moon day label");
    }
    lv_obj_set_width(s_moon_l3, FACE_MOON_TEXT_W);
    lv_label_set_long_mode(s_moon_l3, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_moon_l3, LV_ALIGN_TOP_LEFT, FACE_MOON_TEXT_X,
                 FACE_MOON_TOP + FACE_MOON_L3_DY);

    /* --- Sensor row: y=172, 22 px (.p-sensrow) ---------------------------- */
    s_sens_row = face_make_box(scr, FACE_CONTENT_W, FACE_SENS_H);
    if (s_sens_row == NULL) {
        return face_abort(scr, "sensor row");
    }
    lv_obj_align(s_sens_row, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_SENS_TOP);

    /* The chips: created HIDDEN -- a chip is only shown by a reading that
     * passed the range test (never a fake "0.0"). Recolor carries the key in
     * slate and the value in the chip's colour. */
    s_chip_temp = face_make_label(s_sens_row, FACE_FONT_SMALL, FACE_COLOR_CYAN,
                                  "#93A6C4 TEMP#");
    if (s_chip_temp == NULL) {
        return face_abort(scr, "temperature chip");
    }
    lv_label_set_recolor(s_chip_temp, true);
    lv_obj_set_style_bg_color(s_chip_temp,
                              lv_color_hex(FACE_COLOR_CHIP_TEMP_BG),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_chip_temp, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_chip_temp, FACE_CHIP_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_chip_temp, FACE_CHIP_PAD_H, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_chip_temp, FACE_CHIP_PAD_V, LV_PART_MAIN);
    lv_obj_align(s_chip_temp, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(s_chip_temp, LV_OBJ_FLAG_HIDDEN);
    s_temp_text[0] = '\0';

    s_chip_hum = face_make_label(s_sens_row, FACE_FONT_SMALL, FACE_COLOR_GREEN,
                                 "#93A6C4 HUM#");
    if (s_chip_hum == NULL) {
        return face_abort(scr, "humidity chip");
    }
    lv_label_set_recolor(s_chip_hum, true);
    lv_obj_set_style_bg_color(s_chip_hum, lv_color_hex(FACE_COLOR_CHIP_HUM_BG),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_chip_hum, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_chip_hum, FACE_CHIP_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_chip_hum, FACE_CHIP_PAD_H, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_chip_hum, FACE_CHIP_PAD_V, LV_PART_MAIN);
    lv_obj_align(s_chip_hum, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(s_chip_hum, LV_OBJ_FLAG_HIDDEN);
    s_hum_text[0] = '\0';
    s_temp_shown = false;
    s_hum_shown = false;

    /* Right-hand group, EXACTLY as wide as its visible children and
     * right-aligned: the status pill, then the speaker glyph and the lamp dot
     * (both HIDDEN until their source reports). The width is never
     * LV_SIZE_CONTENT: LVGL 8.3 cannot grow a content-sized flex box whose
     * children are pinned to the row's right edge, and the pill's left 23 px
     * were clipped away as a result (the full story is in
     * face_sens_group_size(), which owns the width from here on -- and which
     * face_sens_visibility() re-runs after every indicator show/hide). It is
     * created with the pill's own width, the both-indicators-hidden state. */
    s_sens_right = face_make_box(s_sens_row, s_pill_w, FACE_SENS_H);
    if (s_sens_right == NULL) {
        return face_abort(scr, "status group");
    }
    lv_obj_align(s_sens_right, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_flex_flow(s_sens_right, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_sens_right, FACE_SENS_GAP, LV_PART_MAIN);
    lv_obj_set_flex_align(s_sens_right, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* The pill: a flex box with the badge and the status sentence
     * (.p-status). Its colours move with the state (face_apply_pill); its SIZE
     * does not: the pill is exactly as wide as its fixed badge slot plus the
     * budget-sized sentence slot (face_pill_measure()), so the group's
     * right-hand neighbours -- the speaker glyph and the lamp dot -- hold one
     * x for the whole boot. */
    s_pill = face_make_box(s_sens_right, s_pill_w, LV_SIZE_CONTENT);
    if (s_pill == NULL) {
        return face_abort(scr, "status pill");
    }
    lv_obj_set_style_bg_color(s_pill, lv_color_hex(FACE_COLOR_PILL_BG),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pill, FACE_PILL_BORDER_W, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_pill, lv_color_hex(FACE_COLOR_LINE),
                                  LV_PART_MAIN);
    lv_obj_set_style_border_opa(s_pill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_pill, FACE_PILL_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_pill, FACE_PILL_PAD_H, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_pill, FACE_PILL_PAD_V, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_pill, FACE_SENS_GAP, LV_PART_MAIN);
    lv_obj_set_flex_align(s_pill, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    s_badge = face_make_label(s_pill, FACE_FONT_TINY, FACE_COLOR_MUTED,
                              FACE_BADGE_PLACEHOLDER);
    if (s_badge == NULL) {
        return face_abort(scr, "status badge");
    }
    lv_obj_set_style_bg_color(s_badge, lv_color_hex(FACE_COLOR_BADGE_BG),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_badge, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_badge, FACE_BADGE_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_badge, FACE_BADGE_PAD_H, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_badge, FACE_BADGE_PAD_V, LV_PART_MAIN);
    /* Fixed slot, text centred in it: "NEXT" and "ELAPSED" are drawn in the
     * same 51 px slot (39 px of text + 2 x 6 pad + 2 x 0 border), so the
     * status sentence never shifts when the badge word changes. CLIP (no wrap,
     * no scroll) and the slot is the widest word; the height is explicit for
     * the same reason as the clock labels -- a SIZE_CONTENT height re-lays-out
     * the pill on every badge change. The badge carries no border (.p-badge
     * has none), so its box is the background fill and the 6 px pad is what
     * keeps the glyphs off that edge. */
    lv_obj_set_size(s_badge, s_badge_slot_w,
                    FACE_FONT_TINY->line_height + 2 * FACE_BADGE_PAD_V);
    lv_label_set_long_mode(s_badge, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_badge, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    snprintf(s_badge_text, sizeof s_badge_text, FACE_BADGE_PLACEHOLDER);

    s_status = face_make_label(s_pill, FACE_FONT_MED, FACE_COLOR_PAPER,
                               FACE_STATUS_PLACEHOLDER);
    if (s_status == NULL) {
        return face_abort(scr, "status sentence");
    }
    lv_label_set_recolor(s_status, true);
    /* Fixed slot, text left-aligned in it: the sentence is drawn from the
     * badge's right edge and the air a short sentence leaves collects at the
     * pill's right end, never between the two labels. The width is the row's
     * budget from face_pill_measure() (never narrower than the widest of the
     * six strings it measures), the height one line: this label is rewritten
     * once a second (the countdown), so it must not re-lay-out the pill per
     * tick. */
    lv_obj_set_size(s_status, s_status_slot_w, FACE_FONT_MED->line_height);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    snprintf(s_status_text, sizeof s_status_text, FACE_STATUS_PLACEHOLDER);

    /* The speaker glyph and the lamp dot: HIDDEN is the resting state, so a
     * board without the feature (or a service not yet started) draws nothing.
     * They sit after the pill inside the right-hand flex group. */
    s_ind_audio = face_make_label(s_sens_right, FACE_FONT_SYMBOL,
                                  FACE_COLOR_MUTED, "");
    if (s_ind_audio == NULL) {
        return face_abort(scr, "speaker indicator");
    }
    lv_obj_add_flag(s_ind_audio, LV_OBJ_FLAG_HIDDEN);
    /* One fixed slot, the wider of the two glyphs (s_spk_w, from
     * face_pill_measure()): a content-sized label would make the group's width
     * depend on which symbol is showing, and the pill would slide by the
     * difference on every mute toggle. Centred in the slot; CLIP and not WRAP
     * for the same reason as the badge and the sentence. */
    lv_obj_set_width(s_ind_audio, s_spk_w);
    lv_label_set_long_mode(s_ind_audio, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_ind_audio, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    s_ind_audio_text[0] = '\0';

    s_ind_lamp = face_make_box(s_sens_right, FACE_IND_LAMP_D, FACE_IND_LAMP_D);
    if (s_ind_lamp == NULL) {
        return face_abort(scr, "night-lamp indicator");
    }
    lv_obj_set_style_radius(s_ind_lamp, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_ind_lamp, 2, LV_PART_MAIN);
    lv_obj_set_style_border_opa(s_ind_lamp, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_ind_lamp, lv_color_hex(FACE_COLOR_SLATE),
                                  LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_ind_lamp, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ind_lamp, lv_color_hex(FACE_COLOR_GOLD),
                              LV_PART_MAIN);
    lv_obj_add_flag(s_ind_lamp, LV_OBJ_FLAG_HIDDEN);
    s_lamp_have = false;
    s_lamp_on = false;

    /* Both indicators are created HIDDEN, so this is the group at its
     * narrowest -- the pill alone. First geometry check of the boot (its
     * "sensor row plan (build)" line), after the indicator visibility above is
     * set, as the layout it verifies requires. */
    face_sens_group_size("build");

    /* --- Detail line: y=194, 14 px (.p-sub) ------------------------------- */
    s_sub = face_make_label(scr, FACE_FONT_SMALL, FACE_COLOR_SLATE, "");
    if (s_sub == NULL) {
        return face_abort(scr, "detail line");
    }
    lv_obj_set_width(s_sub, FACE_CONTENT_W);
    lv_label_set_long_mode(s_sub, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_sub, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_SUB_TOP);
    s_sub_text[0] = '\0';

    /* --- Deck: top 214, 458 px wide, five equal cards (.p-cards) ---------- */
    s_deck = face_make_box(scr, FACE_CONTENT_W, FACE_DECK_H_START);
    if (s_deck == NULL) {
        return face_abort(scr, "deck");
    }
    lv_obj_align(s_deck, LV_ALIGN_TOP_LEFT, FACE_PAD_X, FACE_DECK_TOP);
    lv_obj_set_flex_flow(s_deck, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_deck, FACE_CARD_GAP, LV_PART_MAIN);
    lv_obj_set_flex_align(s_deck, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    for (unsigned i = 0; i < (unsigned)SVC_CONFIG_PRAYER_COUNT; i++) {
        lv_obj_t *card = lv_obj_create(s_deck);
        if (card == NULL) {
            return face_abort(scr, "prayer card");
        }
        lv_obj_set_height(card, lv_pct(100));
        lv_obj_set_flex_grow(card, 1);
        lv_obj_set_style_bg_color(card, lv_color_hex(FACE_COLOR_CARD_BG),
                                  LV_PART_MAIN);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_NONE, LV_PART_MAIN);
        lv_obj_set_style_bg_grad_color(card, lv_color_hex(FACE_COLOR_CARD_BG),
                                       LV_PART_MAIN);
        lv_obj_set_style_border_color(card, lv_color_hex(FACE_COLOR_LINE),
                                      LV_PART_MAIN);
        lv_obj_set_style_border_opa(card, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(card, FACE_CARD_BORDER_REST,
                                      LV_PART_MAIN);
        lv_obj_set_style_radius(card, FACE_CARD_RADIUS, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(card, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(card, 0, LV_PART_MAIN);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        s_card[i] = card;

        /* The name (M8, muted; gold when next, dark on the active card). */
        s_card_name[i] = face_make_label(card, FACE_FONT_TINY,
                                         FACE_COLOR_MUTED, s_prayer_name[i]);
        if (s_card_name[i] == NULL) {
            return face_abort(scr, "card name label");
        }
        lv_obj_align(s_card_name[i], LV_ALIGN_TOP_MID, 0,
                     FACE_CARD_NAME_Y_START);

        /* The primary row: the adhan at M24 in the start-only deck, the jamat
         * at M16 in the iqamah deck (face_apply_layout_mode moves the font,
         * the row and the text). pad_all 0 and CLIP so an overshoot is a cut
         * on the glass, never a wrapped second line inside the card. */
        s_card_prim[i] = face_make_label(card, FACE_FONT_CARD,
                                         FACE_COLOR_PAPER, FACE_HM_PLACEHOLDER);
        if (s_card_prim[i] == NULL) {
            return face_abort(scr, "card time label");
        }
        lv_obj_set_style_pad_all(s_card_prim[i], 0, LV_PART_MAIN);
        lv_label_set_long_mode(s_card_prim[i], LV_LABEL_LONG_CLIP);
        lv_obj_align(s_card_prim[i], LV_ALIGN_TOP_MID, 0,
                     FACE_CARD_PRIM_Y_START);
        snprintf(s_card_prim_text[i], sizeof s_card_prim_text[i],
                 FACE_HM_PLACEHOLDER);

        /* The secondary row: the state word at M8 in the start-only deck, the
         * "start <t>" row at M14 in the iqamah deck. */
        s_card_sec[i] = face_make_label(card, FACE_FONT_TINY,
                                        FACE_COLOR_SLATE,
                                        FACE_BADGE_PLACEHOLDER);
        if (s_card_sec[i] == NULL) {
            return face_abort(scr, "card secondary label");
        }
        lv_obj_set_style_pad_all(s_card_sec[i], 0, LV_PART_MAIN);
        lv_label_set_long_mode(s_card_sec[i], LV_LABEL_LONG_CLIP);
        lv_obj_align(s_card_sec[i], LV_ALIGN_TOP_MID, 0,
                     FACE_CARD_SEC_Y_START);
        snprintf(s_card_sec_text[i], sizeof s_card_sec_text[i],
                 FACE_BADGE_PLACEHOLDER);
    }
    s_card_state_set = false;

    /* --- Footer: y=288, 32 px (.p-foot) ----------------------------------- */
    s_foot = face_make_box(scr, FACE_PANEL_W, FACE_FOOT_H);
    if (s_foot == NULL) {
        return face_abort(scr, "footer");
    }
    lv_obj_align(s_foot, LV_ALIGN_TOP_LEFT, 0, FACE_FOOT_TOP);
    lv_obj_set_style_bg_color(s_foot, lv_color_hex(FACE_COLOR_FOOT_BG),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_foot, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_side(s_foot, LV_BORDER_SIDE_TOP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_foot, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_foot, lv_color_hex(FACE_COLOR_LINE),
                                  LV_PART_MAIN);
    lv_obj_set_style_border_opa(s_foot, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_foot, FACE_PAD_X, LV_PART_MAIN);

    s_meals = face_make_label(s_foot, FACE_FONT_SMALL, FACE_COLOR_SLATE, "");
    if (s_meals == NULL) {
        return face_abort(scr, "footer meals");
    }
    lv_label_set_recolor(s_meals, true);
    lv_obj_align(s_meals, LV_ALIGN_TOP_LEFT, 0, FACE_FOOT_MEALS_Y);
    s_meals_text[0] = '\0';

    s_foot_st = face_make_label(s_foot, FACE_FONT_SMALL, FACE_COLOR_MUTED,
                                FACE_BADGE_PLACEHOLDER);
    if (s_foot_st == NULL) {
        return face_abort(scr, "footer status");
    }
    lv_obj_align(s_foot_st, LV_ALIGN_TOP_RIGHT, 0, FACE_FOOT_MEALS_Y);
    snprintf(s_foot_st_text, sizeof s_foot_st_text, FACE_BADGE_PLACEHOLDER);

    s_bar = lv_bar_create(s_foot);
    if (s_bar == NULL) {
        return face_abort(scr, "footer progress bar");
    }
    lv_obj_set_size(s_bar, FACE_CONTENT_W, FACE_FOOT_BAR_H);
    lv_obj_align(s_bar, LV_ALIGN_TOP_LEFT, 0, FACE_FOOT_BAR_Y);
    lv_bar_set_range(s_bar, 0, 1000);
    lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_pad_all(s_bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(FACE_COLOR_PROG_BG),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(FACE_COLOR_TWILIGHT),
                              LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(s_bar, lv_color_hex(FACE_COLOR_GOLD),
                                   LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(s_bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_INDICATOR);

    /* Start in the deck this boot asked for (the tree above is the start-only
     * geometry; an iqamah boot restyles the five cards here), then write the
     * empty snapshot (placeholders, no jamat valid) and the placeholder
     * status. */
    face_apply_layout_mode(mode);
    face_apply_times();
    face_refresh();

    s_screen = scr;
    s_owner = xTaskGetCurrentTaskHandle();
    s_built = true;

    face_log_screen_identity(scr, disp, s_clock_hm);
    ESP_LOGI(TAG, "solar prayer panel built: header %d, arc %d..%d, clock %d "
                  "px (spec 44), Hijri %d px, moon %d px, deck %d/%d px, "
                  "footer %d; header slots brand=%d date=%d sun=%d+%d "
                  "place=%d/%d pill=%d; board: "
                  "SHT4x=%d, BME280=%d, I2S DOUT=%d, WS2812B DIN=%d",
             (int)FACE_HEAD_H, (int)FACE_ARC_TOP, (int)(FACE_ARC_TOP + FACE_ARC_H),
             (int)40, (int)14, (int)FACE_MOON_SIZE, (int)FACE_DECK_H_START,
             (int)FACE_DECK_H_IQ, (int)FACE_FOOT_H, (int)s_brand_w,
             (int)s_date_w, (int)s_sun_up_w, (int)s_sun_dn_w,
             (int)s_place_w, (int)s_place_slot_w, (int)s_zawal_w,
             (int)PDL_HAS_SENSOR_SHT4X, (int)PDL_HAS_SENSOR_BME280,
             (int)PDL_PIN_I2S_DOUT, (int)PDL_PIN_WS2812B_DIN);
    ESP_LOGI(TAG, "face layout: requested %s, drawn %s",
             ui_face_mode_name(s_requested_mode),
             ui_face_mode_name(s_layout_mode));
    face_log_fit();
    face_log_heap();
    return ESP_OK;
}

/* --- Updates (called from the LVGL task only) ----------------------------- */

/* Show or hide ONE member of the sensor row -- a sensor chip, the speaker
 * glyph, the lamp dot -- and re-size the right-hand group in the same step.
 * The group's width is the sum of its visible children, so every toggle has to
 * re-run face_sens_group_size(); routing every show/hide through here is what
 * makes that impossible to forget at a call site. Returns true when the flag
 * actually changed (a no-op poll costs nothing and logs nothing); `why` names
 * the caller in the geometry line. */
static bool face_sens_visibility(lv_obj_t *obj, bool show, const char *why)
{
    if (obj == NULL) {
        return false;
    }
    const bool hidden = lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);
    if (hidden == !show) {
        return false;   /* already in the requested state: nothing moves */
    }
    if (show) {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
    face_sens_group_size(why);
    return true;
}

/* Show or hide one label chip (a sensor chip or the speaker glyph). Hidden is
 * the resting state for "no reading": created hidden, un-hidden only by a
 * value that passed the range test. The cache is cleared on every transition
 * so the first reading after a hidden period is always drawn. The flag itself
 * is toggled by face_sens_visibility(), which also re-sizes the group. */
static void face_update_chip(lv_obj_t *chip, char *cache, size_t cache_sz,
                             bool show, const char *text, const char *why)
{
    if (chip == NULL) {
        return;
    }
    if (!show) {
        face_sens_visibility(chip, false, why);
        cache[0] = '\0';
        return;
    }
    if (face_sens_visibility(chip, true, why)) {
        cache[0] = '\0';
    }
    face_set_text(chip, cache, cache_sz, text);
}

/* The night-lamp indicator (a drawn dot -- no moon glyph is in the shipped
 * Montserrat subsets): HIDDEN when the lamp is not configured on this board
 * or svc_led has not started (have_lamp false -- "do not render an off state
 * for a feature that does not exist"), a dim outline when the lamp is
 * configured and dark, filled gold when svc_led says commanded_on. The caller
 * passes the state; nothing here reads a service. The pair is cached so a
 * repeating 1 s poll restyles nothing. */
static void face_update_lamp(bool have_lamp, bool lamp_on)
{
    if (s_ind_lamp == NULL) {
        return;
    }
    if (!have_lamp) {
        face_sens_visibility(s_ind_lamp, false, "lamp");
        s_lamp_have = false;
        s_lamp_on = false;
        return;
    }
    if (!s_lamp_have || s_lamp_on != lamp_on) {
        if (lamp_on) {
            lv_obj_set_style_bg_opa(s_ind_lamp, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_bg_color(s_ind_lamp, lv_color_hex(FACE_COLOR_GOLD),
                                      LV_PART_MAIN);
            lv_obj_set_style_border_color(s_ind_lamp,
                                          lv_color_hex(FACE_COLOR_GOLD),
                                          LV_PART_MAIN);
        } else {
            lv_obj_set_style_bg_opa(s_ind_lamp, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_border_color(s_ind_lamp,
                                          lv_color_hex(FACE_COLOR_SLATE),
                                          LV_PART_MAIN);
        }
        s_lamp_have = true;
        s_lamp_on = lamp_on;
    }
    /* Un-hide through the wrapper: the group grows by the gap and the dot, and
     * face_sens_group_size() re-sizes it before the next layout pass paints. */
    face_sens_visibility(s_ind_lamp, true, "lamp");
}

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

    /* The three clock labels, 12-hour, seconds on the HH:MM baseline. */
    char hm[FACE_CLOCK_HM_MAX];
    char ss[FACE_CLOCK_SS_MAX];
    char ap[FACE_CLOCK_AP_MAX];
    if (!face_clock_format(&local, hm, sizeof hm, ss, sizeof ss, ap,
                           sizeof ap)) {
        ESP_LOGE(TAG, "strftime could not format the clock for epoch %lu",
                 (unsigned long)epoch_sec);
        return ESP_FAIL;
    }
    /* Text only. The three labels were given their fixed slots at init
     * (face_clock_layout()) and are never aligned or re-measured again, so
     * "9:05" becoming "10:05" cannot move the seconds or the meridiem: the
     * slot absorbs the 51 px the hour field can travel. face_set_text() skips
     * the write when the string is unchanged, so the seconds label is written
     * once a second and the HH:MM label only when the minute turns. */
    face_set_text(s_clock_hm, s_hm_text, sizeof s_hm_text, hm);
    face_set_text(s_clock_ss, s_ss_text, sizeof s_ss_text, ss);
    face_set_text(s_clock_ap, s_ap_text, sizeof s_ap_text, ap);

    /* The local time-of-day the status machine compares the windows against,
     * from the same broken-down value the clock was formatted from, so the
     * status and the clock can never disagree about what time it is. */
    s_now_tod = (uint32_t)local.tm_hour * 3600u +
                (uint32_t)local.tm_min * 60u + (uint32_t)local.tm_sec;
    s_now_ok = true;

    /* The local date the clock just printed, as yyyymmdd (the moon block's own
     * key, and the reference the Hijri line's civil-date fallback compares a
     * pushed pair against). */
    s_now_ymd = (uint32_t)(local.tm_year + 1900) * 10000u +
                (uint32_t)(local.tm_mon + 1) * 100u + (uint32_t)local.tm_mday;

    /* The Gregorian date, the header's right-hand slot ("%a %d %b %Y"). */
    char dbuf[FACE_DATE_MAX];
    if (strftime(dbuf, sizeof dbuf, "%a %d %b %Y", &local) == 0) {
        ESP_LOGE(TAG, "strftime could not format the date for epoch %lu",
                 (unsigned long)epoch_sec);
    } else {
        face_set_text(s_date_greg, s_greg_text, sizeof s_greg_text, dbuf);
    }

    /* The moon block follows the local date; it recomputes only on a change. */
    face_moon_update(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);

    /* The Hijri line follows the ASTRONOMICAL sunset, not the civil midnight:
     * two cached strings, one compare against sunset_sec, one strcmp on the
     * label -- the roll lands within one 200 ms poll of the boundary (see
     * face_hijri_pick()). This is the only per-poll Hijri work. */
    face_hijri_apply();

    /* Either the time or the payload arriving can change the answer, so the
     * status, the cards, the Zawal pill and the arc are re-derived here, on
     * every poll. */
    face_refresh();
    return ESP_OK;
}

esp_err_t ui_prayer_face_update_hijri(const ui_prayer_face_hijri_t *today,
                                      const ui_prayer_face_hijri_t *after_sunset)
{
    if (today == NULL || after_sunset == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_built) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!face_on_owner_task(__func__)) {
        return ESP_ERR_INVALID_STATE;
    }

    /* The fallback's reference is the date the clock printed when the pair
     * arrived, and a push always starts a fresh civil day: the turn is not yet
     * taken. (The pair can be identical to the last one -- the port re-pushes
     * on a date or offset change -- so this runs before the equality exit.) */
    s_hijri_fb_ymd = s_now_ymd;
    s_hijri_civil_turned = false;

    /* The port pushes on a date / offset / method change, not on a timer, so
     * the same pair is common (a svc_config poll that saw no change still
     * passes the same two days): render only when one of the twelve fields
     * differs. A struct memcmp would compare padding. */
    if (s_hijri_pair_set && s_hijri_day[0].valid == today->valid &&
        s_hijri_day[1].valid == after_sunset->valid &&
        s_hijri_day[0].year == today->year &&
        s_hijri_day[1].year == after_sunset->year &&
        s_hijri_day[0].month == today->month &&
        s_hijri_day[1].month == after_sunset->month &&
        s_hijri_day[0].day == today->day &&
        s_hijri_day[1].day == after_sunset->day &&
        memcmp(s_hijri_day[0].month_short, today->month_short,
               sizeof today->month_short) == 0 &&
        memcmp(s_hijri_day[1].month_short, after_sunset->month_short,
               sizeof after_sunset->month_short) == 0 &&
        memcmp(s_hijri_day[0].month_full, today->month_full,
               sizeof today->month_full) == 0 &&
        memcmp(s_hijri_day[1].month_full, after_sunset->month_full,
               sizeof after_sunset->month_full) == 0) {
        return ESP_OK;
    }

    s_hijri_day[0] = *today;
    s_hijri_day[1] = *after_sunset;
    face_hijri_render(&s_hijri_day[0], s_hijri_str[0], sizeof s_hijri_str[0]);
    face_hijri_render(&s_hijri_day[1], s_hijri_str[1], sizeof s_hijri_str[1]);
    s_hijri_pair_set = true;
    s_hijri_shown = -1;
    ESP_LOGI(TAG, "hijri pair: civil-date \"%s\", after-sunset \"%s\" "
                  "(offset %+d, clock date %lu)", s_hijri_str[0],
             s_hijri_str[1], (int)s_hijri_offset,
             (unsigned long)s_now_ymd);

    /* The two sides of the offset-0 check, then the variant on the glass (the
     * sunset may already have passed today: a boot after maghrib starts on the
     * after-sunset day, not the civil one). */
    face_hijri_check_skew();
    face_hijri_apply();
    return ESP_OK;
}

esp_err_t ui_prayer_face_set_hijri_offset(int8_t offset_days)
{
    if (!s_built) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!face_on_owner_task(__func__)) {
        return ESP_ERR_INVALID_STATE;
    }

    /* The range svc_config_set_hijri_offset() enforces (-3..+3): a value from
     * anywhere else is clamped here and logged once, never silently kept. */
    if (offset_days < -3 || offset_days > 3) {
        const int8_t clamped = (offset_days < -3) ? -3 : 3;
        if (!s_hijri_clamp_logged) {
            s_hijri_clamp_logged = true;
            ESP_LOGW(TAG, "hijri offset %+d outside -3..+3: clamped to %+d "
                          "(logged once)", (int)offset_days, (int)clamped);
        }
        offset_days = clamped;
    }
    if (s_hijri_offset_set && s_hijri_offset == offset_days) {
        return ESP_OK;
    }
    s_hijri_offset = offset_days;
    s_hijri_offset_set = true;
    ESP_LOGI(TAG, "hijri sighting offset %+d (display only: the pushed pair "
                  "already carries it)", (int)s_hijri_offset);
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

    /* Keep the snapshot: the status and the arc are re-derived from it on
     * every clock poll (5 a second) and the payload changes once a day. */
    s_times = *times;

    /* Usable = every adhan time and every window end is a real number, and
     * each window ends after it starts. A sentinel anywhere means the payload
     * cannot drive the cards, the arc or the state machine: the labels stay on
     * their placeholders and the sentinel is never rendered. */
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
                      "window empty): labels stay on their placeholders "
                      "(logged once)", (int)s_times.valid);
    }

    /* The deck follows the snapshot: an iqamah boot degrades to the start-only
     * deck when no jamat is valid (face_layout_choose, one warning) and comes
     * back when a later snapshot carries a valid jamat. Before face_apply_times
     * and face_refresh, which both read s_layout_mode. */
    face_apply_layout_mode(face_layout_choose());

    face_apply_times();
    face_refresh();

    /* The sunset the Hijri line rolls on arrives with the snapshot, and the
     * snapshot's own hijri_* fields are the offset-0 consistency check's
     * second opinion: both are evaluated here, once per snapshot. */
    face_hijri_check_skew();
    face_hijri_apply();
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

    /* A reading the part cannot produce is not a reading (BME280: -40..85 C;
     * SHT4x: -45..125 C, 0..100 %RH). NaN fails both comparisons. The bool --
     * not the value -- decides whether a chip is drawn: a chip reading "0.0 C"
     * would be a lie about the room. */
    if (have_temp_c &&
        !(temp_c >= FACE_TEMP_MIN_C && temp_c <= FACE_TEMP_MAX_C)) {
        have_temp_c = false;
    }
    if (have_humidity && !(humidity_pct >= 0.0f && humidity_pct <= 100.0f)) {
        have_humidity = false;
    }

    char buf[FACE_TIME_MAX];
    char text[FACE_CHIP_TEXT_MAX];

    if (have_temp_c) {
        face_format_temp(temp_c, buf, sizeof buf);
        snprintf(text, sizeof text, "#%06X TEMP# %s",
                 (unsigned)FACE_COLOR_SLATE, buf);
        face_update_chip(s_chip_temp, s_temp_text, sizeof s_temp_text, true,
                         text, "temp chip");
    } else {
        face_update_chip(s_chip_temp, s_temp_text, sizeof s_temp_text, false,
                         "", "temp chip");
    }

    if (have_humidity) {
        snprintf(buf, sizeof buf, "%u%%", (unsigned)(humidity_pct + 0.5f));
        snprintf(text, sizeof text, "#%06X HUM# %s",
                 (unsigned)FACE_COLOR_SLATE, buf);
        face_update_chip(s_chip_hum, s_hum_text, sizeof s_hum_text, true,
                         text, "hum chip");
    } else {
        face_update_chip(s_chip_hum, s_hum_text, sizeof s_hum_text, false, "",
                         "hum chip");
    }

    /* Reflow on a visibility change: the temperature chip at the left edge,
     * the humidity chip after it with the spec's 6 px gap when both are shown
     * (tools/face1.html:588: "absent sensors remove their chip"). */
    if (have_temp_c != s_temp_shown || have_humidity != s_hum_shown) {
        if (have_temp_c) {
            lv_obj_align(s_chip_temp, LV_ALIGN_LEFT_MID, 0, 0);
            if (have_humidity) {
                lv_obj_align_to(s_chip_hum, s_chip_temp,
                                LV_ALIGN_OUT_RIGHT_MID, FACE_CHIP_GAP, 0);
            } else {
                lv_obj_align(s_chip_hum, LV_ALIGN_LEFT_MID, 0, 0);
            }
        } else {
            lv_obj_align(s_chip_hum, LV_ALIGN_LEFT_MID, 0, 0);
        }
        s_temp_shown = have_temp_c;
        s_hum_shown = have_humidity;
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

    /* The speaker: LV_SYMBOL_MUTE when the adhan is OFF, else
     * LV_SYMBOL_VOLUME_MAX, through the same show/hide + compare helper the
     * sensor chips use. `have_audio` false hides the glyph: never an "off"
     * speaker for audio the board does not have. */
    face_update_chip(s_ind_audio, s_ind_audio_text, sizeof s_ind_audio_text,
                     have_audio,
                     audio_muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX,
                     "speaker");

    /* The night lamp: a drawn dot, hidden when the lamp is not configured or
     * svc_led has not started (see face_update_lamp). */
    face_update_lamp(have_lamp, lamp_on);

    return ESP_OK;
}

esp_err_t ui_prayer_face_update_place(const char *place)
{
    if (!s_built) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!face_on_owner_task(__func__)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_place == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* NULL or "" = no location configured: the label is HIDDEN -- never a
     * blank and never "--". Anything else is rendered VERBATIM: no trimming,
     * no case folding, no city-only split (the spec does
     * `place.name.split(',')[0]` and lets the header CSS uppercase it; a view
     * does neither to a string it was handed). The copy is bounded only by
     * the label's own buffer, which is SVC_CONFIG_NAME_MAX -- the field's
     * exact capacity, so a configured name is never cut here; the slot clips
     * whatever is wider than it (~184 px with the shipped fonts). */
    if (place == NULL || place[0] == '\0') {
        if (s_place_shown) {
            s_place_shown = false;
            s_place_w = 0;
            s_place_text[0] = '\0';
            lv_obj_add_flag(s_place, LV_OBJ_FLAG_HIDDEN);
            face_header_pill_place();
        }
        return ESP_OK;
    }

    char buf[FACE_PLACE_MAX];
    snprintf(buf, sizeof buf, "%s", place);
    if (s_place_shown && strcmp(s_place_text, buf) == 0) {
        return ESP_OK;
    }

    face_set_text(s_place, s_place_text, sizeof s_place_text, buf);

    /* The pill follows the rendered width: measured with lv_txt_get_size() at
     * the label's own font, clamped to the slot (a clipped name ends where the
     * clip ends). */
    lv_point_t sz;
    lv_txt_get_size(&sz, buf, FACE_FONT_TINY, 0, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    s_place_w = (sz.x > s_place_slot_w) ? s_place_slot_w : sz.x;
    s_place_shown = true;
    lv_obj_clear_flag(s_place, LV_OBJ_FLAG_HIDDEN);
    face_header_pill_place();
    return ESP_OK;
}

#else /* !defined(PDL_UI_BACKEND_LVGL) */

/* Every board except the one that sets PDL_UI_BACKEND_LVGL (today: only
 * pdl_pins_es3c40p.h). An empty translation unit -- the same shape as
 * lvgl_port.c's #else arm. The API is not defined here and nothing on such a
 * board references it, so neither this object nor any LVGL archive member is
 * linked: the V4 image stays the pre-LVGL image byte for byte. */

#endif /* PDL_UI_BACKEND_LVGL */

