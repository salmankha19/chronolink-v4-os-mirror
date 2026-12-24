#include "hal.h"
#include "hal_gpio.h"
#include "hal_i2c.h"
#include "hal_spi.h"
#include "hal_rtc.h"
#include "hal_display.h"
#include "hal_sensors.h"
#include "hal_sensor_bme280.h"
#include "hal_sensor_sht4x.h"
#include "hal_sensor_veml7700.h"
#include "pdl_pins.h"      /* PDL_HAS_SENSOR_* -- board capabilities live in
                              the board header the dispatcher selects */
#include "pdl_compat.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_heap_caps.h"   /* heap_caps_get_{total,free}_size -- the PSRAM
                              report below. Version-stable API; never
                              esp_psram.h (docs/LVGL_MIGRATION_PLAN.md). */

/* CONFIG_CHRONOLINK_V4_DISPLAY used to guard a set of commented-out
   router/manager/gfx headers here. No Kconfig defines that symbol, so the guard
   was always false and the block could never compile in; it was removed on
   2026-12-08 (DEFERRED_WORK A2). Do not reintroduce a CONFIG_ symbol that no
   Kconfig defines. */

#ifdef CONFIG_DEBUG_DISPLAY_CAPS
#include "esp_log.h"

static const char *DISPLAY_CAP_TAG = "DISPLAY_CAPS";

static const char *cap_name(hal_display_cap_t cap)
{
    switch (cap) {
    case HAL_CAP_DRAW_PIXEL:   return "DRAW_PIXEL";
    case HAL_CAP_FILL:         return "FILL";
    case HAL_CAP_CLEAR:        return "CLEAR";
    case HAL_CAP_SHOW:         return "SHOW";
    case HAL_CAP_TEXT:         return "TEXT";
    case HAL_CAP_BITMAP:       return "BITMAP";
    case HAL_CAP_BRIGHTNESS:   return "BRIGHTNESS";
    case HAL_CAP_ORIENTATION:  return "ORIENTATION";
    default:                   return "UNKNOWN";
    }
}

static void log_display_caps(void)
{
    hal_display_cap_t caps[] = {
        HAL_CAP_DRAW_PIXEL, HAL_CAP_FILL, HAL_CAP_CLEAR, HAL_CAP_SHOW,
        HAL_CAP_TEXT, HAL_CAP_BITMAP, HAL_CAP_BRIGHTNESS, HAL_CAP_ORIENTATION
    };

    for (size_t i = 0; i < sizeof(caps)/sizeof(caps[0]); ++i) {
        hal_status_t s = HAL_Display_HasCapability(caps[i]);
        ESP_LOGI(DISPLAY_CAP_TAG, "%s -> %s", cap_name(caps[i]),
                 (s == HAL_OK) ? "OK" : "NOT SUPPORTED");
    }
}
#endif /* CONFIG_DEBUG_DISPLAY_CAPS */

static const char *TAG = "HAL_INIT";

/* ensure the keep symbol is referenced so the linker keeps it */
#ifdef CONFIG_CHRONOLINK_USE_MOCK_DISPLAY
extern const char keep_display_caps[];
static void __attribute__((constructor)) keep_display_caps_ref_init(void)
{
    volatile const char *p = keep_display_caps;
    (void)p;
}
#endif

/* PSRAM presence report (LVGL migration Phase 0, docs/LVGL_MIGRATION_PLAN.md).
   CONFIG_SPIRAM_BOOT_INIT=y makes the IDF start-up code map and register the
   external RAM before app_main(), so this is the first HAL-level point after
   heap init and the size is already final. The query goes through
   esp_heap_caps.h only (MALLOC_CAP_SPIRAM), never esp_psram.h, so the line
   survives an IDF version bump and still compiles with CONFIG_SPIRAM off --
   it reports 0 there. CONFIG_SPIRAM_IGNORE_NOTFOUND=y keeps "PSRAM absent" a
   warning, not a boot abort: the board continues on internal SRAM. Log only:
   no panic, no assert, no behaviour change. */
static void log_psram_status(void)
{
    const size_t total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    const size_t free_bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    if (total == 0) {
        ESP_LOGW(TAG, "PSRAM not found; continuing on internal SRAM");
        return;
    }

    ESP_LOGI(TAG, "PSRAM: total=%u KB free=%u KB",
             (unsigned)(total / 1024u), (unsigned)(free_bytes / 1024u));
}


hal_status_t HAL_Init(void)
{
    hal_status_t hs;

    /* After heap init (IDF start-up, before app_main): report the PSRAM heap. */
    log_psram_status();

    /* Board level platform init (PDL). Keep existing behavior that returns esp_err_t */
    esp_err_t board_err = pdl_board_init();
    if (board_err != ESP_OK) {
        ESP_LOGE(TAG, "pdl_board_init failed: %s (%d)", esp_err_to_name(board_err), (int)board_err);
        return HAL_ERR_INIT;
    }

    /* GPIO is foundational; treat failure as fatal */
    HAL_GPIO_Init();

    /* I2C. HAL_I2C_Init() takes SDA/SCL from pdl_pins.h and rejects invalid
       pins itself -- no fallback pins are substituted. A failure here is
       not fatal: the clock still runs (NTP supplies the time) and only the
       RTC and the I2C sensors are left out below. */
    hs = HAL_I2C_Init();
    const bool i2c_ok = (hs == HAL_OK);
    if (!i2c_ok) {
        ESP_LOGE(TAG, "HAL_I2C_Init failed (%d) -- continuing without RTC/sensors", (int)hs);
    }

    /* SPI bus init. HAL_SPI_Init() is the single owner of the shared SPI
       bus configuration and must run before any driver that uses the bus
       (e.g. the ST7796S display backend). It's idempotent, so calling it
       here explicitly is safe even if a driver also tries to init later. */
    hs = HAL_SPI_Init();
    if (hs != HAL_OK) {
        ESP_LOGE(TAG, "HAL_SPI_Init failed (%d)", (int)hs);
        return hs;
    }

    /* RTC (soft-fail: the system can run without one). Skipped when the
       I2C bus never came up -- its probe would only repeat that failure. */
    if (i2c_ok) {
        hs = HAL_RTC_Init();
        if (hs != HAL_OK) {
            ESP_LOGE(TAG, "HAL_RTC_Init failed (%d)", (int)hs);
            return hs;
        }
    } else {
        ESP_LOGW(TAG, "Skipping HAL_RTC_Init: I2C bus unavailable");
    }

    /* Concrete display driver: the router in hal_display.c dispatches to
       whichever backend Kconfig selected, and headless returns HAL_OK.
       HAL_GFX_Init() is called by display_manager once the panel is up, not
       here (the commented-out call it replaced took width/height arguments the
       current API does not have).

       The #ifdef CONFIG_CHRONOLINK_V4_DISPLAY wrapper around this call was
       removed on 2026-12-08 (DEFERRED_WORK A2) together with the
       commented-out router/manager/gfx calls it carried. No Kconfig defines
       that symbol, so only the #else branch was ever compiled and the two
       branches were identical anyway. The commented-out GFX block also
       referenced CONFIG_CHRONOLINK_GFX_WIDTH/_HEIGHT, which no Kconfig
       defines either. */
    hs = HAL_Display_Init();
    if (hs != HAL_OK) {
        ESP_LOGE(TAG, "HAL_Display_Init failed (%d)", (int)hs);
        return hs;
    }

#ifdef CONFIG_DEBUG_DISPLAY_CAPS
    log_display_caps();
#endif

    /* Sensors (optional) — only register drivers for hardware actually
       present on this board, per the PDL_HAS_SENSOR_* flags in the board
       header (pdl_pins.h -> pdl_pins_<board>.h). Registering a driver for a
       chip that isn't populated wastes a registry slot and produces
       misleading "Init FAIL" log noise every boot. */
#if PDL_HAS_SENSOR_BME280
    (void)HAL_Sensor_Register(&HAL_SENSOR_BME280_DRIVER);
#endif
#if PDL_HAS_SENSOR_SHT4X
    (void)HAL_Sensor_Register(&HAL_SENSOR_SHT4X_DRIVER);
#endif
#if PDL_HAS_SENSOR_VEML7700
    (void)HAL_Sensor_Register(&HAL_SENSOR_VEML7700_DRIVER);
#endif

    if (i2c_ok) {
        hs = HAL_Sensors_Init();
        if (hs != HAL_OK) {
            ESP_LOGE(TAG, "HAL_Sensors_Init failed (%d)", (int)hs);
            return hs;
        }
    } else {
        /* Every driver registered above is an I2C part; probing them with
           the bus down would only log one failure each. */
        ESP_LOGW(TAG, "Skipping HAL_Sensors_Init: I2C bus unavailable");
    }

    /* Audio is deliberately NOT initialised here.
     *
     * svc_audio owns the I2S lifecycle: it calls audio_output_start() (HIL ->
     * hal_audio_get_ops()->output_start(), which drives the amplifier and then
     * HAL_Audio_Init()) only when a playback is requested, and
     * audio_output_stop() right after the last PCM buffer is written. (The old
     * HIL wrappers audio_init()/audio_deinit() had zero callers and are gone.)
     * Initialising at boot would
     * leave an enabled I2S channel (and its DMA descriptors) idle for the
     * whole uptime, which is exactly what the "no idle I2S instance"
     * invariant in docs/audio-adhan-design.md section 5-I2 forbids, and it
     * would make a Play-vs-Deinit race reachable from a second task.
     *
     * Consequence: "MAX98357A I2S ready" now appears at the first adhan, not
     * during HAL_Init(). A board without a working amp therefore fails
     * audibly-and-logged at playback time (EVENT_AUDIO_ERROR,
     * stage=HAL_INIT) instead of at boot. Nothing else in the boot path
     * depends on audio being up. See docs/boot.md "HAL_Init() order". */

    ESP_LOGI(TAG, "HAL initialized successfully");
    return HAL_OK;
}