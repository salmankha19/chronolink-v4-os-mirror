/*
 * face0_masjidal_parchment.c
 *
 * ChronoLink V4 OS -- display face 0, "masjidal_parchment".
 *
 * A parchment clock face for a masjid hallway: a gold-framed cartouche with the
 * time, the Gregorian and Hijri dates and the countdown to the next prayer, a
 * countdown dial, a weather chip, and one framed card per prayer carrying its
 * adhan and jamat time. Reference design: tools/face1.html.
 *
 * LAYOUT (both orientations, derived from the panel size)
 *
 *   +----------------------------------------------------+
 *   | gold lattice band                                  |  band_h = 10
 *   |  +---------------------------+  +---------------+  |
 *   |  |            AM             |  | (dial)  [12C] |  |  gauge row
 *   |  |         12:40             |  +---------------+  |
 *   |  |   WED 04 DEC 2026         |  | FAJR          |  |
 *   |  |   15 JUMADA II 1448       |  | 06:12  06:30  |  |
 *   |  |   MAGHRIB IN 01:23        |  | ...           |  |
 *   |  |  [=====          ]        |  | ISHA          |  |
 *   |  +---------------------------+  +---------------+  |
 *   | gold lattice band                                  |
 *   +----------------------------------------------------+
 *
 * Portrait puts the hero above the gauge row and the cards; landscape puts the
 * hero on the left and the gauge row + cards in a right-hand column. One code
 * path, two sets of numbers (display_face0_geom()).
 *
 * TWO TIERS (see display_faces.h)
 *
 *   bake  5 frames, one per poll (DM_MAX_CMDS_PER_FRAME is 16, so the chrome
 *         cannot be squeezed into three):
 *           0  sheet, bands, watermark, cartouche, chip pill, track
 *           1  5 x (card fill, card frame, accent placeholder)
 *           2  5 x (label, adhan/jamat) + dial ring + hub
 *           3  the micro captions (5 x ATHAN, 5 x IQAMAH)
 *           4  the pill row (sunrise / sunset / Jumu'ah) + the masjid footer
 *   tick  1 frame:   clock, meridiem, two dates, countdown, dial (clear + hand),
 *                    progress fill, chip text, 5 accent bars = 14 commands with
 *                    everything on, 13 with a 24-hour clock or the chip off,
 *                    12 with both. DF_FACE0_TICK_MAX_CMDS is 16 and the frame is
 *                    submitted at most once a second.
 *
 * Everything the bake prints is gated by the style (lattice, watermark, pills,
 * jumuah, micro labels, iqamah, the masjid label, the typography caps); the
 * tick carries only live values. Both keys include the whole style, so a style
 * change re-bakes instead of leaving a ghost of a rectangle that moved.
 *
 * TWO DIFFERENT QUESTIONS, TWO DIFFERENT ANSWERS: the highlighted accent bar
 * marks the prayer whose INTERVAL the panel is in (after Isha and before Fajr
 * that is Isha), while the countdown line counts to the next ADHAN (after Isha:
 * tomorrow's Fajr, whose name carries the "+1d" marker). Highlighting the next
 * prayer instead would claim a prayer that has not started.
 *
 * The dial is a sweeping second hand: the ring is baked, the interior is cleared
 * and the hand redrawn. Clearing is what keeps the face stateless -- a face that
 * had to remember the previous angle to erase it could not be tested with one
 * input -> one output call.
 *
 * WHY THE CLOCK IS " 4:05" AND NOT "4:05": every glyph of FONT_UI_SANS is as
 * wide as it is tall (the placeholder is a scaled 8x8), so a fixed 5-column field
 * is what makes the centring exact for one- and two-digit hours alike, and the
 * opaque text blit then covers the wider string that was there before. The same
 * is true of "23:45" in 24-hour mode, which is why the field stays 5 columns.
 *
 * UPPERCASE ONLY: the placeholder font's lowercase glyphs are zero width, so any
 * lowercase text would advance the cursor and paint nothing.
 */

#include "display_faces.h"
#include "display_faces_internal.h"

#include <stdio.h>
#include <string.h>

/* Field widths, in glyph columns. Every dynamic string is padded to its field
   width so a shorter value paints over the longer one it replaces. */
#define DF_CLOCK_COLS    5     /* "12:40" / " 4:05"  */
#define DF_MERIDIEM_COLS 2     /* "AM" / "PM"        */
#define DF_DATE_COLS     16    /* "WED 04 DEC 2026"  */
#define DF_NEXT_COLS     16    /* "MAGHRIB IN 01:23" */
#define DF_LABEL_COLS    7     /* "MAGHRIB"          */
#define DF_TIMES_COLS    12    /* "06:12  06:30"     */
#define DF_CHIP_COLS     10    /* "12C CLEAR"        */
#define DF_MICRO_ATHAN_COLS  5 /* "ATHAN"            */
#define DF_MICRO_IQAMAH_COLS 6 /* "IQAMAH"           */

/* Geometry constants. Named so the tests assert against the same numbers the
   renderer uses instead of duplicating magic values. */
#define DF_MARGIN        10
#define DF_GAP            8
#define DF_HERO_PAD      12
#define DF_LINE_BOX_H    16
#define DF_BAR_H          8
#define DF_CARD_PAD_X    14
#define DF_PILL_H        22    /* two 9 px rows: caption over value */
#define DF_PILL_GAP       6
#define DF_PILL_MIN_W    40    /* narrower than this and the pills are dropped */

static const char *const k_prayer_name[DF_PRAYER_COUNT] = {
    "FAJR", "DHUHR", "ASR", "MAGHRIB", "ISHA",
};

/* The countdown progress track, derived from the hero rectangle. One definition
   used by the geometry (so hit-testing and the picture agree) and by the hero
   layout (the bake paints the track, the tick paints the fill). */
static df_rect_t face0_bar_rect(const df_rect_t *hero)
{
    df_rect_t r;

    r.x = (int16_t)(hero->x + DF_HERO_PAD);
    r.y = (int16_t)(hero->y + hero->h - DF_HERO_PAD - DF_BAR_H);
    r.w = (int16_t)(hero->w - 2 * DF_HERO_PAD);
    r.h = DF_BAR_H;
    return r;
}

/* --------------------------------------------------------------------------
 * Geometry
 * -------------------------------------------------------------------------- */

bool display_face0_geom(int16_t W, int16_t H, display_face_geom_t *out)
{
    display_face_geom_t g;
    int16_t top;
    int16_t bot;
    int16_t content_h;
    int16_t col_x;      /* the column holding the gauge row and the cards */
    int16_t col_w;
    int16_t row_y;      /* gauge row: dial + weather chip */
    int16_t row_h;
    int16_t cards_y;
    int16_t spacing;

    if (!out || W < DF_MIN_PANEL_W || H < DF_MIN_PANEL_H) {
        return false;
    }

    memset(&g, 0, sizeof g);
    g.w        = W;
    g.h        = H;
    g.portrait = (H > W);
    g.band_h   = DF_LATTICE_H;

    top       = (int16_t)(g.band_h + 6);
    bot       = (int16_t)(H - g.band_h - 6);
    content_h = (int16_t)(bot - top);
    if (content_h < 120) {
        return false;   /* the hero alone would not fit */
    }

    if (!g.portrait) {
        /* Landscape: hero on the left, one column on the right. */
        int16_t hero_w = (int16_t)(((int32_t)(W - 2 * DF_MARGIN - DF_GAP) * 58) / 100);

        col_x = (int16_t)(DF_MARGIN + hero_w + DF_GAP);
        col_w = (int16_t)(W - DF_MARGIN - col_x);
        if (hero_w < 140 || col_w < 120) {
            return false;
        }

        g.hero  = (df_rect_t){ DF_MARGIN, top, hero_w, content_h };
        row_y   = top;
        row_h   = 44;
        if (row_h > content_h / 3) {
            row_h = (int16_t)(content_h / 3);
        }

        cards_y = (int16_t)(top + row_h + DF_GAP);
        spacing = 6;
    } else {
        /* Portrait: hero on top, then the gauge row, then the cards. */
        int16_t hero_h = (int16_t)(((int32_t)content_h * 45) / 100);

        if (hero_h < 150) {
            return false;
        }

        col_x = DF_MARGIN;
        col_w = (int16_t)(W - 2 * DF_MARGIN);

        g.hero  = (df_rect_t){ DF_MARGIN, top, col_w, hero_h };
        row_y   = (int16_t)(g.hero.y + g.hero.h + DF_GAP);
        row_h   = 56;
        if ((int32_t)row_y + row_h > bot) {
            row_h = (int16_t)(bot - row_y);
        }

        cards_y = (int16_t)(row_y + row_h + DF_GAP);
        spacing = 4;
    }

    g.bar = face0_bar_rect(&g.hero);

    if (row_h < 24) {
        return false;
    }

    /* Gauge row: dial on the left, weather chip filling what is left. */
    {
        int16_t r = (int16_t)(row_h / 2 - 2);
        int16_t chip_x;
        int16_t chip_h;

        if (r > 30) {
            r = 30;
        }
        if (r < 8) {
            return false;
        }

        g.dial.cx = (int16_t)(col_x + r + 4);
        g.dial.cy = (int16_t)(row_y + row_h / 2);
        g.dial.r  = r;

        chip_x = (int16_t)(g.dial.cx + r + 8);
        chip_h = (int16_t)(row_h - 8);
        if (chip_h > 28) {
            chip_h = 28;
        }
        if (chip_x + 60 > col_x + col_w) {
            return false;
        }

        g.chip = (df_rect_t){ chip_x,
                              (int16_t)(row_y + (row_h - chip_h) / 2),
                              (int16_t)(col_x + col_w - chip_x),
                              chip_h };
    }

    /* Prayer cards fill the rest of the column, spaced evenly. */
    {
        int32_t avail  = (int32_t)bot - cards_y;
        int32_t card_h = (avail - 4 * spacing) / DF_PRAYER_COUNT;

        if (card_h < 20) {
            return false;   /* two lines of text would not fit in a card */
        }

        for (int i = 0; i < DF_PRAYER_COUNT; i++) {
            int16_t y = (int16_t)(cards_y + i * (card_h + spacing));

            g.card[i]  = (df_rect_t){ col_x, y, col_w, (int16_t)card_h };
            g.accent[i] = (df_rect_t){ (int16_t)(col_x + 4), (int16_t)(y + 4),
                                       5, (int16_t)(card_h - 8) };
        }
    }

    *out = g;
    return true;
}

/* --------------------------------------------------------------------------
 * Small formatting helpers (no printf: keeps the face's cost predictable and
 * every string a fixed width)
 * -------------------------------------------------------------------------- */

/* Sine of an angle in degrees, scaled by 1000, using the Bhaskara I
   approximation (max error ~1.9%). A 20..60 px hand cannot show that error, and
   a closed form beats a 60-entry table nobody can review. */
static int32_t df_sin_deg(uint16_t deg)
{
    int32_t sign = 1;
    int32_t x;
    int32_t num;
    int32_t den;

    deg = (uint16_t)(deg % 360u);
    if (deg > 180u) {
        deg  = (uint16_t)(deg - 180u);
        sign = -1;
    }
    if (deg > 90u) {
        deg = (uint16_t)(180u - deg);
    }

    x   = (int32_t)deg;
    num = 4 * x * (180 - x);
    den = 40500 - x * (180 - x);
    if (den <= 0) {
        return 1000 * sign;
    }
    return (sign * (num * 1000)) / den;
}

static int32_t df_cos_deg(uint16_t deg)
{
    return df_sin_deg((uint16_t)(deg + 90u));
}

/* "12:40", or " 4:05" so the field is always DF_CLOCK_COLS wide; "23:40" in
   24-hour mode (also 5 columns, so the field width -- and every centring
   calculation that depends on it -- is unchanged). */
static void df_build_clock(char *out, size_t cap, const display_face_data_t *d,
                           bool h24)
{
    uint8_t hh;
    uint8_t mm;

    if (!out || cap < DF_CLOCK_COLS + 1) {
        return;
    }
    if (!d || !d->valid || d->hour24 > 23u || d->minute > 59u) {
        memcpy(out, "--:--", 6);
        return;
    }

    hh = d->hour24;
    if (!h24) {
        hh = (uint8_t)(hh % 12u);
        if (hh == 0u) {
            hh = 12u;
        }
    }
    mm = d->minute;

    if (!h24 && hh < 10u) {
        out[0] = ' ';              /* keeps the field width stable */
    } else {
        out[0] = (char)('0' + hh / 10u);
    }
    out[1] = (char)('0' + hh % 10u);
    out[2] = ':';
    out[3] = (char)('0' + mm / 10u);
    out[4] = (char)('0' + mm % 10u);
    out[5] = '\0';
}

/* "AM" / "PM", or spaces when there is no valid time. */
static void df_build_meridiem(char *out, size_t cap, const display_face_data_t *d)
{
    if (!out || cap < DF_MERIDIEM_COLS + 1) {
        return;
    }
    if (!d || !d->valid) {
        memcpy(out, "  ", 3);
        return;
    }
    memcpy(out, (d->hour24 < 12u) ? "AM" : "PM", 3);
}

/* The prayer whose interval we are in: the interval that began with the
   previous adhan in the cycle. This is what the highlighted accent bar marks.

   It is NOT `next_idx`. After Isha the next adhan is tomorrow's Fajr, yet the
   interval the panel is sitting in is still Isha's, so highlighting Fajr would
   claim a prayer that has not started; before Fajr the same arithmetic gives
   yesterday's Isha, again because that is the interval that is running.

   Two intervals do NOT end at the next adhan, so the bar goes dark between the
   end of the interval and the next prayer (DEFERRED_WORK A1): Fajr ends at
   sunrise (the Duha gap belongs to no prayer) and Isha ends at Islamic midnight
   (the last third of the night is not Isha's). Dhuhr, Asr and Maghrib are
   unchanged -- each ends at the next adhan.

   Returns -1 when there is nothing trustworthy to derive it from; the tick then
   leaves every accent bar muted, the same picture it has always drawn for an
   unknown next prayer. */
static int face0_current_idx(const display_face_data_t *d)
{
    int      current;
    uint32_t now;
    uint32_t now_c;
    uint32_t edge_c;
    uint32_t anchor;

    if (!d || !d->valid || d->rtc_untrusted) {
        return -1;
    }
    if (d->next_idx >= DF_PRAYER_COUNT) {
        return -1;
    }
    current = (d->next_idx == 0) ? (DF_PRAYER_COUNT - 1) : ((int)d->next_idx - 1);
    now     = (uint32_t)d->hour24 * 60u + (uint32_t)d->minute;

    /* Fajr ends at SUNRISE, not at Dhuhr: the Duha gap between sunrise and Dhuhr
       belongs to no prayer, so no bar is lit. Clock and boundary are mapped onto
       one timeline anchored at Fajr, so a clock before Fajr (00:30) is "the next
       calendar day" and the comparison needs no wrap special case. */
    if (current == 0 &&
        d->sunrise_min != (uint16_t)DF_TIME_NONE &&
        d->adhan_min[0] != (uint16_t)DF_TIME_NONE) {
        anchor = d->adhan_min[0];
        now_c  = now;
        edge_c = d->sunrise_min;

        if (now_c < anchor) {
            now_c += 1440u;
        }
        if (edge_c < anchor) {
            edge_c += 1440u;
        }
        if (now_c >= edge_c) {
            return -1;      /* past sunrise: Duha, no card lit */
        }
    }

    /* Isha ends at ISLAMIC MIDNIGHT, not at Fajr: the last third of the night is
       not Isha's, so from midnight to Fajr no bar is lit. Anchored at Isha, which
       also covers a midnight the engine places after local midnight (25:30). */
    if (current == DF_PRAYER_COUNT - 1 &&
        d->midnight_min != (uint16_t)DF_TIME_NONE &&
        d->adhan_min[DF_PRAYER_COUNT - 1] != (uint16_t)DF_TIME_NONE) {
        anchor = d->adhan_min[DF_PRAYER_COUNT - 1];
        now_c  = now;
        edge_c = d->midnight_min;

        if (now_c < anchor) {
            now_c += 1440u;
        }
        if (edge_c < anchor) {
            edge_c += 1440u;
        }
        if (now_c >= edge_c) {
            return -1;      /* past Islamic midnight: dark until Fajr */
        }
    }

    return current;
}

/* True when `next_idx == 0` means TOMORROW's Fajr rather than today's: the only
   way the index can be 0 while every adhan of today has already passed. Only
   Fajr can be a day ahead, which is why the marker needs no room of its own --
   "+1d" fits inside the 7-column name field ("FAJR+1d") and the line stays 16
   columns, so the 17-byte buffer and its _Static_assert are untouched.

   Derived from the data instead of a second flag: there is one truth, and a
   caller that publishes a stale Isha time cannot make the face claim "tomorrow"
   for a Fajr that is still hours away. */
static bool face0_next_is_tomorrow(const display_face_data_t *d)
{
    if (!d || !d->valid || d->rtc_untrusted) {
        return false;
    }
    if (d->next_idx != 0) {
        return false;
    }
    if (d->adhan_min[DF_PRAYER_COUNT - 1] == (uint16_t)DF_TIME_NONE) {
        return false;   /* without Isha there is no proof that it is night */
    }
    return ((int)d->hour24 * 60 + (int)d->minute) >=
           (int)d->adhan_min[DF_PRAYER_COUNT - 1];
}

/* The 7-column name field: "MAGHRIB", "FAJR   ", or "FAJR+1d" while the
   countdown runs to tomorrow's Fajr. */
static void face0_build_name(char *out, size_t cap, const display_face_data_t *d)
{
    df_pad_field(out, cap,
                 face0_next_is_tomorrow(d) ? "FAJR+1d"
                                           : k_prayer_name[d->next_idx],
                 DF_LABEL_COLS);
}

/* "MAGHRIB IN 01:23", "NO PRAYER DATA  ", or "TIME NOT SET    " -- always
   DF_NEXT_COLS wide.

   The number occupies five columns in BOTH dial_mode values once the gap is an
   hour or more: "IN 439" for an overnight count is unreadable, and the field
   has the room. `mmss` (dial_mode=mmss) always prints hh:mm of the remaining
   minutes; dial_mode=min prints the whole minute count below an hour ("DHUHR
   IN 42") and hh:mm from an hour up. The width never changes, so the opaque
   blit always covers the readout it replaces.

   After Isha the line counts to tomorrow's Fajr and the name carries the "+1d"
   marker ("FAJR+1d IN 07:19"): 7 + 4 + 5 = 16 columns either way. The dial
   itself is 40 px across and cannot hold five glyphs, so this line IS the
   face's dial readout. */
static void df_build_next(char *out, size_t cap, const display_face_data_t *d,
                          bool mmss)
{
    char     name[DF_LABEL_COLS + 1];
    char     hhmm[6];
    uint16_t in;
    bool     wide;   /* hh:mm rather than a whole-minute count */

    if (!out || cap < DF_NEXT_COLS + 1) {
        return;
    }
    if (!d || !d->valid || d->rtc_untrusted) {
        df_pad_field(out, cap, "TIME NOT SET", DF_NEXT_COLS);
        return;
    }
    if (d->next_idx >= DF_PRAYER_COUNT) {
        df_pad_field(out, cap, "NO PRAYER DATA", DF_NEXT_COLS);
        return;
    }

    face0_build_name(name, sizeof name, d);

    in   = d->next_in_min;
    wide = mmss || in >= 60u;

    if (in >= 100u * 60u) {
        df_fmt_hhmm(hhmm, sizeof hhmm, DF_TIME_NONE);   /* dashes */
    } else {
        hhmm[0] = (char)('0' + (in / 60u) / 10u);
        hhmm[1] = (char)('0' + (in / 60u) % 10u);
        hhmm[2] = ':';
        hhmm[3] = (char)('0' + (in % 60u) / 10u);
        hhmm[4] = (char)('0' + (in % 60u) % 10u);
        hhmm[5] = '\0';
    }

    if (!wide) {
        /* Whole minutes below an hour: "DHUHR IN 42" then padded, so a 1- or
           2-digit count leaves the same 16-column field behind. */
        char tmp[DF_NEXT_COLS + 1];

        /* 7 (padded name) + 4 (" IN ") + the 5 digits a uint16_t can need + NUL
           = 17 == sizeof tmp, so the buffer is exactly the compiler-visible
           worst case and this branch cannot truncate. The value printed here is
           in fact below 60 (a wider gap takes the hh:mm branch), but the buffer
           is sized from the type, not from the guard. */
        _Static_assert(sizeof tmp >= DF_LABEL_COLS + (sizeof(" IN ") - 1u)
                                   + 5u + 1u,
                       "the countdown line must hold the name, \" IN \" and a "
                       "uint16_t minute count");

        snprintf(tmp, sizeof tmp, "%s IN %u", name, (unsigned)in);
        df_pad_field(out, cap, tmp, DF_NEXT_COLS);
        return;
    }

    /* 7 (name) + 1 + 2 ("IN") + 1 + 5 (hh:mm) = 16 = DF_NEXT_COLS exactly. */
    memcpy(out, name, DF_LABEL_COLS);
    out[DF_LABEL_COLS + 0] = ' ';
    out[DF_LABEL_COLS + 1] = 'I';
    out[DF_LABEL_COLS + 2] = 'N';
    out[DF_LABEL_COLS + 3] = ' ';
    memcpy(&out[DF_LABEL_COLS + 4], hhmm, 5);
    out[DF_NEXT_COLS] = '\0';
}

/* "06:12  06:30" (DF_TIMES_COLS wide); an unavailable time becomes "--:--".
   With `with_jamat` false the jamat half is painted as spaces rather than left
   out: the field width is what lets an opaque blit erase the pair it
   replaces. */
static void df_build_card_times(char *out, size_t cap,
                                uint16_t adhan, uint16_t jamat, bool with_jamat)
{
    char a[6];

    if (!out || cap < DF_TIMES_COLS + 1) {
        return;
    }

    df_fmt_hhmm(a, sizeof a, adhan);
    memcpy(&out[0], a, 5);

    if (with_jamat) {
        char j[6];

        df_fmt_hhmm(j, sizeof j, jamat);
        out[5] = ' ';
        out[6] = ' ';
        memcpy(&out[7], j, 5);
    } else {
        memset(&out[5], ' ', (size_t)(DF_TIMES_COLS - 5));
    }
    out[DF_TIMES_COLS] = '\0';
}

/* --------------------------------------------------------------------------
 * Hero internals: clock, meridiem, two dates, countdown, progress. A pure
 * function of the hero rectangle, shared by the bake (bar track) and the tick.
 * -------------------------------------------------------------------------- */

typedef struct {
    df_rect_t clock;        /* box the clock string is centred in        */
    df_rect_t meridiem;     /* box the AM/PM field is centred in         */
    df_rect_t greg;         /* box the Gregorian date line               */
    df_rect_t hijri;        /* box the Hijri date line                   */
    df_rect_t next;         /* box the countdown line                    */
    df_rect_t bar;          /* progress track                            */

    /* Conditional rows, both printed by the bake:
         pill[]      the sunrise / sunset / Jumu'ah pills, left to right, one
                     slot per enabled pill (DF_PILL_*), dropped when the hero
                     has no vertical room or a slot would be under
                     DF_PILL_MIN_W wide.
         footer      the masjid line, dropped when the pills (or the clock)
                     left no room above the progress track. */
    df_rect_t pill[DF_PILL_COUNT];
    uint8_t   pill_count;
    df_rect_t footer;
    bool      has_footer;
} df_hero_layout_t;

static void face0_hero_layout(const display_face_geom_t *g,
                              const display_face_style_t *style,
                              df_hero_layout_t *hl)
{
    int32_t avail_w = (int32_t)g->hero.w - 2 * DF_HERO_PAD;
    int32_t clock_h = avail_w / DF_CLOCK_COLS;
    int32_t max_h   = ((int32_t)g->hero.h - 2 * DF_HERO_PAD) / 2;
    int32_t mer_h;
    int32_t y;

    memset(hl, 0, sizeof *hl);

    /* The typography cap is an upper bound only: the hero still decides, so a
       62 px clock on a 320-wide panel shrinks instead of running into the
       dates. clock_px == 0 means "no cap", i.e. the pre-contract behaviour. */
    if (style->clock_px != 0u && clock_h > (int32_t)style->clock_px) {
        clock_h = (int32_t)style->clock_px;
    }
    if (clock_h > max_h) {
        clock_h = max_h;
    }
    if (clock_h > DF_TEXT_MAX_H) {
        clock_h = DF_TEXT_MAX_H;
    }
    if (clock_h < DF_TEXT_MIN_H) {
        clock_h = DF_TEXT_MIN_H;
    }

    mer_h = clock_h / 3;
    if (mer_h < 10) {
        mer_h = 10;
    }

    y = (int32_t)g->hero.y + DF_HERO_PAD + mer_h + 4;

    hl->clock    = (df_rect_t){ (int16_t)(g->hero.x + DF_HERO_PAD), (int16_t)y,
                                (int16_t)avail_w, (int16_t)clock_h };
    hl->meridiem = (df_rect_t){ (int16_t)(g->hero.x + g->hero.w - DF_HERO_PAD - 2 * mer_h),
                                (int16_t)(g->hero.y + DF_HERO_PAD),
                                (int16_t)(2 * mer_h), (int16_t)mer_h };

    y += clock_h + 6;
    hl->greg  = (df_rect_t){ (int16_t)(g->hero.x + DF_HERO_PAD), (int16_t)y,
                             (int16_t)avail_w, DF_LINE_BOX_H };
    y += DF_LINE_BOX_H + 2;
    hl->hijri = (df_rect_t){ (int16_t)(g->hero.x + DF_HERO_PAD), (int16_t)y,
                             (int16_t)avail_w, DF_LINE_BOX_H };
    y += DF_LINE_BOX_H + 4;
    hl->next  = (df_rect_t){ (int16_t)(g->hero.x + DF_HERO_PAD), (int16_t)y,
                             (int16_t)avail_w, DF_LINE_BOX_H };
    y += DF_LINE_BOX_H;

    hl->bar = face0_bar_rect(&g->hero);

    /* The pill row: one slot per ENABLED pill, so switching the Jumu'ah pill
       off widens sunrise and sunset instead of leaving a hole. Slots are equal
       widths; the row is dropped entirely when it would not clear the progress
       track. */
    {
        uint8_t slots = 0;

        if (style->pills) {
            slots = (uint8_t)(slots + 2u);
        }
        if (style->jumuah) {
            slots = (uint8_t)(slots + 1u);
        }

        if (slots > 0u && (int32_t)hl->bar.y - y - 4 >= DF_PILL_H) {
            int32_t slot_w = (avail_w - ((int32_t)slots - 1) * DF_PILL_GAP) / slots;

            if (slot_w >= DF_PILL_MIN_W) {
                int32_t x = hl->next.x;
                int32_t py = y + 4;

                if (style->pills) {
                    hl->pill[DF_PILL_SUNRISE] =
                        (df_rect_t){ (int16_t)x, (int16_t)py,
                                     (int16_t)slot_w, DF_PILL_H };
                    x += slot_w + DF_PILL_GAP;
                    hl->pill[DF_PILL_SUNSET] =
                        (df_rect_t){ (int16_t)x, (int16_t)py,
                                     (int16_t)slot_w, DF_PILL_H };
                    x += slot_w + DF_PILL_GAP;
                }
                if (style->jumuah) {
                    hl->pill[DF_PILL_JUMUAH] =
                        (df_rect_t){ (int16_t)x, (int16_t)py,
                                     (int16_t)slot_w, DF_PILL_H };
                }
                hl->pill_count = slots;
                y += DF_PILL_H + 4;
            }
        }
    }

    /* The masjid line under the pills. Dropped, never squeezed: a 6 px footer
       is unreadable, and pushing it into the progress track would be worse. */
    if (style->masjid_label[0] != '\0' &&
        (int32_t)hl->bar.y - y - 2 >= DF_LINE_BOX_H) {
        hl->footer = (df_rect_t){ (int16_t)(g->hero.x + DF_HERO_PAD),
                                  (int16_t)(y + 2),
                                  (int16_t)avail_w, DF_LINE_BOX_H };
        hl->has_footer = true;
    }
}

/* Push one centred, padded line into `box`. The caller guarantees `text` is
   already padded to its field width -- that is what lets the opaque blit erase
   the previous value without a second clear command. */
static void face0_push_line(dm_frame_t *f, uint8_t *n, const df_rect_t *box,
                            hal_gfx_color_t fg, hal_gfx_color_t bg,
                            const char *text)
{
    int len = (int)strlen(text);
    uint16_t h;
    int16_t x;
    int16_t y;

    if (len <= 0) {
        return;
    }

    h = df_fit_text_h(box, len, 0);
    x = df_text_x_centred(box, len, h);
    y = (int16_t)(box->y + ((int32_t)box->h - h) / 2);
    df_push_text(f, n, x, y, h, fg, bg, text);
}

/* Uppercase, fixed-width copy of a caller-supplied line. The placeholder font's
   lowercase glyphs are zero width (see DF_FONT_UI), so a "Wed 04 Dec 2026" from
   ui_producer would render as "W04D2026" and look like a bug in the face. */
static void face0_pad_upper(char *dst, size_t cap, const char *raw, uint8_t cols)
{
    char tmp[DF_LINE_MAX];

    if (!dst || cap == 0) {
        return;
    }

    if (cols >= sizeof tmp) {
        cols = (uint8_t)(sizeof tmp - 1);
    }

    df_pad_field(tmp, sizeof tmp, raw, cols);
    for (uint8_t i = 0; i < cols; i++) {
        char ch = tmp[i];
        if (ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - 'a' + 'A');
        }
        tmp[i] = ch;
    }
    df_pad_field(dst, cap, tmp, cols);
}

/* --------------------------------------------------------------------------
 * Card internals: label, adhan/jamat pair and the optional micro captions
 *
 * Shared by the bake (which prints all three) so the three rows can never
 * disagree about the height they were measured for. `card_px` is an upper
 * bound, like clock_px: the card still decides, because two 22 px rows do not
 * fit in a 31 px card.
 * -------------------------------------------------------------------------- */

typedef struct {
    uint16_t  h;            /* glyph height of the label and the times row   */
    df_rect_t label;
    df_rect_t times;
    bool      has_micro;
    df_rect_t micro_athan;  /* bounds a 5-column caption ("ATHAN")           */
    df_rect_t micro_iqamah; /* bounds a 6-column caption ("IQAMAH")          */
} df_card_layout_t;

static void face0_card_layout(const display_face_style_t *style,
                              const df_rect_t *c, df_card_layout_t *cl)
{
    int32_t inner_w = (int32_t)c->w - DF_CARD_PAD_X - 10;
    int32_t micro_h = DF_TEXT_MIN_H;
    int32_t h;
    int32_t total;
    int32_t y0;

    memset(cl, 0, sizeof *cl);

    /* Micro captions need a third row. They are dropped (not squeezed below
       DF_TEXT_MIN_H, which is not readable text) when the card is too short --
       that is the whole reason this is a measurement and not a constant. */
    cl->has_micro = style->micro_labels &&
                    (c->h >= (int16_t)(3 * DF_TEXT_MIN_H + 4));

    h = ((int32_t)c->h - 6 - (cl->has_micro ? micro_h + 2 : 0)) / 2;
    if (inner_w / DF_TIMES_COLS < h) {
        h = inner_w / DF_TIMES_COLS;
    }
    if (style->card_px != 0u && h > (int32_t)style->card_px) {
        h = (int32_t)style->card_px;
    }
    if (h < DF_TEXT_MIN_H) {
        h = DF_TEXT_MIN_H;
    }
    if (h > DF_TEXT_MAX_H) {
        h = DF_TEXT_MAX_H;
    }

    total = 2 * h + (cl->has_micro ? micro_h + 2 : 0);
    y0    = (int32_t)c->y + ((int32_t)c->h - total) / 2;

    cl->h     = (uint16_t)h;
    cl->label = (df_rect_t){ (int16_t)(c->x + DF_CARD_PAD_X), (int16_t)y0,
                             (int16_t)inner_w, (int16_t)h };
    cl->times = (df_rect_t){ (int16_t)(c->x + DF_CARD_PAD_X), (int16_t)(y0 + h + 2),
                             (int16_t)inner_w, (int16_t)h };

    if (cl->has_micro) {
        int32_t my = y0 + 2 * h + 2;

        cl->micro_athan = (df_rect_t){
            (int16_t)(c->x + DF_CARD_PAD_X), (int16_t)my,
            (int16_t)(DF_MICRO_ATHAN_COLS * DF_TEXT_MIN_H), DF_TEXT_MIN_H };
        cl->micro_iqamah = (df_rect_t){
            (int16_t)(c->x + c->w - 4 - DF_MICRO_IQAMAH_COLS * DF_TEXT_MIN_H),
            (int16_t)my,
            (int16_t)(DF_MICRO_IQAMAH_COLS * DF_TEXT_MIN_H), DF_TEXT_MIN_H };
    }
}

/* One pill: a filled box, a gold frame, a caption and a value, all baked. Four
   commands per pill, which is why the row is capped at DF_PILL_COUNT. */
static void face0_push_pill(dm_frame_t *f, uint8_t *n, const df_rect_t *r,
                            const char *caption, const char *value,
                            hal_gfx_color_t cap_fg, hal_gfx_color_t val_fg,
                            hal_gfx_color_t bg, hal_gfx_color_t frame)
{
    df_rect_t cap_row = { (int16_t)(r->x + 2), (int16_t)(r->y + 1),
                          (int16_t)(r->w - 4), DF_TEXT_MIN_H };
    df_rect_t val_row = { (int16_t)(r->x + 2), (int16_t)(r->y + DF_TEXT_MIN_H + 3),
                          (int16_t)(r->w - 4), DF_TEXT_MIN_H };

    (void)df_push_fill_rect(f, n, r, bg);
    (void)df_push_draw_rect(f, n, r, frame);
    face0_push_line(f, n, &cap_row, cap_fg, bg, caption);
    face0_push_line(f, n, &val_row, val_fg, bg, value);
}

/* --------------------------------------------------------------------------
 * Bake -- the static chrome
 * -------------------------------------------------------------------------- */

/* The lattice band assets are generated for the two panel widths this build
   targets (480 landscape, 320 portrait). Any other width simply gets no band:
   the sheet colour shows through, which still looks deliberate, and the face
   never blits a bitmap of the wrong width into the band. */
static bool face0_band_icon(int16_t panel_w, uint16_t *id)
{
    if (panel_w == 480) {
        *id = (uint16_t)DF_ICON_LATTICE_LANDSCAPE;
        return true;
    }
    if (panel_w == 320) {
        *id = (uint16_t)DF_ICON_LATTICE_PORTRAIT;
        return true;
    }
    return false;
}

bool display_face0_bake(const display_face_geom_t *g,
                        const display_face_style_t *style,
                        const display_face_data_t *data,
                        uint8_t page,
                        dm_frame_t *out)
{
    dm_frame_t f;
    uint8_t n = 0;
    hal_gfx_color_t sheet;
    hal_gfx_color_t card;
    hal_gfx_color_t gold;

    if (!g || !style || !out || page >= DF_FACE0_BAKE_FRAMES) {
        return false;
    }

    /* Build into a local frame and copy at the end: a failing caller keeps
       whatever it had rather than a half-built frame. */
    memset(&f, 0, sizeof f);

    sheet = df_paper_sheet(style);
    card  = df_paper_card(style);
    gold  = df_color(DF_RGB_GOLD);

    switch (page) {
    case 0: {
        /* Sheet, two lattice bands, the watermark rule, the hero cartouche
           (double gold rule), the weather chip pill and the progress track.
           8..11 commands depending on the lattice / watermark / chip gates. */
        uint16_t band_id;

        dm_cmd_clear(&f.cmds[n++], sheet);

        if (style->lattice && face0_band_icon(g->w, &band_id) &&
            n + 2 <= DM_MAX_CMDS_PER_FRAME) {
            dm_cmd_blit_icon(&f.cmds[n++], 0, 0, band_id);
            dm_cmd_blit_icon(&f.cmds[n++], 0, (int16_t)(g->h - g->band_h), band_id);
        }

        (void)df_push_fill_rect(&f, &n, &g->hero, card);
        (void)df_push_draw_rect(&f, &n, &g->hero, gold);
        {
            /* Inset by 3: the classic double rule of a masjid cartouche. */
            df_rect_t inner = { (int16_t)(g->hero.x + 3), (int16_t)(g->hero.y + 3),
                                (int16_t)(g->hero.w - 6), (int16_t)(g->hero.h - 6) };
            (void)df_push_draw_rect(&f, &n, &inner, gold);
        }

        /* The watermark: a faint gold rule set 8 px inside the cartouche. The
           preview paints an arabesque field with a CSS pattern; the same field
           as a bitmap would cost ~288 KB of flash (480 x 300 x 2 B), so the
           rule is the honest stand-in -- one command, no asset, same intent. */
        if (style->watermark) {
            df_rect_t wm = { (int16_t)(g->hero.x + 8), (int16_t)(g->hero.y + 8),
                             (int16_t)(g->hero.w - 16), (int16_t)(g->hero.h - 16) };
            uint8_t   faint = (uint8_t)(((uint16_t)style->brightness * 40u) / 100u);

            (void)df_push_draw_rect(&f, &n, &wm, df_scale(DF_RGB_GOLD, faint));
        }

        /* The chip pill only exists while the chip does: with `weather` off the
           tick paints no text there either, so a pill would frame nothing. */
        if (style->weather) {
            (void)df_push_fill_rect(&f, &n, &g->chip, card);
            (void)df_push_draw_rect(&f, &n, &g->chip, gold);
        }

        {
            /* The track is the card tone darkened, so it reads as a groove in
               the paper at every brightness instead of a fixed grey. */
            hal_gfx_color_t track =
                df_scale(df_paper_card_rgb(style->paper),
                         (uint8_t)(((uint16_t)style->brightness * 78u) / 100u));
            (void)df_push_fill_rect(&f, &n, &g->bar, track);
        }
        break;
    }

    case 1:
        /* Five prayer cards: fill, gold frame, accent-bar placeholder. The tick
           repaints the accent, so gold here is only what a re-bake shows for its
           first frame. 15 commands. */
        for (int i = 0; i < DF_PRAYER_COUNT; i++) {
            (void)df_push_fill_rect(&f, &n, &g->card[i], card);
            (void)df_push_draw_rect(&f, &n, &g->card[i], gold);
            (void)df_push_fill_rect(&f, &n, &g->accent[i], gold);
        }
        break;

    case 2: {
        /* The printed card values: a label and the adhan/jamat pair per card,
           then the dial ring and its hub. 12 commands. */
        hal_gfx_color_t ink   = df_color(DF_RGB_INK);
        hal_gfx_color_t muted = df_color(DF_RGB_INK_MUTED);
        char buf[DF_LINE_MAX + 1];

        for (int i = 0; i < DF_PRAYER_COUNT; i++) {
            df_card_layout_t cl;

            face0_card_layout(style, &g->card[i], &cl);

            df_pad_field(buf, sizeof buf, k_prayer_name[i], DF_LABEL_COLS);
            (void)df_push_text(&f, &n, cl.label.x, cl.label.y, cl.h, ink, card, buf);

            df_build_card_times(buf, sizeof buf,
                                data ? data->adhan_min[i] : (uint16_t)DF_TIME_NONE,
                                data ? data->jamat_min[i] : (uint16_t)DF_TIME_NONE,
                                style->iqamah);
            (void)df_push_text(&f, &n, cl.times.x, cl.times.y, cl.h, muted, card, buf);
        }

        if (n + 2 <= DM_MAX_CMDS_PER_FRAME) {
            dm_cmd_draw_circle(&f.cmds[n++], g->dial.cx, g->dial.cy, g->dial.r, gold);
            dm_cmd_fill_circle(&f.cmds[n++], g->dial.cx, g->dial.cy, 2,
                               df_dial_color(style));
        }
        break;
    }

    case 3: {
        /* The micro captions get a page of their own: ten of them do not fit
           beside the card values (DM_MAX_CMDS_PER_FRAME is 16), and sharing the
           page would silently drop the last cards' captions rather than fail
           loudly. 0..10 commands. */
        hal_gfx_color_t muted = df_color(DF_RGB_INK_MUTED);

        for (int i = 0; i < DF_PRAYER_COUNT; i++) {
            df_card_layout_t cl;

            face0_card_layout(style, &g->card[i], &cl);
            if (!cl.has_micro) {
                continue;
            }

            face0_push_line(&f, &n, &cl.micro_athan, muted, card, "ATHAN");
            if (style->iqamah) {
                face0_push_line(&f, &n, &cl.micro_iqamah, muted, card, "IQAMAH");
            }
        }
        break;
    }

    case 4:
    default: {
        /* The hero's lower rows: the pill row and the masjid footer, both
           measured by face0_hero_layout() so the picture and any future
           hit-testing agree. 0..13 commands. */
        df_hero_layout_t hl;
        hal_gfx_color_t ink   = df_color(DF_RGB_INK);
        hal_gfx_color_t muted = df_color(DF_RGB_INK_MUTED);

        face0_hero_layout(g, style, &hl);

        /* Sunrise and sunset come from the data; the Jumu'ah pill prints the
           Dhuhr jamat, because that is the congregational time the engine
           publishes and nothing in this build separates a Friday jamaat from a
           weekday one. A missing value prints --:--, never a guess. */
        if (hl.pill_count > 0u) {
            char hhmm[6];

            if (style->pills) {
                df_fmt_hhmm(hhmm, sizeof hhmm,
                            data ? data->sunrise_min : (uint16_t)DF_TIME_NONE);
                face0_push_pill(&f, &n, &hl.pill[DF_PILL_SUNRISE],
                                "SUNRISE", hhmm, muted, ink, card, gold);
                df_fmt_hhmm(hhmm, sizeof hhmm,
                            data ? data->sunset_min : (uint16_t)DF_TIME_NONE);
                face0_push_pill(&f, &n, &hl.pill[DF_PILL_SUNSET],
                                "SUNSET", hhmm, muted, ink, card, gold);
            }
            if (style->jumuah) {
                df_fmt_hhmm(hhmm, sizeof hhmm,
                            data ? data->jamat_min[1]     /* Dhuhr */
                                 : (uint16_t)DF_TIME_NONE);
                face0_push_pill(&f, &n, &hl.pill[DF_PILL_JUMUAH],
                                "JUMU'AH", hhmm, muted, ink, card, gold);
            }
        }

        /* The masjid footer. Printed whole when the prefix and the label fit in
           one command's 31 characters; otherwise the label alone, because a
           truncated mosque name is worse than a bare one. */
        if (hl.has_footer) {
            static const char k_pre[] = "PRAYER TIMINGS FOR ";
            /* Sized from the worst case the two calls below can be handed --
               19 prefix characters + the 26-character label svc_config accepts
               + NUL = 46 -- and not from DF_CMD_TEXT_MAX. Sizing it from the
               command width is what -Wformat-truncation rejects: the compiler
               must assume the label can reach its type's maximum (26 bytes in
               a char[DF_MASJID_MAX]), and it cannot see that the branch below
               already refuses any prefix+label longer than 31. Behaviour is
               unchanged: both branches still store at most 31 characters, and
               dm_cmd_draw_text_tint() copies at most DM_MAX_TEXT_LEN - 1 = 31
               of them, so the painted line is byte for byte the same. */
            char line[sizeof("PRAYER TIMINGS FOR ") + 26];

            _Static_assert(sizeof line >= (sizeof k_pre - 1u) + DF_MASJID_MAX,
                           "the footer buffer must hold the prefix, the widest "
                           "label svc_config accepts, and a NUL");

            if (strlen(style->masjid_label) + sizeof k_pre - 1u
                    <= (size_t)DF_CMD_TEXT_MAX) {
                snprintf(line, sizeof line, "%s%s", k_pre, style->masjid_label);
            } else {
                snprintf(line, sizeof line, "%s", style->masjid_label);
            }
            for (char *p = line; *p != '\0'; p++) {
                if (*p >= 'a' && *p <= 'z') {
                    *p = (char)(*p - 'a' + 'A');
                }
            }
            face0_push_line(&f, &n, &hl.footer, muted, card, line);
        }
        break;
    }
    }

    f.cmd_count = n;
    *out = f;
    return true;
}

/* --------------------------------------------------------------------------
 * Draw keys
 *
 * Two keys, because the face has two tiers and they change at different rates.
 * Both are built with snprintf on the once-a-second path (the same way
 * ui_producer builds its own keys); neither is on a per-frame path.
 * -------------------------------------------------------------------------- */

#define DF_KEY_CAP 224

/* Worst-case lengths of the two key formats, counted from the types that feed
   them so the numbers are checkable rather than folklore:
     style block   six uint8 numerics (3 digits each)            18
                   two uint16 numerics (5 digits each)           10
                   nine flags (one digit each)                    9
                   sixteen commas                                16
                   the widest label (26) + NUL                   27  ->  80
     tick key      "F0T|" 4 + style 79 + nine "|%u" (1,1,2,2,2,3,5,5,5 = 26
                   digits + 9 separators = 35)
                   + three "|%s" (23 + 23 + 17 + 3 separators = 66) + NUL -> 185
     bake key      "F0B|" 4 + style 79 + "|" + 5 x 5 digits + 4 commas   (30)
                   + "|" + 5 x 5 digits + 4 commas (30)
                   + "|" + 2 x 5 digits + 1 comma (12) + NUL         -> 156
   (a printed time is a uint16_t, so DF_TIME_NONE=65535 is 5 digits, not 3).
   The asserts are why a caller may hand DF_KEY_CAP bytes to either key
   function and get a complete key instead of a silent 0. */
#define DF_KEY_STYLE_MAX 80
#define DF_KEY_FULL_MAX  185
#define DF_KEY_BAKE_MAX  156

_Static_assert(DF_KEY_CAP >= DF_KEY_STYLE_MAX,
               "the style block of a draw key must fit the key scratch buffer");
_Static_assert(DF_KEY_CAP >= DF_KEY_FULL_MAX,
               "DF_KEY_CAP bytes must hold a complete tick key");
_Static_assert(DF_KEY_CAP >= DF_KEY_BAKE_MAX,
               "DF_KEY_CAP bytes must hold a complete bake key");

/* The style half of both keys, in one place: the two keys cannot disagree about
   which fields the style has, and adding a style field is one edit here. A
   style change re-bakes (page 0 clears), which is what keeps a moved rectangle
   from leaving a ghost. */
static size_t face0_key_style(char *out, size_t cap, const display_face_style_t *s)
{
    int wrote;

    if (!out || cap == 0) {
        return 0;
    }

    wrote = snprintf(out, cap,
                     "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%s",
                     (unsigned)s->paper, (unsigned)s->highlight,
                     (unsigned)s->dial, (unsigned)s->brightness,
                     (unsigned)s->hl_rgb565, (unsigned)s->dial_rgb565,
                     (unsigned)s->clock_px, (unsigned)s->card_px,
                     s->time_24h ? 1u : 0u, s->dial_mmss ? 1u : 0u,
                     s->micro_labels ? 1u : 0u, s->iqamah ? 1u : 0u,
                     s->pills ? 1u : 0u, s->jumuah ? 1u : 0u,
                     s->weather ? 1u : 0u, s->lattice ? 1u : 0u,
                     s->watermark ? 1u : 0u, s->masjid_label);

    if (wrote < 0 || (size_t)wrote >= cap) {
        return 0;
    }
    return (size_t)wrote;
}

size_t display_face0_key(const display_face_style_t *style,
                         const display_face_data_t *data,
                         char *out, size_t cap)
{
    char sbuf[DF_KEY_CAP];
    int wrote;

    if (!style || !data || !out || cap == 0) {
        return 0;
    }
    if (face0_key_style(sbuf, sizeof sbuf, style) == 0) {
        return 0;
    }

    wrote = snprintf(out, cap,
                     "F0T|%s|%u|%u|%u|%u|%u|%u|%u|%u|%u|%s|%s|%s",
                     sbuf,
                     data->valid ? 1u : 0u, data->rtc_untrusted ? 1u : 0u,
                     (unsigned)data->hour24, (unsigned)data->minute,
                     (unsigned)data->second,
                     (unsigned)data->next_idx, (unsigned)data->next_in_min,
                     (unsigned)data->next_span_min, (unsigned)data->midnight_min,
                     data->greg_line, data->hijri_line, data->weather_line);

    if (wrote < 0 || (size_t)wrote >= cap) {
        return 0;
    }
    return (size_t)wrote;
}

size_t display_face0_bake_key(const display_face_style_t *style,
                              const display_face_data_t *data,
                              char *out, size_t cap)
{
    char sbuf[DF_KEY_CAP];
    int wrote;

    if (!style || !out || cap == 0) {
        return 0;
    }
    if (face0_key_style(sbuf, sizeof sbuf, style) == 0) {
        return 0;
    }

    /* The printable values only: the ten prayer times plus sunrise and sunset,
       which the pills print. A missing value (or no data at all) prints
       DF_TIME_NONE, which no valid minute count can equal. */
    wrote = snprintf(out, cap,
                     "F0B|%s|%u,%u,%u,%u,%u|%u,%u,%u,%u,%u|%u,%u",
                     sbuf,
                     (unsigned)(data ? data->adhan_min[0] : DF_TIME_NONE),
                     (unsigned)(data ? data->adhan_min[1] : DF_TIME_NONE),
                     (unsigned)(data ? data->adhan_min[2] : DF_TIME_NONE),
                     (unsigned)(data ? data->adhan_min[3] : DF_TIME_NONE),
                     (unsigned)(data ? data->adhan_min[4] : DF_TIME_NONE),
                     (unsigned)(data ? data->jamat_min[0] : DF_TIME_NONE),
                     (unsigned)(data ? data->jamat_min[1] : DF_TIME_NONE),
                     (unsigned)(data ? data->jamat_min[2] : DF_TIME_NONE),
                     (unsigned)(data ? data->jamat_min[3] : DF_TIME_NONE),
                     (unsigned)(data ? data->jamat_min[4] : DF_TIME_NONE),
                     (unsigned)(data ? data->sunrise_min : DF_TIME_NONE),
                     (unsigned)(data ? data->sunset_min : DF_TIME_NONE));

    if (wrote < 0 || (size_t)wrote >= cap) {
        return 0;
    }
    return (size_t)wrote;
}

/* --------------------------------------------------------------------------
 * Tick -- the live values
 * -------------------------------------------------------------------------- */

bool display_face0_tick(const display_face_geom_t *g,
                        const display_face_style_t *style,
                        const display_face_data_t *data,
                        dm_frame_t *out)
{
    dm_frame_t f;
    uint8_t n = 0;
    df_hero_layout_t hl;
    hal_gfx_color_t sheet;
    hal_gfx_color_t card;
    hal_gfx_color_t ink;
    hal_gfx_color_t muted;
    hal_gfx_color_t accent;
    char buf[DF_LINE_MAX + 1];

    if (!g || !style || !data || !out) {
        return false;
    }

    memset(&f, 0, sizeof f);
    face0_hero_layout(g, style, &hl);

    sheet  = df_paper_sheet(style);
    card   = df_paper_card(style);
    ink    = df_color(DF_RGB_INK);
    muted  = df_color(DF_RGB_INK_MUTED);
    accent = df_highlight(style);

    /* 1. the clock, and 2. AM/PM beside it -- skipped entirely in 24-hour mode,
       where the meridiem box is simply part of the cartouche. Nothing baked the
       old AM/PM into that box, so skipping leaves no ghost. */
    df_build_clock(buf, sizeof buf, data, style->time_24h);
    face0_push_line(&f, &n, &hl.clock, ink, card, buf);

    if (!style->time_24h) {
        df_build_meridiem(buf, sizeof buf, data);
        face0_push_line(&f, &n, &hl.meridiem, muted, card, buf);
    }

    /* 3. and 4. the two date lines. */
    if (data->valid) {
        face0_pad_upper(buf, sizeof buf, data->greg_line, DF_DATE_COLS);
        face0_push_line(&f, &n, &hl.greg, ink, card, buf);

        face0_pad_upper(buf, sizeof buf, data->hijri_line, DF_DATE_COLS);
        face0_push_line(&f, &n, &hl.hijri, muted, card, buf);
    } else {
        face0_push_line(&f, &n, &hl.greg, muted, card, "NO DATE         ");
        face0_push_line(&f, &n, &hl.hijri, muted, card, "                ");
    }

    /* 5. the countdown, in the error colour when there is nothing to count to.
       Its form is the contract's dial_mode: whole minutes or hh:mm. */
    df_build_next(buf, sizeof buf, data, style->dial_mmss);
    face0_push_line(&f, &n, &hl.next,
                    (!data->valid || data->rtc_untrusted) ? df_color(DF_RGB_ERROR)
                                                          : accent,
                    card, buf);

    /* 6. and 7. the dial: clear the interior, then draw the sweep hand. Clearing
       is what keeps the face stateless -- no previous angle to remember. */
    if (n < DM_MAX_CMDS_PER_FRAME) {
        dm_cmd_fill_circle(&f.cmds[n++], g->dial.cx, g->dial.cy,
                           (int16_t)(g->dial.r - 2), sheet);
    }
    if (data->valid && n < DM_MAX_CMDS_PER_FRAME) {
        uint16_t deg = (uint16_t)((data->second % 60u) * 6u);
        int16_t  r   = (int16_t)(g->dial.r - 4);
        int16_t  x1  = (int16_t)(g->dial.cx + ((int32_t)r * df_cos_deg(deg)) / 1000);
        int16_t  y1  = (int16_t)(g->dial.cy + ((int32_t)r * df_sin_deg(deg)) / 1000);

        dm_cmd_draw_line(&f.cmds[n++], g->dial.cx, g->dial.cy, x1, y1,
                         df_dial_color(style));
    }

    /* 8. the progress fill, in whole pixels of the baked track. */
    {
        df_rect_t fill = g->bar;
        int32_t   done = 1000;

        if (data->next_idx < DF_PRAYER_COUNT && data->next_span_min > 1u) {
            uint16_t span = data->next_span_min;
            uint16_t left = (data->next_in_min < span)
                            ? (uint16_t)(span - data->next_in_min) : 0u;
            done = ((int32_t)left * 1000) / (int32_t)span;
        }
        fill.w = (int16_t)(((int32_t)g->bar.w * done) / 1000);
        (void)df_push_fill_rect(&f, &n, &fill, accent);
    }

    /* 9. the weather chip. Always painted (padded, so an empty string wipes the
       previous reading) while the chip is enabled; with `weather` off the bake
       drew no pill either, so there is nothing to erase or to draw. */
    if (style->weather) {
        int32_t h = (int32_t)(g->chip.w - 16) / DF_CHIP_COLS;
        int32_t max_h = (int32_t)g->chip.h - 8;

        if (h > max_h) {
            h = max_h;
        }
        if (h < DF_TEXT_MIN_H) {
            h = DF_TEXT_MIN_H;
        }
        if (h > DF_TEXT_MAX_H) {
            h = DF_TEXT_MAX_H;
        }

        face0_pad_upper(buf, sizeof buf, data->weather_line, DF_CHIP_COLS);
        (void)df_push_text(&f, &n, (int16_t)(g->chip.x + 8),
                           (int16_t)(g->chip.y + ((int32_t)g->chip.h - h) / 2),
                           (uint16_t)h, ink, card, buf);
    }

    /* 10..14. the accent bars. The highlighted bar is the prayer whose INTERVAL
       we are in, which is the previous adhan in the cycle -- not `next_idx`:
       after Isha the next adhan is tomorrow's Fajr, but the interval the panel
       is sitting in is still Isha's, and before Fajr it is yesterday's Isha. The
       countdown line above still counts to the next adhan. */
    {
        const int current = face0_current_idx(data);

        for (int i = 0; i < DF_PRAYER_COUNT; i++) {
            (void)df_push_fill_rect(&f, &n, &g->accent[i],
                                    (i == current) ? accent : muted);
        }
    }

    if (n > DF_FACE0_TICK_MAX_CMDS) {
        return false;   /* the contract in display_faces.h is 16; keep it honest */
    }

    f.cmd_count = n;
    *out = f;
    return true;
}

