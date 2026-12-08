/*
 * test_face0.cpp
 *
 * Host-side checks for components/display_faces -- display face 0
 * ("masjidal_parchment") and the registry/helpers it shares.
 *
 * The Makefile compiles the REAL component sources (display_faces.c,
 * face0_masjidal_parchment.c and the generated face_assets.c) and links them
 * here. Nothing in this file re-implements the layout: every number asserted
 * below comes out of display_face0_geom() / _bake() / _tick(), so a change to
 * the design that breaks a contract (a card outside the panel, a tick frame that
 * overflows DM_MAX_CMDS_PER_FRAME, a clock field that is not 5 columns wide) is
 * caught here rather than on the panel.
 *
 * No ESP-IDF, no HAL, no FreeRTOS, no NVS: the face only fills dm_frame_t
 * descriptors, and display_manager.h / hal_gfx.h are header-only for the
 * dm_cmd_* builders and HAL_GFX_ColorFromRGB. That is the whole reason the face
 * lives in its own component instead of inside ui_producer.
 *
 * What is covered:
 *   registry      ids, names, "is this component the renderer" answers
 *   geometry      landscape + portrait inside-the-panel invariants, no overlap,
 *                 determinism, rejection below DF_MIN_PANEL_*, out untouched
 *   bake          three pages, page bounds, per-page command budget, the clear
 *                 is the sheet colour, the band icons and their ids, printed
 *                 labels/times (including the dashes form when data is NULL)
 *   tick          the command budget (one frame per second), the fixed-width
 *                 clock field, AM/PM, both date lines uppercased, the countdown
 *                 line (whole minutes / hh:mm, "+1d" on tomorrow's Fajr), the
 *                 stateless dial, the progress fill arithmetic, the chip, and the
 *                 accent bar that follows the CURRENT interval (not next_idx)
 *   keys          tick key changes with the clock/weather, bake key does not;
 *                 bake key changes with a printed prayer time, tick key does not
 *   assets        the generated lattice: sizes, ids, colours, periodicity
 *
 * Output: "ok"/"FAIL" per check, then PASSED/FAILED (N checks, M failures);
 * exit code 1 on any failure, so CI needs no parser.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "display_faces.h"
#include "display_faces_internal.h"

/* ---- harness ----------------------------------------------------------- */

static int g_checks = 0;
static int g_fails  = 0;

static void expect(bool ok, const char *what)
{
    g_checks++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        g_fails++;
    }
}

/* ---- fixtures ---------------------------------------------------------- */

/* The shipped look, straight from the component: the same picture a fresh
   board renders (cream paper, the contract's accent pair, clock 62 / card 15,
   every caption and pill on). A test that needs a different picture copies
   this and changes one field, which is also how a "one gate off" case is
   written below. */
static display_face_style_t default_style()
{
    display_face_style_t s;

    memset(&s, 0, sizeof s);
    (void)display_face_style_default(&s);
    return s;
}

/* 07:05:30, Dhuhr next in 01:15 out of a 05:00 span, chip "12C CLEAR",
   sunrise 07:52 / sunset 15:58. */
static display_face_data_t sample_data()
{
    display_face_data_t d;

    memset(&d, 0, sizeof d);
    d.valid         = true;
    d.rtc_untrusted = false;
    d.hour24        = 7;
    d.minute        = 5;
    d.second        = 30;

    snprintf(d.greg_line, sizeof d.greg_line, "Wed 04 Dec 2026");
    snprintf(d.hijri_line, sizeof d.hijri_line, "12 Rabi I 1448");

    d.adhan_min[0] = 6 * 60 + 12;    /* Fajr     06:12 */
    d.adhan_min[1] = 12 * 60 + 20;   /* Dhuhr    12:20 */
    d.adhan_min[2] = 15 * 60 + 40;   /* Asr      15:40 */
    d.adhan_min[3] = 17 * 60 + 55;   /* Maghrib  17:55 */
    d.adhan_min[4] = 19 * 60 + 20;   /* Isha     19:20 */

    d.jamat_min[0] = 6 * 60 + 30;
    d.jamat_min[1] = 13 * 60 + 0;
    d.jamat_min[2] = 16 * 60 + 5;
    d.jamat_min[3] = 18 * 60 + 10;
    d.jamat_min[4] = 19 * 60 + 45;

    d.sunrise_min = 7 * 60 + 52;
    d.sunset_min  = 15 * 60 + 58;

    /* Islamic midnight, where Isha's interval ends (DEFERRED_WORK A1): the
       sunset->Fajr midpoint of this row, (15:58 + 06:12 + 24:00) / 2 = 23:05. */
    d.midnight_min = 23 * 60 + 5;

    d.next_idx      = 1;   /* Dhuhr */
    d.next_in_min   = 75;
    d.next_span_min = 300;

    snprintf(d.weather_line, sizeof d.weather_line, "12C CLEAR");
    return d;
}

/* 22:46 on a December night, Horsham: face1.html's own winter row
   (06:05 / 11:56 / 13:40 / 16:01 / 17:32). Every adhan of the day has passed, so
   the next one is TOMORROW's Fajr -- 07:19 away, across midnight -- while the
   interval the panel is sitting in is still Isha's. This is the fixture the face
   has to get right twice over: the highlight must stay on Isha and the countdown
   must say "+1d" rather than pretending Fajr is 07:19 away today. */
static display_face_data_t night_data()
{
    display_face_data_t d = sample_data();

    d.hour24 = 22;
    d.minute = 46;
    d.second = 0;

    d.adhan_min[0] = 6 * 60 + 5;    /* Fajr     06:05 */
    d.adhan_min[1] = 11 * 60 + 56;  /* Dhuhr    11:56 */
    d.adhan_min[2] = 13 * 60 + 40;  /* Asr      13:40 */
    d.adhan_min[3] = 16 * 60 + 1;   /* Maghrib  16:01 */
    d.adhan_min[4] = 17 * 60 + 32;  /* Isha     17:32 */

    /* Islamic midnight for this winter row, (16:01 + 06:05 + 24:00) / 2 = 23:03,
       so 22:46 is inside Isha's interval and 05:00 the next morning is not (A1). */
    d.midnight_min = 23 * 60 + 3;

    d.next_idx      = 0;            /* tomorrow's Fajr */
    d.next_in_min   = (uint16_t)(24 * 60 - (22 * 60 + 46) + d.adhan_min[0]);
    d.next_span_min = (uint16_t)(24 * 60 - d.adhan_min[4] + d.adhan_min[0]);
    return d;
}

/* ---- frame helpers ----------------------------------------------------- */

/* Index of the accent bar painted in the style's highlight colour, or -1. The
   progress fill uses the same colour, so the match is on the bar's position: the
   accents live inside the cards, the fill in the hero. This is the face's
   "highlighted card" -- the prayer whose interval is running. */
static int highlight_index(const dm_frame_t *f, const display_face_geom_t *g,
                           const display_face_style_t *st)
{
    for (int i = 0; i < (int)f->cmd_count; i++) {
        if (f->cmds[i].type != DM_CMD_FILL_RECT ||
            f->cmds[i].arg.rect.color != df_highlight(st)) {
            continue;
        }
        for (int k = 0; k < DF_PRAYER_COUNT; k++) {
            if (f->cmds[i].arg.rect.x == g->accent[k].x &&
                f->cmds[i].arg.rect.y == g->accent[k].y) {
                return k;
            }
        }
    }
    return -1;
}

/* The n-th *text* command in the frame, not the n-th command: the tick frame
   interleaves circles, lines and rectangles between the labels, and a test
   should not have to know the exact command order to read a line of text. */
static const char *text_at(const dm_frame_t *f, int n)
{
    int seen = 0;

    for (int i = 0; i < (int)f->cmd_count; i++) {
        if (f->cmds[i].type != DM_CMD_DRAW_TEXT_TINT) {
            continue;
        }
        if (seen == n) {
            return f->cmds[i].arg.text_tint.text;
        }
        seen++;
    }
    return "";
}

static int count_type(const dm_frame_t *f, dm_cmd_type_t t)
{
    int c = 0;

    for (int i = 0; i < (int)f->cmd_count; i++) {
        if (f->cmds[i].type == t) {
            c++;
        }
    }
    return c;
}

static const dm_cmd_t *nth_type(const dm_frame_t *f, dm_cmd_type_t t, int k)
{
    int seen = 0;

    for (int i = 0; i < (int)f->cmd_count; i++) {
        if (f->cmds[i].type == t) {
            if (seen == k) {
                return &f->cmds[i];
            }
            seen++;
        }
    }
    return NULL;
}

/* "Untouched" is checked byte-wise: a failed build must not have written a
   single field, the way a caller's previous good frame would be lost. */
static void poison_frame(dm_frame_t *f)
{
    memset(f, 0xA5, sizeof *f);
}

static bool bytes_are(const void *p, size_t n, unsigned char v)
{
    const unsigned char *b = (const unsigned char *)p;

    for (size_t i = 0; i < n; i++) {
        if (b[i] != v) {
            return false;
        }
    }
    return true;
}

static bool frame_is_poisoned(const dm_frame_t *f)
{
    return bytes_are(f, sizeof *f, 0xA5);
}

static bool rect_fits(const df_rect_t *inner, const df_rect_t *outer)
{
    return inner->x >= outer->x && inner->y >= outer->y &&
           inner->x + inner->w <= outer->x + outer->w &&
           inner->y + inner->h <= outer->y + outer->h;
}

static bool rect_inside_panel(const df_rect_t *r, const display_face_geom_t *g)
{
    return r->x >= 0 && r->y >= 0 && r->x + r->w <= g->w && r->y + r->h <= g->h;
}

int main(void)
{
    /* ---------- registry ------------------------------------------------ */
    printf("--- registry ---\n");
    expect(display_faces_count() == (uint8_t)DISPLAY_FACE_COUNT,
           "display_faces_count() == DISPLAY_FACE_COUNT");
    expect(strcmp(display_faces_name(DISPLAY_FACE_MASJIDAL_PARCHMENT),
                  "masjidal_parchment") == 0,
           "face 0 is named masjidal_parchment (the persisted string)");
    expect(strcmp(display_faces_name(DISPLAY_FACE_CLASSIC), "classic") == 0,
           "face 1 is named classic");
    expect(strcmp(display_faces_name(200), "?") == 0,
           "an out-of-range id names as \"?\", never NULL");
    expect(display_faces_is_implemented(DISPLAY_FACE_MASJIDAL_PARCHMENT),
           "face 0 is rendered by this component");
    expect(!display_faces_is_implemented(DISPLAY_FACE_CLASSIC),
           "face 1 is NOT claimed here (ui_producer renders it)");
    expect(!display_faces_is_implemented(200),
           "an out-of-range id is not implemented");

    /* ---------- the shipped style and its palette ----------------------- */
    printf("--- style ---\n");
    {
        display_face_style_t def;

        memset(&def, 0xA5, sizeof def);
        expect(display_face_style_default(&def) &&
               def.paper == DF_PAPER_CREAM && def.brightness == 100 &&
               def.hl_rgb565 == 0x2E36 && def.dial_rgb565 == 0xD943 &&
               def.clock_px == 62 && def.card_px == 15 &&
               def.micro_labels && def.iqamah && def.pills && def.jumuah &&
               def.weather && def.lattice && def.watermark &&
               !def.time_24h && !def.dial_mmss && def.masjid_label[0] == '\0',
               "display_face_style_default() is the shipped contract default");
        expect(!display_face_style_default(NULL),
               "display_face_style_default(NULL) is refused, not a crash");
        expect(df_highlight(&def) == (hal_gfx_color_t)0x2E36 &&
               df_dial_color(&def) == (hal_gfx_color_t)0xD943,
               "the default accent pair is the contract's RGB565 pair");

        display_face_style_t zero;
        memset(&zero, 0, sizeof zero);
        expect(df_highlight(&zero) == df_color(DF_RGB_HL_EMERALD) &&
               df_dial_color(&zero) == df_color(DF_RGB_DIAL_VERMILION),
               "a zeroed 565 falls back to the named palette entry");

        display_face_style_t ivory;
        memset(&ivory, 0, sizeof ivory);
        ivory.paper      = DF_PAPER_IVORY;
        ivory.brightness = 100;
        expect(df_paper_sheet(&ivory) == df_color(0xF4F0E4) &&
               df_paper_card(&ivory) == df_color(0xFDFBF4),
               "DF_PAPER_IVORY is the contract's ivory sheet/card pair");
        expect(DF_PAPER_COUNT == 5,
               "the paper table has five tones (cream/sand/sage/slate/ivory)");
    }

    /* ---------- geometry: 480x320 landscape ----------------------------- */
    printf("--- geometry 480x320 ---\n");
    display_face_geom_t land;
    memset(&land, 0, sizeof land);
    bool ok = display_face0_geom(480, 320, &land);

    expect(ok, "480x320 geometry succeeds");
    expect(!land.portrait, "480x320 is landscape");
    expect(land.band_h == DF_LATTICE_H, "band height == DF_LATTICE_H");
    expect(land.hero.x == 10 && land.hero.w == 262,
           "hero sits at x=10 and takes 58 % of the free width");
    expect(land.hero.y == land.band_h + 6,
           "hero starts just below the top band");
    expect(rect_inside_panel(&land.hero, &land), "hero is inside the panel");

    expect(land.bar.x >= land.hero.x && land.bar.w > 0 &&
           land.bar.y + land.bar.h <= land.hero.y + land.hero.h,
           "progress track is inside the hero");

    expect(land.dial.r >= 8 && land.dial.r <= 30,
           "dial radius is clamped to a visible, in-row size");

    expect(land.chip.h > 0 && land.chip.w > 0 &&
           land.chip.x >= land.hero.x + land.hero.w &&
           rect_inside_panel(&land.chip, &land),
           "weather chip is right of the hero and inside the panel");

    bool cards_ok    = true;
    bool accents_ok  = true;
    bool stacking_ok = true;

    for (int i = 0; i < DF_PRAYER_COUNT; i++) {
        if (!rect_inside_panel(&land.card[i], &land) || land.card[i].h < 20) {
            cards_ok = false;
        }
        if (!rect_fits(&land.accent[i], &land.card[i])) {
            accents_ok = false;
        }
        if (i > 0 && land.card[i].y < land.card[i - 1].y + land.card[i - 1].h) {
            stacking_ok = false;
        }
        if (land.card[i].x != land.card[0].x ||
            land.card[i].w != land.card[0].w) {
            cards_ok = false;
        }
    }
    expect(cards_ok, "all five cards are inside the panel, same column, h >= 20");
    expect(accents_ok, "every accent bar is inside its card");
    expect(stacking_ok, "the cards do not overlap each other");

    display_face_geom_t again;
    memset(&again, 0, sizeof again);
    (void)display_face0_geom(480, 320, &again);
    expect(memcmp(&land, &again, sizeof land) == 0,
           "geometry is a pure function of (W, H)");

    /* ---------- geometry: 320x480 portrait ------------------------------ */
    printf("--- geometry 320x480 ---\n");
    display_face_geom_t port;
    memset(&port, 0, sizeof port);

    expect(display_face0_geom(320, 480, &port), "320x480 geometry succeeds");
    expect(port.portrait, "320x480 is portrait");
    expect(port.hero.x == 10 && port.hero.w == 300,
           "portrait hero spans the full content width");
    expect(port.hero.h > 0 && port.hero.y + port.hero.h < port.h - port.band_h,
           "portrait hero ends above the bottom band");
    expect(port.card[0].y >= port.hero.y + port.hero.h,
           "portrait cards start below the hero");
    expect(port.card[DF_PRAYER_COUNT - 1].y + port.card[DF_PRAYER_COUNT - 1].h
               <= port.h - port.band_h,
           "the last portrait card ends above the bottom band");

    bool port_ok = true;

    for (int i = 0; i < DF_PRAYER_COUNT; i++) {
        if (!rect_inside_panel(&port.card[i], &port) ||
            !rect_fits(&port.accent[i], &port.card[i])) {
            port_ok = false;
        }
    }
    expect(port_ok, "every portrait card and accent is inside the panel");
    expect(rect_inside_panel(&port.bar, &port) && rect_fits(&port.bar, &port.hero),
           "portrait progress track is inside the hero");
    expect(rect_inside_panel(&port.chip, &port),
           "portrait weather chip is inside the panel");
    expect(port.dial.cx - port.dial.r >= 0 &&
           port.dial.cx + port.dial.r <= port.w,
           "portrait dial ring is inside the panel");

    /* ---------- geometry: refusals are refusals, not best efforts ------- */
    printf("--- geometry refusals ---\n");
    expect(!display_face0_geom(480, 320, NULL), "NULL out is rejected");
    expect(!display_face0_geom(DF_MIN_PANEL_W - 1, 320, &again),
           "a panel narrower than DF_MIN_PANEL_W is rejected");
    expect(!display_face0_geom(480, DF_MIN_PANEL_H - 1, &again),
           "a panel shorter than DF_MIN_PANEL_H is rejected");
    expect(!display_face0_geom(200, 200, &again),
           "200x200 is rejected (the hero column would not fit)");

    memset(&again, 0xA5, sizeof again);
    expect(!display_face0_geom(100, 100, &again) &&
           bytes_are(&again, sizeof again, 0xA5),
           "a rejected geometry call writes nothing into *out");

    /* ---------- bake: five pages, fixed budgets ------------------------- */
    printf("--- bake ---\n");
    display_face_style_t st = default_style();
    display_face_data_t  d  = sample_data();
    dm_frame_t fr;

    hal_gfx_color_t sheet = df_paper_sheet(&st);
    hal_gfx_color_t card  = df_paper_card(&st);

    uint8_t page_cmds[DF_FACE0_BAKE_FRAMES];
    bool pages_ok = true;

    for (uint8_t p = 0; p < DF_FACE0_BAKE_FRAMES; p++) {
        memset(&fr, 0, sizeof fr);
        if (!display_face0_bake(&land, &st, &d, p, &fr) ||
            fr.cmd_count == 0 || fr.cmd_count > DM_MAX_CMDS_PER_FRAME) {
            pages_ok = false;
        }
        page_cmds[p] = fr.cmd_count;
    }
    expect(pages_ok,
           "every bake page builds, non-empty and within DM_MAX_CMDS_PER_FRAME");

    int total_cmds = 0;
    for (uint8_t p = 0; p < DF_FACE0_BAKE_FRAMES; p++) {
        total_cmds += page_cmds[p];
    }
    expect(total_cmds <= DF_FACE0_BAKE_FRAMES * DM_MAX_CMDS_PER_FRAME,
           "the five pages together fit the bake budget (<= 5 x 16 commands)");

    memset(&fr, 0, sizeof fr);
    (void)display_face0_bake(&land, &st, &d, 0, &fr);
    expect(fr.cmds[0].type == DM_CMD_CLEAR,
           "page 0 starts by clearing the panel (it must be submitted first)");
    expect(fr.cmds[0].arg.clear.color == sheet,
           "the clear colour is the brightness-scaled sheet colour");

    const dm_cmd_t *band0 = nth_type(&fr, DM_CMD_BLIT_ICON, 0);
    const dm_cmd_t *band1 = nth_type(&fr, DM_CMD_BLIT_ICON, 1);

    expect(count_type(&fr, DM_CMD_BLIT_ICON) == 2 && band0 != NULL &&
           band1 != NULL &&
           band0->arg.icon.icon_id == (uint16_t)DF_ICON_LATTICE_LANDSCAPE &&
           band1->arg.icon.icon_id == (uint16_t)DF_ICON_LATTICE_LANDSCAPE,
           "page 0 blits the 480-wide lattice into both bands");
    expect(band0 != NULL && band0->arg.icon.x == 0 && band0->arg.icon.y == 0 &&
           band1 != NULL && band1->arg.icon.y == land.h - DF_LATTICE_H,
           "the bands sit on the top and bottom edges");
    expect(count_type(&fr, DM_CMD_FILL_RECT) == 3,
           "page 0 fills the hero, the chip and the progress track");
    expect(count_type(&fr, DM_CMD_DRAW_RECT) == 4,
           "page 0 draws the double gold rule, the watermark rule and the chip frame");

    const dm_cmd_t *hero_fill = nth_type(&fr, DM_CMD_FILL_RECT, 0);
    expect(hero_fill != NULL && hero_fill->arg.rect.color == card,
           "the hero is filled with the card tone, not the sheet");

    memset(&fr, 0, sizeof fr);
    (void)display_face0_bake(&land, &st, &d, 1, &fr);
    expect(count_type(&fr, DM_CMD_FILL_RECT) == 2 * DF_PRAYER_COUNT,
           "page 1 fills five cards and five accent placeholders");
    expect(count_type(&fr, DM_CMD_DRAW_RECT) == DF_PRAYER_COUNT,
           "page 1 frames each card in gold");
    expect(fr.cmd_count == 3 * DF_PRAYER_COUNT,
           "page 1 is exactly 15 commands");

    memset(&fr, 0, sizeof fr);
    (void)display_face0_bake(&land, &st, &d, 2, &fr);
    expect(count_type(&fr, DM_CMD_DRAW_TEXT_TINT) == 2 * DF_PRAYER_COUNT,
           "page 2 prints a label and the adhan/jamat pair per card");
    expect(strncmp(text_at(&fr, 0), "FAJR   ", 7) == 0,
           "the first printed label is FAJR, padded to 7 columns");
    expect(strncmp(text_at(&fr, 1), "06:12  06:30", 12) == 0,
           "the first card prints adhan and jamat, 12 columns wide");
    expect(strncmp(text_at(&fr, 9), "19:20  19:45", 12) == 0,
           "the last card prints Isha's adhan and jamat");
    expect(fr.cmd_count == 2 * DF_PRAYER_COUNT + 2,
           "page 2 is 12 commands: ten card lines, the ring and the hub");

    const dm_cmd_t *ring = nth_type(&fr, DM_CMD_DRAW_CIRCLE, 0);
    const dm_cmd_t *hub  = nth_type(&fr, DM_CMD_FILL_CIRCLE, 0);

    expect(ring != NULL && ring->arg.circle.cx == land.dial.cx &&
           ring->arg.circle.cy == land.dial.cy &&
           ring->arg.circle.r == land.dial.r,
           "the baked dial ring matches the geometry (one source for both)");
    expect(hub != NULL && hub->arg.circle.r == 2,
           "the dial hub is a baked 2 px disc");
    expect(hub != NULL &&
           hub->arg.circle.color == (hal_gfx_color_t)st.dial_rgb565,
           "the baked hub uses the explicit dial_rgb565 colour");

    memset(&fr, 0, sizeof fr);
    (void)display_face0_bake(&land, &st, &d, 3, &fr);
    expect(count_type(&fr, DM_CMD_DRAW_TEXT_TINT) == 2 * DF_PRAYER_COUNT &&
           strcmp(text_at(&fr, 0), "ATHAN") == 0 &&
           strcmp(text_at(&fr, 1), "IQAMAH") == 0,
           "page 3 prints the ATHAN / IQAMAH micro captions for all five cards");

    memset(&fr, 0, sizeof fr);
    (void)display_face0_bake(&land, &st, &d, 4, &fr);
    expect(strcmp(text_at(&fr, 0), "SUNRISE") == 0 &&
           strcmp(text_at(&fr, 1), "07:52") == 0 &&
           strcmp(text_at(&fr, 2), "SUNSET") == 0 &&
           strcmp(text_at(&fr, 3), "15:58") == 0 &&
           strcmp(text_at(&fr, 4), "JUMU'AH") == 0 &&
           strcmp(text_at(&fr, 5), "13:00") == 0,
           "page 4 prints sunrise, sunset and the Dhuhr jamat as Jumu'ah");
    expect(count_type(&fr, DM_CMD_FILL_RECT) == DF_PILL_COUNT &&
           count_type(&fr, DM_CMD_DRAW_RECT) == DF_PILL_COUNT,
           "each pill is one fill and one frame");
    expect(fr.cmd_count == 12,
           "page 4 is 12 commands with the three default pills and no footer");

    /* ---------- bake: the masjid footer --------------------------------- */
    {
        display_face_style_t with_label = default_style();

        snprintf(with_label.masjid_label, sizeof with_label.masjid_label,
                 "Demo Masjid");
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &with_label, &d, 4, &fr);
        expect(count_type(&fr, DM_CMD_DRAW_TEXT_TINT) == 7 &&
               strcmp(text_at(&fr, 6), "PRAYER TIMINGS FOR DEMO MASJID") == 0,
               "the footer prints the prefix and the label, uppercased");

        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&port, &with_label, &d, 4, &fr);
        expect(count_type(&fr, DM_CMD_DRAW_TEXT_TINT) == 6,
               "the footer is dropped (not squeezed) when the hero has no room");

        /* A label too long to share the command loses the prefix, never its
           own tail: a truncated mosque name would be worse than a bare one. */
        snprintf(with_label.masjid_label, sizeof with_label.masjid_label,
                 "MASJID AL-NOOR BAHWALPUR");   /* 23 chars */
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &with_label, &d, 4, &fr);
        expect(strcmp(text_at(&fr, 6), "MASJID AL-NOOR BAHWALPUR") == 0,
               "a 23-character label prints alone rather than truncated");
    }

    /* ---------- bake: one gate at a time ------------------------------- */
    {
        display_face_style_t off = default_style();

        off.lattice = false;
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 0, &fr);
        expect(count_type(&fr, DM_CMD_BLIT_ICON) == 0,
               "lattice_enable=false drops both band blits");

        off = default_style();
        off.watermark = false;
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 0, &fr);
        expect(count_type(&fr, DM_CMD_DRAW_RECT) == 3,
               "watermark_enable=false drops the watermark rule");

        off = default_style();
        off.weather = false;
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 0, &fr);
        expect(count_type(&fr, DM_CMD_FILL_RECT) == 2 &&
               count_type(&fr, DM_CMD_DRAW_RECT) == 3,
               "weather_enable=false drops the chip pill and its frame");

        off = default_style();
        off.iqamah = false;
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 2, &fr);
        expect(strncmp(text_at(&fr, 1), "06:12       ", 12) == 0,
               "iqamah_enable=false blanks the jamat column, keeping its width");

        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 3, &fr);
        expect(count_type(&fr, DM_CMD_DRAW_TEXT_TINT) == DF_PRAYER_COUNT,
               "iqamah_enable=false also drops the five IQAMAH captions");

        off = default_style();
        off.micro_labels = false;
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 3, &fr);
        expect(count_type(&fr, DM_CMD_DRAW_TEXT_TINT) == 0,
               "micro_labels=false leaves the caption page empty");

        off = default_style();
        off.pills = false;
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 4, &fr);
        expect(count_type(&fr, DM_CMD_FILL_RECT) == 1 &&
               strcmp(text_at(&fr, 0), "JUMU'AH") == 0,
               "pills_enable=false leaves only the Jumu'ah pill");

        off = default_style();
        off.jumuah = false;
        memset(&fr, 0, sizeof fr);
        (void)display_face0_bake(&land, &off, &d, 4, &fr);
        expect(count_type(&fr, DM_CMD_FILL_RECT) == 2 &&
               strcmp(text_at(&fr, 0), "SUNRISE") == 0,
               "jumuah_enable=false leaves the two sunrise/sunset pills");
    }

    /* ---------- bake: refusals and the dashes form ---------------------- */
    expect(!display_face0_bake(&land, &st, &d, DF_FACE0_BAKE_FRAMES, &fr),
           "a page index past the last page is rejected");
    expect(!display_face0_bake(NULL, &st, &d, 0, &fr),
           "bake rejects a NULL geometry");
    expect(!display_face0_bake(&land, NULL, &d, 0, &fr),
           "bake rejects a NULL style");
    expect(!display_face0_bake(&land, &st, &d, 0, NULL),
           "bake rejects a NULL out");

    poison_frame(&fr);
    expect(!display_face0_bake(&land, &st, &d, 9, &fr) && frame_is_poisoned(&fr),
           "a rejected bake leaves *out untouched (the caller keeps its frame)");

    memset(&fr, 0, sizeof fr);
    expect(display_face0_bake(&land, &st, NULL, 2, &fr) &&
           strncmp(text_at(&fr, 1), "--:--  --:--", 12) == 0,
           "without data the cards print --:-- instead of a guessed time");

    memset(&fr, 0, sizeof fr);
    (void)display_face0_bake(&land, &st, &d, 0, &fr);
    display_face_style_t dim = default_style();
    dim.brightness = 50;
    dm_frame_t dim_fr;
    memset(&dim_fr, 0, sizeof dim_fr);
    (void)display_face0_bake(&land, &dim, &d, 0, &dim_fr);
    expect(dim_fr.cmds[0].arg.clear.color == df_paper_sheet(&dim) &&
           dim_fr.cmds[0].arg.clear.color != sheet,
           "brightness scales the paper (a dim style is a different sheet)");

    /* ---------- bake: the band asset follows the panel width ------------ */
    memset(&fr, 0, sizeof fr);
    (void)display_face0_bake(&port, &st, &d, 0, &fr);
    band0 = nth_type(&fr, DM_CMD_BLIT_ICON, 0);
    band1 = nth_type(&fr, DM_CMD_BLIT_ICON, 1);
    expect(band0 != NULL &&
           band0->arg.icon.icon_id == (uint16_t)DF_ICON_LATTICE_PORTRAIT &&
           band1 != NULL && band1->arg.icon.y == port.h - DF_LATTICE_H,
           "a 320-wide panel gets the portrait band, top and bottom");

    display_face_geom_t odd;
    memset(&odd, 0, sizeof odd);
    bool odd_ok = display_face0_geom(260, 400, &odd);
    memset(&fr, 0, sizeof fr);
    bool odd_bake = odd_ok && display_face0_bake(&odd, &st, &d, 0, &fr);
    expect(odd_bake && count_type(&fr, DM_CMD_BLIT_ICON) == 0 &&
           fr.cmds[0].type == DM_CMD_CLEAR,
           "a panel width with no generated asset gets no band, never a"
           " wrong-size blit");

    /* ---------- tick: one frame, at most DF_FACE0_TICK_MAX_CMDS --------- */
    printf("--- tick ---\n");
    dm_frame_t tf;
    memset(&tf, 0, sizeof tf);

    expect(display_face0_tick(&land, &st, &d, &tf), "tick builds a frame");
    expect(tf.cmd_count <= DF_FACE0_TICK_MAX_CMDS,
           "the tick frame is within DF_FACE0_TICK_MAX_CMDS (16)");
    expect(tf.cmd_count == 14,
           "a full data set costs exactly 14 commands (the documented budget)");

    /* The negative-control arithmetic, always on: there is NO headroom for a
       bake layer on the per-second path. Five label commands -- the smallest
       bake row there is -- take the frame past DF_FACE0_TICK_MAX_CMDS, and a
       whole card page (the plan the mutation below describes) misses it by a
       mile. That is why the bake has pages of its own, and why the == 14 check
       above is the assertion that bites: a saturated frame is silent (the
       16-slot array stops the overflow at 16), so the composition is what
       carries the budget. The mutation was run: see the PR notes -- it failed
       four budget checks and was then reverted. */
    expect(tf.cmd_count + DF_PRAYER_COUNT > DF_FACE0_TICK_MAX_CMDS,
           "a per-second bake layer (5 label commands) would break the budget");
    expect(tf.cmd_count + page_cmds[2] > DF_FACE0_TICK_MAX_CMDS,
           "a whole card page per second is a dozen commands over the budget");

    expect(strcmp(text_at(&tf, 0), " 7:05") == 0,
           "the clock field is 5 columns: a 1-digit hour is padded, \" 7:05\"");
    expect(strcmp(text_at(&tf, 1), "AM") == 0, "07:05 is AM");
    expect(strcmp(text_at(&tf, 2), "WED 04 DEC 2026 ") == 0,
           "the Gregorian line is uppercased and padded to 16 columns");
    expect(strcmp(text_at(&tf, 3), "12 RABI I 1448  ") == 0,
           "the Hijri line is uppercased, 16 columns wide");
    expect(strcmp(text_at(&tf, 4), "DHUHR   IN 01:15") == 0,
           "the countdown names the next prayer and, an hour or more out, reads"
           " hh:mm (5 columns of the 16-column field)");

    const dm_cmd_t *dial_clear = nth_type(&tf, DM_CMD_FILL_CIRCLE, 0);
    const dm_cmd_t *hand       = nth_type(&tf, DM_CMD_DRAW_LINE, 0);

    expect(count_type(&tf, DM_CMD_FILL_CIRCLE) == 1 && dial_clear != NULL &&
           dial_clear->arg.circle.r == land.dial.r - 2 &&
           dial_clear->arg.circle.color == sheet,
           "the dial interior is cleared to the sheet colour on every tick");
    expect(hand != NULL &&
           hand->arg.line.x0 == land.dial.cx && hand->arg.line.y0 == land.dial.cy,
           "the second hand is one line from the dial centre");
    expect(hand != NULL &&
           hand->arg.line.x1 == (int16_t)(land.dial.cx - (land.dial.r - 4)) &&
           hand->arg.line.y1 == land.dial.cy,
           "at :30 the hand points left (cos 180 = -1, sin 180 = 0)");
    expect(hand != NULL &&
           hand->arg.line.color == df_dial_color(&st),
           "the hand uses the configured dial colour");

    const dm_cmd_t *prog = NULL;

    for (int i = 0; i < (int)tf.cmd_count; i++) {
        if (tf.cmds[i].type == DM_CMD_FILL_RECT &&
            tf.cmds[i].arg.rect.y == land.bar.y &&
            tf.cmds[i].arg.rect.h == land.bar.h) {
            prog = &tf.cmds[i];
            break;
        }
    }
    expect(prog != NULL && prog->arg.rect.w ==
               (int16_t)(((int32_t)land.bar.w * 750) / 1000),
           "225 of a 300 minute span fills 75 % of the track");
    expect(prog != NULL && prog->arg.rect.color == df_highlight(&st),
           "the progress fill uses the highlight colour");

    expect(strcmp(text_at(&tf, 5), "12C CLEAR ") == 0,
           "the chip prints the weather text uppercased, 10 columns wide");

    int accent_cmds = 0;
    int hl_count    = 0;
    int hl_index    = -1;
    bool accent_ok  = true;

    for (int i = 0; i < (int)tf.cmd_count; i++) {
        if (tf.cmds[i].type != DM_CMD_FILL_RECT) {
            continue;
        }
        for (int k = 0; k < DF_PRAYER_COUNT; k++) {
            if (tf.cmds[i].arg.rect.x != land.accent[k].x ||
                tf.cmds[i].arg.rect.y != land.accent[k].y) {
                continue;
            }
            accent_cmds++;
            if (tf.cmds[i].arg.rect.color == df_highlight(&st)) {
                hl_count++;
                hl_index = k;
            } else if (tf.cmds[i].arg.rect.color !=
                       df_color(DF_RGB_INK_MUTED)) {
                accent_ok = false;   /* a third colour nobody asked for */
            }
        }
    }
    expect(accent_cmds == DF_PRAYER_COUNT && accent_ok,
           "all five accent bars are repainted each tick (highlight or muted)");
    expect(hl_count == 1 && hl_index == 0,
           "exactly the CURRENT interval's accent bar carries the highlight:"
           " 07:05 sits inside Fajr's interval, so Fajr -- not Dhuhr, the next"
           " adhan the line counts to");
    expect(highlight_index(&tf, &land, &st) == 0,
           "the highlight_index() helper agrees with the manual scan");

    /* ---------- tick: no time, no RTC, no weather ----------------------- */
    display_face_data_t bad = sample_data();
    bad.valid = false;
    memset(&tf, 0, sizeof tf);
    expect(display_face0_tick(&land, &st, &bad, &tf),
           "tick still renders when the time is not known");

    expect(strcmp(text_at(&tf, 0), "--:--") == 0,
           "an invalid time prints --:--, never a guess");
    expect(strcmp(text_at(&tf, 1), "  ") == 0,
           "AM/PM is blank when there is no time");
    expect(strncmp(text_at(&tf, 2), "NO DATE", 7) == 0,
           "the date line says NO DATE");
    expect(count_type(&tf, DM_CMD_DRAW_LINE) == 0,
           "no second hand is drawn without a second");
    expect(tf.cmd_count == 13 && tf.cmd_count <= DF_FACE0_TICK_MAX_CMDS,
           "the invalid-time frame is 13 commands, still within budget");

    display_face_data_t untrusted = sample_data();
    untrusted.rtc_untrusted = true;
    memset(&tf, 0, sizeof tf);
    (void)display_face0_tick(&land, &st, &untrusted, &tf);
    {
        const dm_cmd_t *cnt = nth_type(&tf, DM_CMD_DRAW_TEXT_TINT, 4);

        expect(cnt != NULL &&
               strncmp(cnt->arg.text_tint.text, "TIME NOT SET", 12) == 0 &&
               cnt->arg.text_tint.fg == df_color(DF_RGB_ERROR),
               "an untrusted RTC shows TIME NOT SET in the error colour");
    }

    display_face_data_t nowx = sample_data();
    nowx.weather_line[0] = '\0';
    memset(&tf, 0, sizeof tf);
    (void)display_face0_tick(&land, &st, &nowx, &tf);
    expect(strcmp(text_at(&tf, 5), "          ") == 0,
           "an empty weather line paints 10 spaces over the old reading");

    {
        /* A line longer than its field is truncated, never allowed to spill:
           the opaque text blit's width is the field width. */
        display_face_data_t lng = sample_data();

        snprintf(lng.hijri_line, sizeof lng.hijri_line, "15 Jumada II 1448");
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &st, &lng, &tf);
        expect(strcmp(text_at(&tf, 3), "15 JUMADA II 144") == 0 &&
               strlen(text_at(&tf, 3)) == 16,
               "a 17-character date line is truncated to 16 columns, not spilled");
    }

    /* ---------- tick: the clock field is a fixed 5 columns -------------- */
    {
        struct clock_case {
            uint8_t     h24;
            uint8_t     mm;
            const char *want;
            const char *mer;
        };
        static const clock_case cases[] = {
            {  0,  5, "12:05", "AM" },
            {  9,  9, " 9:09", "AM" },
            { 10, 10, "10:10", "AM" },
            { 12, 34, "12:34", "PM" },
            { 13,  0, " 1:00", "PM" },
            { 23, 59, "11:59", "PM" },
        };
        bool clock_ok = true;
        bool mer_ok   = true;

        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            display_face_data_t c = sample_data();

            c.hour24 = cases[i].h24;
            c.minute = cases[i].mm;

            memset(&tf, 0, sizeof tf);
            if (!display_face0_tick(&land, &st, &c, &tf)) {
                clock_ok = false;
                mer_ok   = false;
                continue;
            }
            if (strcmp(text_at(&tf, 0), cases[i].want) != 0 ||
                strlen(text_at(&tf, 0)) != 5) {
                clock_ok = false;
            }
            if (strcmp(text_at(&tf, 1), cases[i].mer) != 0) {
                mer_ok = false;
            }
        }
        expect(clock_ok,
               "the clock is always 5 columns for 1- and 2-digit hours");
        expect(mer_ok, "AM/PM follows the 24 h hour (12:xx is PM)");
    }

    /* ---------- tick: the style gates ----------------------------------- */
    {
        /* 24-hour clock: no AM/PM command at all, and the field stays 5 wide. */
        display_face_style_t h24 = default_style();

        h24.time_24h = true;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &h24, &d, &tf);
        expect(strcmp(text_at(&tf, 0), "07:05") == 0 &&
               strcmp(text_at(&tf, 1), "WED 04 DEC 2026 ") == 0,
               "24-hour mode drops the meridiem: the dates move up one slot");
        expect(tf.cmd_count == 13,
               "24-hour mode costs one command less (13)");

        display_face_data_t late = sample_data();
        late.hour24 = 23;
        late.minute = 45;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &h24, &late, &tf);
        expect(strcmp(text_at(&tf, 0), "23:45") == 0,
               "24-hour mode prints 23:45 in the same 5-column field");

        /* dial_mode = mmss: the same countdown, hours:minutes. */
        display_face_style_t mmss = default_style();

        mmss.dial_mmss = true;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &mmss, &d, &tf);
        expect(strcmp(text_at(&tf, 4), "DHUHR   IN 01:15") == 0,
               "dial_mmss=true prints the countdown as hh:mm");

        /* Under an hour the two dial_mode values differ, and both still fill the
           bottom five columns: dial_mode=min keeps the whole-minute count,
           dial_mode=mmss prints 00:mm. From an hour up they agree, which is the
           point of the rule -- an overnight count must never read "IN 439". */
        display_face_data_t soon = sample_data();

        soon.next_in_min = 42;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &st, &soon, &tf);
        expect(strcmp(text_at(&tf, 4), "DHUHR   IN 42   ") == 0 &&
               strlen(text_at(&tf, 4)) == 16,
               "dial_mode=min under an hour keeps whole minutes, padded to 16");

        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &mmss, &soon, &tf);
        expect(strcmp(text_at(&tf, 4), "DHUHR   IN 00:42") == 0 &&
               strlen(text_at(&tf, 4)) == 16,
               "dial_mode=mmss under an hour prints 00:mm in the same 5 columns");

        soon.next_in_min = 59;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &st, &soon, &tf);
        expect(strcmp(text_at(&tf, 4), "DHUHR   IN 59   ") == 0,
               "59 minutes is still a minute count (dial_mode=min)");

        soon.next_in_min = 60;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &st, &soon, &tf);
        expect(strcmp(text_at(&tf, 4), "DHUHR   IN 01:00") == 0,
               "the 60-minute boundary flips dial_mode=min to hh:mm");

        /* weather_enable = false: no chip command, and one fewer command. */
        display_face_style_t nowx = default_style();

        nowx.weather = false;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &nowx, &d, &tf);
        expect(strcmp(text_at(&tf, 5), "") == 0 && tf.cmd_count == 13,
               "weather_enable=false paints no chip and costs 13 commands");

        /* clock_px is an upper bound: 28 px on a panel that could carry 47. */
        display_face_style_t small = default_style();
        const dm_cmd_t *first_text;

        small.clock_px = 28;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &small, &d, &tf);
        first_text = nth_type(&tf, DM_CMD_DRAW_TEXT_TINT, 0);
        expect(first_text != NULL && first_text->arg.text_tint.target_h == 28,
               "clock_px caps the clock height (28 px)");

        /* ...and it cannot overflow the hero: 64 px still fits the geometry. */
        small.clock_px = 64;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &small, &d, &tf);
        first_text = nth_type(&tf, DM_CMD_DRAW_TEXT_TINT, 0);
        expect(first_text != NULL && first_text->arg.text_tint.target_h <= 64 &&
               first_text->arg.text_tint.target_h > 0,
               "clock_px=64 is clamped by the hero instead of spilling");

        /* The explicit accent pair reaches the bars and the hand. */
        display_face_style_t accent = default_style();

        accent.hl_rgb565   = 0x1234;
        accent.dial_rgb565 = 0x5678;
        memset(&tf, 0, sizeof tf);
        (void)display_face0_tick(&land, &accent, &d, &tf);
        {
            const dm_cmd_t *hand = nth_type(&tf, DM_CMD_DRAW_LINE, 0);

            expect(hand != NULL && hand->arg.line.color == (hal_gfx_color_t)0x5678,
                   "dial_rgb565 is the colour of the sweep hand");
        }

        /* card_px caps the printed card text (a bake-time value, so it is
           checked on the card page). 10 px is below what the geometry would
           derive (13 px in landscape), so the cap is what binds. */
        {
            display_face_style_t small_card = default_style();

            small_card.card_px = 10;
            memset(&fr, 0, sizeof fr);
            (void)display_face0_bake(&land, &small_card, &d, 2, &fr);
            {
                const dm_cmd_t *label = nth_type(&fr, DM_CMD_DRAW_TEXT_TINT, 0);

                expect(label != NULL && label->arg.text_tint.target_h == 10,
                       "card_px caps the printed card text height (10 px)");
            }
        }
    }

    /* ---------- tick: the current interval, and the overnight next ------- */
    printf("--- tick: current highlight, overnight next ---\n");
    {
        /* 22:46 -- every adhan of today has passed. The next one is TOMORROW's
           Fajr, 439 minutes away, and the line has to say so without widening:
           "+1d" fits inside the 7-column name field, so the frame is still 16
           columns and still 14 commands. The highlight stays on Isha, because
           Isha's interval is the one the panel is in. */
        display_face_data_t night = night_data();
        dm_frame_t           nf;

        memset(&nf, 0, sizeof nf);
        expect(display_face0_tick(&land, &st, &night, &nf),
               "the overnight tick builds a frame");
        expect(nf.cmd_count == 14 && nf.cmd_count <= DF_FACE0_TICK_MAX_CMDS,
               "the +1d line costs the same 14 commands (no new command)");
        expect(strcmp(text_at(&nf, 4), "FAJR+1d IN 07:19") == 0,
               "22:46 prints FAJR+1d IN 07:19 -- the marker lives inside pad7");
        expect(strlen(text_at(&nf, 4)) == 16,
               "the +1d line is still exactly 16 columns (no widening, no spill)");
        expect(highlight_index(&nf, &land, &st) == 4,
               "22:46 highlights ISHA: the interval that is running, not the next"
               " adhan (tomorrow's Fajr)");

        /* The form of the number does not touch the name field: the 24-hour clock
           only moves the text slots. */
        {
            display_face_style_t n24 = default_style();

            n24.time_24h = true;
            memset(&nf, 0, sizeof nf);
            (void)display_face0_tick(&land, &n24, &night, &nf);
            expect(strcmp(text_at(&nf, 3), "FAJR+1d IN 07:19") == 0,
                   "24-hour mode moves the slots and keeps FAJR+1d IN 07:19");
            expect(highlight_index(&nf, &land, &n24) == 4,
                   "24-hour mode highlights ISHA too");
        }

        /* 05:00 -- today's Fajr is 65 minutes away, so it is NOT tomorrow and the
           marker must be absent. Nothing is highlighted either: Islamic midnight
           (23:03 for this fixture) ended Isha's interval, so A1 leaves every bar
           muted until Fajr, while the countdown below still counts to that
           Fajr. */
        display_face_data_t dawn = night;

        dawn.hour24        = 5;
        dawn.minute        = 0;
        dawn.second        = 0;
        dawn.next_idx      = 0;
        dawn.next_in_min   = 65;                /* 05:00 -> 06:05 */
        memset(&nf, 0, sizeof nf);
        (void)display_face0_tick(&land, &st, &dawn, &nf);
        expect(strcmp(text_at(&nf, 4), "FAJR    IN 01:05") == 0,
               "05:00 prints FAJR    IN 01:05 -- today's Fajr, no marker");
        expect(highlight_index(&nf, &land, &st) == -1,
               "05:00 highlights NOTHING: past Islamic midnight, Isha has ended");

        /* The marker is derived, not carried by a second flag: without an Isha
           time there is no proof that it is night, so the face stays plain. */
        display_face_data_t blind = night;

        blind.adhan_min[DF_PRAYER_COUNT - 1] = (uint16_t)DF_TIME_NONE;
        memset(&nf, 0, sizeof nf);
        (void)display_face0_tick(&land, &st, &blind, &nf);
        expect(strncmp(text_at(&nf, 4), "FAJR    IN", 10) == 0,
               "no Isha time means no +1d claim: the line stays plain FAJR");

        /* Only Fajr can be a day ahead, because only Fajr's index wraps. */
        display_face_data_t asr = night;

        asr.next_idx      = 2;
        asr.next_in_min   = 62;
        asr.next_span_min = 120;
        memset(&nf, 0, sizeof nf);
        (void)display_face0_tick(&land, &st, &asr, &nf);
        expect(strcmp(text_at(&nf, 4), "ASR     IN 01:02") == 0,
               "only Fajr takes the +1d marker (ASR stays ASR at the same clock)");

        /* No next prayer at all: no highlight, exactly as before. */
        display_face_data_t none = sample_data();

        none.next_idx = DF_NONE;
        memset(&nf, 0, sizeof nf);
        (void)display_face0_tick(&land, &st, &none, &nf);
        expect(highlight_index(&nf, &land, &st) == -1,
               "an unknown next prayer leaves every accent bar muted");
        expect(count_type(&nf, DM_CMD_FILL_RECT) == 6,
               "an unknown next prayer still paints the fill and five accents");
    }

    /* ---------- A1: the two intervals that outlive the next adhan -------- */
    printf("--- A1: prayer active windows ---\n");
    {
        /* One readable fixture: Fajr 05:00, sunrise 06:00, Isha 20:00, Islamic
           midnight 23:00, and the other three prayers left where they were. The
           bar used to follow the next adhan, so Fajr stayed lit until Dhuhr and
           Isha until Fajr -- the two gaps a masjid panel must not claim a prayer
           for (DEFERRED_WORK A1). */
        display_face_data_t win = sample_data();
        dm_frame_t          a1f;

        win.adhan_min[0] = 5 * 60;          /* Fajr     05:00 */
        win.adhan_min[1] = 12 * 60 + 30;    /* Dhuhr    12:30 */
        win.adhan_min[2] = 15 * 60 + 30;    /* Asr      15:30 */
        win.adhan_min[3] = 18 * 60;         /* Maghrib  18:00 */
        win.adhan_min[4] = 20 * 60;         /* Isha     20:00 */
        win.sunrise_min  = 6 * 60;          /* sunrise  06:00 */
        win.sunset_min   = 18 * 60 + 5;     /* sunset   18:05 */
        win.midnight_min = 23 * 60;         /* Islamic midnight 23:00 */
        win.second       = 0;

        /* 05:30 -- inside Fajr's interval: sunrise is still 30 minutes away. */
        win.hour24   = 5;
        win.minute   = 30;
        win.next_idx = 1;                   /* Dhuhr is next */
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &win, &a1f);
        expect(highlight_index(&a1f, &land, &st) == 0,
               "A1: 05:30 highlights FAJR -- its interval has not ended");

        /* 06:30 -- sunrise is 30 minutes past, so Fajr has ended and the Duha gap
           lights nothing. Dhuhr is not until 12:30, and the bar is NOT on Dhuhr. */
        win.hour24 = 6;
        win.minute = 30;
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &win, &a1f);
        expect(highlight_index(&a1f, &land, &st) == -1,
               "A1: 06:30 highlights NOTHING -- Fajr ends at sunrise, not Dhuhr");

        /* 22:00 -- Isha's interval is running: Islamic midnight is an hour away. */
        win.hour24   = 22;
        win.minute   = 0;
        win.next_idx = 0;                   /* tomorrow's Fajr is next */
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &win, &a1f);
        expect(highlight_index(&a1f, &land, &st) == 4,
               "A1: 22:00 highlights ISHA -- the night is still hers");

        /* 23:30 -- Islamic midnight is past, so Isha has ended: dark until Fajr,
           even though the countdown is still counting to tomorrow's Fajr. */
        win.hour24 = 23;
        win.minute = 30;
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &win, &a1f);
        expect(highlight_index(&a1f, &land, &st) == -1,
               "A1: 23:30 highlights NOTHING -- Isha ends at Islamic midnight");

        /* 00:30 the next day: the clock wrapped, the verdict does not change. */
        win.hour24 = 0;
        win.minute = 30;
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &win, &a1f);
        expect(highlight_index(&a1f, &land, &st) == -1,
               "A1: 00:30 highlights NOTHING too -- the window crosses midnight");

        /* An Islamic midnight the engine places AFTER local midnight: 00:30 the
           next day is 1470 minutes (00:30, not 25:30, and not 1530 -- that would
           be 01:30). Isha 23:00 and this boundary share one timeline, so 23:30 is
           still Isha and 01:00 is past the boundary. */
        display_face_data_t after = win;

        after.adhan_min[4] = 23 * 60;        /* Isha     23:00 */
        after.midnight_min = 1470;           /* Islamic midnight 00:30 (+1 day) */

        after.hour24 = 23;
        after.minute = 30;
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &after, &a1f);
        expect(highlight_index(&a1f, &land, &st) == 4,
               "A1: midnight at 00:30 next day -- 23:30 is still ISHA");

        after.hour24 = 1;
        after.minute = 0;
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &after, &a1f);
        expect(highlight_index(&a1f, &land, &st) == -1,
               "A1: midnight at 00:30 next day -- 01:00 is past it, nothing lit");

        /* An unknown boundary cannot end the interval, so the bar stays where it
           was: the face fails closed on a value it cannot check, it never invents
           a window end. */
        display_face_data_t unknown = win;

        unknown.midnight_min = (uint16_t)DF_TIME_NONE;
        unknown.hour24       = 23;
        unknown.minute       = 30;
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &unknown, &a1f);
        expect(highlight_index(&a1f, &land, &st) == 4,
               "A1: no Islamic midnight means the bar stays on ISHA (no invention)");

        /* Half-open windows: the boundary minute itself already belongs to the
           next state, so the bar is dark at 06:00 (sunrise) and at 23:00 (Islamic
           midnight). "end - 1 min" is therefore exact by construction. */
        win.hour24   = 6;
        win.minute   = 0;
        win.next_idx = 1;                   /* Dhuhr is next */
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &win, &a1f);
        expect(highlight_index(&a1f, &land, &st) == -1,
               "A1: at exactly sunrise (06:00) Fajr has ended -- [fajr, sunrise)");

        win.hour24   = 23;
        win.minute   = 0;
        win.next_idx = 0;                   /* tomorrow's Fajr is next */
        memset(&a1f, 0, sizeof a1f);
        (void)display_face0_tick(&land, &st, &win, &a1f);
        expect(highlight_index(&a1f, &land, &st) == -1,
               "A1: at exactly Islamic midnight (23:00) Isha has ended");
    }

    expect(!display_face0_tick(NULL, &st, &d, &tf), "tick rejects a NULL geometry");
    expect(!display_face0_tick(&land, NULL, &d, &tf), "tick rejects a NULL style");
    expect(!display_face0_tick(&land, &st, NULL, &tf), "tick rejects a NULL data");
    expect(!display_face0_tick(&land, &st, &d, NULL), "tick rejects a NULL out");

    poison_frame(&tf);
    expect(!display_face0_tick(NULL, &st, &d, &tf) && frame_is_poisoned(&tf),
           "a rejected tick leaves *out untouched");

    /* ---------- draw keys: split per tier ------------------------------- */
    printf("--- draw keys ---\n");
    char key_a[256];
    char key_b[256];

    size_t ka = display_face0_key(&st, &d, key_a, sizeof key_a);
    size_t kb = display_face0_key(&st, &d, key_b, sizeof key_b);

    expect(ka > 0 && kb == ka && strcmp(key_a, key_b) == 0,
           "the tick key is stable for identical input");

    display_face_data_t chg = d;
    chg.second = 31;
    (void)display_face0_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0,
           "the tick key changes with the second (the dial moved)");

    chg = d;
    chg.minute = 6;
    (void)display_face0_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0, "the tick key changes with the minute");

    chg = d;
    snprintf(chg.weather_line, sizeof chg.weather_line, "14C RAIN");
    (void)display_face0_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0, "the tick key changes with the weather");

    chg = d;
    chg.adhan_min[2] = 15 * 60 + 41;
    (void)display_face0_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) == 0,
           "the tick key ignores a printed prayer time (that is the bake's job)");

    /* Islamic midnight is NOT printed, but it changes which card is lit, so a
       timetable that moves it has to repaint at once instead of at the next
       bake (DEFERRED_WORK A1). */
    chg = d;
    chg.midnight_min = 23 * 60 + 30;
    (void)display_face0_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0,
           "the tick key changes with Islamic midnight (the end of Isha moved)");

    display_face_style_t st2 = default_style();
    st2.paper = DF_PAPER_SAGE;
    (void)display_face0_key(&st2, &d, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0, "the tick key changes with the style");

    expect(display_face0_key(&st, &d, key_a, 4) == 0,
           "a buffer too small for the key reports 0, not a truncated key");
    expect(display_face0_key(NULL, &d, key_a, sizeof key_a) == 0 &&
           display_face0_key(&st, NULL, key_a, sizeof key_a) == 0,
           "the tick key refuses NULL inputs");

    /* ---------- bake key: only what the bake prints --------------------- */
    ka = display_face0_bake_key(&st, &d, key_a, sizeof key_a);
    expect(ka > 0, "the bake key builds");

    chg = d;
    chg.second = 59;
    chg.minute = 42;
    (void)display_face0_bake_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) == 0,
           "the bake key ignores the clock (a per-second tick must not re-bake)");

    chg = d;
    chg.adhan_min[2] = 15 * 60 + 41;
    (void)display_face0_bake_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0, "the bake key changes with an adhan time");

    chg = d;
    chg.jamat_min[4] = 19 * 60 + 50;
    (void)display_face0_bake_key(&st, &chg, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0, "the bake key changes with a jamat time");

    (void)display_face0_bake_key(&st2, &d, key_b, sizeof key_b);
    expect(strcmp(key_a, key_b) != 0, "the bake key changes with the style");

    /* The contract's gates are style, so they must re-bake: switching a pill off
       changes the printed chrome, and the style lives in both keys. */
    {
        display_face_style_t no_pills = default_style();

        no_pills.pills = false;
        (void)display_face0_bake_key(&st, &d, key_a, sizeof key_a);
        (void)display_face0_bake_key(&no_pills, &d, key_b, sizeof key_b);
        expect(strcmp(key_a, key_b) != 0,
               "pills_enable is part of the bake key");
    }

    /* Sunrise and sunset are printed by the pills, so they belong to the bake
       key -- and must NOT re-trigger the per-second tick. */
    {
        display_face_data_t sun = d;

        sun.sunrise_min = 7 * 60 + 53;
        (void)display_face0_bake_key(&st, &d, key_a, sizeof key_a);
        (void)display_face0_bake_key(&st, &sun, key_b, sizeof key_b);
        expect(strcmp(key_a, key_b) != 0,
               "the bake key changes with sunrise (a printed pill value)");

        (void)display_face0_key(&st, &d, key_a, sizeof key_a);
        (void)display_face0_key(&st, &sun, key_b, sizeof key_b);
        expect(strcmp(key_a, key_b) == 0,
               "the tick key ignores sunrise (the tick prints no pill)");
    }

    /* The masjid footer is baked, so its label is a bake-key field. */
    {
        display_face_style_t labeled = default_style();

        snprintf(labeled.masjid_label, sizeof labeled.masjid_label, "Demo Masjid");
        (void)display_face0_bake_key(&st, &d, key_a, sizeof key_a);
        (void)display_face0_bake_key(&labeled, &d, key_b, sizeof key_b);
        expect(strcmp(key_a, key_b) != 0,
               "the bake key changes with the masjid label");
    }

    expect(display_face0_bake_key(&st, NULL, key_b, sizeof key_b) > 0,
           "the bake key accepts NULL data (it prints the dashes form)");
    expect(display_face0_bake_key(NULL, &d, key_b, sizeof key_b) == 0,
           "the bake key refuses a NULL style");

    /* ---------- generated assets ---------------------------------------- */
    printf("--- generated assets ---\n");
    int16_t aw = 0;
    int16_t ah = 0;
    const hal_gfx_color_t *band_land = display_face_asset_lattice(480, &aw, &ah);

    expect(band_land != NULL && aw == 480 && ah == DF_LATTICE_H,
           "the 480 x DF_LATTICE_H landscape band exists");

    int16_t pw = 0;
    int16_t ph = 0;
    const hal_gfx_color_t *band_port = display_face_asset_lattice(320, &pw, &ph);

    expect(band_port != NULL && pw == 320 && ph == DF_LATTICE_H,
           "the 320 x DF_LATTICE_H portrait band exists");
    expect(band_land != band_port, "the two widths are distinct bitmaps");

    int16_t nw = 123;
    int16_t nh = 123;
    expect(display_face_asset_lattice(123, &nw, &nh) == NULL && nw == 0 && nh == 0,
           "an ungenerated width returns NULL and zeroes the size out-params");
    expect(display_face_asset_lattice(480, NULL, NULL) != NULL,
           "the size out-params are optional");

    {
        /* The band paints its own background, so its two colours must equal the
           palette the face uses (DF_RGB_BAND / DF_RGB_BAND_GOLD). This is the
           check that catches a stale face_assets.c after a palette tweak. */
        hal_gfx_color_t band_rgb = df_color(DF_RGB_BAND);
        hal_gfx_color_t gold_rgb = df_color(DF_RGB_BAND_GOLD);
        bool top_rule    = true;
        bool bottom_rule = true;

        for (int x = 0; x < aw; x++) {
            if (band_land[x] != gold_rgb) {
                top_rule = false;
            }
            if (band_land[(DF_LATTICE_H - 1) * aw + x] != gold_rgb) {
                bottom_rule = false;
            }
        }
        expect(top_rule && bottom_rule,
               "the first and last band rows are gold rules");

        int  golds    = 0;
        int  grounds  = 0;
        bool periodic = true;
        bool two_only = true;

        for (int y = 1; y < DF_LATTICE_H - 1; y++) {
            for (int x = 0; x < aw; x++) {
                hal_gfx_color_t px = band_land[y * aw + x];

                if (px == gold_rgb) {
                    golds++;
                } else if (px == band_rgb) {
                    grounds++;
                } else {
                    two_only = false;
                }
                if (x + 8 < aw && px != band_land[y * aw + x + 8]) {
                    periodic = false;
                }
            }
        }
        expect(two_only && golds > 0 && grounds > 0,
               "interior rows use only the band and gold colours, both present");
        expect(periodic, "the lattice repeats every 8 px (one generated cell)");
    }

    printf("\n%s (%d checks, %d failure(s))\n",
           g_fails ? "FAILED" : "PASSED", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
