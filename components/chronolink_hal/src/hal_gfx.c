// hal_gfx.c
// ChronoLink V4 — Graphics primitives layer (parameterized resolution)
// Assumes router signatures:
//   HAL_Display_DrawPixel(uint16_t x, uint16_t y, uint32_t color24)
//   HAL_Display_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t color24)
//   HAL_Display_BlitRow(uint16_t x, uint16_t y, const uint32_t *pixels24, uint16_t len)
// Color conversion helper: HAL_GFX_ColorToBackend24(hal_gfx_color_t) -> uint32_t (0xRRGGBB)

#include "hal_gfx.h"
#include "hal_display.h"
#include <stdint.h>
#include <string.h>

/* Static clip state (initialized at runtime in HAL_GFX_Init) */
static hal_gfx_rect_t s_clip;

/* Active display size used by HAL_GFX (set in HAL_GFX_Init) */
static int s_disp_w = HAL_GFX_DISPLAY_WIDTH;
static int s_disp_h = HAL_GFX_DISPLAY_HEIGHT;

/* Backend rect-op presence, resolved ONCE per HAL_GFX_Init().
 *
 * The dense path must not discover a missing backend op by calling it: the
 * router answers HAL_ERR_DEV, gfx_note_status() cannot tell that apart from a
 * bus fault, and every bitmap on such a backend would push s_fail_run towards
 * DM_RECOVERY_FAIL_THRESHOLD and re-initialise a panel that merely lacks an
 * optimisation. Absence is a capability answer, not an error, so it is
 * resolved here and the row path draws instead -- identical pixels, one
 * address window per row, zero failure ticks.
 *
 * Defaults to false: if HAL_GFX_Init() has not run (or the display is not up
 * yet) the row path is the correct, failure-free choice. */
static bool s_blit_rect_op = false;

/* Row buffer of uint32_t pixels (0xRRGGBB) to match router/backends */
static uint32_t s_row_buf[HAL_GFX_MAX_ROW_BUF];

/* --------------------------------------------------------------------------
 * Router failure counters
 *
 * Every HAL_Display_* call below is capture-first: the router returns
 * hal_status_t for all of them, and this layer used to throw that away, which
 * made a wedged panel indistinguishable from a working one.
 *
 * Cost on the hot path: one compare against HAL_OK and, when a call fails, two
 * stores. Deliberately no logging -- hal_gfx.h promises no logging in hot paths,
 * and a dead panel fails every command of every frame, so a log here would be a
 * flood rather than a diagnosis. display_manager logs, once per recovery
 * attempt, on the cold path.
 * -------------------------------------------------------------------------- */
static uint32_t s_fail_run   = 0;   /* consecutive failed router calls        */
static uint32_t s_fail_total = 0;   /* failed router calls since the last clear */
static int      s_last_err   = 0;   /* hal_status_t of the last failure       */

/* Has THIS INCARNATION of the panel ever drawn? Set by the first routed call
 * that returns HAL_OK; cleared only by HAL_GFX_ClearFailureState(), i.e. by the
 * function display_manager calls after a successful panel re-initialisation.
 * So the question it answers is "the panel in front of me now has answered a
 * drawing call at least once", not "any panel has ever drawn since boot".
 *
 * display_manager's recovery policy reads it as a precondition. A backend that
 * has never drawn anything is a capability or build answer -- a stub that
 * refuses every op, no backend selected at all, a driver whose bus never came
 * up -- and re-initialising it cannot change any of those. Recovery on such a
 * backend "succeeds" (its init is happy to answer HAL_OK), every draw still
 * fails, and before this bit existed the cycle repeated for ever: ~300 ms of
 * init delays plus a full-screen clear per attempt, at the 30 s ladder cap. This
 * bit is what tells that case apart from a wedged panel, which by definition drew
 * before.
 *
 * Nothing re-arms it by accident. A backend's init clear is its own business --
 * the ST7796S one writes RAMWR inside st7796s_run_init_sequence() and never comes
 * through this layer -- so an incarnation has to draw a real frame before it
 * counts as working again.
 *
 * A run of failures never clears it: losing the panel does not un-draw the
 * frames that already reached it. */
static bool     s_ever_ok    = false;

static inline void gfx_note_status(hal_status_t st)
{
    if (st == HAL_OK) {
        s_ever_ok  = true;          /* this panel has drawn at least once */
        s_fail_run = 0;             /* any success ends the run */
        return;
    }

    s_fail_total++;
    s_last_err = (int)st;
    if (s_fail_run != UINT32_MAX) {
        s_fail_run++;               /* saturate: only the threshold matters */
    }
}

/* One capture point per router entry point, so no drawing site can forget. */
static inline void gfx_route_pixel(uint16_t x, uint16_t y, uint32_t c24)
{
    gfx_note_status(HAL_Display_DrawPixel(x, y, c24));
}

static inline void gfx_route_fill_rect(uint16_t x, uint16_t y, uint16_t w,
                                       uint16_t h, uint32_t c24)
{
    gfx_note_status(HAL_Display_FillRect(x, y, w, h, c24));
}

static inline void gfx_route_blit_row(uint16_t x, uint16_t y,
                                      const uint32_t *pixels24, uint16_t len)
{
    gfx_note_status(HAL_Display_BlitRow(x, y, pixels24, len));
}

static inline void gfx_route_blit_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                       const uint16_t *pixels16)
{
    gfx_note_status(HAL_Display_BlitRect(x, y, w, h, pixels16));
}

/* Helpers */
static inline int16_t gfx_abs_i16(int16_t v) { return v < 0 ? -v : v; }

static inline bool rect_intersect(int16_t x, int16_t y, int16_t w, int16_t h,
                                  hal_gfx_rect_t *out)
{
    if (w <= 0 || h <= 0) return false;

    int16_t x1 = x;
    int16_t y1 = y;
    int16_t x2 = x + w - 1;
    int16_t y2 = y + h - 1;

    int16_t cx1 = s_clip.x;
    int16_t cy1 = s_clip.y;
    int16_t cx2 = s_clip.x + s_clip.w - 1;
    int16_t cy2 = s_clip.y + s_clip.h - 1;

    if (x1 < cx1) x1 = cx1;
    if (y1 < cy1) y1 = cy1;
    if (x2 > cx2) x2 = cx2;
    if (y2 > cy2) y2 = cy2;

    if (x1 > x2 || y1 > y2) return false;

    out->x = x1;
    out->y = y1;
    out->w = x2 - x1 + 1;
    out->h = y2 - y1 + 1;
    return true;
}

/* --------------------------------------------------------------------------
 * Initialization
 * -------------------------------------------------------------------------- */
void HAL_GFX_Init(void)
{
    /* Query the router for the backend's runtime resolution.
       If the backend is headless or not ready, fall back to compile-time defaults. */
    int w = HAL_Display_GetWidth();
    int h = HAL_Display_GetHeight();

    if (w > 0) {
        s_disp_w = w;
    } else {
        s_disp_w = HAL_GFX_DISPLAY_WIDTH;
    }

    if (h > 0) {
        s_disp_h = h;
    } else {
        s_disp_h = HAL_GFX_DISPLAY_HEIGHT;
    }

    /* Runtime safety net: enforce minimums */
    if (s_disp_w < HAL_GFX_MIN_WIDTH)  s_disp_w = HAL_GFX_MIN_WIDTH;
    if (s_disp_h < HAL_GFX_MIN_HEIGHT) s_disp_h = HAL_GFX_MIN_HEIGHT;

    /* Resolve the backend's rect path once, here, while the panel is known to
       be up. display_manager re-runs this after a panel re-init, which is the
       point: a backend recovered onto a table without a rect op must lose the
       fast path rather than start failing dense blits. */
    s_blit_rect_op = HAL_Display_HasBlitRect();

    /* Reset clip region to full screen */
    s_clip.x = 0;
    s_clip.y = 0;
    s_clip.w = (int16_t)s_disp_w;
    s_clip.h = (int16_t)s_disp_h;
}

int HAL_GFX_GetDisplayWidth(void) { return s_disp_w; }
int HAL_GFX_GetDisplayHeight(void) { return s_disp_h; }

/* --------------------------------------------------------------------------
 * Public clip API
 * -------------------------------------------------------------------------- */

void HAL_GFX_SetClip(int16_t x, int16_t y, int16_t w, int16_t h)
{
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    s_clip.x = x;
    s_clip.y = y;
    s_clip.w = w;
    s_clip.h = h;
}

void HAL_GFX_ResetClip(void)
{
    s_clip.x = 0;
    s_clip.y = 0;
    s_clip.w = (int16_t)s_disp_w;
    s_clip.h = (int16_t)s_disp_h;
}

bool HAL_GFX_GetClip(hal_gfx_rect_t *clip)
{
    if (!clip) return false;
    *clip = s_clip;
    return true;
}

/* --------------------------------------------------------------------------
 * Pixel / Fill
 * -------------------------------------------------------------------------- */

void HAL_GFX_DrawPixel(int16_t x, int16_t y, hal_gfx_color_t color)
{
    if (x < s_clip.x || y < s_clip.y) return;
    if (x >= s_clip.x + s_clip.w || y >= s_clip.y + s_clip.h) return;
    uint32_t c24 = HAL_GFX_ColorToBackend24(color);
    gfx_route_pixel((uint16_t)x, (uint16_t)y, c24);
}

void HAL_GFX_FillRect(int16_t x, int16_t y, int16_t w, int16_t h, hal_gfx_color_t color)
{
    hal_gfx_rect_t cr;
    if (!rect_intersect(x, y, w, h, &cr)) return;
    uint32_t c24 = HAL_GFX_ColorToBackend24(color);
    gfx_route_fill_rect((uint16_t)cr.x, (uint16_t)cr.y, (uint16_t)cr.w, (uint16_t)cr.h, c24);
}

/* Fast H/V lines */
void HAL_GFX_DrawHLine(int16_t x, int16_t y, int16_t w, hal_gfx_color_t color)
{
    if (w <= 0) return;
    hal_gfx_rect_t cr;
    if (!rect_intersect(x, y, w, 1, &cr)) return;
    uint32_t c24 = HAL_GFX_ColorToBackend24(color);
    gfx_route_fill_rect((uint16_t)cr.x, (uint16_t)cr.y, (uint16_t)cr.w, 1, c24);
}

void HAL_GFX_DrawVLine(int16_t x, int16_t y, int16_t h, hal_gfx_color_t color)
{
    if (h <= 0) return;
    hal_gfx_rect_t cr;
    if (!rect_intersect(x, y, 1, h, &cr)) return;
    uint32_t c24 = HAL_GFX_ColorToBackend24(color);
    gfx_route_fill_rect((uint16_t)cr.x, (uint16_t)cr.y, 1, (uint16_t)cr.h, c24);
}

/* Bresenham for general lines (per-pixel clipped) */
void HAL_GFX_DrawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, hal_gfx_color_t color)
{
    if (y0 == y1) {
        if (x0 > x1) { int16_t t = x0; x0 = x1; x1 = t; }
        HAL_GFX_DrawHLine(x0, y0, x1 - x0 + 1, color);
        return;
    }
    if (x0 == x1) {
        if (y0 > y1) { int16_t t = y0; y0 = y1; y1 = t; }
        HAL_GFX_DrawVLine(x0, y0, y1 - y0 + 1, color);
        return;
    }

    uint32_t c24 = HAL_GFX_ColorToBackend24(color);
    int16_t dx = gfx_abs_i16(x1 - x0);
    int16_t dy = gfx_abs_i16(y1 - y0);
    int16_t sx = (x0 < x1) ? 1 : -1;
    int16_t sy = (y0 < y1) ? 1 : -1;
    int16_t err = (dx > dy ? dx : -dy) / 2;

    for (;;) {
        if (x0 >= s_clip.x && y0 >= s_clip.y && x0 < s_clip.x + s_clip.w && y0 < s_clip.y + s_clip.h) {
            gfx_route_pixel((uint16_t)x0, (uint16_t)y0, c24);
        }
        if (x0 == x1 && y0 == y1) break;
        int16_t e2 = err;
        if (e2 > -dx) { err -= dy; x0 += sx; }
        if (e2 <  dy) { err += dx; y0 += sy; }
    }
}

/* Rectangles */
void HAL_GFX_DrawRect(int16_t x, int16_t y, int16_t w, int16_t h, hal_gfx_color_t color)
{
    if (w <= 0 || h <= 0) return;
    HAL_GFX_DrawHLine(x, y, w, color);
    HAL_GFX_DrawHLine(x, y + h - 1, w, color);
    HAL_GFX_DrawVLine(x, y + 1, h - 2, color);
    HAL_GFX_DrawVLine(x + w - 1, y + 1, h - 2, color);
}

/* Circles and fills using spans */
void HAL_GFX_DrawCircle(int16_t cx, int16_t cy, int16_t r, hal_gfx_color_t color)
{
    if (r < 0) return;
    if (r == 0) { HAL_GFX_DrawPixel(cx, cy, color); return; }

    uint32_t c24 = HAL_GFX_ColorToBackend24(color);
    int16_t x = 0, y = r;
    int16_t d = 3 - 2 * r;

    while (x <= y) {
        const int16_t pts[8][2] = {
            { cx + x, cy + y }, { cx - x, cy + y },
            { cx + x, cy - y }, { cx - x, cy - y },
            { cx + y, cy + x }, { cx - y, cy + x },
            { cx + y, cy - x }, { cx - y, cy - x }
        };
        for (int i = 0; i < 8; ++i) {
            int16_t px = pts[i][0], py = pts[i][1];
            if (px >= s_clip.x && py >= s_clip.y && px < s_clip.x + s_clip.w && py < s_clip.y + s_clip.h) {
                gfx_route_pixel((uint16_t)px, (uint16_t)py, c24);
            }
        }
        x++;
        if (d < 0) d += 4 * x + 6;
        else { d += 4 * (x - y) + 10; y--; }
    }
}

void HAL_GFX_FillCircle(int16_t cx, int16_t cy, int16_t r, hal_gfx_color_t color)
{
    if (r < 0) return;
    if (r == 0) { HAL_GFX_DrawPixel(cx, cy, color); return; }

    int16_t x = 0, y = r;
    int16_t d = 3 - 2 * r;

    while (x <= y) {
        HAL_GFX_DrawHLine(cx - x, cy - y, 2 * x + 1, color);
        HAL_GFX_DrawHLine(cx - x, cy + y, 2 * x + 1, color);

        /* On the diagonal -- x == y, which really happens (r = 3 ends its loop
           at x = y = 2) -- the two y-spans are the two x-spans written again:
           cx - y is cx - x, cy - x is cy - y, cy + x is cy + y, and 2y + 1 is
           2x + 1. Every pixel is therefore routed a second time. Paint is
           idempotent, so the picture was never wrong, but a span is an address
           window on the panel and there is no reason to open it twice. Skipping
           the pair is exact: it removes only writes that would land on pixels
           the same iteration has just filled. */
        if (x != y) {
            HAL_GFX_DrawHLine(cx - y, cy - x, 2 * y + 1, color);
            HAL_GFX_DrawHLine(cx - y, cy + x, 2 * y + 1, color);
        }

        x++;
        if (d < 0) d += 4 * x + 6;
        else { d += 4 * (x - y) + 10; y--; }
    }
}

/* Rounded rect helpers (outline and fill) */
static void gfx_draw_circle_quarter(int16_t cx, int16_t cy, int16_t r, hal_gfx_color_t color, int8_t qx, int8_t qy)
{
    if (r <= 0) return;
    uint32_t c24 = HAL_GFX_ColorToBackend24(color);
    int16_t x = 0, y = r;
    int16_t d = 3 - 2 * r;

    while (x <= y) {
        int16_t pts[4][2];
        int cnt = 0;
        if (qx > 0 && qy > 0) { pts[cnt][0] = cx + x; pts[cnt++][1] = cy + y; pts[cnt][0] = cx + y; pts[cnt++][1] = cy + x; }
        else if (qx < 0 && qy > 0) { pts[cnt][0] = cx - x; pts[cnt++][1] = cy + y; pts[cnt][0] = cx - y; pts[cnt++][1] = cy + x; }
        else if (qx > 0 && qy < 0) { pts[cnt][0] = cx + x; pts[cnt++][1] = cy - y; pts[cnt][0] = cx + y; pts[cnt++][1] = cy - x; }
        else { pts[cnt][0] = cx - x; pts[cnt++][1] = cy - y; pts[cnt][0] = cx - y; pts[cnt++][1] = cy - x; }

        for (int i = 0; i < cnt; ++i) {
            int16_t px = pts[i][0], py = pts[i][1];
            if (px >= s_clip.x && py >= s_clip.y && px < s_clip.x + s_clip.w && py < s_clip.y + s_clip.h) {
                gfx_route_pixel((uint16_t)px, (uint16_t)py, c24);
            }
        }

        x++;
        if (d < 0) d += 4 * x + 6;
        else { d += 4 * (x - y) + 10; y--; }
    }
}

static void gfx_fill_circle_quarter(int16_t cx, int16_t cy, int16_t r, hal_gfx_color_t color, int8_t qx, int8_t qy)
{
    if (r <= 0) return;
    int16_t x = 0, y = r;
    int16_t d = 3 - 2 * r;

    while (x <= y) {
        if (qy > 0) {
            if (qx > 0) { HAL_GFX_DrawHLine(cx,     cy + y, x + 1, color); HAL_GFX_DrawHLine(cx,     cy + x, y + 1, color); }
            else        { HAL_GFX_DrawHLine(cx - x, cy + y, x + 1, color); HAL_GFX_DrawHLine(cx - y, cy + x, y + 1, color); }
        } else {
            if (qx > 0) { HAL_GFX_DrawHLine(cx,     cy - y, x + 1, color); HAL_GFX_DrawHLine(cx,     cy - x, y + 1, color); }
            else        { HAL_GFX_DrawHLine(cx - x, cy - y, x + 1, color); HAL_GFX_DrawHLine(cx - y, cy - x, y + 1, color); }
        }

        x++;
        if (d < 0) d += 4 * x + 6;
        else { d += 4 * (x - y) + 10; y--; }
    }
}

void HAL_GFX_DrawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, hal_gfx_color_t color)
{
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    int16_t max_r = (w < h) ? (w / 2) : (h / 2);
    if (r > max_r) r = max_r;
    if (r == 0) { HAL_GFX_DrawRect(x, y, w, h, color); return; }

    HAL_GFX_DrawHLine(x + r,     y,         w - 2 * r, color);
    HAL_GFX_DrawHLine(x + r,     y + h - 1, w - 2 * r, color);
    HAL_GFX_DrawVLine(x,         y + r,     h - 2 * r, color);
    HAL_GFX_DrawVLine(x + w - 1, y + r,     h - 2 * r, color);

    gfx_draw_circle_quarter(x + r,         y + r,         r, color, -1, -1);
    gfx_draw_circle_quarter(x + w - r - 1, y + r,         r, color, +1, -1);
    gfx_draw_circle_quarter(x + r,         y + h - r - 1, r, color, -1, +1);
    gfx_draw_circle_quarter(x + w - r - 1, y + h - r - 1, r, color, +1, +1);
}

void HAL_GFX_FillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, hal_gfx_color_t color)
{
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    int16_t max_r = (w < h) ? (w / 2) : (h / 2);
    if (r > max_r) r = max_r;
    if (r == 0) { HAL_GFX_FillRect(x, y, w, h, color); return; }

    HAL_GFX_FillRect(x + r, y, w - 2 * r, h, color);
    HAL_GFX_FillRect(x,         y + r, r, h - 2 * r, color);
    HAL_GFX_FillRect(x + w - r, y + r, r, h - 2 * r, color);

    gfx_fill_circle_quarter(x + r,         y + r,         r, color, -1, -1);
    gfx_fill_circle_quarter(x + w - r - 1, y + r,         r, color, +1, -1);
    gfx_fill_circle_quarter(x + r,         y + h - r - 1, r, color, -1, +1);
    gfx_fill_circle_quarter(x + w - r - 1, y + h - r - 1, r, color, +1, +1);
}

/* Blit: convert source RGB565 -> uint32_t RGB24 into s_row_buf and call router BlitRow.
   Superseded by HAL_GFX_BlitRect for the whole-bitmap case; kept exactly as it
   was because HAL_GFX_BlitRect falls back to this loop for a horizontally
   clipped blit AND for every blit when the backend has no rect op. */
static void gfx_blit_rows(const hal_gfx_color_t *src, int16_t src_w,
                          int16_t src_x, int16_t src_y,
                          int16_t dst_x1, int16_t dst_y1,
                          int16_t out_w, int16_t out_h)
{
    for (int16_t row = 0; row < out_h; ++row) {
        const hal_gfx_color_t *src_row = src + (src_y + row) * src_w + src_x;
        int16_t remaining = out_w;
        int16_t col_offset = 0;
        int16_t blit_x = dst_x1;

        while (remaining > 0) {
            int16_t chunk = remaining > HAL_GFX_MAX_ROW_BUF ? HAL_GFX_MAX_ROW_BUF : remaining;

            for (int16_t i = 0; i < chunk; ++i) {
                s_row_buf[i] = HAL_GFX_ColorToBackend24(src_row[col_offset + i]);
            }

            gfx_route_blit_row((uint16_t)blit_x, (uint16_t)(dst_y1 + row), s_row_buf, (uint16_t)chunk);

            remaining -= chunk;
            col_offset += chunk;
            blit_x += chunk;
        }
    }
}

/* Rect blit: one router call for the whole bitmap when the source rows land
   unclipped AND the backend has the op, one BlitRow per row chunk otherwise.

   Two independent reasons to take the row path:
     1. Geometry. The router's rect op takes a dense w x h source and has no
        stride parameter, so the fast path requires the full source row width
        to reach the panel: src_x == 0, src_w_clip == src_w, and no column
        clipping by s_clip. Vertical clipping is free (the row pointer is
        offset and the height reduced); horizontal clipping is not, because
        the remaining rows are still src_w apart.
     2. Capability. s_blit_rect_op is HAL_Display_HasBlitRect() as resolved in
        HAL_GFX_Init(). Without it there is nothing to call, so the row path
        draws -- and, unlike a failed call, it does not count towards the
        recovery policy. A genuine HAL_ERR_DEV from an implemented op still
        counts, one per call.

   Both branches draw the same pixels; the fallback just costs one address
   window per row instead of one for the whole bitmap. */
void HAL_GFX_BlitRect(const hal_gfx_color_t *src,
                      int16_t src_w, int16_t src_h,
                      int16_t dst_x, int16_t dst_y,
                      int16_t src_x, int16_t src_y,
                      int16_t src_w_clip, int16_t src_h_clip)
{
    if (!src) return;
    if (src_w <= 0 || src_h <= 0) return;
    if (src_w_clip <= 0 || src_h_clip <= 0) return;

    /* Clip source to bitmap bounds */
    if (src_x < 0) { dst_x -= src_x; src_w_clip += src_x; src_x = 0; }
    if (src_y < 0) { dst_y -= src_y; src_h_clip += src_y; src_y = 0; }
    if (src_x + src_w_clip > src_w) src_w_clip = src_w - src_x;
    if (src_y + src_h_clip > src_h) src_h_clip = src_h - src_y;
    if (src_w_clip <= 0 || src_h_clip <= 0) return;

    /* Clip destination to screen clip */
    int16_t clip_x1 = s_clip.x;
    int16_t clip_y1 = s_clip.y;
    int16_t clip_x2 = s_clip.x + s_clip.w - 1;
    int16_t clip_y2 = s_clip.y + s_clip.h - 1;

    int16_t dst_x1 = dst_x;
    int16_t dst_y1 = dst_y;
    int16_t dst_x2 = dst_x + src_w_clip - 1;
    int16_t dst_y2 = dst_y + src_h_clip - 1;

    if (dst_x1 < clip_x1) { int16_t shift = clip_x1 - dst_x1; src_x += shift; dst_x1 = clip_x1; }
    if (dst_y1 < clip_y1) { int16_t shift = clip_y1 - dst_y1; src_y += shift; dst_y1 = clip_y1; }
    if (dst_x2 > clip_x2) dst_x2 = clip_x2;
    if (dst_y2 > clip_y2) dst_y2 = clip_y2;

    int16_t out_w = dst_x2 - dst_x1 + 1;
    int16_t out_h = dst_y2 - dst_y1 + 1;
    if (out_w <= 0 || out_h <= 0) return;

    /* The fast path. `src_x == 0` is implied by the clamp above
       (`if (src_x + src_w_clip > src_w) src_w_clip = src_w - src_x;`,
       hal_gfx.c:475 today): src_w_clip == src_w can only hold when src_x == 0,
       so that term can never be the one that sends a blit down the row path.
       It is kept as stated intent -- the rect op carries no stride, so a
       non-zero src_x must never reach it -- not as a term that can fire.
       Negative control: loosening this line to `s_blit_rect_op && src_w_clip ==
       src_w` still fails only the clip tests, never a src_x test. */
    if (s_blit_rect_op &&
        src_x == 0 && src_w_clip == src_w && out_w == src_w) {
        const hal_gfx_color_t *origin = src + (size_t)src_y * (size_t)src_w;
        gfx_route_blit_rect((uint16_t)dst_x1, (uint16_t)dst_y1,
                            (uint16_t)src_w, (uint16_t)out_h, origin);
        return;
    }

    gfx_blit_rows(src, src_w, src_x, src_y, dst_x1, dst_y1, out_w, out_h);
}

/* Historical entry point. Draws the same pixels as before; it now takes the
   rect path whenever the geometry allows it, which is why a 2x2 blit costs one
   router call instead of two BlitRow calls. */
void HAL_GFX_Blit(const hal_gfx_color_t *src,
                  int16_t src_w, int16_t src_h,
                  int16_t dst_x, int16_t dst_y,
                  int16_t src_x, int16_t src_y,
                  int16_t src_w_clip, int16_t src_h_clip)
{
    HAL_GFX_BlitRect(src, src_w, src_h, dst_x, dst_y,
                     src_x, src_y, src_w_clip, src_h_clip);
}

void HAL_GFX_BlitScaled(const hal_gfx_color_t *src,
                        int16_t src_w, int16_t src_h,
                        int16_t dst_x, int16_t dst_y,
                        int16_t dst_w, int16_t dst_h)
{
    if (!src || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;

    int16_t x1 = dst_x,             y1 = dst_y;
    int16_t x2 = dst_x + dst_w - 1, y2 = dst_y + dst_h - 1;
    if (x1 < s_clip.x)                  x1 = s_clip.x;
    if (y1 < s_clip.y)                  y1 = s_clip.y;
    if (x2 > s_clip.x + s_clip.w - 1)   x2 = s_clip.x + s_clip.w - 1;
    if (y2 > s_clip.y + s_clip.h - 1)   y2 = s_clip.y + s_clip.h - 1;
    if (x1 > x2 || y1 > y2) return;

    int16_t out_w = x2 - x1 + 1;
    int16_t out_h = y2 - y1 + 1;

    for (int16_t row = 0; row < out_h; ++row) {
        int16_t dst_row = y1 + row;
        int32_t src_row = ((int32_t)(dst_row - dst_y) * src_h) / dst_h;
        if (src_row >= src_h) src_row = src_h - 1;
        const hal_gfx_color_t *src_line = src + src_row * src_w;

        int16_t remaining = out_w;
        int16_t blit_x = x1;
        while (remaining > 0) {
            int16_t chunk = remaining > HAL_GFX_MAX_ROW_BUF
                            ? HAL_GFX_MAX_ROW_BUF : remaining;
            for (int16_t i = 0; i < chunk; ++i) {
                int32_t src_col =
                    ((int32_t)(blit_x + i - dst_x) * src_w) / dst_w;
                if (src_col >= src_w) src_col = src_w - 1;
                s_row_buf[i] = HAL_GFX_ColorToBackend24(src_line[src_col]);
            }
            gfx_route_blit_row((uint16_t)blit_x, (uint16_t)dst_row,
                               s_row_buf, (uint16_t)chunk);
            remaining -= chunk;
            blit_x    += chunk;
        }
    }
}

/* --------------------------------------------------------------------------
 * Failure readout (cold path)
 *
 * Read by display_manager once per executed frame -- not per command -- and by
 * diagnostics. The run length is the signal the recovery policy acts on; the
 * lifetime count and last error exist so a single recovery event can be logged
 * with the evidence that produced it.
 * -------------------------------------------------------------------------- */

uint32_t HAL_GFX_GetConsecutiveFailures(void) { return s_fail_run; }
int      HAL_GFX_GetLastError(void)           { return s_last_err; }
uint32_t HAL_GFX_GetFailureCount(void)        { return s_fail_total; }
bool     HAL_GFX_EverDrawn(void)              { return s_ever_ok; }

void HAL_GFX_ClearFailureState(void)
{
    s_fail_run   = 0;
    s_fail_total = 0;
    s_last_err   = 0;
    /* Also a claim about the panel: this call marks the start of a new
     * incarnation (display_manager makes it right after a re-init that returned
     * HAL_OK), and nothing is known about that incarnation until one of its
     * routed calls actually succeeds -- which the repaint that follows does on a
     * working panel, and cannot do on a backend that never draws. */
    s_ever_ok    = false;
}

#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)
/* Bench-only -- see hal_gfx.h for why an absent panel cannot produce a failure
 * and therefore why this exists. Compiled out unless the macro is defined; a
 * default build has no such symbol, so nothing can call it by accident. */
void HAL_GFX_InjectFailures(uint32_t n)
{
    if (n == 0) {
        /* Re-arm the policy, keep the lifetime evidence. */
        s_fail_run = 0;
        return;
    }

    s_fail_run = n;
    s_last_err = (int)HAL_ERR_DEV;

    if (UINT32_MAX - s_fail_total < n) {
        s_fail_total = UINT32_MAX;
    } else {
        s_fail_total += n;
    }
}
#endif /* CHRONOLINK_DEBUG_FORCE_PANEL_FAULT */

