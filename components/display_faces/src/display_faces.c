/*
 * display_faces.c
 *
 * ChronoLink V4 OS -- display face registry and the helpers every face shares.
 *
 * Layer 6 (application), but with no dependency on the application: no HAL, no
 * FreeRTOS, no NVS, no services. The only imports are display_manager.h (the
 * command vocabulary) and hal_gfx.h (the RGB565 colour type). That is what lets
 * a face be unit-tested on the host and re-used by a second panel later.
 */

#include "display_faces.h"
#include "display_faces_internal.h"

#include <string.h>

/* --------------------------------------------------------------------------
 * Registry
 * -------------------------------------------------------------------------- */

static const char *const k_face_names[DISPLAY_FACE_COUNT] = {
    [DISPLAY_FACE_MASJIDAL_PARCHMENT] = "masjidal_parchment",
    [DISPLAY_FACE_CLASSIC]            = "classic",
};

/* Which faces this component renders. CLASSIC is rendered by ui_producer (it
   owns the RTC banner and the SET button the touch work was verified against),
   so it is deliberately absent here: claiming it would make
   display_faces_is_implemented() a lie and would blank the panel. */
static const bool k_face_implemented[DISPLAY_FACE_COUNT] = {
    [DISPLAY_FACE_MASJIDAL_PARCHMENT] = true,
    [DISPLAY_FACE_CLASSIC]            = false,
};

uint8_t display_faces_count(void)
{
    return (uint8_t)DISPLAY_FACE_COUNT;
}

const char *display_faces_name(uint8_t id)
{
    if (id >= (uint8_t)DISPLAY_FACE_COUNT) {
        return "?";
    }
    return k_face_names[id];
}

bool display_faces_is_implemented(uint8_t id)
{
    if (id >= (uint8_t)DISPLAY_FACE_COUNT) {
        return false;
    }
    return k_face_implemented[id];
}

/* --------------------------------------------------------------------------
 * Colour helpers
 * -------------------------------------------------------------------------- */

static const df_paper_pair_t k_papers[DF_PAPER_COUNT] = {
    [DF_PAPER_CREAM] = { 0xF4E7D0u, 0xFBF2E2u },
    [DF_PAPER_SAND]  = { 0xE8D8B4u, 0xF2E6C9u },
    [DF_PAPER_SAGE]  = { 0xDCE3CEu, 0xE8ECDDu },
    [DF_PAPER_SLATE] = { 0xDCE2EAu, 0xE7ECF2u },
    [DF_PAPER_IVORY] = { 0xF4F0E4u, 0xFDFBF4u },   /* tools/face1.html ivory */
};

hal_gfx_color_t df_color(uint32_t rgb888)
{
    return HAL_GFX_ColorFromRGB((uint8_t)((rgb888 >> 16) & 0xFFu),
                                (uint8_t)((rgb888 >> 8) & 0xFFu),
                                (uint8_t)(rgb888 & 0xFFu));
}

hal_gfx_color_t df_scale(uint32_t rgb888, uint8_t percent)
{
    if (percent > 100u) {
        percent = 100u;
    }

    /* One multiply and one divide per channel, a handful of times per bake: the
       paper is never scaled per pixel, so this stays off any hot path. */
    uint32_t r = ((rgb888 >> 16) & 0xFFu) * percent / 100u;
    uint32_t g = ((rgb888 >> 8) & 0xFFu) * percent / 100u;
    uint32_t b = (rgb888 & 0xFFu) * percent / 100u;

    return HAL_GFX_ColorFromRGB((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

uint32_t df_paper_sheet_rgb(uint8_t paper)
{
    if (paper >= (uint8_t)DF_PAPER_COUNT) {
        paper = (uint8_t)DF_PAPER_CREAM;   /* never index past the table */
    }
    return k_papers[paper].sheet;
}

uint32_t df_paper_card_rgb(uint8_t paper)
{
    if (paper >= (uint8_t)DF_PAPER_COUNT) {
        paper = (uint8_t)DF_PAPER_CREAM;
    }
    return k_papers[paper].card;
}

hal_gfx_color_t df_paper_sheet(const display_face_style_t *style)
{
    return df_scale(df_paper_sheet_rgb(style->paper), style->brightness);
}

hal_gfx_color_t df_paper_card(const display_face_style_t *style)
{
    return df_scale(df_paper_card_rgb(style->paper), style->brightness);
}

hal_gfx_color_t df_highlight(const display_face_style_t *style)
{
    /* The contract's explicit RGB565 value wins when it is set; 0 keeps the
       named palette entry, which is what a hand-built style gets. */
    if (style->hl_rgb565 != 0u) {
        return (hal_gfx_color_t)style->hl_rgb565;
    }

    switch (style->highlight) {
    case DF_HIGHLIGHT_VERMILION: return df_color(DF_RGB_HL_VERMILION);
    case DF_HIGHLIGHT_INDIGO:    return df_color(DF_RGB_HL_INDIGO);
    case DF_HIGHLIGHT_EMERALD:
    default:                     return df_color(DF_RGB_HL_EMERALD);
    }
}

hal_gfx_color_t df_dial_color(const display_face_style_t *style)
{
    if (style->dial_rgb565 != 0u) {
        return (hal_gfx_color_t)style->dial_rgb565;
    }

    switch (style->dial) {
    case DF_DIAL_EMERALD: return df_color(DF_RGB_DIAL_EMERALD);
    case DF_DIAL_BRASS:   return df_color(DF_RGB_DIAL_BRASS);
    case DF_DIAL_VERMILION:
    default:              return df_color(DF_RGB_DIAL_VERMILION);
    }
}

/* --------------------------------------------------------------------------
 * Shipped style
 *
 * The numbers are the svc_config factory defaults (see SVC_CONFIG_FACE_*): a
 * host test that uses this helper renders exactly what a fresh board renders.
 * Kept beside the colour helpers so a palette change is one edit.
 * -------------------------------------------------------------------------- */

bool display_face_style_default(display_face_style_t *s)
{
    if (!s) {
        return false;
    }

    memset(s, 0, sizeof *s);
    s->paper       = (uint8_t)DF_PAPER_CREAM;
    s->highlight   = (uint8_t)DF_HIGHLIGHT_EMERALD;
    s->dial        = (uint8_t)DF_DIAL_VERMILION;
    s->brightness  = 100;
    /* The contract's accent pair (tools/face1.html: #2ec4b6 / #d92b1c), which
       is NOT the same colour as the EMERALD / VERMILION palette entries above.
       Both are set so a caller that zeroes one of the two still gets a
       sensible picture. */
    s->hl_rgb565   = 0x2E36u;
    s->dial_rgb565 = 0xD943u;
    s->clock_px    = 62;
    s->card_px     = 15;
    s->time_24h    = false;
    s->dial_mmss   = false;
    s->micro_labels = true;
    s->iqamah      = true;
    s->pills       = true;
    s->jumuah      = true;
    s->weather     = true;
    s->lattice     = true;
    s->watermark   = true;
    s->masjid_label[0] = '\0';
    return true;
}

/* --------------------------------------------------------------------------
 * Text helpers
 * -------------------------------------------------------------------------- */

uint16_t df_fit_text_h(const df_rect_t *box, int cols, int pad)
{
    int inner_w;
    int h;

    if (!box) {
        return DF_TEXT_MIN_H;
    }

    inner_w = (int)box->w - 2 * pad;
    h       = (int)box->h - 2 * pad;
    if (inner_w < 0) {
        inner_w = 0;
    }

    if (cols > 0) {
        int h_by_w = inner_w / cols;
        if (h_by_w < h) {
            h = h_by_w;
        }
    }

    if (h < DF_TEXT_MIN_H) {
        h = DF_TEXT_MIN_H;
    }
    if (h > DF_TEXT_MAX_H) {
        h = DF_TEXT_MAX_H;
    }
    return (uint16_t)h;
}

int16_t df_text_x_centred(const df_rect_t *box, int cols, uint16_t h)
{
    int tw;
    int x;

    if (!box) {
        return 0;
    }

    tw = cols * (int)h;
    x  = (int)box->x + ((int)box->w - tw) / 2;
    return (int16_t)x;
}

bool df_push_text(dm_frame_t *f, uint8_t *n,
                  int16_t x, int16_t y, uint16_t h,
                  hal_gfx_color_t fg, hal_gfx_color_t bg,
                  const char *text)
{
    if (!f || !n || !text || text[0] == '\0') {
        return false;
    }
    if (*n >= DM_MAX_CMDS_PER_FRAME) {
        return false;
    }

    dm_cmd_draw_text_tint(&f->cmds[*n], x, y, DF_FONT_UI, h, fg, bg, text);
    (*n)++;
    return true;
}

bool df_push_fill_rect(dm_frame_t *f, uint8_t *n, const df_rect_t *r,
                       hal_gfx_color_t color)
{
    if (!f || !n || !r || *n >= DM_MAX_CMDS_PER_FRAME) {
        return false;
    }
    if (r->w <= 0 || r->h <= 0) {
        return false;
    }

    dm_cmd_fill_rect(&f->cmds[*n], r->x, r->y, r->w, r->h, color);
    (*n)++;
    return true;
}

bool df_push_draw_rect(dm_frame_t *f, uint8_t *n, const df_rect_t *r,
                       hal_gfx_color_t color)
{
    if (!f || !n || !r || *n >= DM_MAX_CMDS_PER_FRAME) {
        return false;
    }
    if (r->w < 2 || r->h < 2) {
        return false;
    }

    dm_cmd_draw_rect(&f->cmds[*n], r->x, r->y, r->w, r->h, color);
    (*n)++;
    return true;
}

void df_fmt_hhmm(char *out, size_t cap, uint16_t minutes)
{
    if (!out || cap < 6) {
        return;
    }
    if (minutes == DF_TIME_NONE || minutes >= 24u * 60u) {
        memcpy(out, "--:--", 6);   /* cap >= 6, so the NUL fits */
        return;
    }
    out[0] = (char)('0' + (minutes / 60u) / 10u);
    out[1] = (char)('0' + (minutes / 60u) % 10u);
    out[2] = ':';
    out[3] = (char)('0' + (minutes % 60u) / 10u);
    out[4] = (char)('0' + (minutes % 60u) % 10u);
    out[5] = '\0';
}

void df_pad_field(char *dst, size_t cap, const char *raw, uint8_t cols)
{
    size_t len;
    size_t i;

    if (!dst || cap == 0) {
        return;
    }
    if ((size_t)cols + 1 > cap) {
        cols = (uint8_t)(cap - 1);   /* defensive: never write past the buffer */
    }

    len = (raw != NULL) ? strlen(raw) : 0;
    if (len > (size_t)cols) {
        len = (size_t)cols;
    }

    if (len > 0) {
        memcpy(dst, raw, len);
    }
    for (i = len; i < (size_t)cols; i++) {
        dst[i] = ' ';
    }
    dst[cols] = '\0';
}
