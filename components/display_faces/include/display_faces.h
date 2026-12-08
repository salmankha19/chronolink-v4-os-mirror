/*
 * display_faces.h
 *
 * ChronoLink V4 OS -- display face registry (layer 6, MCU-independent)
 *
 * A "face" is a layout of the LCD expressed as display_manager commands. This
 * component owns the layout maths and the pixel plan; it does NOT own the
 * panel, the clock, or the data. It builds dm_frame_t descriptors that the
 * caller (ui_producer) submits, so a face is testable on the host with no HAL,
 * no FreeRTOS and no ESP-IDF: the only thing a face does with a frame is fill
 * its cmds[] array.
 *
 * TWO-TIER RENDERING (the contract every face follows)
 *
 *   bake()  the static chrome -- background, bands, cards, frames, labels,
 *           printed prayer values. Emitted as a small, fixed number of frames
 *           (DF_*_BAKE_FRAMES), each at most DM_MAX_CMDS_PER_FRAME commands.
 *           Called on entry to the face and on every style/data re-bake.
 *
 *   tick()  the live values -- clock, dates, countdown, dial, weather. At most
 *           DF_*_TICK_MAX_CMDS commands, i.e. one frame per second at worst.
 *           Every command paints its own full rectangle (opaque text blits,
 *           full-width bars), so a tick never needs an erase pass.
 *
 * Cost model used by both tiers:
 *   - A text command costs one command regardless of string length, because
 *     DM_CMD_DRAW_TEXT_TINT paints every glyph rect opaquely.
 *   - A primitive costs one command. There is no per-pixel command.
 *   - BLIT_ICON costs one command for the whole bitmap; the bitmap itself is
 *     flash-resident and registered by the caller (display_faces never links
 *     display_manager, so the icon data stays in face_assets.c and the ids are
 *     fixed here).
 *
 * This header deliberately includes display_manager.h only: no svc_config.h,
 * no esp_err.h, no FreeRTOS. The caller maps configuration to the style struct
 * below, which is what keeps the face host-testable.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "display_manager.h"   /* dm_frame_t, DM_MAX_CMDS_PER_FRAME, dm_cmd_* */
#include "hal_gfx.h"           /* hal_gfx_color_t */

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Registry
 *
 * The numeric value is persisted (svc_config key "face_id") and appears in the
 * web portal, so the order is part of the API: append only, never renumber.
 * -------------------------------------------------------------------------- */

typedef enum {
    /* Face 0: parchment masjidal face. Implemented in this component. */
    DISPLAY_FACE_MASJIDAL_PARCHMENT = 0,
    /* Face 1: the original clock face (big H:MM, two date lines, lamp badge).
       NOT implemented here -- ui_producer still owns that layout, because it
       carries the RTC-untrusted banner and the SET button that touch (Slice
       2c) was verified against. It stays selectable so an installer can fall
       back to a face they have already seen. */
    DISPLAY_FACE_CLASSIC            = 1,
    DISPLAY_FACE_COUNT              = 2,
} display_face_id_t;

/* Number of registered faces (== DISPLAY_FACE_COUNT). */
uint8_t display_faces_count(void);

/* Human-readable name for the portal and the on-device control page.
   Returns "?" for an out-of-range id -- never NULL. */
const char *display_faces_name(uint8_t id);

/* True iff this component renders that face. False for DISPLAY_FACE_CLASSIC
   (rendered by ui_producer) and for any out-of-range id, so a caller can fall
   back to the classic path instead of drawing an empty panel. */
bool display_faces_is_implemented(uint8_t id);

/* --------------------------------------------------------------------------
 * Shared face constants
 * -------------------------------------------------------------------------- */

#define DF_PRAYER_COUNT   5      /* Fajr, Dhuhr, Asr, Maghrib, Isha */

/* Sentinel for an INDEX field (uint8_t): "no next prayer". Do not use it for a
   time: 255 is a legal minutes-since-midnight value (04:15). */
#define DF_NONE           0xFF

/* Sentinel for a MINUTE field (uint16_t): "time not available". Distinct from
   DF_NONE on purpose -- see above. */
#define DF_TIME_NONE      0xFFFFu

/* Usable characters in a printed line and in the weather chip. dm_cmd_t's own
   text buffer (DM_MAX_TEXT_LEN = 32) is the hard ceiling; these are the widths
   the layouts are measured against. */
#define DF_LINE_MAX       24
#define DF_CHIP_MAX       18

/* Masjid label ("PRAYER TIMINGS FOR <label>"): 26 printable characters plus
   the NUL, which is exactly what svc_config's masjid_label accepts. The whole
   footer line would be up to 19 + 26 = 45 characters, so face 0 prints it as
   ONE command only when prefix and label fit the 31 usable characters of
   DM_MAX_TEXT_LEN; otherwise it prints the label alone, because a truncated
   mosque name is worse than a bare one. Its staging buffer is therefore sized
   for the 46-byte pair (45 + NUL), not for the command. */
#define DF_MASJID_MAX     27

/* Pills in the hero: sunrise, sunset and the Jumu'ah reminder. A fixed count
   because the hero divides one row between them. */
#define DF_PILL_SUNRISE   0
#define DF_PILL_SUNSET    1
#define DF_PILL_JUMUAH    2
#define DF_PILL_COUNT     3

/* Icon ids. The caller registers the generated bitmaps under these ids with
   display_manager_register_icon(); the face only emits DM_CMD_BLIT_ICON.
   Both are >= 0x0F00 so they cannot collide with an icon set that starts at 1. */
#define DF_ICON_LATTICE_LANDSCAPE 0x0F00u   /* 480 x DF_LATTICE_H */
#define DF_ICON_LATTICE_PORTRAIT  0x0F01u   /* 320 x DF_LATTICE_H */

/* Height of the generated lattice band, in pixels. face_assets.c is generated
   for exactly this height (BAND_H in scripts/gen_face_assets.py, duplicated
   there because the generated bitmap paints its own rectangles). */
#define DF_LATTICE_H      10

/* --------------------------------------------------------------------------
 * Style (bake-time configuration)
 *
 * Colours are bake-time inputs, not tick-time ones: changing parchment, ink or
 * accent colour re-bakes the face (a few frames) instead of repainting every
 * second. That is also why the style lives in svc_config rather than in RAM
 * only -- it survives a reboot.
 * -------------------------------------------------------------------------- */

typedef enum {
    DF_PAPER_CREAM = 0,   /* F4E7D0  default: the face1.html parchment      */
    DF_PAPER_SAND  = 1,   /* E8D8B4  warmer, older paper                     */
    DF_PAPER_SAGE  = 2,   /* DCE3CE  green-grey, cooler                      */
    DF_PAPER_SLATE = 3,   /* DCE2EA  blue-grey, for a dark room              */
    /* Appended (2026-12-06) so the contract's third tone exists without
       renumbering the three indexes a board may already have persisted:
       tools/face1.html offers cream / ivory / sand, and only cream and sand
       were in the table. */
    DF_PAPER_IVORY = 4,   /* F4F0E4 / FDFBF4  the face1.html ivory pair       */
    DF_PAPER_COUNT = 5,
} display_face_paper_t;

typedef enum {
    DF_HIGHLIGHT_EMERALD   = 0,   /* 0F6B4F  default */
    DF_HIGHLIGHT_VERMILION = 1,   /* B03A2E */
    DF_HIGHLIGHT_INDIGO    = 2,   /* 2E4057 */
    DF_HIGHLIGHT_COUNT     = 3,
} display_face_highlight_t;

typedef enum {
    DF_DIAL_VERMILION = 0,   /* C0392B  default: face1.html's red hand */
    DF_DIAL_EMERALD   = 1,   /* 1E7A5A */
    DF_DIAL_BRASS     = 2,   /* B08D3B */
    DF_DIAL_COUNT     = 3,
} display_face_dial_t;

typedef struct {
    uint8_t paper;        /* display_face_paper_t */
    uint8_t highlight;    /* display_face_highlight_t */
    uint8_t dial;         /* display_face_dial_t */
    /* 0..100 %. Scales the PAPER surfaces only (background, cards). Ink, gold
       and the accent colours are left alone: dimming them would either erase a
       label or turn the accent into a different colour. 0 therefore yields a
       dark panel that still shows the design, which is what a bedroom wants at
       02:00. Values above 100 are rejected by svc_config, so this struct never
       carries one; a caller that builds it by hand gets a clamp here. */
    uint8_t brightness;

    /* ----------------------------------------------------------------------
     * Appended 2026-12-06 -- the rest of the tools/face1.html contract.
     *
     * A ZERO-INITIALISED struct is still valid, but it is the MINIMAL style: no
     * lattice bands, no watermark, no weather chip, no iqamah column, no micro
     * labels, no pills, no footer, 12-hour clock, whole-minute dial readout and
     * sizes derived from the panel. That is deliberate -- memset() must not
     * invent a picture -- and it is why every caller that wants the shipped
     * look calls display_face_style_default() (ui_producer fills the fields
     * from svc_config instead, key by key).
     * ---------------------------------------------------------------------- */

    /* Explicit accent colours in RGB565. 0 means "use the `highlight` / `dial`
       palette entry above", which is what a caller predating the contract (and
       every hand-built style) leaves behind. Pure black is not a usable accent,
       so 0 costs nothing and keeps the palette path alive. */
    uint16_t hl_rgb565;      /* highlighted prayer: bar, countdown, accent    */
    uint16_t dial_rgb565;    /* countdown dial ring and sweep hand             */

    /* Typography caps in pixels. 0 == "derive from the panel", i.e. the
       pre-contract look. svc_config validates 28..64 and 10..22; the face still
       clamps to what the geometry allows, so a large cap on a small panel
       shrinks instead of spilling out of its rectangle. */
    uint8_t clock_px;
    uint8_t card_px;

    bool time_24h;        /* false = 12-hour + AM/PM (the shipped default)  */
    bool dial_mmss;       /* false = whole minutes, true = mm:ss            */
    bool micro_labels;    /* ATHAN / IQAMAH captions inside each card        */
    bool iqamah;          /* print the jamat column in each card             */
    bool pills;           /* SUNRISE / SUNSET pills in the hero              */
    bool jumuah;          /* JUMU'AH pill in the hero                        */
    bool weather;         /* weather chip (its text comes from data)         */
    bool lattice;         /* gold lattice bands on the panel edges           */
    bool watermark;       /* faint gold rule inset in the cartouche          */

    /* Footer line, printed verbatim (the face uppercases it). "" = none. */
    char masjid_label[DF_MASJID_MAX];
} display_face_style_t;

/* Fill *s with the shipped look, i.e. the svc_config factory defaults: cream
   paper at full brightness, emerald highlight (0x2E36), vermilion hand
   (0xD943), clock 62 px / card 15 px, 12-hour clock, whole-minute dial, every
   caption and pill on, no masjid label (the caller supplies one -- "" means
   the footer is skipped).

   The defaults live here rather than in svc_config so a host test and the
   device start from the same picture; svc_config duplicates the numbers on
   purpose (a layer-5 service must not include a layer-6 header) and
   ui_producer carries a compile-time check that they still agree.
   Returns false (and leaves *s untouched) on NULL. */
bool display_face_style_default(display_face_style_t *s);

/* --------------------------------------------------------------------------
 * Data (tick-time inputs)
 *
 * Everything a face draws comes through this struct, so a face never calls a
 * service and a host test can feed whatever it likes. Times are minutes since
 * local midnight; DF_NONE means "not available" (no jamat configured for this
 * season, or the prayer does not exist for this date).
 * -------------------------------------------------------------------------- */

typedef struct {
    bool     valid;                 /* false -> draw dashes, never a guess   */
    bool     rtc_untrusted;         /* true -> the face shows its own notice */
    uint8_t  hour24;                /* 0..23                                 */
    uint8_t  minute;                /* 0..59                                 */
    uint8_t  second;                /* 0..59, drives the dial sweep          */

    char     greg_line[DF_LINE_MAX];   /* "Wed 04 Dec 2026", NUL-terminated  */
    char     hijri_line[DF_LINE_MAX];  /* "15 Jumada II 1448"                */

    uint16_t adhan_min[DF_PRAYER_COUNT];  /* minutes since midnight, or DF_NONE */
    uint16_t jamat_min[DF_PRAYER_COUNT];  /* minutes since midnight, or DF_NONE */

    /* The NEXT adhan, which is what the countdown line prints. After Isha it is
       TOMORROW's Fajr (index 0 with next_in_min counted across midnight); the
       face marks that case with "+1d" inside its 7-column name field. It is NOT
       the prayer the highlighted card shows -- that one is the interval the
       panel is in, i.e. the previous index in the cycle. */
    uint8_t  next_idx;              /* 0..DF_PRAYER_COUNT-1, or DF_NONE      */
    uint16_t next_in_min;           /* minutes until that prayer             */
    uint16_t next_span_min;         /* minutes from the previous prayer to it;
                                       0 or 1 -> the progress bar is full     */

    /* Sunrise and sunset, minutes since local midnight, or DF_TIME_NONE. They
       drive the hero's SUNRISE / SUNSET pills, which the bake prints, so they
       belong to the bake key and not to the per-second one. */
    uint16_t sunrise_min;
    uint16_t sunset_min;

    /* Islamic midnight in minutes since local midnight, or DF_TIME_NONE. It is
       where ISHA's interval ENDS (DEFERRED_WORK A1): the bar goes dark at this
       boundary, not at Fajr. May exceed 1440 if midnight falls after 00:00 (25:30
       at 51 N in December), so -- unlike a printed time -- it is NEVER clamped at
       24:00: a consumer comparing it with the clock maps both onto one continuous
       timeline. Tick-time, not printed, so it is not in the bake key. */
    uint16_t midnight_min;

    /* Weather chip text ("12C CLEAR"). Empty = draw no chip. No sensor service
       exists in this build, so ui_producer fills this from svc_config's
       `face_weather` string; a face must not invent a reading. */
    char     weather_line[DF_CHIP_MAX];
} display_face_data_t;

/* --------------------------------------------------------------------------
 * Geometry
 *
 * Derived from the live display size, so one face serves 480x320 (landscape)
 * and 320x480 (portrait) without a second table. Pure function of (W, H):
 * ui_producer uses the same call for drawing and for touch hit-testing, so the
 * picture and the tap target cannot disagree.
 * -------------------------------------------------------------------------- */

typedef struct {
    int16_t x, y, w, h;
} df_rect_t;

typedef struct {
    int16_t w, h;
    bool    portrait;       /* H > W */

    int16_t band_h;         /* height of each lattice band */
    df_rect_t hero;         /* clock card (paper, gold frame) */

    struct {                /* countdown dial: ring + one sweep hand */
        int16_t cx, cy, r;
    } dial;

    df_rect_t chip;         /* weather chip */
    df_rect_t bar;          /* progress track under the dial */

    df_rect_t card[DF_PRAYER_COUNT];     /* one row card per prayer */
    df_rect_t accent[DF_PRAYER_COUNT];   /* accent bar inside each card */
} display_face_geom_t;

/* --------------------------------------------------------------------------
 * Face 0 -- masjidal parchment
 *
 * bake() emits DF_FACE0_BAKE_FRAMES frames; tick() emits at most
 * DF_FACE0_TICK_MAX_CMDS commands. Every entry point returns false (and leaves
 * *out untouched) on bad arguments, so a caller that forgets to check cannot
 * submit a half-built frame.
 *
 * WHICH TIER CONSUMES WHICH STYLE FIELD (the reason the two keys are split):
 *
 *   bake   everything that is printed once and does not move -- the paper, the
 *          bands, the watermark, the cartouche, the card frames, the printed
 *          labels and prayer times, the micro captions, the pills, the footer,
 *          the dial ring. A change here re-submits all three pages.
 *   tick   the live values only -- clock, AM/PM, dates, countdown, dial clear
 *          and hand, progress fill, chip text, the five accent bars.
 *
 * The style struct is part of BOTH keys, because a style field can move a tick
 * rectangle (clock_px drives the clock height) and the tick paints only the
 * pixels it covers: a line that moved up would leave a ghost of its old row
 * behind. Re-baking on a style change is the cheap, always-correct answer and
 * style changes are human-paced.
 *
 * Two hero rows are conditional on the space the hero has left: the pill row
 * (sunrise / sunset / Jumu'ah) and the masjid footer line. On the 480x320 panel
 * both fit; on 320x480 with the default 62 px clock only the pills fit, and the
 * footer is dropped rather than pushed over the progress track.
 * -------------------------------------------------------------------------- */

/* Number of bake pages. Five, not three, because DM_MAX_CMDS_PER_FRAME is 16:
   the card values alone are 12 commands, and the ten micro captions plus three
   pills and a footer would overflow. The pages are:
     0  sheet, bands, watermark, cartouche, chip pill, track   (<= 11)
     1  five cards: fill, frame, accent placeholder            (  15)
     2  five cards: label + adhan/jamat, dial ring, hub        (  12)
     3  the ten micro captions                                 (<= 10)
     4  the pill row and the masjid footer                     (<= 13)
   Total worst case 61 commands, one page per poll, so a full re-bake costs five
   polls (~1.2 s at 250 ms) -- human-paced, since only a style or data change
   starts one. */
#define DF_FACE0_BAKE_FRAMES    5
#define DF_FACE0_TICK_MAX_CMDS  16

/* Minimum panel the design supports. Below this the cards would overlap, so the
   geometry call fails and the caller falls back to the classic face. */
#define DF_MIN_PANEL_W          200
#define DF_MIN_PANEL_H          200

/* Compute the layout for a W x H panel. Pure: same input, same output. */
bool display_face0_geom(int16_t W, int16_t H, display_face_geom_t *out);

/* Build one bake frame. `page` is 0..DF_FACE0_BAKE_FRAMES-1 and must be
   submitted in order: page 0 clears the panel, so a later page out of sequence
   would paint over the previous face's leftovers. `data` is needed because the
   printed prayer times are part of the printed chrome (they change once a day,
   not once a second); passing NULL draws the dashes form. */
bool display_face0_bake(const display_face_geom_t *g,
                        const display_face_style_t *style,
                        const display_face_data_t *data,
                        uint8_t page,
                        dm_frame_t *out);

/* Build the live frame: clock, dates, countdown, dial, progress, chip and the
   highlight on the CURRENT interval's prayer (previous index in the cycle; after
   Isha and before Fajr that is Isha). At most DF_FACE0_TICK_MAX_CMDS commands:
   14 with a full data set, 13 when the time is unknown (no hand). One frame per
   second at worst. */
bool display_face0_tick(const display_face_geom_t *g,
                        const display_face_style_t *style,
                        const display_face_data_t *data,
                        dm_frame_t *out);

/* Draw key: a string that changes exactly when something the face displays
   changes, so ui_producer can render-on-change (the pattern the classic face
   already uses). Both style and data contribute. Returns the number of bytes
   written (excluding the NUL), or 0 if the buffer is too small. */
size_t display_face0_key(const display_face_style_t *style,
                         const display_face_data_t *data,
                         char *out, size_t cap);

/* Bake key: style + the values PRINTED BY THE BAKE (the ten prayer times). A
   change here needs all DF_FACE0_BAKE_FRAMES re-submitted -- the cards carry
   their times -- while a change to the tick key only needs one tick frame.
   Splitting the keys is what stops a per-second tick from re-baking 35 commands
   every second. Returns 0 if the buffer is too small. */
size_t display_face0_bake_key(const display_face_style_t *style,
                              const display_face_data_t *data,
                              char *out, size_t cap);

/* --------------------------------------------------------------------------
 * Generated assets (face_assets.c, produced by scripts/gen_face_assets.py)
 *
 * The bitmaps are returned, never registered: registering is the caller's job
 * (display_faces must stay link-independent of display_manager). Pass the panel
 * width; returns NULL for a width no asset was generated for, so a caller
 * cannot blit a wrong-size bitmap into a band.
 * -------------------------------------------------------------------------- */

const hal_gfx_color_t *display_face_asset_lattice(int16_t panel_w,
                                                  int16_t *out_w, int16_t *out_h);

#ifdef __cplusplus
}
#endif
