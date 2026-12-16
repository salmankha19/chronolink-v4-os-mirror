/*
 * hal_display_st7796s.c
 *
 * Robust ST7796S 320x480 TFT LCD driver for ChronoLink V4 OS
 *
 * Key safety and performance features
 *  - DMA-safe SPI transfers (heap_caps_malloc with MALLOC_CAP_DMA)
 *  - Chunked transfers for fills and clears
 *  - Correct RGB24 -> RGB565 conversion
 *  - Init sequence checks and ID read option
 *  - Deinit turns display off and backlight off
 *
 * Ensure board_pins.h defines BOARD_LCD_CS, BOARD_LCD_DC, BOARD_LCD_RST,
 * BOARD_LCD_BL, PDL_PIN_SPI_MOSI, PDL_PIN_SPI_MISO, PDL_PIN_SPI_SCLK as GPIO numbers.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal.h"
#include "hal_display.h"
#include "hal_display_st7796s.h"
#include "hal_spi.h"
#include "board_pins.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_err.h"
#include "sdkconfig.h"
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

static const char *TAG = "HAL_ST7796S";

/* --------------------------------------------------------------------------
 * Configurable defaults
 *
 * Each macro below is derived from its Kconfig symbol (menu "ST7796S Driver",
 * components/chronolink_hal/Kconfig) and can still be pre-defined by a board
 * header or a build flag, which wins. When the symbol is absent -- a build that
 * does not select CHRONOLINK_HAL_DISPLAY_BACKEND_ST7796S, which hides that menu
 * -- the historical literal is used, so a build that does not use this panel is
 * unaffected.
 *
 * THIS DERIVATION IS THE ONLY ROUTE. Until 2026-12-08 the HAL CMakeLists.txt
 * also passed the same five settings as private -D defines
 * (ST7796S_DMA_CHUNK_BYTES=8192, ...); because a -D is expanded before the
 * source is preprocessed, it made this block dead code in the firmware build and
 * live only in the host suite. That block was deleted after a value-equivalence
 * proof (docs/STATUS.md, "Kconfig audit"), leaving one source, one resolution
 * point and one route (docs/CONFIGURATION_RULES.md section 1).
 *
 * The literal is the last fallback for a build with no configuration at all.
 * Known issue 19 was reported as "the Kconfig menu is dead": it was not, but
 * nothing outside the firmware build could take the CMake route, and nothing
 * checked that a value actually arrived. The host suite now does -- see
 * test_chunk_config_wiring() in gfx_font_host_tests.
 * -------------------------------------------------------------------------- */

/* 1 = SPI1, 2 = SPI2 (HSPI), 3 = SPI3 (VSPI); anything else keeps SPI2. */
#ifndef ST7796S_SPI_HOST
#  if defined(CONFIG_CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM) && \
      (CONFIG_CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM == 1)
#    define ST7796S_SPI_HOST SPI1_HOST
#  elif defined(CONFIG_CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM) && \
        (CONFIG_CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM == 3)
#    define ST7796S_SPI_HOST SPI3_HOST
#  else
#    define ST7796S_SPI_HOST SPI2_HOST
#  endif
#endif

#ifndef ST7796S_SPI_CLOCK_HZ
#  ifdef CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ
#    define ST7796S_SPI_CLOCK_HZ (CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ * 1000000)
#  else
#    define ST7796S_SPI_CLOCK_HZ (20 * 1000 * 1000) /* 20 MHz default */
#  endif
#endif

#ifndef ST7796S_DMA_CHUNK_BYTES
#  ifdef CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB
#    define ST7796S_DMA_CHUNK_BYTES (CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB * 1024)
#  else
#    define ST7796S_DMA_CHUNK_BYTES (8 * 1024) /* 8 KB chunk */
#  endif
#endif

/* Pixels one full DMA chunk carries (RGB565: 2 bytes per pixel). Follows the
   chunk macro, so raising CONFIG_..._DMA_CHUNK_KB moves the fill loop's write
   bound and its clamp with it -- nothing here is special-cased. */
#define FILL_CHUNK_PIXELS (ST7796S_DMA_CHUNK_BYTES / 2)

/* Panel size: hal_display_st7796s.h owns ST7796S_WIDTH/ST7796S_HEIGHT (it
   derives them from CONFIG_..._WIDTH/_HEIGHT and is included above), so these
   are only a last-resort fallback for a translation unit that somehow got here
   without that header. */
#ifndef ST7796S_WIDTH
#define ST7796S_WIDTH 320
#endif

#ifndef ST7796S_HEIGHT
#define ST7796S_HEIGHT 480
#endif

/* One whole chunk goes to the bus per transfer, and the shared bus is created
   with HAL_SPI_MAX_TRANSFER_SZ (hal_spi.h). A chunk above that cap would be
   rejected at transfer time with a confusing ESP_ERR_INVALID_ARG deep in
   spi_master, so refuse to compile instead of shipping that pair. The runtime
   check in st7796s_spi_init() stays as well: it covers a bus created by
   someone else with a smaller cap than the header says. */
_Static_assert(ST7796S_DMA_CHUNK_BYTES <= HAL_SPI_MAX_TRANSFER_SZ,
               "ST7796S_DMA_CHUNK_BYTES exceeds HAL_SPI_MAX_TRANSFER_SZ: raise "
               "HAL_SPI_MAX_TRANSFER_SZ in hal_spi.h, or lower "
               "CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB");


#define ST7796S_COLMOD_RGB565 0x55

/* --------------------------------------------------------------------------
 * Orientation: panel-native geometry vs display frame
 *
 * Two facts, and only one of them changes with the case (docs/CONFIGURATION_
 * RULES.md section 2):
 *
 *  - PANEL-NATIVE geometry is ST7796S_WIDTH x ST7796S_HEIGHT (320x480, Kconfig
 *    via hal_display_st7796s.h). It is the glass's own scan frame -- what
 *    MADCTL 0x48 (MX | BGR) addresses -- and it stays 320x480 on every board.
 *  - DISPLAY FRAME geometry is ST7796S_FRAME_W x ST7796S_FRAME_H: what the rest
 *    of the firmware draws in, what this driver clips against and programs its
 *    address windows with, and what the two GetWidth/GetHeight accessors return.
 *
 * A board whose glass is mounted rotated declares that fixed board fact in its
 * own pdl_pins_<board>.h, next to its pins and PDL_HAS_* flags:
 *
 *     #define PDL_DISPLAY_ORIENTATION_LANDSCAPE 1      (pdl_pins_es3c40p.h)
 *
 * It reaches this file through board_pins.h -> pdl_pins.h (included above),
 * never through Kconfig and never through a build flag: the board is chosen by
 * the -D BOARD_* flag and a Kconfig default cannot follow it (docs/boards.md).
 * A board header that does not define it stays panel-native.
 *
 * With MV (bit 5) set the ST7796S swaps its address space, so the display frame
 * is the panel-native pair transposed -- 480 x 320 on the ES3C40P rig. MV comes
 * from the MADCTL table below and ST7796S_FRAME_W/H from the same #if, so the
 * two cannot disagree: the _Static_assert under the #if fails the build if the
 * active row does not carry the bit that transposes the frame.
 *
 * MADCTL is not a literal at a write site. kSt7796sOrientMadctl is the one place
 * a MADCTL byte is stated; ST7796S_ORIENT_ROW picks the row, and both the init
 * sequence and the cached value read it through ST7796S_DEFAULT_MADCTL.
 *
 * The rig row comes from the bench: POST /debug/panel on single_mcu_rig_test
 * (docs/bringup.md "ES3C40P orientation: landscape display frame"). The probe
 * of 2026-12-16 established that MV=1 swaps the controller's address space and
 * the panel accepts it, and that BGR (bit 3) keeps the face's colours right, so
 * both stay. The second pass the same day settled the MX/MY pair: with MV set
 * the controller exchanges the axes, so the horizontal address order is MY and
 * the vertical is MX. The seeded 0x68 (MX | MV | BGR) filled the 480x320 glass
 * but drew it horizontally mirrored with the vertical correct; 0xE8
 * (MY | MX | MV | BGR) is upright and unmirrored. Changing the answer is a row
 * edit, never a call-site edit, and never re-derives the frame from the byte.
 * -------------------------------------------------------------------------- */
#define ST7796S_MADCTL_MY   0x80u   /* row address order    */
#define ST7796S_MADCTL_MX   0x40u   /* column address order */
#define ST7796S_MADCTL_MV   0x20u   /* row/column exchange  */
#define ST7796S_MADCTL_BGR  0x08u   /* BGR panel order      */

#define ST7796S_ORIENT_NATIVE     0u   /* panel-native: MV clear          */
#define ST7796S_ORIENT_LANDSCAPE  1u   /* MV set: the frame is transposed */

#define ST7796S_MADCTL_NATIVE     (ST7796S_MADCTL_MX | ST7796S_MADCTL_BGR)
/* Landscape = MY | MX | MV | BGR (0xE8). MV transposes the frame; with MV set
   the horizontal address order is MY and the vertical is MX, so both are set:
   the seeded MX-only row (0x68 = MX | MV | BGR) filled the glass but drew it
   horizontally mirrored. Measured on the rig 2026-12-16 (second bench pass). */
#define ST7796S_MADCTL_LANDSCAPE  (ST7796S_MADCTL_MY | ST7796S_MADCTL_MX | ST7796S_MADCTL_MV | ST7796S_MADCTL_BGR)

#if defined(PDL_DISPLAY_ORIENTATION_LANDSCAPE) && (PDL_DISPLAY_ORIENTATION_LANDSCAPE)
#  define ST7796S_ORIENT_ROW ST7796S_ORIENT_LANDSCAPE
#  define ST7796S_FRAME_W    ST7796S_HEIGHT   /* MV set: the axes are transposed */
#  define ST7796S_FRAME_H    ST7796S_WIDTH
#else
#  define ST7796S_ORIENT_ROW ST7796S_ORIENT_NATIVE
#  define ST7796S_FRAME_W    ST7796S_WIDTH
#  define ST7796S_FRAME_H    ST7796S_HEIGHT
#endif

#if ST7796S_ORIENT_ROW == ST7796S_ORIENT_LANDSCAPE
_Static_assert((ST7796S_MADCTL_LANDSCAPE & ST7796S_MADCTL_MV) != 0,
               "landscape row must set MV: MV is what transposes ST7796S_FRAME_W/H");
#else
_Static_assert((ST7796S_MADCTL_NATIVE & ST7796S_MADCTL_MV) == 0,
               "native row must leave MV clear: ST7796S_FRAME_W/H equal the panel-native size");
#endif

/* The orientation table: row = ST7796S_ORIENT_ROW; nothing else states a byte. */
static const uint8_t kSt7796sOrientMadctl[] = {
    [ST7796S_ORIENT_NATIVE]    = ST7796S_MADCTL_NATIVE,
    [ST7796S_ORIENT_LANDSCAPE] = ST7796S_MADCTL_LANDSCAPE,
};

#define ST7796S_DEFAULT_MADCTL (kSt7796sOrientMadctl[ST7796S_ORIENT_ROW])

/* --------------------------------------------------------------------------
 * ST7796S commands used
 * -------------------------------------------------------------------------- */
#define ST7796S_SWRESET   0x01
#define ST7796S_SLPOUT    0x11
#define ST7796S_NORON     0x13
#define ST7796S_DISPON    0x29
#define ST7796S_CASET     0x2A
#define ST7796S_RASET     0x2B
#define ST7796S_RAMWR     0x2C
#define ST7796S_MADCTL    0x36
#define ST7796S_COLMOD    0x3A
#define ST7796S_INVON     0x21
#define ST7796S_FRMCTR1   0xB1
#define ST7796S_INVCTR    0xB4
#define ST7796S_PWCTR1    0xC0
#define ST7796S_PWCTR2    0xC1
#define ST7796S_PWCTR3    0xC2
#define ST7796S_VMCTR1    0xC5
#define ST7796S_VMCTR2    0xC6
#define ST7796S_GMCTRP1   0xE0
#define ST7796S_GMCTRN1   0xE1
#define ST7796S_CSCON     0xF0  /* Command Set Control (extension enable) */
#define ST7796S_DISFUNC   0xB6  /* Display Function Control */
#define ST7796S_DOCA      0xE8  /* Display Output Ctrl Adjust */
#define ST7796S_RDDID     0x04
#define ST7796S_VSCRDEF   0x33  /* Vertical Scrolling Definition */
#define ST7796S_VSCSAD    0x37  /* Vertical Scroll Start Address */

/* --------------------------------------------------------------------------
 * Internal state
 * -------------------------------------------------------------------------- */
static spi_device_handle_t st7796s_spi = NULL;
static bool st7796s_initialized = false;
static uint16_t st7796s_win_x1 = 0;
static uint16_t st7796s_win_y1 = 0;
static uint16_t st7796s_win_x2 = ST7796S_FRAME_W - 1;
static uint16_t st7796s_win_y2 = ST7796S_FRAME_H - 1;

/* 0xFF = no MADCTL written yet; the init sequence stores the orientation row
   (ST7796S_DEFAULT_MADCTL). The initialiser is a non-zero constant on purpose:
   it keeps the byte in .data, so the V4 image layout is untouched by the table
   lookup -- the same byte the literal 0x48 used to occupy. */
static uint8_t st7796s_current_madctl = 0xFF;

/* Shared DMA scratch buffer, used by the init sequence's clear, Fill, FillRect,
   BlitRow and BlitRect.
   All access is serialized by the router's display mutex, so a
   second caller cannot stomp the buffer mid-transfer. (An earlier
   comment claimed this buffer was "only for fills/clears, never
   reused for arbitrary transfers" -- that was wrong; BlitRow uses
   it too, and the mutex is what makes it safe.)

   The mutex stops a data race, not a design violation. It lets each caller
   finish a whole call, so a second *drawing* task would interleave its chunks
   with the pump's and tear the frame -- and font_engine's static tint table
   (512 B, "one consumer (core1_task), no lock", font_engine.c) would be rebuilt
   underneath it. The contract is one drawing task: the display pump in
   core1_task, via display_manager. Test-hook builds assert it below. */
static uint8_t *st7796s_fill_dma_buf = NULL;
static size_t st7796s_fill_dma_bytes = 0;

#ifdef CHRONOLINK_TEST_HOOKS
/* Scratch ownership, test-hook builds only: -DCHRONOLINK_TEST_HOOKS=1, i.e.
   [env:single_mcu_test] in platformio.ini, plus the host suite's CFLAGS.
   Claimed on first use and re-claimed after every hand-off, so what is checked
   is the contract as stated -- one consumer AT A TIME -- rather than "one task
   for ever":
     - Deinit() releases it, because the block it described is about to go;
     - Init() releases it as well, because its full-panel clear runs on the boot
       task (HAL_Init() -> HAL_Display_Init(), before core_os_start() creates
       core1_task). Without that second hand-off the boot clear would pin the
       owner to the boot task and the first rendered frame would trip this
       assert on every boot -- a guaranteed false positive, which would make the
       check worthless.
   A violation means a second drawing task was added. It is worth a panic in the
   test-hook image: the visible symptom otherwise is a torn or half-painted face,
   which reads as a panel fault and is expensive to trace back to its cause.
   Costs nothing when CHRONOLINK_TEST_HOOKS is undefined -- the production
   [env:single_mcu] image: the block, the handle store and both helpers are
   preprocessed away. That gate, and not NDEBUG, is deliberate: ESP-IDF 6 defines
   NDEBUG in no build, so an NDEBUG gate silently ships the assert in every image,
   whereas CHRONOLINK_TEST_HOOKS is the project's one "testing or debugging"
   switch (platformio.ini:34, never in [env:single_mcu]). */
static TaskHandle_t s_scratch_owner = NULL;

/* Called by every function that reads, writes, allocates or frees the scratch,
   before it first touches it. */
static void st7796s_scratch_claim(void)
{
    TaskHandle_t current = xTaskGetCurrentTaskHandle();
    if (s_scratch_owner == NULL) {
        s_scratch_owner = current;      /* first use records the owner */
    }
    assert(s_scratch_owner == current);
}

/* Hand the scratch back; the next claim records a new owner. */
static void st7796s_scratch_release(void)
{
    s_scratch_owner = NULL;
}

/* Probe log for the POST /debug/panel probes, test-hook builds only.
   While a probe runs, s_probe_log points at its report and the three send
   helpers below append to it: every command byte in wire order, the payload
   byte count, and the last address window programmed. That is the whole point
   of the endpoint -- the report is what the bus saw, not what the probe meant
   to send. NULL in normal operation (and in the production image the three
   helpers do not exist at all), so the send path stays what it was. */
static st7796s_probe_report_t *s_probe_log = NULL;

static void st7796s_probe_log_cmd(uint8_t cmd)
{
    if (!s_probe_log) return;
    if (s_probe_log->cmd_count < ST7796S_PROBE_MAX_CMDS) {
        s_probe_log->cmds[s_probe_log->cmd_count++] = cmd;
    }
}

static void st7796s_probe_log_data(size_t len)
{
    if (!s_probe_log) return;
    s_probe_log->data_bytes += (uint32_t)len;
}

static void st7796s_probe_log_window(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    if (!s_probe_log) return;
    s_probe_log->x1 = x1;
    s_probe_log->y1 = y1;
    s_probe_log->x2 = x2;
    s_probe_log->y2 = y2;
}
#else
/* Production: the call sites stay in the source and cost nothing. */
#define st7796s_scratch_claim()   ((void)0)
#define st7796s_scratch_release() ((void)0)
#define st7796s_probe_log_cmd(c)             ((void)0)
#define st7796s_probe_log_data(n)            ((void)0)
#define st7796s_probe_log_window(a, b, c, d) ((void)0)
#endif

/* --------------------------------------------------------------------------
 * Static const gamma tables to keep in flash
 * -------------------------------------------------------------------------- */
static const uint8_t gamma_pos[14] = {
    0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F,
    0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B
};

static const uint8_t gamma_neg[14] = {
    0xE0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2B,
    0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B
};

/* --------------------------------------------------------------------------
 * Helpers
 * -------------------------------------------------------------------------- */
static hal_status_t map_esp_err(esp_err_t e)
{
    if (e == ESP_OK) return HAL_OK;
    if (e == ESP_ERR_NO_MEM) return HAL_ERR_INIT;
    if (e == ESP_ERR_INVALID_STATE) return HAL_ERR_INIT;
    if (e == ESP_ERR_INVALID_ARG) return HAL_ERR_DEV;
    if (e == ESP_ERR_TIMEOUT) return HAL_ERR_BUS;
    return HAL_ERR_DEV;
}

static inline uint16_t rgb24_to_rgb565(uint32_t color)
{
    uint8_t r = (color >> 16) & 0xFF;
    uint8_t g = (color >> 8) & 0xFF;
    uint8_t b = color & 0xFF;
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Validate GPIO macros at compile time where possible */
#if defined(BOARD_LCD_DC) && (BOARD_LCD_DC < 0 || BOARD_LCD_DC > 63)
#error "BOARD_LCD_DC out of valid GPIO range"
#endif

/* Runtime-safe setter for DC pin */
#ifdef CHRONOLINK_TEST_HOOKS
/* DC shadow, test-hook builds only. The DC pad is configured output-only, so
   gpio_get_level() cannot be used to read it back (input buffer off); the
   level is remembered where it is set instead. Read by the POST /debug/panel
   probes (report->dc_level) and by `dc?level=toggle`. -1 = not set yet. */
static int8_t s_dc_shadow = -1;
#endif

static inline void st7796s_dc_set(int level)
{
    if ((int)BOARD_LCD_DC >= 0 && (int)BOARD_LCD_DC <= 63) {
        gpio_set_level((gpio_num_t)BOARD_LCD_DC, level);
    }
#ifdef CHRONOLINK_TEST_HOOKS
    s_dc_shadow = level ? 1 : 0;
#endif
}

/* --------------------------------------------------------------------------
 * Fill-scratch colour cache
 *
 * The shared scratch is filled with one repeated RGB565 word before every
 * fill. That is pure CPU work: a full-screen fill used to store 4096 words
 * per chunk, and a 3-pixel HLine paid the same 8 KB of stores to put 6 bytes
 * on the wire. The cache records what is already in the buffer so a repeat of
 * the same colour can skip (or extend) the loop.
 *
 * `filled` is a count, not a flag: the buffer may already hold the colour in
 * its first 3 entries (a small FillRect) while a later 4096-pixel fill needs
 * the rest, so the run has to be extended rather than trusted. Anything else
 * that writes into the buffer invalidates the cache -- BlitRow's per-pixel
 * RGB565 and any realloc in ensure_fill_dma_buf().
 * -------------------------------------------------------------------------- */
typedef struct {
    uint16_t colour;   /* RGB565 word currently in the scratch */
    size_t   filled;   /* entries from index 0 known to hold it */
    bool     valid;
} st7796s_fill_cache_t;

static st7796s_fill_cache_t st7796s_fill_cache = { 0u, 0u, false };

static void st7796s_fill_cache_invalidate(void)
{
    st7796s_fill_cache.valid  = false;
    st7796s_fill_cache.filled = 0;
}

/* Ensure the first `pixels` entries of the scratch hold `rgb565`.
   `pixels` is clamped to FILL_CHUNK_PIXELS. The caller must have called
   ensure_fill_dma_buf() for at least those many pixels first. */
static void st7796s_fill_scratch(uint16_t rgb565, size_t pixels)
{
    st7796s_scratch_claim();

    size_t start = 0;

    if (pixels > FILL_CHUNK_PIXELS) pixels = FILL_CHUNK_PIXELS;

    if (st7796s_fill_cache.valid && st7796s_fill_cache.colour == rgb565) {
        if (st7796s_fill_cache.filled >= pixels) {
            return;                                 /* already holds enough */
        }
        start = st7796s_fill_cache.filled;          /* extend the run       */
    }

    for (size_t i = start; i < pixels; ++i) {
        st7796s_fill_dma_buf[2 * i]     = (uint8_t)(rgb565 >> 8);
        st7796s_fill_dma_buf[2 * i + 1] = (uint8_t)(rgb565 & 0xFF);
    }

    st7796s_fill_cache.colour = rgb565;
    st7796s_fill_cache.filled = pixels;
    st7796s_fill_cache.valid  = true;
}

/* Ensure fill DMA buffer exists and is large enough */
static bool ensure_fill_dma_buf(size_t bytes)
{
    st7796s_scratch_claim();

    if (st7796s_fill_dma_bytes >= bytes && st7796s_fill_dma_buf) return true;

    /* Individually redundant, jointly load-bearing with the invalidation in
       Deinit() -- neither line can be deleted alone, but deleting BOTH is a
       real bug. The buffer is about to be replaced, so whatever the cache
       believed about its contents no longer holds.

       Why one line alone looks sufficient: Fill()/FillRect() always request a
       whole chunk, and BlitRow() invalidates the cache itself, so the only way
       to reach a reallocation while the cache is still valid is
       Deinit() + Init(). Deinit() frees the scratch (and invalidates), then
       Init() allocates a fresh, uninitialised block and its first act is a
       full-panel black clear that asks fill_scratch() for a whole chunk. With
       only Deinit()'s line gone this one catches it; with only this one gone
       Deinit()'s catches it; with BOTH gone the stale cache answers "colour 0,
       filled 4096", the store loop is skipped, and the heap's contents go to
       the panel. gfx_font_host_tests pins exactly that sequence -- see
       test_fill_cache_after_deinit(). Keep both lines. */
    st7796s_fill_cache_invalidate();

    if (st7796s_fill_dma_buf) {
        heap_caps_free(st7796s_fill_dma_buf);
        st7796s_fill_dma_buf = NULL;
        st7796s_fill_dma_bytes = 0;
    }
    st7796s_fill_dma_buf = heap_caps_malloc(bytes, MALLOC_CAP_DMA);
    if (!st7796s_fill_dma_buf) {
        ESP_LOGE(TAG, "Failed to allocate fill DMA buffer (%u bytes)", (unsigned)bytes);
        return false;
    }
    st7796s_fill_dma_bytes = bytes;
    return true;
}

/* --------------------------------------------------------------------------
 * DMA-safe SPI helpers
 * -------------------------------------------------------------------------- */

static esp_err_t st7796s_send_command_raw(uint8_t cmd)
{
    if (!st7796s_spi) return ESP_ERR_INVALID_STATE;
    st7796s_dc_set(0);
    st7796s_probe_log_cmd(cmd);   /* test-hook builds only, see above */

    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = 8;
    t.flags = SPI_TRANS_USE_TXDATA;
    t.tx_data[0] = cmd;
    return spi_device_polling_transmit(st7796s_spi, &t);
}

static esp_err_t st7796s_send_data_raw(const uint8_t *data, size_t len)
{
    if (!st7796s_spi) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0) return ESP_OK;

    st7796s_dc_set(1);
    st7796s_probe_log_data(len);  /* test-hook builds only, see above */

    if (len <= 4) {
        spi_transaction_t t;
        memset(&t, 0, sizeof(t));
        t.length = len * 8;
        t.flags = SPI_TRANS_USE_TXDATA;
        memcpy(t.tx_data, data, len);
        return spi_device_polling_transmit(st7796s_spi, &t);
    }

    if (esp_ptr_dma_capable(data)) {
        spi_transaction_t t;
        memset(&t, 0, sizeof(t));
        t.length = len * 8;
        t.tx_buffer = data;
        return spi_device_polling_transmit(st7796s_spi, &t);
    }

    uint8_t *dma_buf = heap_caps_malloc(len, MALLOC_CAP_DMA);
    if (!dma_buf) {
        ESP_LOGE(TAG, "Failed to allocate DMA buffer for %u bytes", (unsigned)len);
        return ESP_ERR_NO_MEM;
    }
    memcpy(dma_buf, data, len);

    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = len * 8;
    t.tx_buffer = dma_buf;
    esp_err_t err = spi_device_polling_transmit(st7796s_spi, &t);
    heap_caps_free(dma_buf);
    return err;
}

static esp_err_t st7796s_send_cmd_with_byte(uint8_t cmd, uint8_t b)
{
    esp_err_t e = st7796s_send_command_raw(cmd);
    if (e != ESP_OK) return e;
    return st7796s_send_data_raw(&b, 1);
}

static esp_err_t st7796s_send_cmd_with_data(uint8_t cmd, const uint8_t *buf, size_t len)
{
    esp_err_t e = st7796s_send_command_raw(cmd);
    if (e != ESP_OK) return e;
    return st7796s_send_data_raw(buf, len);
}

/* --------------------------------------------------------------------------
 * GPIO init and reset
 * -------------------------------------------------------------------------- */
static void st7796s_gpio_init(void)
{
    uint64_t mask = 0;
    /* Preprocessor guards, not runtime `if`s. A runtime check does not stop the
       compiler folding `1ULL << PIN` for a board whose pin is the -1 sentinel
       literal: the shift is evaluated while the statement is folded, long
       before dead-code elimination, so -Wshift-count-negative fires under
       -Werror and the whole target fails to compile. Only a #if removes the
       expression. DC, RST and BL are all treated the same here: DC is required
       (the #error above rejects an out-of-range DC), RST is the -1 sentinel on
       the ES3C40P rig, and a future board with BL = -1 must compile too. */
#if defined(BOARD_LCD_DC) && (BOARD_LCD_DC >= 0) && (BOARD_LCD_DC <= 63)
    mask |= (1ULL << BOARD_LCD_DC);
#endif
#if defined(BOARD_LCD_RST) && (BOARD_LCD_RST >= 0) && (BOARD_LCD_RST <= 63)
    mask |= (1ULL << BOARD_LCD_RST);
#endif
#if defined(BOARD_LCD_BL) && (BOARD_LCD_BL >= 0) && (BOARD_LCD_BL <= 63)
    mask |= (1ULL << BOARD_LCD_BL);
#endif

    if (mask == 0) {
        ESP_LOGW(TAG, "No control pins defined for ST7796S");
        return;
    }

    gpio_config_t io_conf = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io_conf);

    st7796s_dc_set(0);
    if ((int)BOARD_LCD_RST >= 0 && (int)BOARD_LCD_RST <= 63) gpio_set_level((gpio_num_t)BOARD_LCD_RST, 1);
    if ((int)BOARD_LCD_BL >= 0 && (int)BOARD_LCD_BL <= 63) gpio_set_level((gpio_num_t)BOARD_LCD_BL, 0);
}

static void st7796s_hard_reset(void)
{
    if ((int)BOARD_LCD_RST < 0 || (int)BOARD_LCD_RST > 63) {
        /* No reset GPIO on this board (BOARD_LCD_RST is the -1 sentinel: the
           panel's RESET is tied to CHIP_PU on the ES3C40P rig). Nothing to
           pulse here; HAL_Display_ST7796S_Init() issues a software reset once
           the SPI device exists. */
        ESP_LOGW(TAG, "RST pin not defined (BOARD_LCD_RST %d), skipping hardware reset",
                 (int)BOARD_LCD_RST);
        return;
    }
    gpio_set_level((gpio_num_t)BOARD_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level((gpio_num_t)BOARD_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
}

/* --------------------------------------------------------------------------
 * SPI init
 * -------------------------------------------------------------------------- */
static hal_status_t st7796s_spi_init(void)
{
    if (st7796s_spi) return HAL_OK;

    spi_bus_config_t buscfg = {
        .mosi_io_num = PDL_PIN_SPI_MOSI,
        .miso_io_num = PDL_PIN_SPI_MISO,
        .sclk_io_num = PDL_PIN_SPI_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ST7796S_DMA_CHUNK_BYTES,
        .flags = 0,
        .intr_flags = 0
    };

    esp_err_t err = spi_bus_initialize(ST7796S_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err == ESP_ERR_INVALID_STATE) {
        ESP_LOGI(TAG, "SPI bus already initialized, reusing shared bus");

        /* In normal boot, HAL_SPI_Init() owns the bus and runs before us.
           Verify the bus was sized to accommodate our largest transfer
           (ST7796S_DMA_CHUNK_BYTES, used for clear/fill). If not, we'd
           fail at transfer time with a confusing ESP_ERR_INVALID_ARG —
           fail fast here instead. */
        int bus_max = HAL_SPI_GetMaxTransferSize();
        if (bus_max < (int)ST7796S_DMA_CHUNK_BYTES) {
            ESP_LOGE(TAG, "Shared SPI bus max_transfer_sz (%d) < ST7796S needs (%d). "
                          "Raise HAL_SPI_MAX_TRANSFER_SZ in hal_spi.h.",
                     bus_max, (int)ST7796S_DMA_CHUNK_BYTES);
            return HAL_ERR_INIT;
        }
        err = ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return HAL_ERR_INIT;
    }

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = ST7796S_SPI_CLOCK_HZ,
        .mode = 0,
        .spics_io_num = BOARD_LCD_CS,
        .queue_size = 3,
        .pre_cb = NULL,
        .post_cb = NULL,
        .flags = 0
    };

    err = spi_bus_add_device(ST7796S_SPI_HOST, &devcfg, &st7796s_spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device failed: %s", esp_err_to_name(err));
        return HAL_ERR_INIT;
    }

    ESP_LOGI(TAG, "SPI initialized host=%d clk=%u", ST7796S_SPI_HOST, ST7796S_SPI_CLOCK_HZ);
    return HAL_OK;
}

/* --------------------------------------------------------------------------
 * Address window and memory write
 * -------------------------------------------------------------------------- */
static esp_err_t st7796s_set_address_window(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    uint8_t colbuf[4] = {
        (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF),
        (uint8_t)(x2 >> 8), (uint8_t)(x2 & 0xFF)
    };
    esp_err_t e = st7796s_send_cmd_with_data(ST7796S_CASET, colbuf, sizeof(colbuf));
    if (e != ESP_OK) return e;

    uint8_t rowbuf[4] = {
        (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF),
        (uint8_t)(y2 >> 8), (uint8_t)(y2 & 0xFF)
    };
    e = st7796s_send_cmd_with_data(ST7796S_RASET, rowbuf, sizeof(rowbuf));
    if (e != ESP_OK) return e;

    st7796s_win_x1 = x1;
    st7796s_win_y1 = y1;
    st7796s_win_x2 = x2;
    st7796s_win_y2 = y2;
    st7796s_probe_log_window(x1, y1, x2, y2);   /* test-hook builds only */

    return ESP_OK;
}

static esp_err_t st7796s_write_memory_prepare(void)
{
    return st7796s_send_command_raw(ST7796S_RAMWR);
}

/* --------------------------------------------------------------------------
 * Optional ID read (useful for bring-up). Returns ESP_OK on success.
 * -------------------------------------------------------------------------- */
static esp_err_t st7796s_read_id(uint8_t *out, size_t out_len)
{
    if (!st7796s_spi || !out || out_len == 0 || out_len > 4)
        return ESP_ERR_INVALID_ARG;

    st7796s_send_command_raw(ST7796S_RDDID);
    st7796s_dc_set(1);

    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = out_len * 8;
    t.rxlength = out_len * 8;
    t.rx_buffer = out;
    t.flags = SPI_TRANS_USE_TXDATA;
    memset(t.tx_data, 0x00, sizeof(t.tx_data));

    return spi_device_polling_transmit(st7796s_spi, &t);
}

/* --------------------------------------------------------------------------
 * Initialization sequence with error checks
 * -------------------------------------------------------------------------- */
static hal_status_t st7796s_run_init_sequence(void)
{
    ESP_LOGI(TAG, "Running ST7796S init sequence");

    esp_err_t e;

    e = st7796s_send_command_raw(ST7796S_SWRESET);
    if (e != ESP_OK) { ESP_LOGE(TAG, "SWRESET failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    vTaskDelay(pdMS_TO_TICKS(10));

    e = st7796s_send_command_raw(ST7796S_SLPOUT);
    if (e != ESP_OK) { ESP_LOGE(TAG, "SLPOUT failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    vTaskDelay(pdMS_TO_TICKS(120));

    e = st7796s_send_command_raw(ST7796S_MADCTL);
    if (e != ESP_OK) { ESP_LOGE(TAG, "MADCTL cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    st7796s_current_madctl = (uint8_t)ST7796S_DEFAULT_MADCTL;
    e = st7796s_send_data_raw(&st7796s_current_madctl, 1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "MADCTL data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_COLMOD);
    if (e != ESP_OK) { ESP_LOGE(TAG, "COLMOD cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t colmod = ST7796S_COLMOD_RGB565;
    e = st7796s_send_data_raw(&colmod, 1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "COLMOD data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_INVON);
    if (e != ESP_OK) { ESP_LOGW(TAG, "INVON failed: %s", esp_err_to_name(e)); /* non-fatal */ }

#if defined(BOARD_ES3C40P_RIG)
    /* Rig glass. Its extension register set -- INVCTR (B4), DISFUNC (B6),
     * DOCA (E8), PWCTR2/3 (C1/C2), VMCTR1 (C5), GMCTRP1/N1 (E0/E1) -- is only
     * honoured after the CSCON unlock (F0 C3, F0 96). The legacy table in the
     * #else branch below never sent the unlock, so this glass silently ignored
     * those writes: the bus was healthy and every byte arrived, the panel just
     * stayed dark (bench, 2026-12-16, docs/bringup.md).
     * Order is the reference's (TFT_eSPI TFT_Drivers/ST7796_Init.h,
     * Waveshare-validated): unlock -> panel function -> power -> gamma -> lock.
     * gamma_pos[]/gamma_neg[] above are byte-identical to the reference
     * tables, so they are reused here rather than duplicated. */

    /* CSCON enable: extension command set, part I then part II. */
    e = st7796s_send_cmd_with_byte(ST7796S_CSCON, 0xC3);
    if (e != ESP_OK) { ESP_LOGE(TAG, "CSCON enable I failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    e = st7796s_send_cmd_with_byte(ST7796S_CSCON, 0x96);
    if (e != ESP_OK) { ESP_LOGE(TAG, "CSCON enable II failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    /* Column inversion (1-dot), display function control, output ctrl adjust. */
    e = st7796s_send_cmd_with_byte(ST7796S_INVCTR, 0x01);
    if (e != ESP_OK) { ESP_LOGE(TAG, "INVCTR failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    {
        static const uint8_t disfunc[] = {0x80, 0x02, 0x3B};
        e = st7796s_send_cmd_with_data(ST7796S_DISFUNC, disfunc, sizeof(disfunc));
        if (e != ESP_OK) { ESP_LOGE(TAG, "DISFUNC failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    }
    {
        static const uint8_t doca[] = {0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33};
        e = st7796s_send_cmd_with_data(ST7796S_DOCA, doca, sizeof(doca));
        if (e != ESP_OK) { ESP_LOGE(TAG, "DOCA failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    }

    /* Power control 2/3 and VCOM. */
    e = st7796s_send_cmd_with_byte(ST7796S_PWCTR2, 0x06);
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR2 failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    e = st7796s_send_cmd_with_byte(ST7796S_PWCTR3, 0xA7);
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR3 failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    e = st7796s_send_cmd_with_byte(ST7796S_VMCTR1, 0x18);
    if (e != ESP_OK) { ESP_LOGE(TAG, "VMCTR1 failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    vTaskDelay(pdMS_TO_TICKS(120));

    /* Gamma + and gamma - (the shared tables, reused). */
    e = st7796s_send_cmd_with_data(ST7796S_GMCTRP1, gamma_pos, sizeof(gamma_pos));
    if (e != ESP_OK) { ESP_LOGE(TAG, "GMCTRP1 failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    e = st7796s_send_cmd_with_data(ST7796S_GMCTRN1, gamma_neg, sizeof(gamma_neg));
    if (e != ESP_OK) { ESP_LOGE(TAG, "GMCTRN1 failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    vTaskDelay(pdMS_TO_TICKS(120));

    /* CSCON disable: part I then part II. */
    e = st7796s_send_cmd_with_byte(ST7796S_CSCON, 0x3C);
    if (e != ESP_OK) { ESP_LOGE(TAG, "CSCON disable I failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    e = st7796s_send_cmd_with_byte(ST7796S_CSCON, 0x69);
    if (e != ESP_OK) { ESP_LOGE(TAG, "CSCON disable II failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
#else
    /* V4 legacy block -- text unchanged. These values are another glass's
     * table; V4 renders correctly with them, so leave them alone until the V4
     * panel is on the bench (unification is a separate bench decision). */
    e = st7796s_send_command_raw(ST7796S_FRMCTR1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "FRMCTR1 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t frmctr1[] = {0x00, 0x1B};
    e = st7796s_send_data_raw(frmctr1, sizeof(frmctr1));
    if (e != ESP_OK) { ESP_LOGE(TAG, "FRMCTR1 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_INVCTR);
    if (e != ESP_OK) { ESP_LOGE(TAG, "INVCTR cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t invctr = 0x01;
    e = st7796s_send_data_raw(&invctr, 1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "INVCTR data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_PWCTR1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR1 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t pw1[] = {0x17, 0x15, 0x00};
    e = st7796s_send_data_raw(pw1, sizeof(pw1));
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR1 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_PWCTR2);
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR2 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t pw2 = 0x41;
    e = st7796s_send_data_raw(&pw2, 1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR2 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_PWCTR3);
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR3 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t pw3[] = {0x00, 0x12, 0x12};
    e = st7796s_send_data_raw(pw3, sizeof(pw3));
    if (e != ESP_OK) { ESP_LOGE(TAG, "PWCTR3 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_VMCTR1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "VMCTR1 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t vm1[] = {0x00, 0x3C, 0x00};
    e = st7796s_send_data_raw(vm1, sizeof(vm1));
    if (e != ESP_OK) { ESP_LOGE(TAG, "VMCTR1 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_VMCTR2);
    if (e != ESP_OK) { ESP_LOGE(TAG, "VMCTR2 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    uint8_t vm2 = 0x00;
    e = st7796s_send_data_raw(&vm2, 1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "VMCTR2 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_GMCTRP1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "GMCTRP1 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    e = st7796s_send_data_raw(gamma_pos, sizeof(gamma_pos));
    if (e != ESP_OK) { ESP_LOGE(TAG, "GMCTRP1 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }

    e = st7796s_send_command_raw(ST7796S_GMCTRN1);
    if (e != ESP_OK) { ESP_LOGE(TAG, "GMCTRN1 cmd failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    e = st7796s_send_data_raw(gamma_neg, sizeof(gamma_neg));
    if (e != ESP_OK) { ESP_LOGE(TAG, "GMCTRN1 data failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
#endif /* BOARD_ES3C40P_RIG */

    e = st7796s_set_address_window(0, 0, ST7796S_FRAME_W - 1, ST7796S_FRAME_H - 1);
    if (e != ESP_OK) return map_esp_err(e);
    e = st7796s_write_memory_prepare();
    if (e != ESP_OK) return map_esp_err(e);

    st7796s_scratch_claim();

    size_t chunk_pixels = FILL_CHUNK_PIXELS;
    size_t chunk_bytes = chunk_pixels * 2;
    if (!ensure_fill_dma_buf(chunk_bytes)) {
        ESP_LOGW(TAG, "Unable to allocate fill buffer; skipping clear");
    } else {
        int total_pixels = ST7796S_FRAME_W * ST7796S_FRAME_H;

        /* Write only the words that are actually transmitted. */
        st7796s_fill_scratch(0x0000u,
                             ((size_t)total_pixels < chunk_pixels)
                                 ? (size_t)total_pixels : chunk_pixels);

        int remaining = total_pixels;
        int chunks_sent = 0;
        while (remaining > 0) {
            int to_send = (remaining > (int)chunk_pixels) ? (int)chunk_pixels : remaining;
            esp_err_t er = st7796s_send_data_raw(st7796s_fill_dma_buf, to_send * 2);
            if (er != ESP_OK) {
                ESP_LOGW(TAG, "Clear chunk transmit failed: %s", esp_err_to_name(er));
                break;
            }
            remaining -= to_send;
            ++chunks_sent;
            if ((chunks_sent & 0x7) == 0) taskYIELD();
        }
    }

    e = st7796s_send_command_raw(ST7796S_NORON);
    if (e != ESP_OK) { ESP_LOGE(TAG, "NORON failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    vTaskDelay(pdMS_TO_TICKS(10));

    e = st7796s_send_command_raw(ST7796S_DISPON);
    if (e != ESP_OK) { ESP_LOGE(TAG, "DISPON failed: %s", esp_err_to_name(e)); return map_esp_err(e); }
    vTaskDelay(pdMS_TO_TICKS(20));

    return HAL_OK;
}

/* --------------------------------------------------------------------------
 * HIL API
 * -------------------------------------------------------------------------- */
hal_status_t HAL_Display_ST7796S_Init(void)
{
    ESP_LOGI(TAG, "ST7796S backend init start");

    st7796s_gpio_init();
    st7796s_hard_reset();

    hal_status_t hs = st7796s_spi_init();
    if (hs != HAL_OK) {
        ESP_LOGE(TAG, "SPI init failed");
        return hs;
    }

    /* Software reset when the panel's RESET is not on a controllable GPIO.
     *
     * BOARD_LCD_RST < 0 (or out of range) means st7796s_hard_reset() above had
     * nothing to pulse: the panel is reset only by board power-on, so a warm
     * MCU reset can leave it wedged. The ST7796S answers command 0x01
     * (SWRESET) on the SPI bus, and the datasheet gives the controller up to
     * 120 ms to come back before the next command -- that full wait is why
     * this is not left to the SWRESET + 10 ms inside
     * st7796s_run_init_sequence().
     *
     * V4 (BOARD_LCD_RST = 16) does not enter this branch: the GPIO pulse above
     * and st7796s_run_init_sequence() are unchanged, and no extra byte is put
     * on the bus. A SWRESET failure here is fatal (HAL_ERR_INIT) -- a panel
     * that was never reset must not be reported as initialised. */
    if ((int)BOARD_LCD_RST < 0 || (int)BOARD_LCD_RST > 63) {
        esp_err_t sw = st7796s_send_command_raw(ST7796S_SWRESET);
        if (sw != ESP_OK) {
            ESP_LOGE(TAG, "SWRESET (no RST pin) failed: %s", esp_err_to_name(sw));
            return HAL_ERR_INIT;
        }
        vTaskDelay(pdMS_TO_TICKS(120));
        ESP_LOGI(TAG, "No RST pin: software reset via SWRESET, waited 120 ms");
    }

    if (st7796s_run_init_sequence() != HAL_OK) {
        ESP_LOGE(TAG, "Panel init sequence failed");
        return HAL_ERR_INIT;
    }

     /* Read and log the panel ID. Not fatal: some ST7796S clones
     * return a slightly different value from RDDID and still work.
     * But a wildly different ID (or all zeros, or all 0xFF) usually
     * means the SPI bus is miswired or the panel isn't an ST7796S at
     * all, and having the value in the boot log saves bring-up time. */
    {
        uint8_t id[4] = {0};
        esp_err_t id_err = st7796s_read_id(id, sizeof(id));
        if (id_err == ESP_OK) {
            ESP_LOGI(TAG, "Panel ID (RDDID): %02X %02X %02X %02X",
                     id[0], id[1], id[2], id[3]);
            if (id[0] == 0x00 && id[1] == 0x00 &&
                id[2] == 0x00 && id[3] == 0x00) {
                ESP_LOGW(TAG, "Panel ID all zero -- SPI miswired, or no panel");
            }
        } else {
            ESP_LOGW(TAG, "Panel ID read failed: %s", esp_err_to_name(id_err));
        }
    }

    if ((int)BOARD_LCD_BL >= 0 && (int)BOARD_LCD_BL <= 63) {
        gpio_set_level((gpio_num_t)BOARD_LCD_BL, 1);
    }

    /* The scratch was used by the clear above, on this task. Hand it back so
       the first drawing task (core1_task, via display_manager) claims it instead
       -- see the ownership block at the top of this file. */
    st7796s_scratch_release();

    st7796s_initialized = true;
    ESP_LOGI(TAG, "ST7796S backend initialized");
    return HAL_OK;
}

hal_status_t HAL_Display_ST7796S_DrawPixel(uint16_t x, uint16_t y, uint32_t color)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;
    if (x >= ST7796S_FRAME_W || y >= ST7796S_FRAME_H) return HAL_ERR_DEV;

    uint16_t rgb565 = rgb24_to_rgb565(color);
    uint8_t pix[2] = { (uint8_t)(rgb565 >> 8), (uint8_t)(rgb565 & 0xFF) };

    esp_err_t e = st7796s_set_address_window(x, y, x, y);
    if (e != ESP_OK) return map_esp_err(e);
    e = st7796s_write_memory_prepare();
    if (e != ESP_OK) return map_esp_err(e);
    e = st7796s_send_data_raw(pix, 2);
    return map_esp_err(e);
}

hal_status_t HAL_Display_ST7796S_Clear(void)
{
    return HAL_Display_ST7796S_Fill(0x000000);
}

hal_status_t HAL_Display_ST7796S_Fill(uint32_t color)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;
    if (ST7796S_FRAME_W <= 0 || ST7796S_FRAME_H <= 0) return HAL_ERR_DEV;

    st7796s_scratch_claim();

    uint16_t rgb565 = rgb24_to_rgb565(color);

    size_t chunk_pixels = FILL_CHUNK_PIXELS;
    size_t chunk_bytes = chunk_pixels * 2;
    if (!ensure_fill_dma_buf(chunk_bytes)) return HAL_ERR_INIT;

    int total_pixels = ST7796S_FRAME_W * ST7796S_FRAME_H;

    /* Write only the words that are actually transmitted. */
    st7796s_fill_scratch(rgb565,
                         ((size_t)total_pixels < chunk_pixels)
                             ? (size_t)total_pixels : chunk_pixels);

    esp_err_t addr_err = st7796s_set_address_window(0, 0, ST7796S_FRAME_W - 1, ST7796S_FRAME_H - 1);
    if (addr_err != ESP_OK) return map_esp_err(addr_err);
    addr_err = st7796s_write_memory_prepare();
    if (addr_err != ESP_OK) return map_esp_err(addr_err);

    int remaining = total_pixels;
    int chunks_sent = 0;
    while (remaining > 0) {
        int to_send = (remaining > (int)chunk_pixels) ? (int)chunk_pixels : remaining;
        esp_err_t e = st7796s_send_data_raw(st7796s_fill_dma_buf, to_send * 2);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "Fill chunk transmit failed: %s", esp_err_to_name(e));
            return map_esp_err(e);
        }
        remaining -= to_send;
        ++chunks_sent;
        if ((chunks_sent & 0x7) == 0) taskYIELD();
    }

    return HAL_OK;
}

hal_status_t HAL_Display_ST7796S_Show(void)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;
    return HAL_OK;
}

hal_status_t HAL_Display_ST7796S_WriteText(const char *text)
{
    (void)text;
    ESP_LOGW(TAG, "WriteText not implemented");
    return HAL_ERR_DEV;
}

hal_status_t HAL_Display_ST7796S_SetScrollArea(uint16_t tfa, uint16_t vsa, uint16_t bfa)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;

    uint8_t buf[6] = {
        (uint8_t)(tfa >> 8), (uint8_t)(tfa & 0xFF),
        (uint8_t)(vsa >> 8), (uint8_t)(vsa & 0xFF),
        (uint8_t)(bfa >> 8), (uint8_t)(bfa & 0xFF)
    };
    return map_esp_err(st7796s_send_cmd_with_data(ST7796S_VSCRDEF, buf, sizeof(buf)));
}

hal_status_t HAL_Display_ST7796S_SetScrollStart(uint16_t vss)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;

    uint8_t buf[2] = { (uint8_t)(vss >> 8), (uint8_t)(vss & 0xFF) };
    return map_esp_err(st7796s_send_cmd_with_data(ST7796S_VSCSAD, buf, sizeof(buf)));
}

hal_status_t HAL_Display_ST7796S_HasCapability(hal_display_cap_t cap)
{
    switch (cap) {
    case HAL_CAP_DRAW_PIXEL:
    case HAL_CAP_FILL:
    case HAL_CAP_CLEAR:
    case HAL_CAP_SHOW:
    case HAL_CAP_ORIENTATION:
    case HAL_CAP_SCROLL:
        return HAL_OK;
    case HAL_CAP_BRIGHTNESS:
        return HAL_ERR_DEV;
    default:
        return HAL_ERR_DEV;
    }
}

hal_status_t HAL_Display_ST7796S_Deinit(void)
{
    hal_status_t status = HAL_OK;

    if (st7796s_spi) {
        esp_err_t e = st7796s_send_command_raw(0x28); /* DISP OFF */
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "Display off failed during deinit: %s", esp_err_to_name(e));
            status = map_esp_err(e);
        }
        vTaskDelay(pdMS_TO_TICKS(10));

        if ((int)BOARD_LCD_BL >= 0 && (int)BOARD_LCD_BL <= 63) {
            gpio_set_level((gpio_num_t)BOARD_LCD_BL, 0);
        }

        e = spi_bus_remove_device(st7796s_spi);
        if (e != ESP_OK && status == HAL_OK) {
            status = map_esp_err(e);
        }
        st7796s_spi = NULL;
    }

    if (st7796s_fill_dma_buf) {
        /* Claimed, not just freed: tearing the scratch down from a task other
           than the one drawing it is the same violation the assert is for. */
        st7796s_scratch_claim();
        heap_caps_free(st7796s_fill_dma_buf);
        st7796s_fill_dma_buf = NULL;
        st7796s_fill_dma_bytes = 0;
        /* Half of a pair: individually redundant, jointly load-bearing with the
           same call in ensure_fill_dma_buf(). This is the line that stops the
           cache outliving the block it describes; that one is the line that
           stops a fresh block inheriting the cache. test_fill_cache_after_deinit()
           in gfx_font_host_tests fails when both are removed, and passes when
           either one is. Keep both. */
        st7796s_fill_cache_invalidate();
    }

    /* The block the owner was recorded against is gone (or never existed), so
       the next task to draw claims the replacement -- see the ownership block
       at the top of this file. */
    st7796s_scratch_release();

    st7796s_initialized = false;
    ESP_LOGI(TAG, "ST7796S deinitialized");

    return status;
}

hal_status_t HAL_Display_ST7796S_SetMadctl(uint8_t madctl)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;

    esp_err_t e = st7796s_send_cmd_with_byte(ST7796S_MADCTL, madctl);
    if (e != ESP_OK) return map_esp_err(e);

    st7796s_current_madctl = madctl;
    return HAL_OK;
}

hal_status_t HAL_Display_ST7796S_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t color)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;
    if (w == 0 || h == 0) return HAL_OK;
    if (x >= ST7796S_FRAME_W || y >= ST7796S_FRAME_H) return HAL_ERR_DEV;

    st7796s_scratch_claim();

    uint32_t x2 = (uint32_t)x + (uint32_t)w - 1u;
    uint32_t y2 = (uint32_t)y + (uint32_t)h - 1u;
    if (x2 >= (uint32_t)ST7796S_FRAME_W)  x2 = (uint32_t)ST7796S_FRAME_W - 1u;
    if (y2 >= (uint32_t)ST7796S_FRAME_H)  y2 = (uint32_t)ST7796S_FRAME_H - 1u;

    uint16_t rgb565 = rgb24_to_rgb565(color);
    size_t chunk_pixels = FILL_CHUNK_PIXELS;
    size_t chunk_bytes = chunk_pixels * 2;
    if (!ensure_fill_dma_buf(chunk_bytes)) return HAL_ERR_INIT;

    int total_pixels = (int)((x2 - x + 1u) * (y2 - y + 1u));

    /* Write only the words that are actually transmitted: a 3-pixel fill
       used to paint all 4096 scratch entries for 6 bytes on the wire. */
    st7796s_fill_scratch(rgb565,
                         ((size_t)total_pixels < chunk_pixels)
                             ? (size_t)total_pixels : chunk_pixels);

    esp_err_t addr_err = st7796s_set_address_window(x, y, (uint16_t)x2, (uint16_t)y2);
    if (addr_err != ESP_OK) return map_esp_err(addr_err);
    addr_err = st7796s_write_memory_prepare();
    if (addr_err != ESP_OK) return map_esp_err(addr_err);

    int remaining = total_pixels;
    int chunks_sent = 0;
    while (remaining > 0) {
        int to_send = (remaining > (int)chunk_pixels) ? (int)chunk_pixels : remaining;
        esp_err_t e = st7796s_send_data_raw(st7796s_fill_dma_buf, (size_t)to_send * 2u);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "FillRect chunk failed: %s", esp_err_to_name(e));
            return map_esp_err(e);
        }
        remaining -= to_send;
        ++chunks_sent;
        if ((chunks_sent & 0x7) == 0) taskYIELD();
    }
    return HAL_OK;
}

hal_status_t HAL_Display_ST7796S_BlitRow(uint16_t x, uint16_t y, const uint32_t *pixels24, uint16_t len)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;
    if (len == 0) return HAL_OK;
    if (!pixels24) return HAL_ERR_DEV;
    if (y >= ST7796S_FRAME_H) return HAL_ERR_DEV;
    if (x >= ST7796S_FRAME_W) return HAL_ERR_DEV;

    uint32_t max_len = (uint32_t)ST7796S_FRAME_W - (uint32_t)x;
    if ((uint32_t)len > max_len) len = (uint16_t)max_len;

    st7796s_scratch_claim();

    size_t need_bytes = (size_t)len * 2u;
    if (need_bytes > st7796s_fill_dma_bytes) {
        if (!ensure_fill_dma_buf(need_bytes)) return HAL_ERR_INIT;
    }

    for (uint16_t i = 0; i < len; ++i) {
        uint16_t c = rgb24_to_rgb565(pixels24[i]);
        st7796s_fill_dma_buf[2 * i]     = (uint8_t)(c >> 8);
        st7796s_fill_dma_buf[2 * i + 1] = (uint8_t)(c & 0xFF);
    }

    /* The scratch no longer holds one repeated colour word, so the fill
       cache's `colour`/`filled` are stale. */
    st7796s_fill_cache_invalidate();

    esp_err_t addr_err = st7796s_set_address_window(x, y, (uint16_t)(x + len - 1u), y);
    if (addr_err != ESP_OK) return map_esp_err(addr_err);
    addr_err = st7796s_write_memory_prepare();
    if (addr_err != ESP_OK) return map_esp_err(addr_err);

    esp_err_t e = st7796s_send_data_raw(st7796s_fill_dma_buf, need_bytes);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "BlitRow transmit failed: %s", esp_err_to_name(e));
        return map_esp_err(e);
    }
    return HAL_OK;
}

/* Serialize `count` native RGB565 pixels into the scratch in the order the
   panel expects: high byte first, low byte second -- the same big-endian word
   order BlitRow writes (pinned by gfx_font_host_tests' "F8 00" assertion).
   This is one shift and one mask per pixel; the BlitRow path paid RGB565 ->
   RGB888 -> RGB565 plus this split for the same pixels. */
static void st7796s_scratch_from_rgb565(const uint16_t *src, size_t count)
{
    st7796s_scratch_claim();

    for (size_t i = 0; i < count; ++i) {
        uint16_t c = src[i];
        st7796s_fill_dma_buf[2 * i]     = (uint8_t)(c >> 8);
        st7796s_fill_dma_buf[2 * i + 1] = (uint8_t)(c & 0xFF);
    }
}

hal_status_t HAL_Display_ST7796S_BlitRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                          const uint16_t *pixels16_native)
{
    if (!st7796s_initialized) return HAL_ERR_INIT;
    if (w == 0 || h == 0) return HAL_OK;
    if (!pixels16_native) return HAL_ERR_DEV;
    if (x >= ST7796S_FRAME_W || y >= ST7796S_FRAME_H) return HAL_ERR_DEV;

    st7796s_scratch_claim();

    /* Clip the destination window to the display frame, exactly as FillRect
       does. The source is always read with `w` as its row stride, so clipping
       columns drops pixels without shearing the rows below them. */
    uint32_t x2 = (uint32_t)x + (uint32_t)w - 1u;
    uint32_t y2 = (uint32_t)y + (uint32_t)h - 1u;
    if (x2 >= (uint32_t)ST7796S_FRAME_W)  x2 = (uint32_t)ST7796S_FRAME_W - 1u;
    if (y2 >= (uint32_t)ST7796S_FRAME_H)  y2 = (uint32_t)ST7796S_FRAME_H - 1u;

    uint16_t vis_w = (uint16_t)(x2 - (uint32_t)x + 1u);
    uint16_t vis_h = (uint16_t)(y2 - (uint32_t)y + 1u);

    size_t chunk_pixels = FILL_CHUNK_PIXELS;
    if (!ensure_fill_dma_buf(chunk_pixels * 2u)) return HAL_ERR_INIT;

    /* ONE address window for the whole rectangle, one RAMWR. Every transmit
       below continues that write -- the panel's address counter walks the rows
       for us. This is the entire point of the op: the row path needs `vis_h`
       windows (CASET + RASET each) for the same pixels. */
    esp_err_t addr_err = st7796s_set_address_window(x, y, (uint16_t)x2, (uint16_t)y2);
    if (addr_err != ESP_OK) return map_esp_err(addr_err);
    addr_err = st7796s_write_memory_prepare();
    if (addr_err != ESP_OK) return map_esp_err(addr_err);

    /* The scratch no longer holds one repeated colour word, so the fill
       cache's colour/filled are stale -- the same invalidation BlitRow does,
       and jointly load-bearing with Deinit's for the realloc path. */
    st7796s_fill_cache_invalidate();

    /* Unclipped columns mean the rows are contiguous in the source, so the
       whole rect can stream as a few full-chunk transfers. A horizontally
       clipped rect must not let a chunk cross a row end: the next row's first
       visible pixel would land one column early. */
    const bool rows_contiguous = (vis_w == w);
    const size_t total = (size_t)vis_w * (size_t)vis_h;
    size_t done = 0;
    uint16_t row = 0;
    uint16_t row_done = 0;
    unsigned chunks_sent = 0;

    while (done < total) {
        size_t to_send;
        const uint16_t *src;

        if (rows_contiguous) {
            to_send = total - done;
            if (to_send > chunk_pixels) to_send = chunk_pixels;
            src = pixels16_native + done;
        } else {
            if (row_done == vis_w) { ++row; row_done = 0; }
            to_send = (size_t)vis_w - (size_t)row_done;
            if (to_send > chunk_pixels) to_send = chunk_pixels;
            src = pixels16_native + (size_t)row * (size_t)w + (size_t)row_done;
            row_done = (uint16_t)(row_done + to_send);
        }

        st7796s_scratch_from_rgb565(src, to_send);

        esp_err_t e = st7796s_send_data_raw(st7796s_fill_dma_buf, to_send * 2u);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "BlitRect chunk failed: %s", esp_err_to_name(e));
            return map_esp_err(e);
        }

        done += to_send;
        ++chunks_sent;
        if ((chunks_sent & 0x7) == 0) taskYIELD();
    }

    return HAL_OK;
}

/* --------------------------------------------------------------------------
 * Runtime display-frame dimensions
 *
 * The resolved frame, not the panel-native size: 480x320 on a board whose
 * header sets PDL_DISPLAY_ORIENTATION_LANDSCAPE (the ES3C40P rig), 320x480
 * elsewhere (V4, host builds). See the orientation block at the top of this
 * file. ST7796S_WIDTH/ST7796S_HEIGHT stay the panel's own 320x480.
 * -------------------------------------------------------------------------- */
int HAL_Display_ST7796S_GetWidth(void)
{
    return ST7796S_FRAME_W;
}

int HAL_Display_ST7796S_GetHeight(void)
{
    return ST7796S_FRAME_H;
}

/* --------------------------------------------------------------------------
 * Test-hook probes (CHRONOLINK_TEST_HOOKS + ESP_PLATFORM) -- POST /debug/panel
 *
 * Every one of these runs on the HTTP task, i.e. NOT the drawing task. The
 * handler has already paused the display pump (HAL_Display_TestHookPause) and
 * had that pause acknowledged (HAL_Display_TestHookPauseAcked) from a stop
 * point -- between commands, so nothing is on the bus; the scratch
 * release/claim pair here
 * is what makes that hand-off acceptable to the ownership assert above:
 * releasing before the probe means the probe task becomes the new owner when it
 * claims, and releasing after means the pump re-claims cleanly on resume.
 * Nothing in this block exists in the production image.
 *
 * The guard is `CHRONOLINK_TEST_HOOKS && ESP_PLATFORM`, tighter than the plain
 * macro the scratch-ownership assert above uses, and the second half is not
 * optional. ESP_PLATFORM is the ESP-IDF build system's own compile definition
 * (tools/cmakev2/project.cmake appends it; tools/cmake/build.cmake sets the
 * same property), so every target translation unit has it and no host build
 * does. gfx_font_host_tests compiles this source TWICE: hal_display_st7796s.o
 * and chunk4k_driver.c, which #includes the same file for its 4 KB-chunk copy
 * and renames only the HAL_Display_ST7796S_* family. The eight probe symbols
 * were left unrenamed, so both host objects defined them and the link died with
 * a multiple definition of HAL_Display_ST7796S_TestHook_*. A host build has no
 * panel and no /debug/panel, so dropping the definitions there costs the suite
 * nothing (it never calls them) and the probe doubles live on the host side,
 * not here. On target ESP_PLATFORM is always defined: [env:single_mcu_test] and
 * [env:single_mcu_rig_test] keep all eight probes, and [env:single_mcu] never
 * had them.
 * -------------------------------------------------------------------------- */
#if defined(CHRONOLINK_TEST_HOOKS) && defined(ESP_PLATFORM)

/* Start a report: zero it, take the scratch off the pump, arm the log. */
static void st7796s_probe_begin(st7796s_probe_report_t *report)
{
    memset(report, 0, sizeof(*report));
    st7796s_scratch_release();
    s_probe_log = report;
}

/* Finish a report: disarm the log, record the post-state, hand the scratch
   back to the pump. Always paired with st7796s_probe_begin(). */
static void st7796s_probe_end(st7796s_probe_report_t *report)
{
    s_probe_log = NULL;
    report->madctl = st7796s_current_madctl;
    report->initialized = st7796s_initialized;
    report->dc_level = s_dc_shadow;   /* -1 until the first st7796s_dc_set() */
    st7796s_scratch_release();
}

hal_status_t HAL_Display_ST7796S_TestHook_RawFill(uint32_t rgb24, st7796s_probe_report_t *report)
{
    if (!report) return HAL_ERR_INIT;
    if (!st7796s_spi) return HAL_ERR_INIT;

    st7796s_probe_begin(report);

    hal_status_t status = HAL_OK;
    const uint16_t rgb565 = rgb24_to_rgb565(rgb24);
    const size_t chunk_pixels = FILL_CHUNK_PIXELS;
    const int total_pixels = ST7796S_FRAME_W * ST7796S_FRAME_H;

    if (!ensure_fill_dma_buf(chunk_pixels * 2)) {
        status = HAL_ERR_INIT;
    } else {
        st7796s_fill_scratch(rgb565,
                             ((size_t)total_pixels < chunk_pixels)
                                 ? (size_t)total_pixels : chunk_pixels);

        esp_err_t e = st7796s_set_address_window(0, 0,
                                                 ST7796S_FRAME_W - 1, ST7796S_FRAME_H - 1);
        if (e == ESP_OK) e = st7796s_write_memory_prepare();

        int remaining = total_pixels;
        int chunks_sent = 0;
        while (e == ESP_OK && remaining > 0) {
            int to_send = (remaining > (int)chunk_pixels) ? (int)chunk_pixels : remaining;
            e = st7796s_send_data_raw(st7796s_fill_dma_buf, (size_t)to_send * 2);
            if (e != ESP_OK) {
                ESP_LOGE(TAG, "Probe fill chunk transmit failed: %s", esp_err_to_name(e));
                break;
            }
            remaining -= to_send;
            report->pixels += (uint32_t)to_send;
            if ((++chunks_sent & 7) == 0) taskYIELD();
        }
        if (e != ESP_OK) status = map_esp_err(e);
    }

    st7796s_probe_end(report);
    return status;
}

hal_status_t HAL_Display_ST7796S_TestHook_Wake(st7796s_probe_report_t *report)
{
    if (!report) return HAL_ERR_INIT;
    if (!st7796s_spi) return HAL_ERR_INIT;

    st7796s_probe_begin(report);

    /* The datasheet's own timing: 120 ms after SLPOUT before DISPON. The init
       sequence in this file waits 10 ms after SWRESET before SLPOUT instead,
       which is what once made this probe the first thing to try on a black
       panel. On the rig (2026-12-16) it changed nothing: the panel was awake
       all along and the fault was the extension registers written outside the
       CSCON unlock (see st7796s_run_init_sequence()). The probe stays as a
       plain SLPOUT+DISPON nudge, not as evidence for a timing theory. */
    esp_err_t e = st7796s_send_command_raw(ST7796S_SLPOUT);
    if (e == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(120));
        e = st7796s_send_command_raw(ST7796S_DISPON);
    }
    if (e == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    st7796s_probe_end(report);
    return map_esp_err(e);
}

hal_status_t HAL_Display_ST7796S_TestHook_Reinit(st7796s_probe_report_t *report)
{
    if (!report) return HAL_ERR_INIT;

    st7796s_probe_begin(report);
    hal_status_t status = HAL_Display_ST7796S_Init();
    st7796s_probe_end(report);

    return status;
}

hal_status_t HAL_Display_ST7796S_TestHook_SetMadctlRaw(uint8_t val, st7796s_probe_report_t *report)
{
    if (!report) return HAL_ERR_INIT;
    if (!st7796s_spi) return HAL_ERR_INIT;

    st7796s_probe_begin(report);
    esp_err_t e = st7796s_send_cmd_with_byte(ST7796S_MADCTL, val);
    if (e == ESP_OK) {
        st7796s_current_madctl = val;   /* keep the driver's cache honest */
    }
    st7796s_probe_end(report);
    return map_esp_err(e);
}

hal_status_t HAL_Display_ST7796S_TestHook_SetColmod(uint8_t val, st7796s_probe_report_t *report)
{
    if (!report) return HAL_ERR_INIT;
    if (!st7796s_spi) return HAL_ERR_INIT;

    st7796s_probe_begin(report);
    esp_err_t e = st7796s_send_cmd_with_byte(ST7796S_COLMOD, val);
    st7796s_probe_end(report);
    return map_esp_err(e);
}

hal_status_t HAL_Display_ST7796S_TestHook_SetDc(int level, st7796s_probe_report_t *report)
{
    if (!report) return HAL_ERR_INIT;
    if (!st7796s_spi) return HAL_ERR_INIT;

    st7796s_probe_begin(report);

    if (level != 0 && level != 1) {
        /* toggle: flip the shadow, not the pad -- DC is output-only. */
        level = (s_dc_shadow == 1) ? 0 : 1;
    }
    st7796s_dc_set(level);

    st7796s_probe_end(report);
    return HAL_OK;
}

hal_status_t HAL_Display_ST7796S_TestHook_ReadId(st7796s_probe_report_t *report)
{
    if (!report) return HAL_ERR_INIT;
    if (!st7796s_spi) return HAL_ERR_INIT;

    st7796s_probe_begin(report);
    uint8_t id[4] = { 0, 0, 0, 0 };
    esp_err_t e = st7796s_read_id(id, sizeof(id));
    if (e == ESP_OK) {
        memcpy(report->readback, id, sizeof(id));
        report->readback_len = (uint8_t)sizeof(id);
    }
    st7796s_probe_end(report);
    return map_esp_err(e);
}

/* Hand the scratch to whoever draws next. Only the `gfx` probe needs it: it
   calls the production Fill() path, which claims the scratch and keeps it for
   the life of the task, so the HTTP task has to take it off the pump first and
   give it back afterwards -- see st7796s_scratch_claim() above. */
void HAL_Display_ST7796S_TestHook_ReleaseScratch(void)
{
    st7796s_scratch_release();
}

#endif /* CHRONOLINK_TEST_HOOKS && ESP_PLATFORM */

/* --------------------------------------------------------------------------
 * Ops table exported to the router
 * -------------------------------------------------------------------------- */
const display_backend_ops_t HAL_DISPLAY_ST7796S_OPS = {
    .name              = "st7796s",
    .init              = HAL_Display_ST7796S_Init,
    .deinit            = HAL_Display_ST7796S_Deinit,
    .draw_pixel        = HAL_Display_ST7796S_DrawPixel,
    .fill              = HAL_Display_ST7796S_Fill,
    .fill_rect         = HAL_Display_ST7796S_FillRect,
    .blit_row          = HAL_Display_ST7796S_BlitRow,
    .clear             = HAL_Display_ST7796S_Clear,
    .show              = HAL_Display_ST7796S_Show,
    .write_text        = HAL_Display_ST7796S_WriteText,
    .has_capability    = HAL_Display_ST7796S_HasCapability,
    .set_madctl        = HAL_Display_ST7796S_SetMadctl,
    .set_scroll_area   = HAL_Display_ST7796S_SetScrollArea,
    .set_scroll_start  = HAL_Display_ST7796S_SetScrollStart,
    .get_width         = HAL_Display_ST7796S_GetWidth,
    .get_height        = HAL_Display_ST7796S_GetHeight,
    .blit_rect         = HAL_Display_ST7796S_BlitRect,
};