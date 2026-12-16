/*
 * hal_display.h
 *
 * ChronoLink V4 OS — Hardware Abstraction Layer
 * Display Router Public Interface
 *
 * This header defines the backend-agnostic API consumed by application
 * code and upper layers (graphics, UI shell). The implementation in
 * hal_display.c routes calls to the active backend selected at compile
 * time via Kconfig or board configuration.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Return the active panel width in pixels.
 * @return Width > 0 if known, 0 if backend is headless or not initialized.
 */
int HAL_Display_GetWidth(void);

/**
 * @brief Return the active panel height in pixels.
 * @return Height > 0 if known, 0 if backend is headless or not initialized.
 */
int HAL_Display_GetHeight(void);

/* --------------------------------------------------------------------------
 * Capability flags
 *
 * Backends return HAL_OK for capabilities they support, HAL_ERR_DEV for
 * those they do not. The router validates the cap value before dispatch.
 * -------------------------------------------------------------------------- */
typedef enum {
    HAL_CAP_DRAW_PIXEL = 0,
    HAL_CAP_FILL,
    HAL_CAP_CLEAR,
    HAL_CAP_SHOW,
    HAL_CAP_TEXT,          /* Character/text output */
    HAL_CAP_BITMAP,        /* Buffered bitmap/blitting */
    HAL_CAP_BRIGHTNESS,    /* PWM or DAC brightness control */
    HAL_CAP_ORIENTATION,   /* MADCTL / SetMadctl support */
    HAL_CAP_SCROLL,        /* Hardware vertical scroll (VSCRDEF + VSCSAD) */
    HAL_CAP_COUNT          /* Keep last; not a valid capability */
} hal_display_cap_t;

/* --------------------------------------------------------------------------
 * Backend identifiers (for diagnostics and runtime inspection)
 * -------------------------------------------------------------------------- */
typedef enum {
    HAL_DISPLAY_BACKEND_NONE = 0,
    HAL_DISPLAY_BACKEND_MOCK,
    HAL_DISPLAY_BACKEND_ST7796S,
    HAL_DISPLAY_BACKEND_MAX7219,
    HAL_DISPLAY_BACKEND_REMOTE,
    HAL_DISPLAY_BACKEND_CUSTOM,
    HAL_DISPLAY_BACKEND_COUNT
} hal_display_backend_t;

/* --------------------------------------------------------------------------
 * Backend ops table
 *
 * Each backend exports exactly one const instance of this struct. The
 * router stores a pointer to the active one and dispatches all public
 * HAL_Display_* calls through it.
 *
 * Field names intentionally match chronolink_display_driver_t from
 * chronolink_driver_sdk.h so the custom-driver path can reuse this shape.
 *
 * Any function pointer may be NULL. The router returns HAL_ERR_DEV if
 * the active backend doesn't implement a given operation (e.g. MAX7219
 * has no set_madctl). For @c blit_rect a caller that would rather not pay
 * for a doomed call can ask HAL_Display_HasBlitRect() first -- that is
 * exactly what hal_gfx does, once, in HAL_GFX_Init().
 *
 * IMPORTANT: this typedef must appear AFTER hal_display_cap_t above,
 * because it references hal_display_cap_t as a parameter type.
 * -------------------------------------------------------------------------- */
typedef struct display_backend_ops_s {
    const char *name;   /* human-readable, e.g. "st7796s" */

    hal_status_t (*init)(void);
    hal_status_t (*deinit)(void);

    hal_status_t (*draw_pixel)(uint16_t x, uint16_t y, uint32_t color);
    hal_status_t (*fill)(uint32_t color);
    hal_status_t (*fill_rect)(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t color);
    hal_status_t (*blit_row)(uint16_t x, uint16_t y, const uint32_t *pixels24, uint16_t len);
    hal_status_t (*clear)(void);
    hal_status_t (*show)(void);
    hal_status_t (*write_text)(const char *text);

    hal_status_t (*has_capability)(hal_display_cap_t cap);
    hal_status_t (*set_madctl)(uint8_t madctl);
    hal_status_t (*set_scroll_area)(uint16_t tfa, uint16_t vsa, uint16_t bfa);
    hal_status_t (*set_scroll_start)(uint16_t vss);

    int (*get_width)(void);
    int (*get_height)(void);

    /* Bulk rect blit -- APPENDED LAST on purpose. Every ops table in the tree
       uses designated initializers, so a backend that predates this member
       simply leaves it NULL and the router answers HAL_ERR_DEV; no other
       member moves, and a table written positionally would still compile.
       A NULL member is a SUPPORTED configuration, not a broken one: it means
       "no rect path", which HAL_Display_HasBlitRect() reports and hal_gfx
       acts on before drawing.
       Source is a DENSE w x h block of native RGB565 (little-endian in
       memory, the layout hal_gfx_color_t already has). The backend owns wire
       order -- the ST7796S backend writes high byte first -- so no caller has
       to pre-swap or expand to 24-bit RGB. */
    hal_status_t (*blit_rect)(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                              const uint16_t *pixels16_native);
} display_backend_ops_t;

/* --------------------------------------------------------------------------
 * Public HAL Display API (backend-agnostic)
 *
 * All functions return HAL_OK on success, or an appropriate hal_status_t
 * error code. The router validates state and dispatches to the active
 * backend; backends must not be called directly from application code.
 * -------------------------------------------------------------------------- */

/**
 * @brief Initialize the display subsystem.
 *
 * Selects the backend based on Kconfig/board configuration, initializes
 * the underlying driver, and creates the display mutex.
 */
hal_status_t HAL_Display_Init(void);

/**
 * @brief Deinitialize the display subsystem.
 *
 * Turns off the panel, releases driver resources, and resets state.
 * The mutex is retained so re-init is safe.
 */
hal_status_t HAL_Display_Deinit(void);

/**
 * @brief Draw a single pixel.
 * @param x X coordinate (0..width-1)
 * @param y Y coordinate (0..height-1)
 * @param color 24-bit RGB color (0xRRGGBB)
 */
hal_status_t HAL_Display_DrawPixel(uint16_t x, uint16_t y, uint32_t color);

/**
 * @brief Fill the entire screen with a color.
 * @param color 24-bit RGB color (0xRRGGBB)
 */
hal_status_t HAL_Display_Fill(uint32_t color);

/**
 * @brief Clear the screen to black.
 */
hal_status_t HAL_Display_Clear(void);

/**
 * @brief Flush / show any pending frame buffer changes.
 *
 * For direct-write panels (like ST7796S) this is a no-op.
 * For buffered displays this commits the back-buffer.
 */
hal_status_t HAL_Display_Show(void);

hal_status_t HAL_Display_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t color);
hal_status_t HAL_Display_BlitRow(uint16_t x, uint16_t y, const uint32_t *pixels24, uint16_t len);

/**
 * @brief Blit a dense w x h block of native RGB565 pixels.
 *
 * Source layout: native 16-bit RGB565, little-endian in memory -- the same
 * layout hal_gfx_color_t uses. Wire order is the backend's business (ST7796S
 * writes high byte first, matching its RAMWR expectation), so callers never
 * pre-swap, never expand to 24-bit RGB, and never repeat a conversion per row.
 *
 * One call sets ONE address window for the whole rectangle and streams it.
 * That is the reason this op exists: an h-row blit through HAL_Display_BlitRow
 * costs h address windows (CASET + RASET each) and two colour conversions per
 * pixel (RGB565 -> RGB888 -> RGB565); this costs one window and one byte
 * split per pixel.
 *
 * A rectangle that runs past the panel is clipped to it; a clipped rectangle
 * still reads its source with `w` as the row stride, so no pixel is sheared.
 *
 * Backends that cannot draw a rect never accept pixels they will not draw:
 * MAX7219 and remote export a stub that returns HAL_ERR_DEV, and a custom SDK
 * driver (whose frozen struct has no rect member) leaves ops->blit_rect NULL and
 * the router answers HAL_ERR_DEV. Both are capability answers, not bus faults --
 * which is why HAL_Display_HasBlitRect() exists and why hal_gfx asks it once at
 * init instead of discovering the absence with one failed call per bitmap.
 */
hal_status_t HAL_Display_BlitRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                  const uint16_t *pixels16_native);

/**
 * @brief Report whether the ACTIVE backend implements the dense rect blit.
 *
 * Cold path: a metadata query with no bus traffic, no lock, and no side
 * effects. Returns true only when the selected ops table has a non-NULL
 * blit_rect, so a caller can pick the row path up front instead of calling
 * HAL_Display_BlitRect() and counting the HAL_ERR_DEV as a fault. A bitmap
 * failure is a capability question, not a bus fault, and must not feed a
 * recovery policy's consecutive-failure counter.
 *
 * Deliberately NOT HAL_CAP_BITMAP: that flag predates this op and means "this
 * backend has some bitmap/row path", which every colour backend answers HAL_OK
 * to -- it cannot distinguish a backend with a rect op from one without.
 *
 * @return true if the current backend has blit_rect, false otherwise (including
 *         when the router is not initialized).
 */
bool HAL_Display_HasBlitRect(void);

/**
 * @brief Write text to the display.
 *
 * NOTE: The ST7796S backend returns HAL_ERR_DEV for HAL_CAP_TEXT;
 * a graphics/font layer should be used for real text rendering.
 */
hal_status_t HAL_Display_WriteText(const char *text);

/**
 * @brief Query whether the active backend supports a capability.
 * @param cap Capability to query
 * @return HAL_OK if supported, HAL_ERR_DEV if not, HAL_ERR_INIT if not initialized
 */
hal_status_t HAL_Display_HasCapability(hal_display_cap_t cap);

/**
 * @brief Low-level MADCTL register write (orientation control).
 *
 * Supported by backends that expose raw register access (e.g. ST7796S).
 * Returns HAL_ERR_DEV if the active backend does not implement it.
 *
 * @param madctl Raw MADCTL byte (see panel datasheet)
 */
hal_status_t HAL_Display_SetMadctl(uint8_t madctl);

/**
 * @brief Return the currently active backend identifier.
 *
 * Useful for diagnostics and feature-gating in upper layers.
 */
hal_display_backend_t HAL_Display_GetBackend(void);

/**
 * @brief Define the vertical scrolling area.
 *
 * Configures the panel's three vertical regions: Top Fixed Area (TFA),
 * Vertical Scroll Area (VSA), and Bottom Fixed Area (BFA). The sum of
 * TFA + VSA + BFA must equal the panel height (e.g. 480 for ST7796S).
 *
 * Supported by backends that implement HAL_CAP_SCROLL (e.g. ST7796S).
 *
 * @param tfa Lines in the top fixed area
 * @param vsa Lines in the vertical scroll area
 * @param bfa Lines in the bottom fixed area
 */
hal_status_t HAL_Display_SetScrollArea(uint16_t tfa, uint16_t vsa, uint16_t bfa);

/**
 * @brief Set the vertical scroll start address (VSS).
 *
 * Sets the first line of the vertical scroll area to display at the top of
 * the scroll window. Wraps within the scroll area defined by
 * HAL_Display_SetScrollArea.
 *
 * @param vss Vertical scroll start address (line number within VSA)
 */
hal_status_t HAL_Display_SetScrollStart(uint16_t vss);

/* --------------------------------------------------------------------------
 * Test-hook quiesce (CHRONOLINK_TEST_HOOKS builds only)
 *
 * Panel diagnostics (POST /debug/panel) drive the panel from the HTTP task,
 * which is NOT the drawing task: the display pump in core1_task would repaint
 * the probe's pixels away within 250 ms, and the driver's scratch-ownership
 * assert in test builds would fire on the second drawing task. So a diagnostic
 * first pauses the pump and waits for the pump to acknowledge:
 *
 *   - display_manager's pump returns without drawing while paused, and drops
 *     queued frames instead of letting the queue fill;
 *   - at each of its stop points -- the top of dm_pump(), and the boundary
 *     between two commands of a frame -- the pump calls
 *     HAL_Display_TestHookAckPause();
 *   - on the transition paused -> running the pump bumps its panel generation,
 *     so the producer repaints the panel from scratch (the same mechanism as
 *     the panel-recovery path).
 *
 * The ack, not a delay, is what makes the pause a proof. The flag is sampled
 * only at those stop points, so Paused() == true on its own says nothing about
 * a command already on the bus (a full-panel fill is ~125 ms of synchronous SPI
 * at 20 MHz). PauseAcked() == true means the pump observed the request at a
 * stop point, which is outside dm_execute_cmd: no scratch claim and no bus
 * transfer can follow until the pause is released. A caller polls for it with a
 * bound and refuses to probe if the bound expires -- a probe that ran
 * unquiesced could interleave with a frame in flight and produce evidence that
 * looks valid.
 *
 * Ordering inside TestHookPause(): the ack is cleared BEFORE the new request is
 * published, so a pump that acks between the two stores cannot have its ack
 * wiped. TestHookPause(false) clears it too, so no stale ack leaks into the
 * next session.
 *
 * The flag lives in the router, not in a backend: the pump must be able to ask
 * about it without naming a driver. Undefined macro -> no symbols at all, so
 * nothing of this exists in the production image.
 * -------------------------------------------------------------------------- */
#ifdef CHRONOLINK_TEST_HOOKS
void HAL_Display_TestHookPause(bool pause);
bool HAL_Display_TestHookPaused(void);
/* Called by the pump from a stop point: "I am parked, nothing is in flight". */
void HAL_Display_TestHookAckPause(void);
/* Paused() AND the pump acknowledged. The only state a probe may run in. */
bool HAL_Display_TestHookPauseAcked(void);
#endif

#ifdef __cplusplus
}
#endif