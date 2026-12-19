#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "hal_gfx.h"

/* Truncation guard in dm_copy_text() -- test-hook builds only. Both headers are
   freestanding C, not ESP-IDF, so the property this header is counted on for
   still holds with the guard compiled in: display_faces.h is included by
   display_faces_host_tests, which has no stubs directory because nothing it
   compiles includes an ESP-IDF header. Do not replace this with esp_log.h --
   that would drag an ESP-IDF header into a pure component. */
#ifdef CHRONOLINK_TEST_HOOKS
#include <assert.h>
#include <string.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Display Manager — ChronoLink V4 OS
 *
 * Declarative frame executor. Producers build lightweight dm_frame_t
 * descriptors and hand them to a FreeRTOS queue; the consumer (Core 1 /
 * core1_task) blocks on that queue and executes one frame per wake via HAL_GFX.
 *
 * There is no lock on the submit path. xQueueSend() is safe to call from any
 * task on its own, the frame is copied into the queue by value, and the project
 * has exactly one producer (ui_producer, one task on core 0, at most one frame
 * per 250 ms poll), so queue order is submission order. A second concurrent
 * producer would still be safe -- it would only make the interleaving of its
 * frames with the first producer's unspecified between two sends.
 *
 * Design constraints:
 *   - Zero heap allocation after init.
 *   - Frame struct is small enough to be copied by value into the FreeRTOS queue.
 *   - Icon registry holds const flash pointers for zero-copy blitting.
 *   - No ESP-IDF and no FreeRTOS header, ever: the only conditional includes are
 *     the freestanding <assert.h> and <string.h>, and only under
 *     CHRONOLINK_TEST_HOOKS (see dm_copy_text()). display_faces.h is included by
 *     display_faces_host_tests, which stubs nothing because nothing it compiles
 *     needs stubbing.
 * -------------------------------------------------------------------------- */

#define DM_MAX_CMDS_PER_FRAME 16
/* Room for "HH:MM:SS" (8 chars) plus the terminating NUL = 9 bytes minimum.
   Bumped to 32 in PR 5.5b to accommodate the time-invalid banner text. Must
   stay > 8: at 8 an 8-char text has no room for the NUL, and
   font_engine_draw_text() walks the string until it finds one. */
#define DM_MAX_TEXT_LEN       32
#define DM_MAX_ICONS          16
/* How many whole dm_frame_t values the FreeRTOS queue holds. Each one is copied
   by value on submit (4 + 16 x sizeof(dm_cmd_t) bytes) and there is no pixel
   framebuffer anywhere in this path: drawing goes straight to panel memory.
   DM_CMD_SWAP maps to HAL_Display_Show(), which the ST7796S backend implements
   as a no-op, so DM_FRAME_FLAG_DISABLE_SWAP / FORCE_SWAP change nothing on this
   backend -- they only matter to a backend with an off-screen buffer. */
#define DM_FRAME_QUEUE_DEPTH  3

/* How many consecutive failed router calls -- counted in hal_gfx, see
 * HAL_GFX_GetConsecutiveFailures() -- trigger a panel re-initialisation.
 *
 * 8 because a frame is at most DM_MAX_CMDS_PER_FRAME (16) commands and a wedged
 * panel fails every one of them, so a genuinely dead panel crosses the threshold
 * inside a single frame; a single transient error cannot reach it, and any
 * successful router call resets the run to 0, so a run of 8 means eight failures
 * with no success between them. Detection is therefore per frame, not per
 * command, and it costs one compare in the hot path. */
#define DM_RECOVERY_FAIL_THRESHOLD 8

/* Frame flags */
#define DM_FRAME_FLAG_NONE      0x00
#define DM_FRAME_FLAG_DISABLE_SWAP 0x01
#define DM_FRAME_FLAG_FORCE_SWAP   0x02

typedef enum {
    DM_CMD_NOP = 0,
    DM_CMD_CLEAR,            /* arg.clear.color  (fills entire screen) */
    DM_CMD_FILL_RECT,        /* arg.rect         */
    DM_CMD_DRAW_RECT,        /* arg.rect         */
    DM_CMD_DRAW_LINE,        /* arg.line         */
    DM_CMD_DRAW_CIRCLE,      /* arg.circle       */
    DM_CMD_FILL_CIRCLE,      /* arg.circle       */
    DM_CMD_DRAW_ROUND_RECT,  /* arg.round_rect   */
    DM_CMD_FILL_ROUND_RECT,  /* arg.round_rect   */
    DM_CMD_DRAW_TEXT,        /* arg.text         */
    DM_CMD_DRAW_TEXT_SCALED, /* arg.text_scaled, uses font_engine scalable path */
    DM_CMD_BLIT_ICON,        /* arg.icon         */
    DM_CMD_SET_CLIP,         /* arg.clip         */
    DM_CMD_RESET_CLIP,       /* no args          */
    DM_CMD_SET_SCROLL_AREA,  /* arg.scroll_area  */
    DM_CMD_SET_SCROLL_START, /* arg.scroll_start */
    DM_CMD_SWAP,             /* no args (present)*/
    /* Appended, not inserted: the numeric order is the ABI of every existing
       producer's stored command. RECOLOURED text (fg on bg) for a face that is
       not black -- the same glyph geometry as DM_CMD_DRAW_TEXT_SCALED, but each
       glyph is tinted and painted opaquely over `bg`, which is what lets a
       parchment/paper face repaint a value without an erase pass. */
    DM_CMD_DRAW_TEXT_TINT,   /* arg.text_tint    */
} dm_cmd_type_t;

typedef struct {
    dm_cmd_type_t type;
    union {
        struct { hal_gfx_color_t color; } clear;
        struct { int16_t x, y, w, h; hal_gfx_color_t color; } rect;
        struct { int16_t x0, y0, x1, y1; hal_gfx_color_t color; } line;
        struct { int16_t cx, cy, r; hal_gfx_color_t color; } circle;
        struct { int16_t x, y, w, h, r; hal_gfx_color_t color; } round_rect;
        struct { int16_t x, y; hal_gfx_color_t color; uint8_t font_id; char text[DM_MAX_TEXT_LEN]; } text;
        struct { int16_t x, y; uint8_t font_id; uint16_t target_h;
                 char text[DM_MAX_TEXT_LEN]; } text_scaled;
        /* RECOLOURED scaled text: fg = glyph ink, bg = the rectangle behind it.
           The glyph cell is painted opaquely, so the same x/y with a different
           string leaves no residue as long as the caller pads fixed-width
           fields (see df_pad_field() in display_faces). */
        struct { int16_t x, y; uint8_t font_id; uint16_t target_h;
                 hal_gfx_color_t fg, bg;
                 char text[DM_MAX_TEXT_LEN]; } text_tint;
        struct { int16_t x, y; uint16_t icon_id; } icon;
        struct { int16_t x, y, w, h; } clip;
        struct { uint16_t tfa, vsa, bfa; } scroll_area;
        struct { uint16_t vss; } scroll_start;
    } arg;
} dm_cmd_t;

typedef struct {
    uint8_t cmd_count;                  /* Valid commands in this frame (0..DM_MAX_CMDS_PER_FRAME) */
    uint8_t flags;                      /* DM_FRAME_FLAG_* */
    dm_cmd_t cmds[DM_MAX_CMDS_PER_FRAME];
} dm_frame_t;

/* --------------------------------------------------------------------------
 * Lifecycle
 * -------------------------------------------------------------------------- */

void display_manager_init(void);

/* NON-BLOCKING variant, retained with no live caller: dequeues and executes at
 * most one frame and returns at once whether or not one was waiting. core1_task
 * -- the only consumer in the tree -- uses the wait variant below, so this is
 * not the display pump; it is kept for a future poll consumer or a host test
 * that owns its own timing. */
void display_manager_process_frame(void);

/* BLOCKING variant -- this is the display pump. Parks in xQueueReceive() for up
 * to `ticks` and executes one frame if one arrives, then returns. One frame per
 * call either way, in FIFO order. The send itself unblocks the receive: the
 * producer's send dispatches this task, so a submitted frame is drawn on that
 * wake-up, not after a fixed sleep and not a tick later. The timeout is only the
 * idle backstop. Returns true when a frame was dequeued and executed, false on
 * timeout (or when the queue does not exist yet). core1_task calls this with a
 * bounded timeout -- pdMS_TO_TICKS(1000), never portMAX_DELAY -- so a lost frame
 * costs one wake instead of a permanently asleep display pump.
 *
 * `ticks` is a TICK COUNT: callers pass the same value they would hand the
 * FreeRTOS API (pdMS_TO_TICKS(...)). It is deliberately a plain uint32_t and NOT
 * TickType_t, because this header is included by display_faces.h and
 * display_faces_host_tests compiles that with no ESP-IDF header at all (its
 * Makefile says so; it has no stubs directory). Do not "fix" it to TickType_t:
 * that would drag a FreeRTOS include into a pure component. display_manager.c
 * static-asserts that a TickType_t is 32 bits, so a 16-bit-tick build fails at
 * compile time instead of truncating the timeout. */
bool display_manager_process_frame_wait(uint32_t ticks);

/* Empty the queue. Like display_manager_process_frame(), it has no caller today;
 * kept as part of the API. */
void display_manager_clear_queue(void);

/* --------------------------------------------------------------------------
 * Panel failure recovery
 *
 * The consumer checks the run of consecutive router failures after each frame
 * it executes (DM_RECOVERY_FAIL_THRESHOLD, see above). At the threshold it runs
 * a Deinit -> Init -> HAL_GFX_Init cycle on core 1 and, on success, bumps the
 * generation counter below.
 *
 * What that costs: the ST7796S init sequence is ~300 ms of vTaskDelay plus a
 * full-screen clear (both inside HAL_Display_ST7796S_Init()), on the consumer's
 * task. That is why this is a rare path -- it runs only after 8 consecutive
 * failures with no success between them -- and why the producer must react to
 * the generation bump: the panel comes back cleared, with nothing on it.
 * -------------------------------------------------------------------------- */

/* Incremented once per successful panel re-initialisation (never on a failed
 * attempt). Zero at boot. Written on core 1, read on core 0; a 32-bit aligned
 * load or store is atomic on both cores, and the producer only compares it
 * against the value it saw on its previous poll, so a torn read is not possible
 * and no lock is needed.
 *
 * THE PRODUCER MUST INVALIDATE ITS DRAW KEY WHEN THIS CHANGES. Recovery leaves
 * the panel cleared, so the key describing the picture that was on the old panel
 * still matches, no frame would be submitted, and the clock would stay blank for
 * ever. ui_producer does exactly that once per 250 ms poll. */
uint32_t display_manager_get_panel_generation(void);

/* --------------------------------------------------------------------------
 * Producer API (callable from any task; the queue is the only shared state)
 * -------------------------------------------------------------------------- */

/* Single-drawer contract (docs/LVGL_MIGRATION_PLAN.md section 5): on a board
 * whose pin header sets PDL_UI_BACKEND_LVGL (pdl_pins_es3c40p.h), LVGL's task
 * owns the panel and this function REFUSES every frame -- it returns false at
 * once, logs one warning per boot and never touches the queue, so core1_task's
 * pump has nothing to execute and keeps parking. The check is a compile-time
 * fact inside display_manager.c (which includes pdl_pins.h); this header stays
 * free of ESP-IDF headers, as display_faces_host_tests requires. On V4 the
 * branch does not exist and the behaviour is the documented one below. */
bool display_manager_submit_frame(const dm_frame_t *frame);

/* --------------------------------------------------------------------------
 * Icon registry (call during init, before core_os_start)
 * -------------------------------------------------------------------------- */

bool display_manager_register_icon(uint16_t id,
                                   const hal_gfx_color_t *data,
                                   int16_t w,
                                   int16_t h);

/* --------------------------------------------------------------------------
 * Inline helpers for building frames cleanly
 * -------------------------------------------------------------------------- */

static inline void dm_cmd_nop(dm_cmd_t *c) {
    c->type = DM_CMD_NOP;
}

static inline void dm_cmd_clear(dm_cmd_t *c, hal_gfx_color_t color) {
    c->type = DM_CMD_CLEAR;
    c->arg.clear.color = color;
}

static inline void dm_cmd_fill_rect(dm_cmd_t *c, int16_t x, int16_t y,
                                    int16_t w, int16_t h, hal_gfx_color_t color) {
    c->type = DM_CMD_FILL_RECT;
    c->arg.rect.x = x; c->arg.rect.y = y;
    c->arg.rect.w = w; c->arg.rect.h = h;
    c->arg.rect.color = color;
}

static inline void dm_cmd_draw_rect(dm_cmd_t *c, int16_t x, int16_t y,
                                    int16_t w, int16_t h, hal_gfx_color_t color) {
    c->type = DM_CMD_DRAW_RECT;
    c->arg.rect.x = x; c->arg.rect.y = y;
    c->arg.rect.w = w; c->arg.rect.h = h;
    c->arg.rect.color = color;
}

static inline void dm_cmd_draw_line(dm_cmd_t *c, int16_t x0, int16_t y0,
                                    int16_t x1, int16_t y1, hal_gfx_color_t color) {
    c->type = DM_CMD_DRAW_LINE;
    c->arg.line.x0 = x0; c->arg.line.y0 = y0;
    c->arg.line.x1 = x1; c->arg.line.y1 = y1;
    c->arg.line.color = color;
}

static inline void dm_cmd_draw_circle(dm_cmd_t *c, int16_t cx, int16_t cy,
                                      int16_t r, hal_gfx_color_t color) {
    c->type = DM_CMD_DRAW_CIRCLE;
    c->arg.circle.cx = cx; c->arg.circle.cy = cy;
    c->arg.circle.r  = r;
    c->arg.circle.color = color;
}

static inline void dm_cmd_fill_circle(dm_cmd_t *c, int16_t cx, int16_t cy,
                                      int16_t r, hal_gfx_color_t color) {
    c->type = DM_CMD_FILL_CIRCLE;
    c->arg.circle.cx = cx; c->arg.circle.cy = cy;
    c->arg.circle.r  = r;
    c->arg.circle.color = color;
}

static inline void dm_cmd_draw_round_rect(dm_cmd_t *c, int16_t x, int16_t y,
                                          int16_t w, int16_t h, int16_t r,
                                          hal_gfx_color_t color) {
    c->type = DM_CMD_DRAW_ROUND_RECT;
    c->arg.round_rect.x = x; c->arg.round_rect.y = y;
    c->arg.round_rect.w = w; c->arg.round_rect.h = h;
    c->arg.round_rect.r = r;
    c->arg.round_rect.color = color;
}

static inline void dm_cmd_fill_round_rect(dm_cmd_t *c, int16_t x, int16_t y,
                                          int16_t w, int16_t h, int16_t r,
                                          hal_gfx_color_t color) {
    c->type = DM_CMD_FILL_ROUND_RECT;
    c->arg.round_rect.x = x; c->arg.round_rect.y = y;
    c->arg.round_rect.w = w; c->arg.round_rect.h = h;
    c->arg.round_rect.r = r;
    c->arg.round_rect.color = color;
}

/* Copy a producer's string into one of the DM_MAX_TEXT_LEN text buffers.
 *
 * Stops at the source NUL, then zero-fills the tail. Both halves matter:
 *
 *   - Stopping at the NUL is what keeps the read inside the caller's object. A
 *     producer may hand over a buffer far shorter than DM_MAX_TEXT_LEN -- a
 *     char[17] lamp label, a char[24] date line, a char[17] AP passphrase, or
 *     a string literal -- and a fixed-length loop that reads text[i] for every
 *     i up to DM_MAX_TEXT_LEN - 2 reads past the end of any such object. That
 *     is what the three helpers below did until 2026-12-07; -Warray-bounds
 *     names it once -O2 inlines the loop over a known local:
 *       "forming offset [24, 30] is out of the bounds [0, 24] of object
 *        'greg_date' with type 'char[24]'"   (ui_producer.c)
 *     No symptom was ever visible -- the bytes read landed after the NUL and
 *     nothing downstream reads past the NUL -- but it is an out-of-bounds read
 *     and it aborts under a sanitiser, so it is fixed rather than documented.
 *   - Zero-filling the tail makes the command byte-for-byte deterministic: two
 *     frames that draw the same text are then identical regardless of what the
 *     caller had on its stack past the NUL.
 *   - Truncation itself is still silent in production: 31 characters fit, the
 *     32nd onwards is dropped. In a test-hook build the copy is *checked*
 *     instead (see the guard below), so a producer that hands over an over-long
 *     string fails on the bench rather than shipping a cut-off line. What the
 *     guard cannot see is a producer that truncates the line itself before
 *     calling -- face0_parchment.c's bounded snprintf, ui_producer.c's SSID.
 *
 * text == NULL clears the buffer, which is what the old ternary did. */
static inline void dm_copy_text(char dst[DM_MAX_TEXT_LEN], const char *text) {
    size_t i = 0;

    if (text) {
#ifdef CHRONOLINK_TEST_HOOKS
        /* Test-hook builds only: -DCHRONOLINK_TEST_HOOKS=1, i.e.
           [env:single_mcu_test] (platformio.ini:34) and the two host suites that
           include this header. An over-long string is cut to 31 characters
           below, which can hide a producer bug -- an unexpectedly long mosque
           label, SSID or date line -- behind a picture that still looks
           plausible, so fail loudly where a bench can see it.

           strlen() stops at the caller's NUL, so the check reads no further than
           the copy loop already does. Deliberately NOT text[DM_MAX_TEXT_LEN - 1]:
           the producers really pass char[17] and char[24] objects (see above),
           and probing index 31 is the out-of-bounds read fixed on 2026-12-07.

           CHRONOLINK_TEST_HOOKS rather than NDEBUG, for the reason recorded at
           hal_display_st7796s.c:179: ESP-IDF 6 defines NDEBUG in no build, so an
           NDEBUG gate would ship in every image. With the macro absent, this
           strlen and this assert both preprocess away -- the production image
           carries no length scan at all. */
        assert(strlen(text) < (size_t)DM_MAX_TEXT_LEN &&
               "text exceeds DM_MAX_TEXT_LEN, would be silently truncated");
#endif
        while (i < (size_t)(DM_MAX_TEXT_LEN - 1) && text[i] != '\0') {
            dst[i] = text[i];
            i++;
        }
    }
    while (i < (size_t)DM_MAX_TEXT_LEN) {
        dst[i] = '\0';
        i++;
    }
}

static inline void dm_cmd_draw_text(dm_cmd_t *c, int16_t x, int16_t y,
                                    hal_gfx_color_t color, uint8_t font_id,
                                    const char *text) {
    c->type = DM_CMD_DRAW_TEXT;
    c->arg.text.x = x; c->arg.text.y = y;
    c->arg.text.color = color;
    c->arg.text.font_id = font_id;
    dm_copy_text(c->arg.text.text, text);
}

static inline void dm_cmd_draw_text_scaled(dm_cmd_t *c, int16_t x, int16_t y,
                                           uint8_t font_id, uint16_t target_h,
                                           const char *text) {
    c->type = DM_CMD_DRAW_TEXT_SCALED;
    c->arg.text_scaled.x = x;
    c->arg.text_scaled.y = y;
    c->arg.text_scaled.font_id = font_id;
    c->arg.text_scaled.target_h = target_h;
    dm_copy_text(c->arg.text_scaled.text, text);
}

static inline void dm_cmd_draw_text_tint(dm_cmd_t *c, int16_t x, int16_t y,
                                         uint8_t font_id, uint16_t target_h,
                                         hal_gfx_color_t fg, hal_gfx_color_t bg,
                                         const char *text) {
    c->type = DM_CMD_DRAW_TEXT_TINT;
    c->arg.text_tint.x = x;
    c->arg.text_tint.y = y;
    c->arg.text_tint.font_id = font_id;
    c->arg.text_tint.target_h = target_h;
    c->arg.text_tint.fg = fg;
    c->arg.text_tint.bg = bg;
    dm_copy_text(c->arg.text_tint.text, text);
}

static inline void dm_cmd_blit_icon(dm_cmd_t *c, int16_t x, int16_t y, uint16_t icon_id) {
    c->type = DM_CMD_BLIT_ICON;
    c->arg.icon.x = x; c->arg.icon.y = y;
    c->arg.icon.icon_id = icon_id;
}

static inline void dm_cmd_set_clip(dm_cmd_t *c, int16_t x, int16_t y,
                                   int16_t w, int16_t h) {
    c->type = DM_CMD_SET_CLIP;
    c->arg.clip.x = x; c->arg.clip.y = y;
    c->arg.clip.w = w; c->arg.clip.h = h;
}

static inline void dm_cmd_reset_clip(dm_cmd_t *c) {
    c->type = DM_CMD_RESET_CLIP;
}

static inline void dm_cmd_set_scroll_area(dm_cmd_t *c, uint16_t tfa,
                                          uint16_t vsa, uint16_t bfa) {
    c->type = DM_CMD_SET_SCROLL_AREA;
    c->arg.scroll_area.tfa = tfa;
    c->arg.scroll_area.vsa = vsa;
    c->arg.scroll_area.bfa = bfa;
}

static inline void dm_cmd_set_scroll_start(dm_cmd_t *c, uint16_t vss) {
    c->type = DM_CMD_SET_SCROLL_START;
    c->arg.scroll_start.vss = vss;
}

static inline void dm_cmd_swap(dm_cmd_t *c) {
    c->type = DM_CMD_SWAP;
}

#ifdef __cplusplus
}
#endif