/*
 * hal_gfx.h
 *
 * ChronoLink V4 — Graphics primitives layer (Phase 2)
 *
 * Backend-agnostic, efficient, clipped drawing built on the HAL display router.
 *
 * Design goals:
 *   - Internal pixel format: RGB565 (hal_gfx_color_t).
 *   - Router/backends consume 24-bit RGB packed as 0xRRGGBB in uint32_t.
 *   - Bounded stack, no dynamic allocation, no logging in hot paths.
 *   - Bulk ops routed to backend DMA-friendly APIs (FillRect, BlitRow).
 *
 * Resolution and configuration:
 *   - Default compile-time resolution: 480x320 (override via build system).
 *   - Override by pre-defining HAL_GFX_DISPLAY_WIDTH and HAL_GFX_DISPLAY_HEIGHT
 *     at compile time (board header or build flag). ONE route only: do not also
 *     re-derive the same value in CMake -- see docs/CONFIGURATION_RULES.md
 *     section 1.
 *   - HAL_GFX_MAX_ROW_BUF defaults to HAL_GFX_DISPLAY_WIDTH and controls
 *     the internal row buffer used by HAL_GFX_Blit. If smaller than the
 *     display width, blits are chunked automatically.
 *
 * Minimum supported resolution:
 *   - Compile-time enforced minimum: 32x32 (practical minimum for primitives).
 *   - HAL_GFX_MAX_ROW_BUF must be >= 1.
 *
 * Initialization:
 *   - Call HAL_GFX_Init() after hal_display_init() so the GFX layer can
 *     query the backend for runtime width/height and set the clip region.
 *
 * Router contract expected by this layer:
 *   HAL_Display_DrawPixel(uint16_t x, uint16_t y, uint32_t color24);
 *   HAL_Display_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t color24);
 *   HAL_Display_BlitRow(uint16_t x, uint16_t y, const uint32_t *pixels24, uint16_t len);
 */

#ifndef HAL_GFX_H
#define HAL_GFX_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Configuration defaults (override at compile time)
 * -------------------------------------------------------------------------- */

#ifndef HAL_GFX_DISPLAY_WIDTH
#define HAL_GFX_DISPLAY_WIDTH  480
#endif

#ifndef HAL_GFX_DISPLAY_HEIGHT
#define HAL_GFX_DISPLAY_HEIGHT 320
#endif

#ifndef HAL_GFX_MAX_ROW_BUF
#define HAL_GFX_MAX_ROW_BUF HAL_GFX_DISPLAY_WIDTH
#endif

/* --------------------------------------------------------------------------
 * Compile-time sanity checks
 * -------------------------------------------------------------------------- */

/* Practical minimums */
#ifndef HAL_GFX_MIN_WIDTH
#define HAL_GFX_MIN_WIDTH 32
#endif

#ifndef HAL_GFX_MIN_HEIGHT
#define HAL_GFX_MIN_HEIGHT 32
#endif

#if (HAL_GFX_DISPLAY_WIDTH < HAL_GFX_MIN_WIDTH) || (HAL_GFX_DISPLAY_HEIGHT < HAL_GFX_MIN_HEIGHT)
#error "HAL_GFX_DISPLAY_WIDTH/HEIGHT too small. Increase to at least HAL_GFX_MIN_WIDTH x HAL_GFX_MIN_HEIGHT"
#endif

#if (HAL_GFX_MAX_ROW_BUF <= 0)
#error "HAL_GFX_MAX_ROW_BUF must be > 0"
#endif

/* --------------------------------------------------------------------------
 * Types
 * -------------------------------------------------------------------------- */

typedef uint16_t hal_gfx_color_t;   /* RGB565 */

typedef struct {
    int16_t x;
    int16_t y;
} hal_gfx_point_t;

typedef struct {
    int16_t x;
    int16_t y;
    int16_t w;   /* width in pixels (count) */
    int16_t h;   /* height in pixels (count) */
} hal_gfx_rect_t;

/* --------------------------------------------------------------------------
 * Color helpers
 * -------------------------------------------------------------------------- */

/* Pack 8-bit RGB channels into RGB565 */
static inline hal_gfx_color_t HAL_GFX_ColorFromRGB(uint8_t r, uint8_t g, uint8_t b)
{
    return (hal_gfx_color_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Expand RGB565 to 24-bit 0xRRGGBB for backend/router.
 * Uses bit-replicate (fast, no division) rather than multiply+divide. */
static inline uint32_t HAL_GFX_ColorToBackend24(hal_gfx_color_t c)
{
    uint8_t r5 = (c >> 11) & 0x1F;
    uint8_t g6 = (c >> 5)  & 0x3F;
    uint8_t b5 = c & 0x1F;
    uint8_t r8 = (r5 << 3) | (r5 >> 2);
    uint8_t g8 = (g6 << 2) | (g6 >> 4);
    uint8_t b8 = (b5 << 3) | (b5 >> 2);
    return ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | (uint32_t)b8;
}

/* --------------------------------------------------------------------------
 * Initialization
 * -------------------------------------------------------------------------- */

/**
 * Initialize the HAL GFX layer.
 * Must be called after hal_display_init() so the GFX layer can query the
 * backend for runtime width/height and set the initial clip rectangle.
 *
 * If the backend does not provide runtime size, compile-time defaults are used.
 */
void HAL_GFX_Init(void);

/* Optional helpers to query the active display size used by HAL_GFX */
int HAL_GFX_GetDisplayWidth(void);
int HAL_GFX_GetDisplayHeight(void);

/* --------------------------------------------------------------------------
 * Clipping API
 * -------------------------------------------------------------------------- */

void HAL_GFX_SetClip(int16_t x, int16_t y, int16_t w, int16_t h);
void HAL_GFX_ResetClip(void);
bool HAL_GFX_GetClip(hal_gfx_rect_t *clip);

/* --------------------------------------------------------------------------
 * Low-level pixel / fill (clipped)
 * -------------------------------------------------------------------------- */

void HAL_GFX_DrawPixel(int16_t x, int16_t y, hal_gfx_color_t color);
void HAL_GFX_FillRect(int16_t x, int16_t y, int16_t w, int16_t h, hal_gfx_color_t color);

#define HAL_GFX_FillRegion HAL_GFX_FillRect   /* alias */

/* --------------------------------------------------------------------------
 * Lines
 * -------------------------------------------------------------------------- */

void HAL_GFX_DrawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, hal_gfx_color_t color);
void HAL_GFX_DrawHLine(int16_t x, int16_t y, int16_t w, hal_gfx_color_t color);
void HAL_GFX_DrawVLine(int16_t x, int16_t y, int16_t h, hal_gfx_color_t color);

/* --------------------------------------------------------------------------
 * Rectangles
 * -------------------------------------------------------------------------- */

void HAL_GFX_DrawRect(int16_t x, int16_t y, int16_t w, int16_t h, hal_gfx_color_t color);

/* --------------------------------------------------------------------------
 * Circles (midpoint)
 * -------------------------------------------------------------------------- */

void HAL_GFX_DrawCircle(int16_t cx, int16_t cy, int16_t r, hal_gfx_color_t color);
void HAL_GFX_FillCircle(int16_t cx, int16_t cy, int16_t r, hal_gfx_color_t color);

/* --------------------------------------------------------------------------
 * Rounded rectangles
 * -------------------------------------------------------------------------- */

void HAL_GFX_DrawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, hal_gfx_color_t color);
void HAL_GFX_FillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, hal_gfx_color_t color);

/* --------------------------------------------------------------------------
 * Bitmaps / Blitting (clipped)
 *
 * Source buffer is row-major in hal_gfx_color_t (RGB565). Two flavours:
 *
 *   HAL_GFX_BlitRect -- draws a whole bitmap with ONE router rect call
 *     (one panel address window, no RGB565 -> RGB888 -> RGB565 round trip).
 *     Falls back to one HAL_Display_BlitRow per row chunk when the clip rect
 *     cuts columns, because the rect op carries no source stride, and also
 *     when the active backend has no rect op at all -- that presence is
 *     resolved once in HAL_GFX_Init() via HAL_Display_HasBlitRect(), and a
 *     backend without it draws identically and counts no failures.
 *
 *   HAL_GFX_Blit -- the historical entry point; now the same implementation,
 *     so existing callers pick the fast path up for free.
 *
 * Neither pre-swaps bytes: wire order is the backend's business.
 * -------------------------------------------------------------------------- */

void HAL_GFX_Blit(const hal_gfx_color_t *src,
                  int16_t src_w, int16_t src_h,
                  int16_t dst_x, int16_t dst_y,
                  int16_t src_x, int16_t src_y,
                  int16_t src_w_clip, int16_t src_h_clip);

/* Same arguments and same clipping as HAL_GFX_Blit, with the intent stated
   explicitly. Use this for a glyph cell or an icon registered as a dense
   bitmap: those are the shapes the rect path was added for.

   Fast path conditions: src_x == 0, src_w_clip == src_w, the clip rect leaves
   the destination columns alone, AND the active backend implements the rect
   op (resolved once in HAL_GFX_Init). Vertical clipping is always free (the
   row pointer is offset, the height reduced). A horizontally clipped blit, or
   a backend with no rect op, is drawn row by row -- identical pixels, more
   address windows, and not counted as a failure. */
void HAL_GFX_BlitRect(const hal_gfx_color_t *src,
                      int16_t src_w, int16_t src_h,
                      int16_t dst_x, int16_t dst_y,
                      int16_t src_x, int16_t src_y,
                      int16_t src_w_clip, int16_t src_h_clip);

/* Scale-blit an RGB565 source bitmap into the active clip rect using
   nearest-neighbour sampling. dst is (dst_x, dst_y, dst_w, dst_h);
   each destination pixel reads exactly one source pixel. No
   anti-aliasing. Used by the scalable-font path (font_engine) and by
   any future scaled icon. Respects the current clip rect set by
   HAL_GFX_SetClip(). */
void HAL_GFX_BlitScaled(const hal_gfx_color_t *src,
                        int16_t src_w, int16_t src_h,
                        int16_t dst_x, int16_t dst_y,
                        int16_t dst_w, int16_t dst_h);

/* --------------------------------------------------------------------------
 * Failure counters (cold path: diagnostics, and the input to the recovery
 * policy in display_manager)
 *
 * The router below this layer returns hal_status_t for every call. This layer
 * used to discard all of them; it now folds each one into three counters, so a
 * wedged panel is observable instead of silent. Nothing here is called from a
 * drawing path: display_manager reads the run length once per executed frame.
 *
 * PLAIN INTEGER TYPES, NOT hal_status_t, and this header must not include hal.h.
 * The include chain is hal_gfx.h -> display_manager.h -> display_faces.h, and
 * display_faces_host_tests compiles that chain with no ESP-IDF and no HAL header
 * at all (its Makefile has no stubs directory), so pulling hal.h in here would
 * break a pure component's host build. HAL_GFX_GetLastError() therefore returns
 * the same value as an int -- HAL_OK is 0, HAL_ERR_INIT -1, HAL_ERR_BUS -2,
 * HAL_ERR_DEV -3 -- and 0 means "no failure recorded". Do not "fix" the type.
 * -------------------------------------------------------------------------- */

/* Length of the current run of consecutive failed router calls. Reset to 0 by
 * any successful call, incremented by each failure, saturating at UINT32_MAX.
 * This is what a recovery policy reads: a run length, not a rate. */
uint32_t HAL_GFX_GetConsecutiveFailures(void);

/* The hal_status_t of the most recent failed router call, as an int
 * (HAL_OK / 0 until the first failure). */
int HAL_GFX_GetLastError(void);

/* Failed router calls since boot, or since the last HAL_GFX_ClearFailureState(). */
uint32_t HAL_GFX_GetFailureCount(void);

/* Zero the run length, the lifetime count, the last error and the
 * "has drawn" bit. display_manager calls this once a panel re-initialisation
 * has succeeded, so the next frame's verdict is about the new panel, not the
 * one that failed. Nothing sets the bit back except the first routed draw that
 * succeeds afterwards: the backend's own init-time full-screen clear is not a
 * routed call, so a re-init cannot re-arm its own recovery. */
void HAL_GFX_ClearFailureState(void);

/* True once a routed drawing call has succeeded since the last
 * HAL_GFX_ClearFailureState() -- i.e. this incarnation of the panel has drawn at
 * least once. Set by any routed success (pixel, fill, row or rect), never
 * cleared by a failure, and never set by a display init: the ST7796S init
 * sequence clears the panel by writing RAMWR data itself, below this layer.
 *
 * This is the recovery precondition, not a diagnostic: display_manager refuses
 * to re-initialise a panel that has never drawn, because a backend that answers
 * errors without ever having worked is a capability or build problem (a
 * refusing stub, no backend, a dead bus) and re-init cannot change it. A real
 * wedge drew before it wedged, so it stays recoverable. Plain bool, and this
 * header still does not include hal.h -- see the note above. */
bool HAL_GFX_EverDrawn(void);

/* --------------------------------------------------------------------------
 * Bench-only fault injection -- NOT COMPILED INTO A SHIPPED IMAGE
 *
 * AN ABSENT PANEL DOES NOT GENERATE ROUTER ERRORS. The ST7796S init sequence
 * returns HAL_OK with nothing connected (panel writes need no acknowledgement
 * and a failed RDDID read is non-fatal), and polled SPI transmits "succeed"
 * whether or not anything is listening. So unplugging the panel cannot reach
 * DM_RECOVERY_FAIL_THRESHOLD, and recovery cannot be exercised that way. This
 * hook makes it exercisable; display_manager also injects once at boot when it
 * is built in, so the whole chain (threshold -> re-init -> generation bump ->
 * producer repaint) runs on a board whose panel is fine. See the bench recipe
 * in docs/STATUS.md.
 *
 * Opt-in exactly like CHRONOLINK_DEBUG_PRINT_TOKEN: define
 * CHRONOLINK_DEBUG_FORCE_PANEL_FAULT (in the git-ignored platformio.local.ini,
 * env:single_mcu_debug). With the macro undefined this declaration and its
 * definition are removed by the preprocessor -- there is no stub and no runtime
 * switch, so the symbol does not exist in a release build and a call to it
 * cannot even be linked.
 *
 * HAL_GFX_InjectFailures(n) makes the counters read as if the last n router
 * calls had all failed with HAL_ERR_DEV: the run becomes n (it is SET, not
 * appended -- the caller is simulating a state), the lifetime count grows by n,
 * and the last error becomes HAL_ERR_DEV. n == 0 only clears the run, so the
 * policy can be re-armed without wiping the lifetime evidence.
 * -------------------------------------------------------------------------- */
#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)
void HAL_GFX_InjectFailures(uint32_t n);
#endif

#ifdef __cplusplus
}
#endif

#endif /* HAL_GFX_H */