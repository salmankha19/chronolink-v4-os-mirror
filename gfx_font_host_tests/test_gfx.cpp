/*
 * test_gfx.cpp
 *
 * Host-side checks for the display hot paths, all without hardware, without
 * ESP-IDF and without a panel:
 *
 *   1. ST7796S fill scratch  -- a fill used to repaint all 4096 words of the
 *      shared DMA scratch (8 KB) even when 3 pixels (6 bytes) went out, and
 *      BlitRow reused the same buffer without telling anyone. The fixes are the
 *      min(total, chunk) write bound and the colour cache; the bound is observed
 *      as a STORE count in the poisoned scratch (the byte capture cannot see
 *      it), the cache through the bytes that reach the "bus", the
 *      free-and-replace path through a forced allocation failure, and the
 *      Deinit+Init sequence -- where the two remaining cache invalidations are
 *      individually redundant but jointly load-bearing -- through a full-panel
 *      fill that a cache surviving the free would skip.
 *   2. Mono glyph geometry  -- a MONO_1BPP font whose glyph_w is not a multiple
 *      of 8 is now rejected at registration, and bytes_per_glyph is 32-bit so a
 *      32x64 glyph (256 bytes) no longer wraps to 0.
 *   3. Tinted text          -- the per-pixel fg/bg blend became a 256-entry
 *      table built once per call; the reference implementation from before the
 *      change is kept in this file and every result is compared against it bit
 *      for bit, at dst_w == g->w, at a scaled size where the hoisted column map
 *      is what picks the source column, and across two calls with different
 *      (fg, bg) pairs.
 *   4. Kconfig wiring       -- the same driver compiled a second time with a
 *      non-default DMA chunk, so a value that never reached the driver cannot
 *      pass.
 *   5. Rect blit             -- a whole-bitmap blit used to be one BlitRow per
 *      row, i.e. h address windows and two colour conversions per pixel. The
 *      new display_backend_ops_t.blit_rect takes native RGB565 and sends one
 *      address window per rectangle, converting once (hi byte first, the order
 *      BlitRow already produced). Checked as claims, not vibes: CASET / RASET /
 *      RAMWR are counted separately and must each be 1 per rect (including a
 *      rect that needs two chunks), the payload is compared byte for byte
 *      against src[i] >> 8 / src[i] & 0xFF, a panel-edge clamp must keep the
 *      source stride w so rows cannot shear, and the fill cache must be
 *      invalidated. The hal_gfx side is checked against the framebuffer double:
 *      one rect call and zero BlitRow calls when the rows are dense, the row
 *      fallback when they are not (horizontal clip, src_x != 0), vertical clip
 *      still on the fast path, and one failed blit = one failure in the run.
 *
 * The Makefile compiles the REAL hal_display_st7796s.c, hal_gfx.c and
 * font_engine.c (as C) and links them against the doubles below. Nothing here
 * re-implements the code under test: the reference tint blend is the only copy
 * of anything, and it exists precisely to prove the table is equivalent.
 *
 * Three doubles, at three seams:
 *   - the display router (HAL_Display_*) is replaced by a RAM framebuffer, so
 *     hal_gfx's own clipping can be checked pixel by pixel -- the real router
 *     would have to be linked with a backend and a mutex to say the same thing;
 *   - SPI / GPIO are replaced by a capture, so the ST7796S driver runs its real
 *     init sequence and its real fill loop and this file only counts what it
 *     transmitted;
 *   - the heap is a registry (plus poison on allocation and a one-shot
 *     failure), because the fix under test is a STORE COUNT, not a byte count:
 *     a 3-pixel fill sends 6 bytes whether it stored 3 scratch words or all
 *     4096. The capture says what reached the panel; the registry says what the
 *     fill loop actually touched.
 *
 * Output: ok / FAIL lines and the summary go to stdout; the code under test
 * logs to stderr (stubs/esp_log.h), so the result stays readable.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

#include "hal.h"
#include "hal_display.h"
#include "hal_display_st7796s.h"
#include "hal_gfx.h"
/* For DM_RECOVERY_FAIL_THRESHOLD only: the counters below are checked against
   the same macro display_manager's recovery policy uses. Including this header
   here doubles as a check that it needs no ESP-IDF and no FreeRTOS header --
   it pulls in hal_gfx.h and the C library and nothing else. */
#include "display_manager.h"
#include "board_pins.h"
#include "font_engine.h"
#include "chunk4k_probe.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"

/* ---- harness ----------------------------------------------------------- */

static int g_checks = 0;
static int fails    = 0;

static void expect(bool ok, const char *what)
{
    g_checks++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static void section(const char *title)
{
    printf("\n-- %s --\n", title);
}


/* --------------------------------------------------------------------------
 * Double 1: the display router -> a RAM framebuffer
 *
 * hal_gfx calls seven router entry points (GetWidth, GetHeight, DrawPixel,
 * FillRect, BlitRow, BlitRect, and HasBlitRect -- the last only from
 * HAL_GFX_Init). They store RGB565 here -- the three legacy
 * drawing calls convert 24-bit the way the ST7796S backend does, BlitRect takes
 * native RGB565 -- so a pixel read back is the pixel that would have gone to
 * the panel. HasBlitRect draws nothing: it reports whether this double claims
 * the rect op at all, which is how the row-path fallback is exercised.
 * -------------------------------------------------------------------------- */

#define FB_W 480
#define FB_H 320

static hal_gfx_color_t g_fb[FB_W * FB_H];

static long g_router_out_of_bounds = 0;   /* must stay 0: hal_gfx clips first */
static long g_router_pixels        = 0;
static long g_router_fills         = 0;
static long g_router_blits         = 0;   /* BlitRow calls: one per row chunk  */
static long g_router_rects         = 0;   /* BlitRect calls: one per bitmap    */
static long g_router_rect_pixels   = 0;   /* pixels accepted by BlitRect       */

/* Failure injection, off unless a check arms it: while it is set, every drawing
   call below returns g_router_fail_st without touching the framebuffer. That is
   how the hal_gfx failure counters are exercised -- the panel double is a real
   router from hal_gfx's point of view, so an error here is the only way to make
   HAL_Display_* report one. */
static bool         g_router_fail    = false;
static hal_status_t g_router_fail_st = HAL_ERR_DEV;

/* Emulates an ops table whose blit_rect member is NULL (a legacy custom SDK
   driver). The reference router answers HAL_ERR_DEV for such a member, so the
   double does too, and HAL_Display_HasBlitRect() reports the absence. hal_gfx
   resolves that ONCE in HAL_GFX_Init(), so a check that flips this must call
   HAL_GFX_Init() again -- which is exactly what display_manager does after a
   panel re-init. */
static bool g_router_has_blit_rect = true;

static uint16_t rgb24_to_565(uint32_t c24)
{
    uint8_t r = (uint8_t)((c24 >> 16) & 0xFF);
    uint8_t g = (uint8_t)((c24 >> 8) & 0xFF);
    uint8_t b = (uint8_t)(c24 & 0xFF);
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void fb_clear(hal_gfx_color_t colour)
{
    for (int i = 0; i < FB_W * FB_H; ++i) g_fb[i] = colour;
}

/* FNV-1a over a framebuffer, printed so a regression shows up as a diffable
   number in the CI log. */
static uint32_t fb_hash_of(const hal_gfx_color_t *buf)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < FB_W * FB_H; ++i) {
        uint8_t lo = (uint8_t)(buf[i] & 0xFF);
        uint8_t hi = (uint8_t)(buf[i] >> 8);
        h = (h ^ lo) * 16777619u;
        h = (h ^ hi) * 16777619u;
    }
    return h;
}

static long fb_count_not(hal_gfx_color_t background)
{
    long n = 0;
    for (int i = 0; i < FB_W * FB_H; ++i) if (g_fb[i] != background) n++;
    return n;
}

extern "C" {

hal_status_t HAL_Display_Init(void)                { return HAL_OK; }
hal_status_t HAL_Display_Deinit(void)              { return HAL_OK; }
hal_status_t HAL_Display_Clear(void)               { fb_clear(0); return HAL_OK; }
hal_status_t HAL_Display_Show(void)                { return HAL_OK; }
hal_status_t HAL_Display_WriteText(const char *t)  { (void)t; return HAL_OK; }
hal_status_t HAL_Display_HasCapability(hal_display_cap_t c) { (void)c; return HAL_OK; }
hal_status_t HAL_Display_SetMadctl(uint8_t m)      { (void)m; return HAL_OK; }
hal_status_t HAL_Display_SetScrollStart(uint16_t v){ (void)v; return HAL_OK; }
hal_display_backend_t HAL_Display_GetBackend(void) { return HAL_DISPLAY_BACKEND_CUSTOM; }

hal_status_t HAL_Display_SetScrollArea(uint16_t tfa, uint16_t vsa, uint16_t bfa)
{
    (void)tfa; (void)vsa; (void)bfa;
    return HAL_OK;
}

int HAL_Display_GetWidth(void)  { return FB_W; }
int HAL_Display_GetHeight(void) { return FB_H; }

hal_status_t HAL_Display_DrawPixel(uint16_t x, uint16_t y, uint32_t color)
{
    if (g_router_fail) return g_router_fail_st;
    if (x >= FB_W || y >= FB_H) { g_router_out_of_bounds++; return HAL_ERR_DEV; }
    g_fb[(size_t)y * FB_W + x] = rgb24_to_565(color);
    g_router_pixels++;
    return HAL_OK;
}

hal_status_t HAL_Display_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                  uint32_t color)
{
    if (g_router_fail) return g_router_fail_st;
    uint16_t c = rgb24_to_565(color);
    g_router_fills++;
    for (uint16_t row = 0; row < h; ++row) {
        for (uint16_t col = 0; col < w; ++col) {
            uint32_t px = (uint32_t)x + col;
            uint32_t py = (uint32_t)y + row;
            if (px >= FB_W || py >= FB_H) { g_router_out_of_bounds++; continue; }
            g_fb[(size_t)py * FB_W + px] = c;
        }
    }
    return HAL_OK;
}

hal_status_t HAL_Display_BlitRow(uint16_t x, uint16_t y, const uint32_t *pixels24,
                                 uint16_t len)
{
    if (g_router_fail) return g_router_fail_st;
    if (y >= FB_H) { g_router_out_of_bounds++; return HAL_ERR_DEV; }
    g_router_blits++;
    for (uint16_t i = 0; i < len; ++i) {
        uint32_t px = (uint32_t)x + i;
        if (px >= FB_W) { g_router_out_of_bounds++; continue; }
        g_fb[(size_t)y * FB_W + px] = rgb24_to_565(pixels24[i]);
    }
    return HAL_OK;
}

/* The rect op: the source is native RGB565 and already clipped by hal_gfx, so
   there is no conversion here and any out-of-range coordinate is a hal_gfx
   bug, exactly as for the calls above. */
hal_status_t HAL_Display_BlitRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                  const uint16_t *pixels16)
{
    /* ops->blit_rect == NULL. The router refuses before touching the panel and
       without locking; see HAL_Display_BlitRect in hal_display.c. */
    if (!g_router_has_blit_rect) return HAL_ERR_DEV;
    if (g_router_fail) return g_router_fail_st;
    if (!pixels16 || w == 0 || h == 0) return HAL_ERR_DEV;
    g_router_rects++;
    for (uint16_t row = 0; row < h; ++row) {
        for (uint16_t col = 0; col < w; ++col) {
            uint32_t px = (uint32_t)x + col;
            uint32_t py = (uint32_t)y + row;
            if (px >= FB_W || py >= FB_H) { g_router_out_of_bounds++; continue; }
            g_fb[(size_t)py * FB_W + px] = pixels16[(size_t)row * w + col];
            g_router_rect_pixels++;
        }
    }
    return HAL_OK;
}

/* Same shape as the router's answer: the ops table's own member, nothing else.
   hal_gfx asks this once per HAL_GFX_Init() and never on a drawing path. */
bool HAL_Display_HasBlitRect(void) { return g_router_has_blit_rect; }

/* The ST7796S driver asks the shared bus for its maximum transfer size when
   spi_bus_initialize() reports ESP_ERR_INVALID_STATE. The capture below answers
   ESP_OK instead, so this is only needed to satisfy the linker; it reports the
   driver's own chunk size, so the branch it guards would pass anyway. */
int HAL_SPI_GetMaxTransferSize(void) { return 8 * 1024; }

} /* extern "C" */

/* --------------------------------------------------------------------------
 * Double 2: SPI / GPIO / heap -> a capture of what reached the bus
 *
 * The ST7796S driver's fill loop is the thing under test, so it has to run for
 * real: this lets it run its true init sequence and its true chunking, and only
 * counts and keeps the bytes it hands to spi_device_polling_transmit().
 *
 * A byte counts as pixel payload only once DC is high AND a RAMWR (0x2C) has
 * been sent, because that is the only phase where the panel interprets the bus
 * as pixel data. Anything the driver sends to set up the address window is
 * excluded, so "pixel_bytes" is exactly what a logic analyser would score.
 * -------------------------------------------------------------------------- */

#define CAP_MAX (24 * 1024)   /* first N payload bytes of the current fill */

struct spi_capture {
    long    commands;        /* 8-bit transfers with DC low                  */
    long    data_transfers;  /* transfers with DC high                       */
    long    pixel_bytes;     /* payload bytes sent while RAMWR was open      */
    long    max_data_bytes;  /* largest single DC-high transfer              */
    long    caset;           /* 0x2A writes: one per address window          */
    long    raset;           /* 0x2B writes                                  */
    long    ramwr;           /* 0x2C writes: one per pixel-write phase       */
    size_t  stored;          /* bytes copied into buf (CAP_MAX max)          */
    bool    window_open;     /* last command was RAMWR (0x2C)                */
    uint8_t buf[CAP_MAX];
};

static spi_capture g_spi;
static int        g_dc_level       = -1;   /* -1: not driven yet            */
static long       g_gpio_sets      = 0;
static int        g_bl_last_level  = -1;

static void capture_reset(void)
{
    memset(&g_spi, 0, sizeof(g_spi));
}

extern "C" {

esp_err_t gpio_config(const gpio_config_t *cfg)
{
    (void)cfg;
    return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t pin, uint32_t level)
{
    g_gpio_sets++;
    if ((int)pin == (int)BOARD_LCD_DC) g_dc_level = (int)level;
    if ((int)pin == (int)BOARD_LCD_BL) g_bl_last_level = (int)level;
    return ESP_OK;
}

/* The driver tolerates finding the bus already up (normal boot: HAL_SPI_Init
   got there first). Reporting ESP_OK takes that branch, which is the one the
   firmware actually runs and the one where the fill path must still work. */
esp_err_t spi_bus_initialize(spi_host_device_t host_id,
                             const spi_bus_config_t *bus_config, int dma_chan)
{
    (void)host_id; (void)bus_config; (void)dma_chan;
    return ESP_OK;
}

esp_err_t spi_bus_add_device(spi_host_device_t host_id,
                             const spi_device_interface_config_t *dev_config,
                             spi_device_handle_t *handle)
{
    (void)host_id;
    if (!dev_config || !handle) return ESP_ERR_INVALID_ARG;
    if (dev_config->spics_io_num != BOARD_LCD_CS) return ESP_ERR_INVALID_ARG;
    if (dev_config->clock_speed_hz <= 0) return ESP_ERR_INVALID_ARG;
    static int device_marker;
    *handle = (spi_device_handle_t)&device_marker;
    return ESP_OK;
}

esp_err_t spi_bus_remove_device(spi_device_handle_t handle)
{
    (void)handle;
    return ESP_OK;
}

esp_err_t spi_device_polling_transmit(spi_device_handle_t handle,
                                      spi_transaction_t *t)
{
    (void)handle;
    if (!t) return ESP_ERR_INVALID_ARG;

    size_t bytes = t->length / 8u;

    if (g_dc_level == 0) {
        /* Command phase. Only RAMWR opens the pixel window; every other
           command (CASET/RASET included) closes it again. CASET, RASET and
           RAMWR are counted separately: "one address window per rectangle"
           is a statement about these three numbers, and nothing else in the
           capture can express it. */
        g_spi.commands++;
        if (t->flags & SPI_TRANS_USE_TXDATA) {
            const uint8_t cmd = t->tx_data[0];
            if (cmd == 0x2A)      g_spi.caset++;
            else if (cmd == 0x2B) g_spi.raset++;
            else if (cmd == 0x2C) g_spi.ramwr++;
            g_spi.window_open = (cmd == 0x2C);
        } else {
            g_spi.window_open = false;
        }
        return ESP_OK;
    }

    /* Data phase. */
    g_spi.data_transfers++;
    if ((long)bytes > g_spi.max_data_bytes) g_spi.max_data_bytes = (long)bytes;

    if (g_spi.window_open && bytes > 0) {
        const uint8_t *src = (t->flags & SPI_TRANS_USE_TXDATA)
                                 ? t->tx_data
                                 : (const uint8_t *)t->tx_buffer;
        g_spi.pixel_bytes += (long)bytes;
        for (size_t i = 0; i < bytes && g_spi.stored < CAP_MAX; ++i) {
            g_spi.buf[g_spi.stored++] = src[i];
        }
    }
    return ESP_OK;
}

void vTaskDelay(TickType_t ticks) { (void)ticks; }
void taskYIELD(void)              {}

} /* extern "C" */


/* --------------------------------------------------------------------------
 * Double 3: the heap -> a registry, poison on allocation, one-shot failure
 *
 * The fill scratch IS the driver's heap_caps_malloc() block, and the property
 * under test is a number of STORES into it. Three properties of a real heap
 * make that observable, and none of them survives a transparent malloc:
 *
 *   - a registry of live blocks, so the scratch can be found and measured;
 *   - poison on allocation, so a word the driver never wrote reads back as
 *     0xA5A5 instead of whatever free() left there, which is what turns
 *     "the store loop skipped this entry" into a deterministic FAIL;
 *   - a one-shot allocation failure, so ensure_fill_dma_buf()'s
 *     free-and-replace path can be reached at all: a fill always requests the
 *     whole chunk, so the scratch can only be replaced after an allocation
 *     that failed, never by asking for more than it already holds.
 *
 * Poisoning the scratch from this side is a write behind the driver's back, so
 * the fill cache has to be dropped first -- see scratch_invalidate_and_poison().
 * Doing it the other way round would manufacture the very stale-cache bug the
 * store-count checks are looking for.
 * -------------------------------------------------------------------------- */

#define HEAP_MAX_BLOCKS  32
#define HEAP_POISON_BYTE 0xA5u
#define POISON_WORD      0xA5A5u   /* a colour no fill below uses */

static void   *g_heap_block[HEAP_MAX_BLOCKS];
static size_t  g_heap_block_size[HEAP_MAX_BLOCKS];
static bool    g_heap_block_live[HEAP_MAX_BLOCKS];
static long    g_heap_allocs    = 0;
static long    g_heap_frees     = 0;
static bool    g_heap_oom_armed = false;

extern "C" {

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;

    if (g_heap_oom_armed) {
        g_heap_oom_armed = false;
        return NULL;
    }
    if (size == 0) size = 1;

    void *p = malloc(size);
    if (!p) return NULL;

    /* Uninitialised, exactly like a real heap block. */
    memset(p, HEAP_POISON_BYTE, size);

    for (int i = 0; i < HEAP_MAX_BLOCKS; ++i) {
        if (!g_heap_block_live[i]) {
            g_heap_block_live[i] = true;
            g_heap_block[i]      = p;
            g_heap_block_size[i] = size;
            g_heap_allocs++;
            return p;
        }
    }

    /* Registry full: refuse like an out-of-memory heap instead of handing out
       a block the test cannot see. */
    free(p);
    return NULL;
}

void heap_caps_free(void *ptr)
{
    if (!ptr) return;
    for (int i = 0; i < HEAP_MAX_BLOCKS; ++i) {
        if (g_heap_block_live[i] && g_heap_block[i] == ptr) {
            g_heap_block_live[i] = false;
            g_heap_frees++;
            break;
        }
    }
    free(ptr);
}

bool esp_ptr_dma_capable(const void *p) { return p != NULL; }

} /* extern "C" */

static void heap_fail_next_allocation(void) { g_heap_oom_armed = true; }
static bool heap_failure_pending(void)      { return g_heap_oom_armed; }

static long heap_live_blocks(void)
{
    long n = 0;
    for (int i = 0; i < HEAP_MAX_BLOCKS; ++i) if (g_heap_block_live[i]) n++;
    return n;
}

/* The driver's DMA scratch is its only long-lived block, and every helper
   below assumes it is also the largest one -- true throughout this file: the
   driver's other allocation (the temp copy in st7796s_send_data_raw()) is only
   taken when a buffer is not DMA capable and is freed before it returns. */
static uint8_t *heap_largest_block(size_t *size_out)
{
    uint8_t *best      = NULL;
    size_t   best_size = 0;
    for (int i = 0; i < HEAP_MAX_BLOCKS; ++i) {
        if (g_heap_block_live[i] && g_heap_block_size[i] > best_size) {
            best_size = g_heap_block_size[i];
            best      = (uint8_t *)g_heap_block[i];
        }
    }
    if (size_out) *size_out = best_size;
    return best;
}

/* Write `word` over every entry of the scratch. The fill cache must already be
   invalid, or the cache would be lying about a buffer this call rewrote. */
static bool scratch_poison(uint16_t word)
{
    size_t n = 0;
    uint8_t *p = heap_largest_block(&n);
    if (!p) return false;
    for (size_t i = 0; i + 1 < n; i += 2) {
        p[i]     = (uint8_t)(word >> 8);
        p[i + 1] = (uint8_t)(word & 0xFF);
    }
    return true;
}

/* How many entries from index 0 of the scratch hold `word`: the number of
   stores the fill loop performed, capped at the scratch size. */
static size_t scratch_word_run(uint16_t word)
{
    size_t n = 0;
    const uint8_t *p = heap_largest_block(&n);
    if (!p) return 0;
    size_t i = 0;
    for (; i + 1 < n; i += 2) {
        uint16_t w = (uint16_t)(((uint16_t)p[i] << 8) | (uint16_t)p[i + 1]);
        if (w != word) break;
    }
    return i / 2;
}

/* Drop the fill cache, THEN poison: one-pixel BlitRow is the cheapest way to
   make the driver forget what the buffer holds, and it cannot grow it. */
static bool scratch_invalidate_and_poison(void)
{
    static const uint32_t black1[1] = { 0x000000 };
    (void)HAL_Display_ST7796S_BlitRow(0, 0, black1, 1);
    return scratch_poison((uint16_t)POISON_WORD);
}


/* --------------------------------------------------------------------------
 * Phase 1: the ST7796S fill path
 *
 * Every check below reads g_spi.pixel_bytes, which only counts bytes sent while
 * the RAMWR window was open. The address-window setup (CASET, RASET), the
 * 1-byte parameter writes and the RDDID read are therefore excluded: if they
 * leaked into the count, the 3-pixel case would show dozens of bytes instead of
 * 6.
 * -------------------------------------------------------------------------- */

#define PANEL_PIXELS_TEST (ST7796S_WIDTH * ST7796S_HEIGHT)
#define PANEL_BYTES_TEST  (PANEL_PIXELS_TEST * 2)

static bool bytes_all(const uint8_t *buf, size_t n, uint8_t hi, uint8_t lo)
{
    if (n < 2 || (n % 2) != 0) return false;   /* half a pixel is never "all" */
    for (size_t i = 0; i + 1 < n; i += 2) {
        if (buf[i] != hi || buf[i + 1] != lo) return false;
    }
    return true;
}

/* "The capture holds at least n payload bytes and all n of them are hi/lo."
 *
 * The count is written ONCE, on purpose. Spelled as two literals -- `stored >=
 * n && bytes_all(buf, n, hi, lo)` -- the guard and the compared length are two
 * copies of one number, and an edit that raises the guard or lowers the
 * comparison compares FEWER bytes than the check's name claims while still
 * passing: the silent direction of the same sizing bug that, in the loud
 * direction, made the rect payload check unable to pass at all (the RECT_WANT
 * note below). Both directions are pinned by construction here. */
static bool payload_is(size_t n, uint8_t hi, uint8_t lo)
{
    return g_spi.stored >= n && bytes_all(g_spi.buf, n, hi, lo);
}

static void test_st7796s_fill(void)
{
    section("ST7796S fill scratch (Fix 1)");

    capture_reset();
    hal_status_t hs = HAL_Display_ST7796S_Init();
    expect(hs == HAL_OK, "HAL_Display_ST7796S_Init() succeeds against the capture");

    /* The init sequence ends with a full-panel clear; that is the driver's own
       first fill and the baseline for everything after it. */
    expect(g_spi.pixel_bytes == PANEL_BYTES_TEST,
           "init clear sends exactly W*H*2 payload bytes");
    expect(g_spi.max_data_bytes == 8 * 1024,
           "init clear is chunked to 8 KB, not handed over as one buffer");

    /* --- what a small fill puts on the wire ------------------------------ */
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(10, 20, 3, 1, 0xFFFFFF);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 6,
           "3-pixel FillRect sends 6 payload bytes (was 8192 of scratch work "
           "for every fill)");
    expect(payload_is(6, 0xFF, 0xFF),
           "3-pixel white FillRect sends white");

    /* --- a repeat of the same colour still transmits everything ---------- */
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(11, 21, 3, 1, 0xFFFFFF);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 6,
           "repeat 3-pixel FillRect still sends 6 bytes (cache hit)");
    expect(payload_is(6, 0xFF, 0xFF),
           "repeat 3-pixel FillRect still sends white");

    /* --- the cache stores a COUNT, so a longer run must extend it --------
       A cache that only remembered "the buffer holds white" would skip the
       refill here and put whatever was left in entries 3..99 on the wire. */
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(0, 0, 100, 1, 0xFFFFFF);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 200,
           "100-pixel FillRect sends 200 payload bytes");
    expect(payload_is(200, 0xFF, 0xFF),
           "the 100-pixel run is white to the last byte (the cached prefix is "
           "extended, not trusted)");

    /* --- a colour with two distinct bytes, so a byte swap cannot hide ---- */
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(0, 0, 4, 1, 0xF80000);   /* red */
    expect(hs == HAL_OK && g_spi.pixel_bytes == 8 &&
               payload_is(8, 0xF8, 0x00),
           "red 4-pixel FillRect sends F8 00 F8 00 F8 00 F8 00 (big-endian RGB565)");

    /* --- BlitRow rewrites the shared scratch, so the cache must drop -----
       Same colour as the run before, same length: without the invalidation the
       driver would skip the refill and transmit the blit's green. */
    static const uint32_t green8[8] = {
        0x00FF00, 0x00FF00, 0x00FF00, 0x00FF00,
        0x00FF00, 0x00FF00, 0x00FF00, 0x00FF00
    };
    hal_status_t bs = HAL_Display_ST7796S_BlitRow(0, 0, green8, 8);
    expect(bs == HAL_OK, "BlitRow of 8 green pixels succeeds");
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(0, 0, 8, 1, 0xF80000);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 16 &&
               payload_is(16, 0xF8, 0x00),
           "a fill after BlitRow transmits its own colour, not the blit's "
           "(BlitRow invalidates the fill cache)");

    /* --- whole-panel fill: the byte count must not depend on the cache --- */
    capture_reset();
    hs = HAL_Display_ST7796S_Fill(0x00FF00);                   /* green */
    expect(hs == HAL_OK && g_spi.pixel_bytes == PANEL_BYTES_TEST,
           "full-panel Fill sends W*H*2 payload bytes");
    expect(g_spi.max_data_bytes == 8 * 1024,
           "full-panel Fill still hands the bus 8 KB chunks");
    /* A spot check of the first two pixels, not the whole 614 400-byte payload:
       the length is what the check above asserts, this one says the colour is
       right at the start of the stream (a stale cached prefix shows here). */
    expect(payload_is(4, 0x07, 0xE0),
           "full-panel green Fill sends 07 E0");

    capture_reset();
    hs = HAL_Display_ST7796S_Fill(0x00FF00);
    expect(hs == HAL_OK && g_spi.pixel_bytes == PANEL_BYTES_TEST,
           "repeating the same full-panel Fill changes nothing on the wire");

    /* --- FillRect clamps to the panel, so the count follows the clamp ---- */
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(300, 470, 100, 100, 0x0000FF);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 20 * 10 * 2,
           "FillRect that runs off the panel sends only the clamped 20x10 pixels");

    /* --- deinit frees the scratch, re-init rebuilds it ------------------- */
    hal_status_t ds = HAL_Display_ST7796S_Deinit();
    expect(ds == HAL_OK && g_bl_last_level == 0,
           "Deinit succeeds and drives the backlight low");

    capture_reset();
    hs = HAL_Display_ST7796S_Init();
    expect(hs == HAL_OK && g_spi.pixel_bytes == PANEL_BYTES_TEST,
           "re-init after Deinit performs a fresh full-panel clear");
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(0, 0, 3, 1, 0x000000);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 6,
           "a 3-pixel fill of the init colour is served from the rebuilt cache");
}


/* --------------------------------------------------------------------------
 * Phase 1e: BlitRect -- one address window per rectangle, native RGB565
 *
 * The op's contract, in three parts, each of which the bytes can prove:
 *
 *   - ONE window per rectangle. CASET + RASET + RAMWR are counted, so a rect
 *     drawn as N rows would show N of each. This is the whole reason the op
 *     exists: the row path needs one window per row for the same pixels.
 *   - The source is native RGB565 and goes out high byte first, the same order
 *     BlitRow writes (the "F8 00" assertion above pins that order for the row
 *     path; this pins it for the rect path), in row-major order, with no
 *     RGB565 -> RGB888 -> RGB565 round trip anywhere.
 *   - A rect clamped by the panel edge must drop COLUMNS without shearing the
 *     rows below, which is why the source row stride stays `w`.
 * -------------------------------------------------------------------------- */

/* Distinct in every byte, so a byte swap, a wrong row stride, or a shifted row
   all change the payload. */
static const uint16_t g_rect_px[4 * 3] = {
    0x1234, 0x5678, 0x9ABC, 0xDEF0,
    0x0F1E, 0x2D3C, 0x4B5A, 0x6978,
    0xFFFF, 0x8000, 0x07FF, 0x001F,
};

/* 320 columns x 20 rows: 6400 pixels, i.e. two fills' worth of chunks, so the
   "one window" claim is tested across a chunk boundary, not just inside one. */
static uint16_t g_rect_big[ST7796S_WIDTH * 20];

static void test_st7796s_blit_rect(void)
{
    section("ST7796S BlitRect: one address window, native RGB565 on the wire");

    /* --- the window: one CASET + one RASET + one RAMWR ------------------- */
    capture_reset();
    hal_status_t hs = HAL_Display_ST7796S_BlitRect(10, 20, 4, 3, g_rect_px);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 12 * 2,
           "a 4x3 BlitRect sends exactly W*H*2 payload bytes");
    expect(g_spi.caset == 1 && g_spi.raset == 1 && g_spi.ramwr == 1,
           "a 4x3 BlitRect opens ONE address window (1 CASET, 1 RASET, 1 RAMWR) "
           "-- the row path sets one per row, three here");

    /* --- the bytes: row-major, high byte first, no conversion -------------
       The expectation is sized from the pixel count, ONCE: 12 pixels x 2 bytes
       = 24. The earlier form was `uint8_t want[sizeof(g_rect_px) * 2]`, and
       sizeof() of a uint16_t array is already a count of BYTES, so it declared
       48, filled only the first 24 and then compared 48 against a 24-byte
       payload. `stored >= sizeof(want)` short-circuited, so the check could
       never pass however correct the driver was -- the DIAG dump below shows
       all 24 payload bytes matching while it failed. */
    static_assert(sizeof(g_rect_px) == 4u * 3u * sizeof(uint16_t),
                  "the rect under test is 4x3 native RGB565 pixels");
    constexpr size_t RECT_PX   = sizeof(g_rect_px) / sizeof(g_rect_px[0]);  /* 12 */
    constexpr size_t RECT_WANT = RECT_PX * 2u;                              /* 24 */
    /* Pin BOTH directions from the geometry: declared bytes == W*H*2 payload
       bytes. Too large is the bug this check had (short-circuit, always FAIL);
       too small would compare fewer bytes than the name claims and pass. */
    static_assert(RECT_WANT == 4u * 3u * 2u,
                  "the expectation covers the rect's full W*H*2 payload");
    uint8_t want[RECT_WANT];
    for (size_t i = 0; i < RECT_PX; ++i) {
        want[2 * i]     = (uint8_t)(g_rect_px[i] >> 8);
        want[2 * i + 1] = (uint8_t)(g_rect_px[i] & 0xFF);
    }
    bool same = g_spi.stored >= sizeof(want);
    for (size_t i = 0; same && i < sizeof(want); ++i) {
        if (g_spi.buf[i] != want[i]) same = false;
    }
    if (!same) {
        /* Diagnostic: both sides of the comparison, offset by offset with the
           lengths that produced the verdict. A short payload and a wrong byte
           look identical in a FAIL line, and they are different bugs. */
        const size_t show = RECT_WANT;   /* 24 */
        printf("      DIAG rect payload: pixel_bytes=%ld captured=%u expected_buf=%u\n",
               g_spi.pixel_bytes, (unsigned)g_spi.stored, (unsigned)sizeof(want));
        printf("      off  want  got\n");
        for (size_t i = 0; i < show; ++i) {
            char got[8];
            if (i < g_spi.stored) snprintf(got, sizeof(got), "%02X", g_spi.buf[i]);
            else                  snprintf(got, sizeof(got), "--");
            const bool differs = (i < g_spi.stored) && (want[i] != g_spi.buf[i]);
            printf("      [%2u] %02X    %s%s\n", (unsigned)i, want[i], got,
                   differs ? "   <-- DIFFERS" : "");
        }
        if (g_spi.stored < sizeof(want)) {
            printf("      DIAG: capture holds %u of the %u bytes compared -> "
                   "short-circuit, not one byte was examined\n",
                   (unsigned)g_spi.stored, (unsigned)sizeof(want));
        }
    }
    expect(same,
           "the payload is the source in row-major order, each pixel high byte "
           "then low (12 34 56 78 9A BC DE F0 ...), with no RGB888 round trip");

    /* --- still one window when the payload needs two chunks -------------- */
    for (size_t i = 0; i < sizeof(g_rect_big) / sizeof(g_rect_big[0]); ++i) {
        g_rect_big[i] = (uint16_t)(0x1000u + (uint32_t)i * 7u);
    }
    capture_reset();
    hs = HAL_Display_ST7796S_BlitRect(0, 0, ST7796S_WIDTH, 20, g_rect_big);
    expect(hs == HAL_OK && g_spi.pixel_bytes == (long)ST7796S_WIDTH * 20 * 2 &&
               g_spi.caset == 1 && g_spi.raset == 1 && g_spi.ramwr == 1,
           "a 320x20 BlitRect (6400 px, two 8 KB chunks) still uses ONE window "
           "-- chunking continues the open RAMWR write, it does not restart it");
    expect(g_spi.max_data_bytes == 8 * 1024,
           "each chunk of the rect stream is a full DMA transfer, not a row");

    /* --- clamped by the panel edge: columns dropped, rows not sheared ---- */
    capture_reset();
    hs = HAL_Display_ST7796S_BlitRect(ST7796S_WIDTH - 2, 10, 4, 2, g_rect_px);
    uint8_t want_clip[2 * 2 * 2] = {
        0x12, 0x34, 0x56, 0x78,     /* row 0, columns 0..1 */
        0x0F, 0x1E, 0x2D, 0x3C,     /* row 1 columns 0..1: NOT 0x4B 0x5A */
    };
    /* Declared bytes == the clipped rect's W*H*2 payload, written as the same
       three factors the pixel_bytes assertion below uses. */
    static_assert(sizeof(want_clip) == 2u * 2u * sizeof(uint16_t),
                  "2x2 clipped rect = 2 * 2 * 2 payload bytes");
    bool same_clip = g_spi.stored >= sizeof(want_clip);
    for (size_t i = 0; same_clip && i < sizeof(want_clip); ++i) {
        if (g_spi.buf[i] != want_clip[i]) same_clip = false;
    }
    expect(hs == HAL_OK && g_spi.pixel_bytes == 2 * 2 * 2 && same_clip,
           "a rect clamped to the last two columns sends 2x2 pixels read with "
           "stride 4: row 1 starts at its own column 0, so the rows are not "
           "sheared by the clamp");

    /* --- guards ---------------------------------------------------------- */
    capture_reset();
    hs = HAL_Display_ST7796S_BlitRect(10, 20, 0, 3, g_rect_px);
    hal_status_t hs_null = HAL_Display_ST7796S_BlitRect(10, 20, 4, 3, NULL);
    hal_status_t hs_off  = HAL_Display_ST7796S_BlitRect(ST7796S_WIDTH, 0, 4, 3,
                                                       g_rect_px);
    expect(hs == HAL_OK && g_spi.pixel_bytes == 0,
           "a zero-width BlitRect is a successful no-op with nothing on the bus");
    expect(hs_null == HAL_ERR_DEV && hs_off == HAL_ERR_DEV,
           "a NULL source and a rect starting off-panel are refused, not "
           "clipped into a wrong window");

    /* --- the shared scratch, so the fill cache must drop ------------------
       Same colour and length as the fill before it: without the invalidation
       the fill would skip the refill and transmit the rect's words instead. */
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(0, 0, 12, 1, 0xF80000);       /* red */
    hal_status_t rs = HAL_Display_ST7796S_BlitRect(0, 0, 4, 3, g_rect_px);
    capture_reset();
    hs = HAL_Display_ST7796S_FillRect(0, 0, 12, 1, 0xF80000);
    expect(hs == HAL_OK && rs == HAL_OK && g_spi.pixel_bytes == 24 &&
               payload_is(24, 0xF8, 0x00),
           "a fill after BlitRect transmits its own colour, not the rect's "
           "(BlitRect invalidates the fill cache, as BlitRow does)");
}


/* --------------------------------------------------------------------------
 * Phase 1b: the fill loop's STORE count
 *
 * The byte counts in Phase 1 cannot see the defect this fixes: a 3-pixel fill
 * transmits 6 bytes whether st7796s_fill_scratch() wrote 3 entries or all 4096,
 * because the transfer length is the pixel count in both cases. So the scratch
 * itself is read here. The cache is dropped, every entry is poisoned with a
 * word no fill uses, the fill runs, and the poisoned entries that come back
 * holding the fill colour ARE the number of stores. That count must be
 * min(total_pixels, FILL_CHUNK_PIXELS) -- 3 for a 3-pixel HLine, one chunk for
 * everything wider, never one chunk per chunk.
 * -------------------------------------------------------------------------- */

#define FILL_CHUNK_BYTES_TEST  ((size_t)8 * 1024)           /* ST7796S_DMA_CHUNK_BYTES */
#define FILL_CHUNK_PIXELS_TEST (FILL_CHUNK_BYTES_TEST / 2u) /* FILL_CHUNK_PIXELS     */

static void test_fill_store_count(void)
{
    section("ST7796S fill scratch: stores per fill (Fix 1, the loop bound)");

    size_t scratch_bytes = 0;
    (void)heap_largest_block(&scratch_bytes);
    expect(heap_live_blocks() == 1 && scratch_bytes == FILL_CHUNK_BYTES_TEST,
           "the driver owns exactly one DMA block and it is one fill chunk "
           "(8 KB = 4096 words), so a word count is a store count");

    /* --- 3 pixels: 3 stores, not 4096 ----------------------------------- */
    bool poisoned = scratch_invalidate_and_poison();
    capture_reset();
    hal_status_t hs = HAL_Display_ST7796S_FillRect(10, 20, 3, 1, 0xFFFFFF);
    size_t stores = scratch_word_run(0xFFFFu);
    expect(poisoned && hs == HAL_OK && stores == 3 && g_spi.pixel_bytes == 6,
           "a 3-pixel FillRect touches 3 scratch words (min(3, 4096)), not all "
           "4096: 6 bytes on the wire cost 6 stores, not 8 KB of them");

    /* --- a whole panel: one pass over the chunk, not one per chunk ------ */
    poisoned = scratch_invalidate_and_poison();
    capture_reset();
    hs = HAL_Display_ST7796S_Fill(0x00FF00);                        /* green */
    stores = scratch_word_run(0x07E0u);
    expect(poisoned && hs == HAL_OK && stores == FILL_CHUNK_PIXELS_TEST &&
               g_spi.pixel_bytes == PANEL_BYTES_TEST,
           "a full-panel Fill touches each scratch word exactly once (4096 "
           "stores for 37.5 chunks) and still sends W*H*2 bytes");

    /* --- two full chunks plus a partial last chunk ---------------------- */
    poisoned = scratch_invalidate_and_poison();
    capture_reset();
    /* 320x30 = 9600 px = 4096 + 4096 + 1408: the last chunk is served from the
       words already in the scratch, so the store count stays at one chunk. */
    hs = HAL_Display_ST7796S_FillRect(0, 0, 320, 30, 0x0000FF);      /* blue */
    stores = scratch_word_run(0x001Fu);
    expect(poisoned && hs == HAL_OK && stores == FILL_CHUNK_PIXELS_TEST &&
               g_spi.pixel_bytes == (long)9600 * 2,
           "a 9600-pixel FillRect (two full chunks + a 1408-pixel last chunk) "
           "touches 4096 scratch words, not 4096 + 1408");
}


/* --------------------------------------------------------------------------
 * Phase 1c: a replaced scratch is an empty scratch
 *
 * ensure_fill_dma_buf() drops the fill cache *before* it frees and reallocates,
 * so a scratch that is replaced can never be described by the old cache.
 * Reaching that branch through the public HIL needs a scratch smaller than the
 * next request, and a fill always asks for the full chunk -- so the only way in
 * is an allocation that failed. That path is reachable, and it is also one the
 * driver documents ("Unable to allocate fill buffer; skipping clear") and
 * nothing covered before: Deinit, then an Init whose clear cannot allocate.
 * -------------------------------------------------------------------------- */

static uint32_t g_wide_row[ST7796S_WIDTH];

static void test_fill_scratch_replacement(void)
{
    section("ST7796S fill scratch: a replaced buffer vs the fill cache");

    hal_status_t ds = HAL_Display_ST7796S_Deinit();
    expect(ds == HAL_OK && heap_live_blocks() == 0,
           "Deinit frees the scratch, leaving nothing for a cache to describe");

    heap_fail_next_allocation();
    capture_reset();
    hal_status_t hs = HAL_Display_ST7796S_Init();
    expect(hs == HAL_OK && !heap_failure_pending() && heap_live_blocks() == 0 &&
               g_spi.pixel_bytes == 0,
           "a refused scratch allocation does not abort Init: the clear is "
           "skipped and no payload is sent");

    /* With no scratch, a wide BlitRow allocates exactly its own row (640 bytes
       for 320 pixels), not a chunk -- which is what makes the next fill take
       the free-and-reallocate branch instead of reusing what is there. */
    for (int i = 0; i < ST7796S_WIDTH; ++i) g_wide_row[i] = 0x00FF00;  /* green */
    capture_reset();
    hal_status_t bs = HAL_Display_ST7796S_BlitRow(0, 0, g_wide_row,
                                                  (uint16_t)ST7796S_WIDTH);
    size_t scratch_bytes = 0;
    (void)heap_largest_block(&scratch_bytes);
    expect(bs == HAL_OK && g_spi.pixel_bytes == ST7796S_WIDTH * 2 &&
               scratch_bytes == (size_t)ST7796S_WIDTH * 2,
           "a wide BlitRow allocates the missing scratch at row size (640 "
           "bytes), not a full chunk");

    /* The fill now asks for 8 KB, so the 640-byte block is freed and replaced
       with 8 KB of fresh memory whose every word is poison (A5 A5). Nothing
       except the store loop can put red there, so a loop that does not run --
       or a driver that trusts a cache describing the freed block -- sends
       poison to the panel and fails here. */
    capture_reset();
    hs = HAL_Display_ST7796S_Fill(0xFF0000);                        /* red */
    (void)heap_largest_block(&scratch_bytes);
    bool fresh_block_painted = payload_is(FILL_CHUNK_BYTES_TEST, 0xF8, 0x00);
    printf("     scratch replacement: %ld allocations, %ld frees\n",
           g_heap_allocs, g_heap_frees);
    expect(hs == HAL_OK && scratch_bytes == FILL_CHUNK_BYTES_TEST &&
               g_spi.pixel_bytes == PANEL_BYTES_TEST && fresh_block_painted,
           "a fill after the scratch is freed and re-allocated (640 -> 8192 "
           "bytes) paints the fresh block from index 0: no word of it reaches "
           "the panel as poison or as the old contents");
}


/* --------------------------------------------------------------------------
 * Phase 1d: the two cache invalidations are individually redundant but jointly
 * load-bearing
 *
 * ensure_fill_dma_buf() and Deinit() each invalidate the fill cache. Delete
 * either one alone and this suite stays green (see README): Fill()/FillRect()
 * always request a whole chunk and BlitRow() invalidates on its own, so the
 * only way to reach a FRESH scratch with a VALID cache is the pair together.
 *
 *   Fill(black)  -> cache = {colour 0, filled 4096, valid}
 *   Deinit()     -> frees the block (the line that stops the cache outliving it)
 *   Init()       -> allocates a new, uninitialised block, then clears it black
 *
 * Init()'s clear asks fill_scratch() for a whole chunk of black, which is
 * exactly the colour and the count the stale cache claims to hold. With both
 * invalidation lines gone it returns early, the store loop never runs, and the
 * heap's contents -- 0xA5A5 from the double's poison, real garbage on the
 * device -- are what the panel receives. Remove one line and the other still
 * runs, which is precisely why neither could be covered before.
 * -------------------------------------------------------------------------- */

static void test_fill_cache_after_deinit(void)
{
    section("ST7796S fill cache: Deinit + Init, the jointly load-bearing pair");

    /* The previous phase leaves red in the cache, so this black fill has to
       rewrite every entry: the state the next step must not inherit. */
    bool poisoned = scratch_invalidate_and_poison();
    capture_reset();
    hal_status_t hs = HAL_Display_ST7796S_Fill(0x000000);
    size_t stores = scratch_word_run(0x0000u);
    expect(poisoned && hs == HAL_OK && stores == FILL_CHUNK_PIXELS_TEST &&
               g_spi.pixel_bytes == PANEL_BYTES_TEST,
           "setup: a full-panel black Fill leaves the cache describing all 4096 "
           "words, which is what a surviving cache would go on to claim");

    /* Deinit frees the scratch. Init allocates a NEW one -- every word 0xA5 from
       the double's poison -- and its clear is the first thing to touch it. */
    hal_status_t ds = HAL_Display_ST7796S_Deinit();
    capture_reset();
    hs = HAL_Display_ST7796S_Init();

    size_t chunk_bytes = 0;
    (void)heap_largest_block(&chunk_bytes);
    size_t cleared = scratch_word_run(0x0000u);
    bool blank = payload_is(FILL_CHUNK_BYTES_TEST, 0x00, 0x00);

    printf("     deinit/init: %u stores into the fresh %u-byte block, first "
           "chunk on the bus: %s\n", (unsigned)cleared, (unsigned)chunk_bytes,
           blank ? "black" : "NOT black");

    expect(ds == HAL_OK && hs == HAL_OK && chunk_bytes == FILL_CHUNK_BYTES_TEST &&
               cleared == FILL_CHUNK_PIXELS_TEST && blank &&
               g_spi.pixel_bytes == PANEL_BYTES_TEST,
           "the init clear after Deinit stores all 4096 words of the fresh block "
           "and the panel reads black, not the 0xA5 poison of a cache that "
           "survived the free: ensure_fill_dma_buf()'s invalidation and "
           "Deinit()'s are jointly load-bearing");
}


/* --------------------------------------------------------------------------
 * Phase 1e: the Kconfig wiring is live, not decorative
 *
 * Everything above runs at the Kconfig defaults (8 KB chunk, 320x480), and at
 * those defaults a driver that ignored CONFIG_* entirely would behave
 * identically: the literals it used to carry are exactly the values Kconfig
 * publishes. So the defaults can never tell "derived" from "hard-coded".
 *
 * chunk4k_driver.c is the same driver source compiled a second time with
 * CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB=4 and linked into this binary, so
 * the derivation has to show up in three places at once:
 *
 *   - the scratch it allocates: 4096 bytes, not the 8 KB fallback;
 *   - the store count of a fill: FILL_CHUNK_PIXELS follows the chunk (2048
 *     words, not 4096), which is what Phase 1b's assertions rest on;
 *   - the clamp in st7796s_fill_scratch(): a 9600-pixel rect still stores one
 *     chunk, so raising the config changes the loop bound everywhere or nowhere.
 *
 * The measured chunk comes from the heap double and the store counts from the
 * poison, so all three are observed behaviour, not macro arithmetic.
 * -------------------------------------------------------------------------- */

#define C4K_BYTES  ((size_t)4 * 1024)       /* CONFIG_..._DMA_CHUNK_KB = 4 */
#define C4K_PIXELS (C4K_BYTES / 2u)         /* FILL_CHUNK_PIXELS    = 2048 */

static void test_chunk_config_wiring(void)
{
    section("ST7796S chunk size: Kconfig -> FILL_CHUNK_PIXELS, stores and clamp");

    static const uint32_t one_black[1] = { 0x000000 };

    /* Free the 8 KB copy's scratch first: heap_largest_block() has to be able
       to see the 4 KB copy's block and nothing else. Nothing after this section
       uses the 8 KB backend. */
    bool heaps_clear = HAL_Display_ST7796S_Deinit() == HAL_OK &&
                       heap_live_blocks() == 0;

    capture_reset();
    hal_status_t hs = chunk4k_init();

    size_t chunk_bytes = 0;
    (void)heap_largest_block(&chunk_bytes);

    /* --- a full-panel fill stores one chunk's worth of words ------------ */
    (void)chunk4k_blit_row(0, 0, one_black, 1);      /* drop this copy's cache */
    scratch_poison((uint16_t)POISON_WORD);
    capture_reset();
    hal_status_t fill_status = chunk4k_fill(0xFF0000);          /* red  = F800 */
    long   fill_bytes  = g_spi.pixel_bytes;
    size_t fill_stores = scratch_word_run(0xF800u);

    /* --- 9600 pixels: the clamp is the chunk, not the request ----------- */
    (void)chunk4k_blit_row(0, 0, one_black, 1);
    scratch_poison((uint16_t)POISON_WORD);
    capture_reset();
    hal_status_t rect_status = chunk4k_fill_rect(0, 0, (uint16_t)ST7796S_WIDTH,
                                                 30, 0x00FF00);  /* green = 07E0 */
    long   rect_bytes  = g_spi.pixel_bytes;
    size_t rect_stores = scratch_word_run(0x07E0u);

    bool cleaned = chunk4k_deinit() == HAL_OK && heap_live_blocks() == 0;

    printf("     4 KB copy: chunk %u B, Fill stored %u words (%ld bytes), "
           "9600-px FillRect stored %u words (%ld bytes)\n",
           (unsigned)chunk_bytes, (unsigned)fill_stores, fill_bytes,
           (unsigned)rect_stores, rect_bytes);

    expect(heaps_clear && hs == HAL_OK && chunk_bytes == C4K_BYTES &&
               fill_status == HAL_OK && fill_bytes == PANEL_BYTES_TEST &&
               fill_stores == C4K_PIXELS &&
               rect_status == HAL_OK && rect_bytes == (long)9600 * 2 &&
               rect_stores == C4K_PIXELS && cleaned,
           "CONFIG_..._DMA_CHUNK_KB=4 reaches the driver: the scratch is 4096 "
           "bytes (not the 8 KB fallback), a full-panel Fill stores 2048 words "
           "and a 9600-pixel FillRect stores the same 2048 -- FILL_CHUNK_PIXELS "
           "and the fill_scratch clamp follow Kconfig, they are not literals");
}


/* --------------------------------------------------------------------------
 * Phase 2: the framebuffer double is an exact RGB565 store
 *
 * hal_gfx hands the router 24-bit values expanded by bit replication; the
 * backend truncates them back to RGB565. If that round trip were lossy, every
 * pixel comparison in the rest of this file would be unreliable.
 * -------------------------------------------------------------------------- */

static void test_rgb565_round_trip(void)
{
    section("framebuffer double fidelity");

    long mismatches = 0;
    for (uint32_t c = 0; c <= 0xFFFFu; ++c) {
        hal_gfx_color_t back =
            rgb24_to_565(HAL_GFX_ColorToBackend24((hal_gfx_color_t)c));
        if (back != (hal_gfx_color_t)c) mismatches++;
    }
    expect(mismatches == 0,
           "all 65536 RGB565 values survive HAL_GFX_ColorToBackend24 -> router "
           "and back unchanged");
}

/* --------------------------------------------------------------------------
 * Phase 3: clipping
 *
 * The scene is drawn twice into the RAM framebuffer, once with no clip and once
 * with a clip rect in the middle of it. Every pixel outside the rect must still
 * be background, and every pixel inside must be identical to the unclipped
 * render -- that is the whole contract of HAL_GFX_SetClip, and it is what stops
 * a face from painting over the clock face it shares the panel with.
 * -------------------------------------------------------------------------- */

#define SCENE_BG   ((hal_gfx_color_t)0x0000)

/* Colours chosen so no two primitives share one: a wrong pixel is traceable. */
#define C_FILL      ((hal_gfx_color_t)0xF800)   /* red      */
#define C_RECT      ((hal_gfx_color_t)0x07E0)   /* green    */
#define C_LINE      ((hal_gfx_color_t)0xFFE0)   /* yellow   */
#define C_HLINE     ((hal_gfx_color_t)0x001F)   /* blue     */
#define C_VLINE     ((hal_gfx_color_t)0xF81F)   /* magenta  */
#define C_CIRCLE    ((hal_gfx_color_t)0x07FF)   /* cyan     */
#define C_ROUND     ((hal_gfx_color_t)0x8410)   /* grey     */
#define C_ICON      ((hal_gfx_color_t)0xFC00)   /* orange   */
#define C_SCALED    ((hal_gfx_color_t)0x4208)   /* dark grey*/

static hal_gfx_color_t g_fb_ref[FB_W * FB_H];

static void draw_scene(void)
{
    static const hal_gfx_color_t icon[6 * 5] = {
        C_ICON, C_ICON, C_ICON, C_ICON, C_ICON, C_ICON,
        C_ICON, C_ICON, C_ICON, C_ICON, C_ICON, C_ICON,
        C_ICON, C_ICON, C_ICON, C_ICON, C_ICON, C_ICON,
        C_ICON, C_ICON, C_ICON, C_ICON, C_ICON, C_ICON,
        C_ICON, C_ICON, C_ICON, C_ICON, C_ICON, C_ICON,
    };

    HAL_GFX_FillRect(-20, -20, 120, 120, C_FILL);          /* crosses top-left  */
    HAL_GFX_DrawRect(100, 100, 200, 160, C_RECT);
    HAL_GFX_DrawLine(-40, 40, 500, 260, C_LINE);           /* both side edges   */
    HAL_GFX_DrawHLine(-10, 200, 520, C_HLINE);             /* both side edges   */
    HAL_GFX_DrawVLine(240, -10, 400, C_VLINE);             /* both ends         */
    HAL_GFX_FillCircle(240, 160, 90, C_CIRCLE);
    HAL_GFX_FillRoundRect(10, 10, 120, 60, 12, C_ROUND);
    HAL_GFX_Blit(icon, 6, 5, 462, 300, 0, 0, 6, 5);        /* off right/bottom  */
    HAL_GFX_BlitScaled(icon, 6, 5, 430, 280, 100, 100);    /* off right/bottom  */
    HAL_GFX_DrawPixel(-1, 5, C_RECT);                      /* off left          */
    HAL_GFX_DrawPixel(700, 5, C_RECT);                     /* off right         */
}

static void test_clipping(void)
{
    section("HAL_GFX clip rect");

    /* Reference: the whole screen, no clip. */
    HAL_GFX_ResetClip();
    fb_clear(SCENE_BG);
    draw_scene();
    memcpy(g_fb_ref, g_fb, sizeof(g_fb));

    long painted_full = fb_count_not(SCENE_BG);
    expect(painted_full > 0, "the scene paints something with no clip");

    /* Now the same scene inside a clip rect. */
    const int16_t cx = 60, cy = 40, cw = 200, ch = 140;
    HAL_GFX_SetClip(cx, cy, cw, ch);
    fb_clear(SCENE_BG);
    draw_scene();

    long outside_painted = 0;
    long inside_diff     = 0;
    long inside_painted  = 0;
    for (int y = 0; y < FB_H; ++y) {
        for (int x = 0; x < FB_W; ++x) {
            size_t i = (size_t)y * FB_W + x;
            bool inside = (x >= cx && x < cx + cw && y >= cy && y < cy + ch);
            if (!inside) {
                if (g_fb[i] != SCENE_BG) outside_painted++;
            } else {
                if (g_fb[i] != SCENE_BG) inside_painted++;
                if (g_fb[i] != g_fb_ref[i]) inside_diff++;
            }
        }
    }

    /* The scene must want to paint outside the rect, or the test proves
       nothing. */
    long scene_wants_outside = 0;
    for (int y = 0; y < FB_H; ++y) {
        for (int x = 0; x < FB_W; ++x) {
            bool inside = (x >= cx && x < cx + cw && y >= cy && y < cy + ch);
            if (!inside && g_fb_ref[(size_t)y * FB_W + x] != SCENE_BG)
                scene_wants_outside++;
        }
    }
    expect(scene_wants_outside > 0,
           "the unclipped scene does paint outside the clip rect (the clip has "
           "something to suppress)");
    expect(outside_painted == 0,
           "clipped scene leaves every pixel outside the rect at background");
    expect(inside_painted > 0, "clipped scene still paints inside the rect");
    expect(inside_diff == 0,
           "clipped scene is pixel-identical to the unclipped one inside the "
           "rect");
    printf("     unclipped %ld px, clipped %ld px inside, hash full=%08X clip=%08X\n",
           painted_full, inside_painted, fb_hash_of(g_fb_ref), fb_hash_of(g_fb));
}


static void test_clip_edges(void)
{
    section("HAL_GFX clip rect edge cases");

    /* A 1x1 clip at the origin: only (0,0) may be drawn. */
    HAL_GFX_SetClip(0, 0, 1, 1);
    fb_clear(SCENE_BG);
    HAL_GFX_DrawPixel(0, 0, C_FILL);
    HAL_GFX_DrawPixel(1, 0, C_FILL);
    HAL_GFX_DrawPixel(0, 1, C_FILL);
    expect(g_fb[0] == C_FILL && g_fb[1] == SCENE_BG &&
               g_fb[(size_t)FB_W] == SCENE_BG,
           "a 1x1 clip at the origin passes (0,0) and blocks (1,0) and (0,1)");

    /* Last pixel inside a 10x10 clip is (9,9); (10,10) is the first outside. */
    HAL_GFX_SetClip(0, 0, 10, 10);
    fb_clear(SCENE_BG);
    HAL_GFX_DrawPixel(9, 9, C_RECT);
    HAL_GFX_DrawPixel(10, 10, C_RECT);
    expect(g_fb[(size_t)9 * FB_W + 9] == C_RECT &&
               g_fb[(size_t)10 * FB_W + 10] == SCENE_BG,
           "clip 0,0,10,10 includes (9,9) and excludes (10,10)");

    /* Zero-size and fully off-screen clips must suppress everything. */
    HAL_GFX_SetClip(10, 10, 0, 0);
    fb_clear(SCENE_BG);
    draw_scene();
    long painted_empty = fb_count_not(SCENE_BG);

    HAL_GFX_SetClip(-100, -100, 50, 50);
    fb_clear(SCENE_BG);
    draw_scene();
    long painted_offscreen = fb_count_not(SCENE_BG);

    expect(painted_empty == 0 && painted_offscreen == 0,
           "a zero-size clip and a fully off-screen clip both suppress the "
           "whole scene");

    /* A fill that starts outside and ends inside is clipped, not dropped. */
    HAL_GFX_ResetClip();
    fb_clear(SCENE_BG);
    HAL_GFX_FillRect(-50, 10, 60, 4, C_HLINE);
    expect(g_fb[(size_t)10 * FB_W + 0] == C_HLINE &&
               g_fb[(size_t)13 * FB_W + 9] == C_HLINE &&
               g_fb[(size_t)10 * FB_W + 10] == SCENE_BG,
           "FillRect starting at x=-50 paints its first 10 visible columns only");

    HAL_GFX_ResetClip();
    expect(g_router_out_of_bounds == 0,
           "HAL_GFX never hands the router an out-of-range coordinate");
}


/* --------------------------------------------------------------------------
 * Phase 3b: HAL_GFX_BlitRect -- when the rect op is used, and when it is not
 *
 * The rect op carries no source stride, so hal_gfx may only take it when the
 * bitmap's rows reach the panel whole. The gradient block below makes that
 * observable: every pixel differs from its neighbours, so a lost row offset, a
 * kept row stride across a horizontal clamp, or a one-column shift all change
 * which framebuffer cell holds which value.
 * -------------------------------------------------------------------------- */

#define BLK_W 6
#define BLK_H 5

static hal_gfx_color_t g_blk[BLK_W * BLK_H];

static void blk_init(void)
{
    for (int y = 0; y < BLK_H; ++y) {
        for (int x = 0; x < BLK_W; ++x) {
            g_blk[y * BLK_W + x] = (hal_gfx_color_t)(0x0821u + (uint32_t)y * 0x40u +
                                                    (uint32_t)x);
        }
    }
}

/* The framebuffer region at (dx,dy) must equal the source sub-rectangle at
   (sx,sy) pixel for pixel, and nothing else may be painted. */
static bool fb_matches_block(int dx, int dy, int sx, int sy, int w, int h)
{
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t i = (size_t)(dy + y) * FB_W + (size_t)(dx + x);
            if (g_fb[i] != g_blk[(sy + y) * BLK_W + (sx + x)]) return false;
        }
    }
    return fb_count_not(SCENE_BG) == (long)w * (long)h;
}

static void test_gfx_blit_rect(void)
{
    section("HAL_GFX_BlitRect: one router rect call per unclipped bitmap");

    blk_init();
    HAL_GFX_ResetClip();

    /* --- unclipped: one rect call, no row calls -------------------------- */
    fb_clear(SCENE_BG);
    long rects0 = g_router_rects, rows0 = g_router_blits;
    long px0    = g_router_rect_pixels;
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, 100, 100, 0, 0, BLK_W, BLK_H);
    expect(g_router_rects - rects0 == 1 && g_router_blits == rows0 &&
               g_router_rect_pixels - px0 == BLK_W * BLK_H &&
               fb_matches_block(100, 100, 0, 0, BLK_W, BLK_H),
           "an unclipped 6x5 blit is ONE router rect call (zero BlitRow calls) "
           "and lands pixel for pixel");

    /* --- HAL_GFX_Blit takes the same path -------------------------------- */
    fb_clear(SCENE_BG);
    rects0 = g_router_rects; rows0 = g_router_blits;
    HAL_GFX_Blit(g_blk, BLK_W, BLK_H, 200, 20, 0, 0, BLK_W, BLK_H);
    expect(g_router_rects - rects0 == 1 && g_router_blits == rows0 &&
               fb_matches_block(200, 20, 0, 0, BLK_W, BLK_H),
           "HAL_GFX_Blit is the same implementation, so existing callers get "
           "the rect path without being changed");

    /* --- vertical clipping is free: still one rect call ------------------ */
    fb_clear(SCENE_BG);
    rects0 = g_router_rects; rows0 = g_router_blits;
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, 100, -2, 0, 0, BLK_W, BLK_H);
    expect(g_router_rects - rects0 == 1 && g_router_blits == rows0 &&
               fb_matches_block(100, 0, 0, 2, BLK_W, 3),
           "a vertically clipped blit stays on the rect path: one call, the "
           "top two source rows dropped, the rest still aligned");

    /* --- horizontal clipping is not: the rows stop being dense ----------- */
    fb_clear(SCENE_BG);
    rects0 = g_router_rects; rows0 = g_router_blits;
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, -2, 40, 0, 0, BLK_W, BLK_H);
    expect(g_router_rects == rects0 && g_router_blits - rows0 == BLK_H &&
               fb_matches_block(0, 40, 2, 0, 4, BLK_H),
           "a horizontally clipped blit falls back to one BlitRow per row and "
           "is not sheared (every row still starts at source column 2)");

    /* --- a source sub-rectangle has a stride, so the op cannot take it --- */
    fb_clear(SCENE_BG);
    rects0 = g_router_rects; rows0 = g_router_blits;
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, 300, 40, 2, 1, 3, 2);
    expect(g_router_rects == rects0 && g_router_blits - rows0 == 2 &&
               fb_matches_block(300, 40, 2, 1, 3, 2),
           "a source sub-rectangle (src_x != 0) stays on the row path: 3 "
           "columns of a 6-wide block are not contiguous in memory");

    /* --- the clip rect, not only the panel edge -------------------------- */
    HAL_GFX_SetClip(120, 120, 3, 2);
    fb_clear(SCENE_BG);
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, 118, 119, 0, 0, BLK_W, BLK_H);
    bool clip_ok = fb_matches_block(120, 120, 2, 1, 3, 2);
    HAL_GFX_ResetClip();
    expect(clip_ok,
           "the clip rect is honoured: a blit crossing it paints only the 3x2 "
           "intersection, from the right source pixels, and clips in both axes");

    /* --- one failed rect call moves the recovery run by one -------------- */
    HAL_GFX_ClearFailureState();
    g_router_fail    = true;
    g_router_fail_st = HAL_ERR_BUS;
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, 0, 0, 0, 0, BLK_W, BLK_H);
    bool one = (HAL_GFX_GetConsecutiveFailures() == 1);
    g_router_fail = false;
    HAL_GFX_ClearFailureState();
    expect(one && g_router_out_of_bounds == 0,
           "a failed blit is ONE failure in the recovery counters (it used to "
           "be one per row), and hal_gfx still never hands the router an "
           "out-of-range coordinate");
}


/* --------------------------------------------------------------------------
 * Capability absence vs. bus fault
 *
 * The dense path has two reasons to fall back to rows. The geometric one is
 * covered above; this is the capability one. It has to be a gate, not a failed
 * call: HAL_ERR_DEV from a missing op is indistinguishable from HAL_ERR_DEV from
 * a wedged bus at the counter, so counting it would march s_fail_run towards
 * DM_RECOVERY_FAIL_THRESHOLD and re-init a panel that is merely missing an
 * optimisation. Three checks: the pixels, the counters, and the fact that the
 * gate does not swallow a real error.
 * -------------------------------------------------------------------------- */

static void test_gfx_blit_rect_absent(void)
{
    section("HAL_GFX_BlitRect: a backend without the rect op is not a fault");

    blk_init();

    /* Nail the capability to "absent" and re-run the one function that asks.
       HAL_GFX_Init() is also what display_manager calls after a panel re-init,
       so this is the production path, not a test-only hook. */
    g_router_has_blit_rect = false;
    HAL_GFX_Init();
    HAL_GFX_ClearFailureState();

    fb_clear(SCENE_BG);
    long rects0 = g_router_rects, rows0 = g_router_blits;
    long oob0   = g_router_out_of_bounds;
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, 100, 100, 0, 0, BLK_W, BLK_H);
    expect(g_router_rects == rects0 && g_router_blits - rows0 == BLK_H &&
               fb_matches_block(100, 100, 0, 0, BLK_W, BLK_H) &&
               g_router_out_of_bounds == oob0,
           "with no rect op the same dense blit takes the row path: zero rect "
           "calls, one BlitRow per row, and the same pixels the fast path "
           "paints (byte for byte -- the RGB565 round trip is lossless)");

    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
               HAL_GFX_GetFailureCount() == 0 &&
               HAL_GFX_GetLastError() == 0 &&
               HAL_GFX_GetConsecutiveFailures() < DM_RECOVERY_FAIL_THRESHOLD,
           "capability absence is not a bus fault: zero failure ticks, the "
           "consecutive run stays 0, so the panel re-init threshold is never "
           "approached");

    /* And the gate must only suppress absence: with the op present, the very
       same blit that fails still counts, once. */
    g_router_has_blit_rect = true;
    HAL_GFX_Init();
    HAL_GFX_ClearFailureState();
    g_router_fail    = true;
    g_router_fail_st = HAL_ERR_BUS;
    HAL_GFX_BlitRect(g_blk, BLK_W, BLK_H, 0, 0, 0, 0, BLK_W, BLK_H);
    bool one = (HAL_GFX_GetConsecutiveFailures() == 1);
    g_router_fail = false;
    HAL_GFX_ClearFailureState();
    expect(one, "restoring the op restores the counting: one failed dense blit "
                "with an implemented blit_rect is still exactly one failure");
}


/* --------------------------------------------------------------------------
 * Phase 4: mono glyph geometry (Fix 2)
 *
 * Two independent defects, one test each:
 *   - a glyph_w that is not a multiple of 8 must be refused at registration,
 *     because draw_text() walks whole bytes per row;
 *   - bytes_per_glyph must be 32-bit, so a 32x64 glyph (256 bytes) is indexed
 *     correctly instead of wrapping to a 0-byte stride.
 * -------------------------------------------------------------------------- */

/* 8x8, 'A' lights only its top-left pixel, 'B' only its bottom-right: the two
   glyphs are distinguishable by position alone, which pins the per-glyph
   offset and the cursor advance at the same time. */
static const uint8_t mono8_bitmap[2 * 8] = {
    0x80, 0, 0, 0, 0, 0, 0, 0,     /* 'A' */
    0, 0, 0, 0, 0, 0, 0, 0x01      /* 'B' */
};

static const font_desc_t font_mono8 = {
    /*id*/ 7, /*first*/ (uint8_t)'A', /*last*/ (uint8_t)'B',
    FONT_FORMAT_MONO_1BPP, FONT_SCRIPT_LATIN,
    /*glyph_w*/ 8, /*glyph_h*/ 8, /*bitmap*/ mono8_bitmap,
    /*native_h*/ 0, /*glyphs*/ NULL, /*pixels*/ NULL
};

/* 12 px wide: 1.5 bytes per row. Never valid, must be refused. */
static const uint8_t mono12_bitmap[2 * 2 * 8] = { 0 };

static const font_desc_t font_mono12 = {
    /*id*/ 8, /*first*/ (uint8_t)'A', /*last*/ (uint8_t)'B',
    FONT_FORMAT_MONO_1BPP, FONT_SCRIPT_LATIN,
    /*glyph_w*/ 12, /*glyph_h*/ 8, /*bitmap*/ mono12_bitmap,
    /*native_h*/ 0, /*glyphs*/ NULL, /*pixels*/ NULL
};

/* 32x64: 4 bytes per row, 64 rows = 256 bytes per glyph -- exactly the value a
   uint8_t bytes_per_glyph wraps to 0. */
#define BIG_W 32
#define BIG_H 64
#define BIG_GLYPH_BYTES ((BIG_W / 8) * BIG_H)

static uint8_t big_bitmap[2 * BIG_GLYPH_BYTES];

static const font_desc_t font_big = {
    /*id*/ 9, /*first*/ (uint8_t)'A', /*last*/ (uint8_t)'B',
    FONT_FORMAT_MONO_1BPP, FONT_SCRIPT_LATIN,
    /*glyph_w*/ BIG_W, /*glyph_h*/ BIG_H, /*bitmap*/ big_bitmap,
    /*native_h*/ 0, /*glyphs*/ NULL, /*pixels*/ NULL
};

static void test_font_glyph_geometry(void)
{
    section("mono glyph geometry (Fix 2)");

    /* --- registration rules ---------------------------------------------- */
    expect(font_engine_register(&font_mono12) == false,
           "a MONO_1BPP font with glyph_w=12 is refused at registration");
    expect(font_engine_register(&font_mono8) == true,
           "the same font at glyph_w=8 registers (the rule is %8, not a blanket "
           "refusal)");
    expect(font_engine_register(&font_big) == true,
           "a 32x64 MONO_1BPP font (256 bytes per glyph) registers");

    /* The refusal must be real, not cosmetic: drawing with the rejected id
       must reach the registry miss and paint nothing. */
    fb_clear(SCENE_BG);
    font_engine_draw_text(0, 0, C_FILL, 8, "AB");
    expect(fb_count_not(SCENE_BG) == 0,
           "drawing with the rejected font id paints nothing");

    /* --- 8x8 control: per-glyph offset and cursor advance ---------------- */
    fb_clear(SCENE_BG);
    font_engine_draw_text(2, 3, C_FILL, 7, "AB");
    long painted = fb_count_not(SCENE_BG);
    bool a_ok = (g_fb[(size_t)3 * FB_W + 2] == C_FILL);
    bool b_ok = (g_fb[(size_t)(3 + 7) * FB_W + (2 + 8 + 7)] == C_FILL);
    expect(painted == 2 && a_ok && b_ok,
           "8x8 'AB' lights exactly (2,3) from 'A' and (17,10) from 'B'");

    /* An out-of-range character advances by the glyph width without drawing. */
    fb_clear(SCENE_BG);
    font_engine_draw_text(0, 0, C_FILL, 7, "aA");
    expect(fb_count_not(SCENE_BG) == 1 && g_fb[0 * FB_W + 8] == C_FILL,
           "an unprintable character advances 8 px and draws nothing ('aA' "
           "lights (8,0) only)");

    /* --- 32x64 glyph: the 256-byte offset that used to wrap to 0 -------- */
    memset(big_bitmap, 0x00, sizeof(big_bitmap));
    memset(big_bitmap + BIG_GLYPH_BYTES, 0xFF, BIG_GLYPH_BYTES);   /* 'B' solid */

    fb_clear(SCENE_BG);
    font_engine_draw_text(0, 0, C_FILL, 9, "A");
    expect(fb_count_not(SCENE_BG) == 0,
           "the blank 32x64 glyph 'A' paints nothing");

    fb_clear(SCENE_BG);
    font_engine_draw_text(0, 0, C_FILL, 9, "B");
    long big_painted = fb_count_not(SCENE_BG);
    bool corner_ok = (g_fb[(size_t)(BIG_H - 1) * FB_W + (BIG_W - 1)] == C_FILL);
    bool edge_ok   = (g_fb[(size_t)0 * FB_W + BIG_W] == SCENE_BG);
    expect(big_painted == BIG_W * BIG_H && corner_ok && edge_ok,
           "the solid 32x64 glyph 'B' paints exactly 2048 pixels inside its own "
           "32x64 cell (a uint8_t bytes_per_glyph made this 0-byte stride)");
}


/* --------------------------------------------------------------------------
 * Phase 5: tinted text (Fix 3)
 *
 * The per-pixel blend was replaced by a 256-entry table built once per draw
 * call. "Bit-identical" is not a claim taken on trust here: ref_tint_pixel()
 * below is the implementation that was deleted, and every pixel the table
 * produces is compared against it.
 *
 * The glyph used for the sweep is 80x80 -- the largest the recolour scratch
 * accepts -- so one draw checks 6400 consecutive RGB565 values. Eleven draws
 * cover all 65536.
 * -------------------------------------------------------------------------- */

#define TINT_W 80
#define TINT_H 80
#define TINT_FONT_ID 2

static uint16_t tint_src[TINT_W * TINT_H];

static const font_glyph_t tint_glyph[1] = { { (uint16_t)TINT_W, 0u } };

static const font_desc_t font_tint = {
    /*id*/ (uint8_t)TINT_FONT_ID, /*first*/ (uint8_t)'A', /*last*/ (uint8_t)'A',
    FONT_FORMAT_RGB565, FONT_SCRIPT_LATIN,
    /*glyph_w*/ 0, /*glyph_h*/ 0, /*bitmap*/ NULL,
    /*native_h*/ (uint16_t)TINT_H, tint_glyph, tint_src
};

/* ---- the oracle: the code Fix 3 deleted, verbatim ---------------------- */

static void ref_unpack(hal_gfx_color_t c, uint8_t *r, uint8_t *g, uint8_t *b)
{
    *r = (uint8_t)(((c >> 11) & 0x1Fu) * 255u / 31u);
    *g = (uint8_t)(((c >> 5) & 0x3Fu) * 255u / 63u);
    *b = (uint8_t)((c & 0x1Fu) * 255u / 31u);
}

static uint32_t ref_luminance(hal_gfx_color_t c)
{
    uint8_t r, g, b;
    ref_unpack(c, &r, &g, &b);
    return (uint32_t)(r * 77u + g * 150u + b * 29u) >> 8;
}

static hal_gfx_color_t ref_tint_pixel(hal_gfx_color_t c,
                                      hal_gfx_color_t fg, hal_gfx_color_t bg)
{
    uint32_t l = ref_luminance(c);
    if (l == 0) return bg;
    if (l >= 255) return fg;

    uint8_t fr, fgc, fb, br, bgc, bb;
    ref_unpack(fg, &fr, &fgc, &fb);
    ref_unpack(bg, &br, &bgc, &bb);

    return HAL_GFX_ColorFromRGB(
        (uint8_t)(br + (((int32_t)fr - (int32_t)br) * (int32_t)l) / 255),
        (uint8_t)(bgc + (((int32_t)fgc - (int32_t)bgc) * (int32_t)l) / 255),
        (uint8_t)(bb + (((int32_t)fb - (int32_t)bb) * (int32_t)l) / 255));
}

/* ---- helper: compare one drawn 80x80 cell against the oracle ----------- */

static void compare_tint_cell(hal_gfx_color_t fg, hal_gfx_color_t bg,
                              long *compared, long *mismatches,
                              bool *lum_seen, unsigned *lum_distinct)
{
    for (int y = 0; y < TINT_H; ++y) {
        for (int x = 0; x < TINT_W; ++x) {
            hal_gfx_color_t src  = tint_src[(size_t)y * TINT_W + x];
            hal_gfx_color_t want = ref_tint_pixel(src, fg, bg);
            hal_gfx_color_t got  = g_fb[(size_t)y * FB_W + x];

            (*compared)++;
            if (got != want) (*mismatches)++;

            uint32_t l = ref_luminance(src);
            if (!lum_seen[l]) { lum_seen[l] = true; (*lum_distinct)++; }
        }
    }
}


static void test_tint_lut(void)
{
    section("tinted text: 256-entry LUT vs the per-pixel blend (Fix 3)");

    expect(font_engine_register(&font_tint) == true,
           "the 80x80 RGB565 tint font registers");

    HAL_GFX_ResetClip();

    /* Endpoints first, because they are the two branches the table has to
       reproduce without a blend: entry 0 is bg itself, entry 255 is fg. */
    const hal_gfx_color_t fg = (hal_gfx_color_t)0xF800;   /* red  */
    const hal_gfx_color_t bg = (hal_gfx_color_t)0x001F;   /* blue */
    tint_src[0] = 0x0000;
    tint_src[1] = 0xFFFF;
    fb_clear((hal_gfx_color_t)0x1234);
    font_engine_draw_text_scaled_tinted(0, 0, TINT_FONT_ID, TINT_H, fg, bg, "A");
    expect(g_fb[0] == bg && g_fb[1] == fg,
           "coverage 0 yields bg exactly and coverage 255 yields fg exactly");

    /* The (fg, bg) pairs: half hand-picked, half pseudo-random from a fixed
       seed so the run is reproducible. */
    static const hal_gfx_color_t fixed_pairs[][2] = {
        { 0xFFFF, 0x0000 },   /* white on black          */
        { 0x0000, 0xFFFF },   /* black on white          */
        { 0xF800, 0x001F },   /* red on blue             */
        { 0x001F, 0xF800 },   /* blue on red             */
        { 0x07E0, 0x0000 },   /* green on black          */
        { 0x0000, 0x0000 },   /* fg == bg: identity      */
        { 0xFFFF, 0xFFFF },   /* fg == bg: identity      */
        { 0x8410, 0xE71C },   /* grey on cream           */
        { 0xFFE0, 0x2104 },   /* yellow on maroon        */
        { 0x07FF, 0x7BEF },   /* cyan on grey            */
    };

    enum { FIXED_PAIRS = (int)(sizeof(fixed_pairs) / sizeof(fixed_pairs[0])) };
    enum { RANDOM_PAIRS = 6, TOTAL_PAIRS = FIXED_PAIRS + RANDOM_PAIRS };

    hal_gfx_color_t pair_list[TOTAL_PAIRS][2];
    for (int i = 0; i < FIXED_PAIRS; ++i) {
        pair_list[i][0] = fixed_pairs[i][0];
        pair_list[i][1] = fixed_pairs[i][1];
    }
    uint32_t seed = 0x2545F491u;
    for (int i = FIXED_PAIRS; i < TOTAL_PAIRS; ++i) {
        seed = seed * 1664525u + 1013904223u;
        pair_list[i][0] = (hal_gfx_color_t)(seed >> 8);
        seed = seed * 1664525u + 1013904223u;
        pair_list[i][1] = (hal_gfx_color_t)(seed >> 8);
    }

    long compared = 0;
    long mismatches = 0;
    bool lum_seen[256] = { false };
    unsigned lum_distinct = 0;

    const uint32_t cell = (uint32_t)TINT_W * TINT_H;

    for (int p = 0; p < TOTAL_PAIRS; ++p) {
        hal_gfx_color_t pfg = pair_list[p][0];
        hal_gfx_color_t pbg = pair_list[p][1];

        /* 65536 source values / 6400 per draw = 11 draws per pair. The last
           one runs past 0xFFFF and wraps, which just re-covers early values. */
        for (uint32_t base = 0; base < 0x10000u; base += cell) {
            for (uint32_t i = 0; i < cell; ++i) {
                tint_src[i] = (uint16_t)((base + i) & 0xFFFFu);
            }
            fb_clear((hal_gfx_color_t)0x1234);
            font_engine_draw_text_scaled_tinted(0, 0, TINT_FONT_ID, TINT_H,
                                                pfg, pbg, "A");
            compare_tint_cell(pfg, pbg, &compared, &mismatches,
                              lum_seen, &lum_distinct);
        }
    }

    printf("     %ld pixels compared over %d (fg,bg) pairs, %u distinct "
           "coverage values\n", compared, (int)TOTAL_PAIRS, lum_distinct);

    expect(mismatches == 0,
           "every pixel of a tinted draw is bit-identical to the deleted "
           "per-pixel blend, for all 65536 source values");
    expect(compared == (long)TOTAL_PAIRS * 11L * (long)cell,
           "the sweep covered all 65536 RGB565 source values for each pair");

    /* Not every one of the 256 entries can ever be indexed: the luma formula
       maps 65536 RGB565 values onto 255 of them (254 is unreachable). Derive
       that set from the same oracle instead of hard-coding the number, then
       require that every entry the table COULD serve was in fact compared. */
    bool reachable[256] = { false };
    unsigned reachable_count = 0;
    for (uint32_t v = 0; v < 0x10000u; ++v) {
        uint32_t l = ref_luminance((hal_gfx_color_t)v);
        if (!reachable[l]) { reachable[l] = true; reachable_count++; }
    }
    unsigned uncovered = 0;
    for (unsigned l = 0; l < 256u; ++l) {
        if (reachable[l] && !lum_seen[l]) uncovered++;
    }
    printf("     %u of the 256 coverage values are reachable by the luma "
           "formula; %u of those were exercised\n",
           reachable_count, reachable_count - uncovered);

    expect(uncovered == 0 && reachable[0] && reachable[255],
           "every coverage value the luma formula can produce was compared "
           "against the table, endpoints 0 and 255 included");
}


/* --------------------------------------------------------------------------
 * Phase 6: the non-tinted scaled path is untouched
 *
 * Fix 3 added the table next to the existing nearest-neighbour blit rather than
 * replacing it (DM_CMD_DRAW_TEXT_SCALED still uses this one), so its geometry
 * has to keep meaning what it did.
 * -------------------------------------------------------------------------- */

static void test_scaled_path(void)
{
    section("scaled (non-tinted) RGB565 path");

    for (int i = 0; i < TINT_W * TINT_H; ++i) {
        tint_src[i] = (uint16_t)((uint32_t)i * 7u);
    }

    HAL_GFX_ResetClip();
    fb_clear(SCENE_BG);

    int16_t end_x = -1;
    font_engine_draw_text_scaled(4, 6, TINT_FONT_ID, 40, "A", &end_x);

    /* 80 px wide at native_h 80 becomes 40 px at target_h 40. */
    expect(end_x == 4 + 40,
           "draw_text_scaled advances by the scaled width (4 -> 44)");

    hal_gfx_color_t want_00 = tint_src[0];
    hal_gfx_color_t want_39 = tint_src[(size_t)((39 * TINT_H) / 40) * TINT_W +
                                       ((39 * TINT_W) / 40)];
    expect(g_fb[(size_t)6 * FB_W + 4] == want_00 &&
               g_fb[(size_t)(6 + 39) * FB_W + (4 + 39)] == want_39,
           "the 2:1 downscale samples src[(0,0)] at the first cell and "
           "src[(78,78)] at the last");
}

/* --------------------------------------------------------------------------
 * Phase 5b: the same table and the same sampling at a scaled glyph size
 *
 * The sweep above runs at target_h == native_h (80), where dst_w == g->w == 80:
 * the column map is the identity, so nothing there can tell a map from no map.
 * At half height dst_w is 40 while g->w stays 80, so every destination column
 * picks a different source column and the map is the only thing deciding which.
 *
 * The expected pixel is built without re-deriving any formula: the NON-TINTED
 * scaled path is drawn first at the same size (its own geometry is pinned by
 * test_scaled_path() and is what DM_CMD_DRAW_TEXT_SCALED ships), the source it
 * samples is read back out of the framebuffer, and that value goes through
 * ref_tint_pixel(), the blend Fix 3 deleted.
 * -------------------------------------------------------------------------- */

#define TINT_HALF_H 40
#define TINT_HALF_W 40

static void compare_tint_cell_half(hal_gfx_color_t fg, hal_gfx_color_t bg,
                                   long *compared, long *mismatches)
{
    static hal_gfx_color_t sampled[TINT_HALF_W * TINT_HALF_H];

    HAL_GFX_ResetClip();

    /* (a) what the non-tinted scaled path samples at this size. */
    fb_clear(SCENE_BG);
    font_engine_draw_text_scaled(0, 0, TINT_FONT_ID, TINT_HALF_H, "A", NULL);
    for (int y = 0; y < TINT_HALF_H; ++y) {
        for (int x = 0; x < TINT_HALF_W; ++x) {
            sampled[(size_t)y * TINT_HALF_W + x] = g_fb[(size_t)y * FB_W + x];
        }
    }

    /* (b) the same cell, recoloured. */
    fb_clear(SCENE_BG);
    font_engine_draw_text_scaled_tinted(0, 0, TINT_FONT_ID, TINT_HALF_H,
                                        fg, bg, "A");
    for (int y = 0; y < TINT_HALF_H; ++y) {
        for (int x = 0; x < TINT_HALF_W; ++x) {
            hal_gfx_color_t want =
                ref_tint_pixel(sampled[(size_t)y * TINT_HALF_W + x], fg, bg);
            hal_gfx_color_t got = g_fb[(size_t)y * FB_W + x];
            (*compared)++;
            if (got != want) (*mismatches)++;
        }
    }
}

static void test_tint_scaled_size(void)
{
    section("tinted text: the hoisted column map at dst_w != g->w");

    static const hal_gfx_color_t pairs[][2] = {
        { 0xFFFF, 0x0000 },   /* white on black */
        { 0x0000, 0xFFFF },   /* black on white */
        { 0xF800, 0x001F },   /* red on blue    */
        { 0x8410, 0xE71C },   /* grey on cream  */
    };
    enum { PAIRS = (int)(sizeof(pairs) / sizeof(pairs[0])) };
    enum { WINDOWS = 65536 / (TINT_HALF_W * TINT_HALF_H) + 1 };   /* 41 */

    long compared = 0;
    long mismatches = 0;
    const uint32_t cell = (uint32_t)TINT_HALF_W * TINT_HALF_H;

    for (int p = 0; p < PAIRS; ++p) {
        for (uint32_t base = 0; base < 0x10000u; base += cell) {
            for (uint32_t i = 0; i < cell; ++i) {
                tint_src[i] = (uint16_t)((base + i) & 0xFFFFu);
            }
            compare_tint_cell_half(pairs[p][0], pairs[p][1],
                                   &compared, &mismatches);
        }
    }

    printf("     %ld pixels compared at %dx%d (dst_w %d vs g->w %d), %ld "
           "mismatches\n", compared, (int)TINT_HALF_W, (int)TINT_HALF_H,
           (int)TINT_HALF_W, (int)TINT_W, mismatches);

    expect(mismatches == 0,
           "a tinted draw at half height (dst_w 40, g->w 80) is bit-identical "
           "to the non-tinted sampling passed through the deleted per-pixel "
           "blend: hoisting sx into a column map changes no pixel");
    expect(compared == (long)PAIRS * (long)WINDOWS * (long)cell,
           "the scaled sweep ran a full 65536-value cycle for each of the 4 "
           "(fg, bg) pairs");
}


/* --------------------------------------------------------------------------
 * Phase 5c: the table persists between calls as storage only
 *
 * The 256-entry table is static (512 B) for the same reason s_tint_buf is --
 * the engine has a no-heap contract and its only caller is core1_task -- which
 * means it survives from one call to the next. That is only safe because it is
 * rebuilt at the top of every call; a build that rebuilt it lazily (only when
 * (fg, bg) happened to change, say) would leak one pair's colours into the next
 * draw. This drives two calls with different pairs back to back, then repeats
 * the first one, and requires every pixel of every call to match its own pair.
 * -------------------------------------------------------------------------- */

static void test_tint_sequential_pairs(void)
{
    section("tinted text: two calls with different (fg, bg) pairs");

    const hal_gfx_color_t fg_a = (hal_gfx_color_t)0xFFFF;
    const hal_gfx_color_t bg_a = (hal_gfx_color_t)0x0000;
    const hal_gfx_color_t fg_b = (hal_gfx_color_t)0xF800;
    const hal_gfx_color_t bg_b = (hal_gfx_color_t)0x001F;

    static hal_gfx_color_t first[TINT_W * TINT_H];

    for (int i = 0; i < TINT_W * TINT_H; ++i) {
        tint_src[i] = (uint16_t)((uint32_t)i * 37u);
    }

    HAL_GFX_ResetClip();

    /* Call 1: pair A. Keep the cell, not the framebuffer (it has a row stride). */
    fb_clear(SCENE_BG);
    font_engine_draw_text_scaled_tinted(0, 0, TINT_FONT_ID, TINT_H,
                                        fg_a, bg_a, "A");
    for (int y = 0; y < TINT_H; ++y) {
        for (int x = 0; x < TINT_W; ++x) {
            first[(size_t)y * TINT_W + x] = g_fb[(size_t)y * FB_W + x];
        }
    }

    /* Call 2: pair B. Every pixel must be B's, none of it A's. */
    fb_clear(SCENE_BG);
    font_engine_draw_text_scaled_tinted(0, 0, TINT_FONT_ID, TINT_H,
                                        fg_b, bg_b, "A");
    long b_bad = 0;
    for (int y = 0; y < TINT_H; ++y) {
        for (int x = 0; x < TINT_W; ++x) {
            hal_gfx_color_t want =
                ref_tint_pixel(tint_src[(size_t)y * TINT_W + x], fg_b, bg_b);
            if (g_fb[(size_t)y * FB_W + x] != want) b_bad++;
        }
    }

    /* Call 3: pair A again. Same pixels as call 1, and still A's. */
    fb_clear(SCENE_BG);
    font_engine_draw_text_scaled_tinted(0, 0, TINT_FONT_ID, TINT_H,
                                        fg_a, bg_a, "A");
    long a_bad_ref = 0;
    long a_diff_first = 0;
    for (int y = 0; y < TINT_H; ++y) {
        for (int x = 0; x < TINT_W; ++x) {
            size_t i = (size_t)y * TINT_W + x;
            hal_gfx_color_t got = g_fb[(size_t)y * FB_W + x];
            if (got != ref_tint_pixel(tint_src[i], fg_a, bg_a)) a_bad_ref++;
            if (got != first[i]) a_diff_first++;
        }
    }

    printf("     call2 mismatches %ld, call3 vs pair A %ld, call3 vs call1 "
           "%ld\n", b_bad, a_bad_ref, a_diff_first);

    expect(b_bad == 0,
           "a call with a different (fg, bg) pair is that pair's blend exactly: "
           "the static table, rebuilt per call, leaks nothing");
    expect(a_bad_ref == 0 && a_diff_first == 0,
           "repeating the first pair after a different one reproduces it pixel "
           "for pixel");
}

/* --------------------------------------------------------------------------
 * HAL_GFX failure counters -- the evidence display_manager's recovery reads
 *
 * hal_gfx used to discard every hal_status_t the router returned; it now folds
 * each one into a run length, a lifetime count and a last error. The RECOVERY
 * POLICY is not tested here and cannot be: it lives in display_manager.c
 * (Deinit -> Init -> HAL_GFX_Init at DM_RECOVERY_FAIL_THRESHOLD, the
 * 1 s -> 30 s backoff ladder, and the panel-generation counter the producer
 * watches), and that file needs FreeRTOS queues, a task to run on and a real
 * router. This suite does not compile display_manager.c. What is checked below
 * is only the input to that policy -- that the counters say exactly what the
 * router said.
 * -------------------------------------------------------------------------- */
static void test_gfx_failure_counters(void)
{
    section("HAL_GFX failure counters (input to the recovery policy)");

    const uint32_t k_n = DM_RECOVERY_FAIL_THRESHOLD;   /* the same 8 the policy uses */

    HAL_GFX_ResetClip();
    HAL_GFX_ClearFailureState();
    g_router_fail = false;

    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
           HAL_GFX_GetFailureCount() == 0 &&
           HAL_GFX_GetLastError() == 0,
           "a cleared state reads run 0, lifetime 0, last error 0");

    /* One failure: all three counters move together, and the status survives as
       an int (HAL_ERR_BUS is -2; HAL_OK is 0, which is why 0 can mean "none"). */
    g_router_fail    = true;
    g_router_fail_st = HAL_ERR_BUS;
    HAL_GFX_DrawPixel(5, 5, HAL_GFX_ColorFromRGB(0, 0, 0));
    expect(HAL_GFX_GetConsecutiveFailures() == 1 &&
           HAL_GFX_GetFailureCount() == 1 &&
           HAL_GFX_GetLastError() == (int)HAL_ERR_BUS,
           "one failed router call moves the run, the lifetime count and the "
           "last error together (status kept as -2, not swallowed)");

    /* A success ends the run but does not rewrite history. */
    g_router_fail = false;
    HAL_GFX_DrawPixel(5, 5, HAL_GFX_ColorFromRGB(0, 0, 0));
    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
           HAL_GFX_GetFailureCount() == 1,
           "a successful router call resets the run to 0 and leaves the lifetime "
           "count at 1");

    /* N-1 failures do not reach the threshold; the Nth does. That is the whole
       detection rule: a run of 8 with no success between them. */
    HAL_GFX_ClearFailureState();
    g_router_fail    = true;
    g_router_fail_st = HAL_ERR_DEV;
    for (uint32_t i = 0; i + 1 < k_n; ++i) {
        HAL_GFX_DrawPixel(0, 0, HAL_GFX_ColorFromRGB(0, 0, 0));
    }
    expect(HAL_GFX_GetConsecutiveFailures() == k_n - 1 &&
           HAL_GFX_GetConsecutiveFailures() < DM_RECOVERY_FAIL_THRESHOLD,
           "N-1 consecutive failures stop one short of the recovery threshold");

    HAL_GFX_DrawPixel(0, 0, HAL_GFX_ColorFromRGB(0, 0, 0));
    expect(HAL_GFX_GetConsecutiveFailures() == k_n &&
           HAL_GFX_GetConsecutiveFailures() >= DM_RECOVERY_FAIL_THRESHOLD,
           "the Nth consecutive failure reaches it");

    expect(HAL_GFX_GetLastError() == (int)HAL_ERR_DEV &&
           HAL_GFX_GetFailureCount() == k_n,
           "after the run the last error is the most recent status and the "
           "lifetime count is N");

    /* Capture covers fill and blit, not only the single-pixel path: one fill
       plus a 2x2 blit. The blit is now ONE rect call rather than two BlitRow
       calls, so the run grows by two in total, not by three. */
    HAL_GFX_FillRect(0, 0, 4, 4, HAL_GFX_ColorFromRGB(0, 0, 0));
    const bool fill_counted = (HAL_GFX_GetConsecutiveFailures() == k_n + 1);
    static const hal_gfx_color_t k_px[4] = { 0, 0, 0, 0 };
    HAL_GFX_Blit(k_px, 2, 2, 0, 0, 0, 0, 2, 2);
    expect(fill_counted && HAL_GFX_GetConsecutiveFailures() == k_n + 2,
           "FillRect and the blit are captured too: the 2x2 blit is one router "
           "call, so the run grows by one, not by one per row");

    /* A different status replaces the last error without breaking the run. */
    g_router_fail_st = HAL_ERR_INIT;
    HAL_GFX_DrawPixel(0, 0, HAL_GFX_ColorFromRGB(0, 0, 0));
    expect(HAL_GFX_GetLastError() == (int)HAL_ERR_INIT &&
           HAL_GFX_GetConsecutiveFailures() == k_n + 3 &&
           HAL_GFX_GetFailureCount() == k_n + 3,
           "a new status replaces the last error and the run keeps counting");

    /* ClearFailureState is what display_manager calls after a re-init succeeded:
       it must zero everything, because the next frame's run is about the new
       panel, not the one that failed. */
    HAL_GFX_ClearFailureState();
    g_router_fail = false;
    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
           HAL_GFX_GetFailureCount() == 0 &&
           HAL_GFX_GetLastError() == 0,
           "ClearFailureState zeroes the run, the lifetime count and the last "
           "error");
}

/* --------------------------------------------------------------------------
 * HAL_GFX_EverDrawn -- the recovery precondition
 *
 * Same seam as the counters above, and the same limit: this checks the INPUT to
 * display_manager's policy, not the policy. The guard that consumes it
 * (dm_recover_panel_if_needed, "never drawn -> do not recover") lives in
 * display_manager.c, which this suite does not compile -- it needs FreeRTOS
 * queues, a task to run on and a real router -- so the guard itself has NO host
 * coverage. What can be checked here is that the bit says exactly what the
 * router answered: set by a success, untouched by a failure, cleared by the call
 * display_manager makes after a re-init.
 *
 * The static initialiser (a process that has never drawn reads false) cannot be
 * observed after the drawing tests above have run; the reset below is the same
 * state reached the same way a re-init reaches it, and the stickiness check is
 * the property that matters.
 *
 * What this does NOT model is the re-arm: a re-init's own full-screen clear is a
 * backend-internal RAMWR, never a routed call, so it cannot set the bit here or
 * on the device. Recovery is re-armed by the repaint that follows it, and that
 * first successful routed draw is the same `FillRect`/`DrawPixel` case checked
 * below.
 * -------------------------------------------------------------------------- */
static void test_gfx_ever_drawn(void)
{
    section("HAL_GFX_EverDrawn (precondition for the recovery policy)");

    const uint32_t        k_n = DM_RECOVERY_FAIL_THRESHOLD;
    const hal_gfx_color_t k_c = HAL_GFX_ColorFromRGB(0, 0, 0);

    /* The state a successful re-init leaves: counters zero, nothing known about
       this incarnation of the panel until it draws. */
    HAL_GFX_ClearFailureState();
    g_router_fail = false;
    expect(!HAL_GFX_EverDrawn(),
           "a cleared state reads EverDrawn false -- a fresh incarnation of the "
           "panel has not drawn yet");

    /* One successful routed draw is the whole qualification. */
    HAL_GFX_DrawPixel(1, 1, k_c);
    expect(HAL_GFX_EverDrawn(),
           "one successful routed draw sets EverDrawn: the panel has answered");

    /* A failure afterwards must not un-draw it -- otherwise a wedged panel would
       look exactly like a backend that never worked, and lose its recovery. */
    g_router_fail    = true;
    g_router_fail_st = HAL_ERR_DEV;
    HAL_GFX_DrawPixel(1, 1, k_c);
    expect(HAL_GFX_EverDrawn() && HAL_GFX_GetConsecutiveFailures() == 1,
           "a following failure leaves it set: losing the panel does not "
           "un-draw the frames that already reached it");

    /* Every capture point counts, not only the pixel path: the fill route sets
       it too (same one-line note in gfx_note_status, four callers). */
    HAL_GFX_ClearFailureState();
    g_router_fail = false;
    HAL_GFX_FillRect(0, 0, 4, 4, k_c);
    expect(HAL_GFX_EverDrawn(),
           "a successful FillRect sets it too -- the bit is per routed success, "
           "not per DrawPixel");

    /* display_manager's re-init path: clear, then a panel that never draws
       again. The policy input has to say "do not recover". */
    HAL_GFX_ClearFailureState();
    expect(!HAL_GFX_EverDrawn(),
           "ClearFailureState clears it again: the next verdict is about the new "
           "panel, not the one that failed");

    g_router_fail    = true;
    g_router_fail_st = HAL_ERR_DEV;
    for (uint32_t i = 0; i < k_n; ++i) {
        HAL_GFX_DrawPixel(0, 0, k_c);
    }
    expect(!HAL_GFX_EverDrawn() &&
           HAL_GFX_GetConsecutiveFailures() >= DM_RECOVERY_FAIL_THRESHOLD,
           "N consecutive failures with no prior success leave it false: the "
           "threshold is crossed but the policy input says do not recover");

    HAL_GFX_ClearFailureState();
    g_router_fail = false;
}

/* --------------------------------------------------------------------------
 * Bench fault injection -- the two halves of the contract
 *
 * An absent panel does NOT produce router errors (see hal_gfx.h), which is why
 * this hook exists: without it the recovery path cannot be reached on a bench at
 * all. Two different properties matter, and only one of them is visible in each
 * build:
 *
 *   default build -- the hook does not exist. That is a link-time property, so
 *                    the proof is the nm check in the Makefile; what is checked
 *                    here is the corollary: a default build never starts with a
 *                    failure state, so nothing can fake the run the policy reads.
 *   inject build  -- the injected state must be indistinguishable from real
 *                    failures: same run, same lifetime count, same last error,
 *                    same threshold crossing, same reset-on-success.
 * -------------------------------------------------------------------------- */
#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)
static void test_gfx_injected_failures(void)
{
    section("bench fault injection (CHRONOLINK_DEBUG_FORCE_PANEL_FAULT build)");

    const uint32_t k_n = DM_RECOVERY_FAIL_THRESHOLD;
    const hal_gfx_color_t k_c = HAL_GFX_ColorFromRGB(0, 0, 0);

    /* Reference: N real router failures, exactly what a wedged panel produces. */
    HAL_GFX_ClearFailureState();
    g_router_fail    = true;
    g_router_fail_st = HAL_ERR_DEV;
    for (uint32_t i = 0; i < k_n; ++i) {
        HAL_GFX_DrawPixel(0, 0, k_c);
    }
    const uint32_t real_run   = HAL_GFX_GetConsecutiveFailures();
    const uint32_t real_total = HAL_GFX_GetFailureCount();
    const int      real_err   = HAL_GFX_GetLastError();
    g_router_fail = false;

    expect(real_run == k_n && real_err == (int)HAL_ERR_DEV,
           "reference: N real failures leave a run of N and the router's status");

    /* Injection produces the same state with no router involved. */
    HAL_GFX_ClearFailureState();
    HAL_GFX_InjectFailures(k_n);
    expect(HAL_GFX_GetConsecutiveFailures() == real_run &&
           HAL_GFX_GetFailureCount()        == real_total &&
           HAL_GFX_GetLastError()           == real_err,
           "an injected run of N is identical to N real failures -- run, lifetime "
           "count and last error all match");

    expect(HAL_GFX_GetConsecutiveFailures() >= DM_RECOVERY_FAIL_THRESHOLD,
           "the injected run reaches the threshold display_manager acts on, so its "
           "boot hook really drives the policy");

    /* The same reset-on-success rule: a working call ends the run and does not
       rewrite the lifetime count, exactly as after a real run. */
    HAL_GFX_DrawPixel(1, 1, k_c);
    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
           HAL_GFX_GetFailureCount() == real_total,
           "one successful router call resets an injected run to 0 and leaves the "
           "lifetime count at N, as it does after real failures");

    /* A simulated state, not an event log: injecting 3 over a run of 6 reads 3. */
    HAL_GFX_InjectFailures(6);
    HAL_GFX_InjectFailures(3);
    expect(HAL_GFX_GetConsecutiveFailures() == 3,
           "injection SETS the run (3 over a run of 6 reads 3) -- the caller is "
           "simulating a state, not appending events");

    /* n == 0 re-arms the policy without hiding the evidence. */
    HAL_GFX_InjectFailures(k_n);
    const uint32_t before_zero = HAL_GFX_GetFailureCount();
    const int      err_before  = HAL_GFX_GetLastError();
    HAL_GFX_InjectFailures(0);
    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
           HAL_GFX_GetFailureCount() == before_zero &&
           HAL_GFX_GetLastError() == err_before,
           "InjectFailures(0) clears the run only, keeping the lifetime count and "
           "the last error");

    HAL_GFX_ClearFailureState();
}
#else
static void test_gfx_injection_not_built_in(void)
{
    section("fault injection is absent from a default build");

    HAL_GFX_ClearFailureState();
    HAL_GFX_Init();
    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
           HAL_GFX_GetFailureCount() == 0 &&
           HAL_GFX_GetLastError() == 0,
           "a default build starts with no failure state, so nothing can fake the "
           "run the recovery policy reads");

    /* The only writer of the counters is a router call, and a working router
       cannot move them. (The stronger statement -- that HAL_GFX_InjectFailures
       is not even in the binary -- is a link-time property: see the nm check in
       the Makefile and the #if around the declaration in hal_gfx.h.) */
    for (int i = 0; i < 16; ++i) {
        HAL_GFX_DrawPixel((int16_t)i, 0, HAL_GFX_ColorFromRGB(0, 0, 0));
    }
    expect(HAL_GFX_GetConsecutiveFailures() == 0 &&
           HAL_GFX_GetFailureCount() == 0 &&
           HAL_GFX_GetLastError() == 0,
           "16 successful router calls leave run, lifetime count and last error "
           "at 0");
}
#endif

/* --------------------------------------------------------------------------
 * main
 * -------------------------------------------------------------------------- */

int main(void)
{
    printf("gfx/font hot-path host tests (ST7796S fill, glyph geometry, tint\n"
           "LUT, clipping) -- no hardware, no ESP-IDF\n");

#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)
    printf("build: CHRONOLINK_DEBUG_FORCE_PANEL_FAULT -- bench fault injection ON\n");
#else
    printf("build: default -- bench fault injection compiled out\n");
#endif

    /* The GFX layer queries the router for the panel size and installs the
       initial clip rect. */
    HAL_GFX_Init();

    test_rgb565_round_trip();
    test_st7796s_fill();
    test_st7796s_blit_rect();
    test_fill_store_count();
    test_fill_scratch_replacement();
    test_fill_cache_after_deinit();
    test_chunk_config_wiring();
    test_clipping();
    test_clip_edges();
    test_gfx_blit_rect();
    test_gfx_blit_rect_absent();
    test_font_glyph_geometry();
    test_tint_lut();
    test_tint_scaled_size();
    test_tint_sequential_pairs();
    test_scaled_path();
    test_gfx_failure_counters();
    test_gfx_ever_drawn();

#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)
    test_gfx_injected_failures();
#else
    test_gfx_injection_not_built_in();
#endif

    printf("\n%d checks, %d failed\n", g_checks, fails);
    return fails == 0 ? 0 : 1;
}

