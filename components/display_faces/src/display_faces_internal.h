/*
 * display_faces_internal.h
 *
 * ChronoLink V4 OS -- shared internals of the display face registry.
 *
 * NOT a public header: only the face implementations (face0_*.c) and the host
 * tests include it. Keeping the colour tables and the text-fitting rules here
 * means a second face cannot silently pick a different "ink" or a different
 * minimum label height.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "display_faces.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Palette (RGB888, converted to RGB565 on use)
 *
 * face1.html is the reference: parchment ground, warm dark-brown ink, a deep
 * green band with a gold lattice, and one accent colour that follows the
 * prayers. The band colours are duplicated in scripts/gen_face_assets.py, which
 * bakes the lattice bitmap: the generated asset paints its own background, so
 * the two definitions must agree exactly (the band is an "ink" element and does
 * NOT follow paper_tone or brightness -- a band that dimmed with the paper would
 * make the lattice disappear).
 * -------------------------------------------------------------------------- */

#define DF_RGB_BAND        0x1F3B2Eu   /* deep green band background  */
#define DF_RGB_BAND_GOLD   0xC19A3Eu   /* gold lattice thread         */
#define DF_RGB_GOLD        0xC19A3Eu   /* card frames, rules          */
#define DF_RGB_INK         0x2B2216u   /* primary text                */
#define DF_RGB_INK_MUTED   0x6E5E47u   /* secondary text, dashes      */
#define DF_RGB_ERROR       0xC0392Bu   /* RTC-untrusted notice        */

/* Paper surfaces (indexed by display_face_paper_t). Two tones per entry: the
   sheet, and the raised card that sits on it. */
typedef struct {
    uint32_t sheet;   /* full-screen background */
    uint32_t card;    /* hero card, prayer cards, chip */
} df_paper_pair_t;

/* Accent colours (indexed by display_face_highlight_t / display_face_dial_t). */
#define DF_RGB_HL_EMERALD    0x0F6B4Fu
#define DF_RGB_HL_VERMILION  0xB03A2Eu
#define DF_RGB_HL_INDIGO     0x2E4057u

#define DF_RGB_DIAL_VERMILION 0xC0392Bu
#define DF_RGB_DIAL_EMERALD   0x1E7A5Au
#define DF_RGB_DIAL_BRASS     0xB08D3Bu

/* --------------------------------------------------------------------------
 * Colour helpers
 * -------------------------------------------------------------------------- */

/* 0xRRGGBB -> RGB565 */
hal_gfx_color_t df_color(uint32_t rgb888);

/* Scale an RGB888 triple by percent (0..100) and pack it. Used for the paper
   surfaces only; see the note in display_face_style_t. */
hal_gfx_color_t df_scale(uint32_t rgb888, uint8_t percent);

/* Paper sheet / raised card for the style, already brightness-scaled. */
uint32_t df_paper_sheet_rgb(uint8_t paper);
uint32_t df_paper_card_rgb(uint8_t paper);
hal_gfx_color_t df_paper_sheet(const display_face_style_t *style);
hal_gfx_color_t df_paper_card(const display_face_style_t *style);

/* Accent for the style (highlight and dial are separate settings). */
hal_gfx_color_t df_highlight(const display_face_style_t *style);
hal_gfx_color_t df_dial_color(const display_face_style_t *style);

/* --------------------------------------------------------------------------
 * Text helpers
 * -------------------------------------------------------------------------- */

/* Longest text a single command can carry: dm_cmd_t::arg.text_tint.text is
   DM_MAX_TEXT_LEN bytes including the NUL, so 31 usable characters. */
#define DF_CMD_TEXT_MAX (DM_MAX_TEXT_LEN - 1)

/* Font used by every face: FONT_UI_SANS (id 1), the scalable RGB565 face. The
   shipped placeholder covers ASCII 0x20..0x7E but its lowercase glyphs are
   ZERO WIDTH (see font_ui_sans.h), so a face must print UPPERCASE ONLY.
   Lowercase would advance the cursor and paint nothing. */
#define DF_FONT_UI      1

/* Label heights. The shipped FONT_UI_SANS placeholder is 8x8 (square glyphs),
   so `cols` glyphs are at most cols * h pixels wide; fitting against that worst
   case is what keeps a label inside its rectangle with the placeholder AND with
   the real Inter face (~2/3 of it). */
#define DF_TEXT_MIN_H   9
#define DF_TEXT_MAX_H   80   /* == the tinted-text scratch height, see font_engine */

/* Height for `cols` characters that must fit in `box`: bounded by the box
   height, by the box width / cols, and by [DF_TEXT_MIN_H, DF_TEXT_MAX_H]. */
uint16_t df_fit_text_h(const df_rect_t *box, int cols, int pad);

/* Centred X for `cols` characters of height `h` inside `box`. */
int16_t df_text_x_centred(const df_rect_t *box, int cols, uint16_t h);

/* Append one opaque, tinted, scaled text command. Returns false (and pushes
   nothing) if the frame is full or the string is empty, so a caller can rely on
   the frame's cmd_count never exceeding DM_MAX_CMDS_PER_FRAME. */
bool df_push_text(dm_frame_t *f, uint8_t *n,
                  int16_t x, int16_t y, uint16_t h,
                  hal_gfx_color_t fg, hal_gfx_color_t bg,
                  const char *text);

/* Frame-builder guards: both return false instead of overflowing. */
bool df_push_fill_rect(dm_frame_t *f, uint8_t *n, const df_rect_t *r,
                       hal_gfx_color_t color);
bool df_push_draw_rect(dm_frame_t *f, uint8_t *n, const df_rect_t *r,
                       hal_gfx_color_t color);

/* Write "HH:MM" for minutes-since-midnight into out (>= 6 bytes). DF_TIME_NONE
   or an out-of-range value writes dashes ("--:--"), never a wrong time. */
void df_fmt_hhmm(char *out, size_t cap, uint16_t minutes);

/* Copy `raw` into `dst` as exactly `cols` columns: padded with spaces, truncated
   if longer. This is the classic face's set_field() rule and it exists for the
   same reason: an opaque text blit only erases what it paints, so a value that
   gets shorter must still paint the width the previous value used. */
void df_pad_field(char *dst, size_t cap, const char *raw, uint8_t cols);

#ifdef __cplusplus
}
#endif
