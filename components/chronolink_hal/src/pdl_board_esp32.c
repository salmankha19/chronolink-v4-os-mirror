#include "pdl_board.h"
#include "pdl_pins.h"      /* pins, PDL_BOARD_NAME/PDL_BOARD_ID and the
                              PDL_HAS_* capability flags for this board */
#include "board_pins.h"    /* always-built TU for board_pins.h's BOARD_LCD_*
                              cross-layer asserts (Step 5) */
#include "pdl_partitions.h"
#include "hal.h"
#include "hal_gpio_safe.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include <string.h>
#include "soc/soc_caps.h"

static const char *TAG = "pdl_board";

#if defined(PDL_PIN_LED_STATUS) && (PDL_PIN_LED_STATUS >= 0)
#define PINDBG_LED_STATUS PDL_PIN_LED_STATUS
#else
#define PINDBG_LED_STATUS -1
#endif

#if defined(PDL_PIN_I2C_SDA)
#define PINDBG_I2C_SDA PDL_PIN_I2C_SDA
#else
#define PINDBG_I2C_SDA -1
#endif

#if defined(PDL_PIN_I2C_SCL)
#define PINDBG_I2C_SCL PDL_PIN_I2C_SCL
#else
#define PINDBG_I2C_SCL -1
#endif

#if defined(PDL_PIN_SPI_MOSI)
#define PINDBG_SPI_MOSI PDL_PIN_SPI_MOSI
#else
#define PINDBG_SPI_MOSI -1
#endif

#if defined(PDL_PIN_SPI_MISO)
#define PINDBG_SPI_MISO PDL_PIN_SPI_MISO
#else
#define PINDBG_SPI_MISO -1
#endif

#if defined(PDL_PIN_SPI_SCLK)
#define PINDBG_SPI_SCLK PDL_PIN_SPI_SCLK
#else
#define PINDBG_SPI_SCLK -1
#endif

#if defined(PDL_PIN_SPI_CS_DISPLAY)
#define PINDBG_SPI_CS_DISPLAY PDL_PIN_SPI_CS_DISPLAY
#else
#define PINDBG_SPI_CS_DISPLAY -1
#endif

#if defined(PDL_PIN_DISPLAY_DC)
#define PINDBG_DISPLAY_DC PDL_PIN_DISPLAY_DC
#else
#define PINDBG_DISPLAY_DC -1
#endif

#if defined(PDL_PIN_DISPLAY_RST)
#define PINDBG_DISPLAY_RST PDL_PIN_DISPLAY_RST
#else
#define PINDBG_DISPLAY_RST -1
#endif

#if defined(PDL_PIN_DISPLAY_BL)
#define PINDBG_DISPLAY_BL PDL_PIN_DISPLAY_BL
#else
#define PINDBG_DISPLAY_BL -1
#endif

#if defined(PDL_PIN_RTC_INT) && (PDL_PIN_RTC_INT >= 0)
#define PINDBG_RTC_INT PDL_PIN_RTC_INT
#else
#define PINDBG_RTC_INT -1
#endif

#if defined(PDL_PIN_DF_TX)
#define PINDBG_DF_TX PDL_PIN_DF_TX
#else
#define PINDBG_DF_TX -1
#endif

#if defined(PDL_PIN_DF_RX)
#define PINDBG_DF_RX PDL_PIN_DF_RX
#else
#define PINDBG_DF_RX -1
#endif

#if defined(PDL_PIN_DF_BUSY)
#define PINDBG_DF_BUSY PDL_PIN_DF_BUSY
#else
#define PINDBG_DF_BUSY -1
#endif

#if defined(PDL_PIN_DF_RESET)
#define PINDBG_DF_RESET PDL_PIN_DF_RESET
#else
#define PINDBG_DF_RESET -1
#endif

#if defined(PDL_PIN_BUF_EN)
#define PINDBG_BUF_EN PDL_PIN_BUF_EN
#else
#define PINDBG_BUF_EN -1
#endif

#if defined(PDL_PIN_BUFFER_EN)
#define PINDBG_BUFFER_EN PDL_PIN_BUFFER_EN
#else
#define PINDBG_BUFFER_EN -1
#endif

#if defined(PDL_PIN_MOSFET_GATE)
#define PINDBG_MOSFET_GATE PDL_PIN_MOSFET_GATE
#else
#define PINDBG_MOSFET_GATE -1
#endif

#if defined(PDL_PIN_SAFE_MODE) && (PDL_PIN_SAFE_MODE >= 0)
#define PINDBG_SAFE_MODE PDL_PIN_SAFE_MODE
#else
#define PINDBG_SAFE_MODE -1
#endif

#if defined(PDL_PIN_AUDIO_SD_MODE) && (PDL_PIN_AUDIO_SD_MODE >= 0)
#define PINDBG_AUDIO_SD_MODE PDL_PIN_AUDIO_SD_MODE
#else
#define PINDBG_AUDIO_SD_MODE -1
#endif

#ifndef CONFIG_SOC_GPIO_PIN_COUNT
#error "CONFIG_SOC_GPIO_PIN_COUNT not defined -- soc/soc_caps.h should provide it"
#endif

/* ------------------------------------------------------------------ */
/* Board info table — ported from legacy src/platformDependentLayer/  */
/* pdl_board.c.                                                       */
/*                                                                    */
/* Every field is derived from the selected board header; nothing    */
/* here is a literal, so a new board cannot forget to update this     */
/* table (2026-12-14). The values come from the same macros the      */
/* rest of the HAL reads: PDL_BOARD_ID / PDL_BOARD_NAME next to the   */
/* pins in pdl_pins_<board>.h, and the PDL_HAS_* capability flags     */
/* that hal_init.c also uses for sensor registration.                 */
/* ------------------------------------------------------------------ */
static const pdl_board_info_t g_board_info = {
    .id = PDL_BOARD_ID,
    .name = PDL_BOARD_NAME,
    .has_rtc = PDL_HAS_RTC_DS3231M != 0,
    .has_sensors = (PDL_HAS_SENSOR_SHT4X != 0) ||
                   (PDL_HAS_SENSOR_BME280 != 0) ||
                   (PDL_HAS_SENSOR_VEML7700 != 0),
};

const pdl_board_info_t *pdl_board_get_info(void)
{
    return &g_board_info;
}

/* ------------------------------------------------------------------ */
/* Conservative ESP32-S3 GPIO validity guard.                         */
/* Used by hal_init.c to skip peripheral init if pins are invalid.    */
/* Note: 35..37 are PSRAM-connected on WROOM-1 N16R8 variants and     */
/* GPIO_IS_VALID_GPIO() correctly rejects them at runtime.            */
/* ------------------------------------------------------------------ */
bool valid_gpio(int pin)
{
        return (pin >= 0 && pin < CONFIG_SOC_GPIO_PIN_COUNT) && GPIO_IS_VALID_GPIO(pin);
}

static bool validate_pin(int pin, const char *name)
{
    if (pin >= 0 && pin < CONFIG_SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_GPIO(pin)) {
        return true;
    }

    ESP_LOGE("PINCHK", "Invalid pin for %s: %d", name, pin);
    return false;
}

static bool validate_output_pin(int pin, const char *name)
{
    if (!validate_pin(pin, name)) {
        return false;
    }

    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
        ESP_LOGE("PINCHK", "Pin for %s is not output-capable: %d", name, pin);
        return false;
    }

    return true;
}

static bool validate_pin_optional(int pin, const char *name)
{
    if (pin >= 0 && pin < CONFIG_SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_GPIO(pin)) {
        return true;
    }

    ESP_LOGD("PINCHK", "optional pin %s=%d not valid on this chip", name, pin);
    return false;
}

/* safe_pin_mask: return 0 for invalid pins and log a warning
 * Prevents shifting by negative or out-of-range values which produces
 * huge masks that later cause gpio_config/gpio_set_level errors.
 *
 * Caller contract: every call is written inside a preprocessor
 * `#if (PIN >= 0)` region. The runtime check here is a second line of
 * defence, not the first: a board header's -1 sentinel is a literal, and a
 * literal shift count can be folded and diagnosed (-Wshift-count-negative,
 * fatal under -Werror) before this check has any say. A new call site for a
 * pin that is -1 on any board must use the same #if.
 */
static uint64_t safe_pin_mask(int pin, const char *name)
{
    if (!validate_pin(pin, name)) {
        ESP_LOGW("PINCHK", "Mask skipped for %s due to invalid pin %d", name, pin);
        return 0ULL;
    }
    return (1ULL << pin);
}

static uint64_t safe_pin_mask_optional(int pin, const char *name)
{
    (void)name;
    if (pin >= 0 && pin < CONFIG_SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_GPIO(pin)) {
        return (1ULL << pin);
    }

    return 0ULL;
}

static void log_pindbg_line(void)
{
    ESP_LOGI("PINDBG",
             "PIN_LED_STATUS=%d PIN_I2C_SDA=%d PIN_I2C_SCL=%d PIN_SPI_MOSI=%d PIN_SPI_MISO=%d PIN_SPI_SCLK=%d PIN_SPI_CS_DISPLAY=%d PIN_DISPLAY_DC=%d PIN_DISPLAY_RST=%d PIN_DISPLAY_BL=%d PIN_RTC_INT=%d PIN_DF_TX=%d PIN_DF_RX=%d PIN_DF_BUSY=%d PIN_DF_RESET=%d PIN_BUF_EN=%d PIN_BUFFER_EN=%d PIN_MOSFET_GATE=%d PIN_SAFE_MODE=%d PIN_AUDIO_SD_MODE=%d",
             PINDBG_LED_STATUS,
             PINDBG_I2C_SDA,
             PINDBG_I2C_SCL,
             PINDBG_SPI_MOSI,
             PINDBG_SPI_MISO,
             PINDBG_SPI_SCLK,
             PINDBG_SPI_CS_DISPLAY,
             PINDBG_DISPLAY_DC,
             PINDBG_DISPLAY_RST,
             PINDBG_DISPLAY_BL,
             PINDBG_RTC_INT,
             PINDBG_DF_TX,
             PINDBG_DF_RX,
             PINDBG_DF_BUSY,
             PINDBG_DF_RESET,
             PINDBG_BUF_EN,
             PINDBG_BUFFER_EN,
             PINDBG_MOSFET_GATE,
             PINDBG_SAFE_MODE,
             PINDBG_AUDIO_SD_MODE);
}

/* Every assigned pin on the board, including the pads board init does not
 * configure. The touch RST/INT lines and the WS2812B DIN are owned by their
 * drivers at runtime -- that is a statement about who writes the pad, not
 * about whether two functions may share it. Two functions on one pad is a
 * schematic error whichever layer drives it, so the duplicate check below
 * covers them; they stay out of PINDBG and the validate_* range checks for
 * the documented ownership reason. Pins defined as -1 (function not fitted)
 * are skipped. */
typedef struct {
    int         pin;
    const char *name;
} pdl_pin_owner_t;

static const pdl_pin_owner_t s_assigned_pins[] = {
#ifdef PDL_PIN_I2C_SDA
    { PDL_PIN_I2C_SDA,       "I2C_SDA"       },
#endif
#ifdef PDL_PIN_I2C_SCL
    { PDL_PIN_I2C_SCL,       "I2C_SCL"       },
#endif
#ifdef PDL_PIN_SPI_MOSI
    { PDL_PIN_SPI_MOSI,      "SPI_MOSI"      },
#endif
#ifdef PDL_PIN_SPI_MISO
    { PDL_PIN_SPI_MISO,      "SPI_MISO"      },
#endif
#ifdef PDL_PIN_SPI_SCLK
    { PDL_PIN_SPI_SCLK,      "SPI_SCLK"      },
#endif
#ifdef PDL_PIN_SPI_CS_DISPLAY
    { PDL_PIN_SPI_CS_DISPLAY, "SPI_CS_DISPLAY" },
#endif
#ifdef PDL_PIN_DISPLAY_DC
    { PDL_PIN_DISPLAY_DC,    "DISPLAY_DC"    },
#endif
#ifdef PDL_PIN_DISPLAY_RST
    { PDL_PIN_DISPLAY_RST,   "DISPLAY_RST"   },
#endif
#ifdef PDL_PIN_DISPLAY_BL
    { PDL_PIN_DISPLAY_BL,    "DISPLAY_BL"    },
#endif
#ifdef PDL_PIN_SD_CS
    { PDL_PIN_SD_CS,         "SD_CS"         },
#endif
#ifdef PDL_PIN_AUDIO_SD_MODE
    { PDL_PIN_AUDIO_SD_MODE, "AUDIO_SD_MODE" },
#endif
#ifdef PDL_PIN_I2S_MCLK
    { PDL_PIN_I2S_MCLK,      "I2S_MCLK"      },
#endif
#ifdef PDL_PIN_AUDIO_AMP_EN
    { PDL_PIN_AUDIO_AMP_EN,  "AUDIO_AMP_EN"  },
#endif
#ifdef PDL_PIN_WS2812B_DIN
    { PDL_PIN_WS2812B_DIN,   "WS2812B_DIN"   },
#endif
#ifdef PDL_PIN_TOUCH_RST
    { PDL_PIN_TOUCH_RST,     "TOUCH_RST"     },
#endif
#ifdef PDL_PIN_TOUCH_INT
    { PDL_PIN_TOUCH_INT,     "TOUCH_INT"     },
#endif
#ifdef PDL_PIN_I2S_BCLK
    { PDL_PIN_I2S_BCLK,      "I2S_BCLK"      },
#endif
#ifdef PDL_PIN_I2S_WS
    { PDL_PIN_I2S_WS,        "I2S_WS"        },
#endif
#ifdef PDL_PIN_I2S_DOUT
    { PDL_PIN_I2S_DOUT,      "I2S_DOUT"      },
#endif
#ifdef PDL_PIN_I2S_DIN
    { PDL_PIN_I2S_DIN,       "I2S_DIN"       },
#endif
#ifdef PDL_PIN_RTC_INT
    { PDL_PIN_RTC_INT,       "RTC_INT"       },
#endif
#ifdef PDL_PIN_SAFE_MODE
    { PDL_PIN_SAFE_MODE,     "SAFE_MODE"     },
#endif
#ifdef PDL_PIN_LED_STATUS
    { PDL_PIN_LED_STATUS,    "LED_STATUS"    },
#endif
#ifdef PDL_PIN_DF_TX
    { PDL_PIN_DF_TX,         "DF_TX"         },
#endif
#ifdef PDL_PIN_DF_RX
    { PDL_PIN_DF_RX,         "DF_RX"         },
#endif
#ifdef PDL_PIN_DF_BUSY
    { PDL_PIN_DF_BUSY,       "DF_BUSY"       },
#endif
#ifdef PDL_PIN_DF_RESET
    { PDL_PIN_DF_RESET,      "DF_RESET"      },
#endif
#ifdef PDL_PIN_BUF_EN
    { PDL_PIN_BUF_EN,        "BUF_EN"        },
#endif
#ifdef PDL_PIN_BUFFER_EN
    { PDL_PIN_BUFFER_EN,     "BUFFER_EN"     },
#endif
#ifdef PDL_PIN_MOSFET_GATE
    { PDL_PIN_MOSFET_GATE,   "MOSFET_GATE"   },
#endif
};

/* O(n^2) over a table of tens of entries, once at boot. A collision is a
 * schematic error, so it fails pdl_board_init() instead of warning. */
static bool validate_pin_duplicates(void)
{
    const size_t n = sizeof(s_assigned_pins) / sizeof(s_assigned_pins[0]);
    bool ok = true;

    for (size_t i = 0; i < n; ++i) {
        if (s_assigned_pins[i].pin < 0) {
            continue;                   /* -1 = function not fitted */
        }
        for (size_t j = i + 1; j < n; ++j) {
            if (s_assigned_pins[j].pin < 0) {
                continue;
            }
            if (s_assigned_pins[i].pin != s_assigned_pins[j].pin) {
                continue;
            }
            ESP_LOGE("PINCHK", "Pin %d assigned to both %s and %s",
                     s_assigned_pins[i].pin,
                     s_assigned_pins[i].name,
                     s_assigned_pins[j].name);
            ok = false;
        }
    }

    return ok;
}

static esp_err_t validate_pdl_pins(void)
{
    bool ok = true;

#if defined(PDL_PIN_LED_STATUS) && (PDL_PIN_LED_STATUS >= 0)
    ok = validate_output_pin(PDL_PIN_LED_STATUS, "LED_STATUS") && ok;
#endif
#ifdef PDL_PIN_I2C_SDA
    (void)validate_pin_optional(PDL_PIN_I2C_SDA, "I2C_SDA");
#endif
#ifdef PDL_PIN_I2C_SCL
    (void)validate_pin_optional(PDL_PIN_I2C_SCL, "I2C_SCL");
#endif
#ifdef PDL_PIN_SPI_MOSI
    ok = validate_output_pin(PDL_PIN_SPI_MOSI, "SPI_MOSI") && ok;
#endif
#ifdef PDL_PIN_SPI_MISO
    ok = validate_pin(PDL_PIN_SPI_MISO, "SPI_MISO") && ok;
#endif
#ifdef PDL_PIN_SPI_SCLK
    ok = validate_output_pin(PDL_PIN_SPI_SCLK, "SPI_SCLK") && ok;
#endif
#ifdef PDL_PIN_SPI_CS_DISPLAY
    ok = validate_output_pin(PDL_PIN_SPI_CS_DISPLAY, "SPI_CS_DISPLAY") && ok;
#endif
#ifdef PDL_PIN_DISPLAY_DC
    ok = validate_output_pin(PDL_PIN_DISPLAY_DC, "DISPLAY_DC") && ok;
#endif
#if defined(PDL_PIN_DISPLAY_RST) && (PDL_PIN_DISPLAY_RST >= 0)
    /* -1 is the documented sentinel for a board whose panel RESET is tied to
       CHIP_PU (the ES3C40P rig): nothing to range-check, and the display
       driver issues SWRESET instead of a GPIO pulse. On V4 this is 16. */
    ok = validate_output_pin(PDL_PIN_DISPLAY_RST, "DISPLAY_RST") && ok;
#endif
#if defined(PDL_PIN_DISPLAY_BL) && (PDL_PIN_DISPLAY_BL >= 0)
    /* Optional, like LED_STATUS: a board without a backlight pin is legal
       (hal_backlight.c returns HAL_ERR_DEV for it). On V4 this is 8. */
    ok = validate_output_pin(PDL_PIN_DISPLAY_BL, "DISPLAY_BL") && ok;
#endif
#if defined(PDL_PIN_RTC_INT) && (PDL_PIN_RTC_INT >= 0)
    ok = validate_pin(PDL_PIN_RTC_INT, "RTC_INT") && ok;
#endif
#ifdef PDL_PIN_DF_TX
    ok = validate_pin(PDL_PIN_DF_TX, "DF_TX") && ok;
#endif
#ifdef PDL_PIN_DF_RX
    ok = validate_pin(PDL_PIN_DF_RX, "DF_RX") && ok;
#endif
#ifdef PDL_PIN_DF_BUSY
    ok = validate_pin(PDL_PIN_DF_BUSY, "DF_BUSY") && ok;
#endif
#ifdef PDL_PIN_DF_RESET
    ok = validate_pin(PDL_PIN_DF_RESET, "DF_RESET") && ok;
#endif
#ifdef PDL_PIN_BUF_EN
    ok = validate_pin(PDL_PIN_BUF_EN, "BUF_EN") && ok;
#endif
#ifdef PDL_PIN_BUFFER_EN
    ok = validate_pin(PDL_PIN_BUFFER_EN, "BUFFER_EN") && ok;
#endif
#ifdef PDL_PIN_MOSFET_GATE
    ok = validate_pin(PDL_PIN_MOSFET_GATE, "MOSFET_GATE") && ok;
#endif
#ifdef PDL_PIN_SAFE_MODE
    ok = validate_pin(PDL_PIN_SAFE_MODE, "SAFE_MODE") && ok;
#endif
#if defined(PDL_PIN_AUDIO_SD_MODE) && (PDL_PIN_AUDIO_SD_MODE >= 0)
    /* Driven as an output by pdl_board_config_pins() (silent boot) and by
       HAL_Audio_AmpSetEnabled() at playback time, so it must be
       output-capable. */
    ok = validate_output_pin(PDL_PIN_AUDIO_SD_MODE, "AUDIO_SD_MODE") && ok;
#endif
#if defined(PDL_PIN_AUDIO_AMP_EN) && (PDL_PIN_AUDIO_AMP_EN >= 0)
    /* The FM8002E /SHUTDOWN gate, ACTIVE LOW: owned and driven by the audio
       backend's HAL_Audio_AmpSetEnabled() at playback time (NOT by
       pdl_board_config_pins() -- the R26 pull-up keeps the amplifier off until
       the driver drives it LOW, which is the same boot state board init would
       produce), so it must be output-capable. */
    ok = validate_output_pin(PDL_PIN_AUDIO_AMP_EN, "AUDIO_AMP_EN") && ok;
#endif

    /* Duplicate coverage is separate from range validity: a pad can be
       perfectly valid and still carry two functions. This is the one check
       that also covers the touch lines and the lamp pin -- see
       s_assigned_pins for why ownership does not exempt them. */
    ok = validate_pin_duplicates() && ok;

    if (!ok) {
        ESP_LOGE("HWINIT", "pdl_board_init failed: invalid pin(s)");
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

static esp_err_t pdl_board_config_pins(void)
{
    ESP_LOGI(TAG, "Configuring board pins");

    /* single gpio_config_t used and reinitialized per block */
    gpio_config_t io_conf;
    memset(&io_conf, 0, sizeof(io_conf));

    /* Status LED */
#if defined(PDL_PIN_LED_STATUS) && (PDL_PIN_LED_STATUS >= 0)
    memset(&io_conf, 0, sizeof(io_conf));
    {
        uint64_t led_mask = safe_pin_mask(PDL_PIN_LED_STATUS, "LED_STATUS");
        if (led_mask == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        io_conf.pin_bit_mask = led_mask;
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_LOGD(TAG, "Config LED_STATUS mask=0x%llx", (unsigned long long)io_conf.pin_bit_mask);
        gpio_config(&io_conf);
        board_gpio_set_level(PDL_PIN_LED_STATUS, 0, "PDL_PIN_LED_STATUS");
    }
#endif

    /* I2C pins (SDA, SCL) - leave as inputs if not used by driver init.
       The `>= 0` terms are compile-time, not a runtime skip: the mask helpers
       below shift by their pin argument, and a -1 sentinel literal passed to
       them would be folded into `1ULL << -1` by the compiler even with a
       runtime range check inside the helper (-Werror fails the target). A
       board with no I2C bus carries the -1 sentinel and must compile. */
#if defined(PDL_PIN_I2C_SDA) && (PDL_PIN_I2C_SDA >= 0) && \
    defined(PDL_PIN_I2C_SCL) && (PDL_PIN_I2C_SCL >= 0)
    memset(&io_conf, 0, sizeof(io_conf));
    {
        uint64_t sda_mask = safe_pin_mask_optional(PDL_PIN_I2C_SDA, "I2C_SDA");
        uint64_t scl_mask = safe_pin_mask_optional(PDL_PIN_I2C_SCL, "I2C_SCL");
        if (sda_mask == 0 || scl_mask == 0) {
            ESP_LOGD("PINCHK", "Skipping board-level I2C GPIO preconfig; HAL_I2C will configure effective pins");
        } else {
            io_conf.pin_bit_mask = sda_mask | scl_mask;
            io_conf.mode = GPIO_MODE_INPUT_OUTPUT_OD;
            io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
            io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
            io_conf.intr_type = GPIO_INTR_DISABLE;
            ESP_LOGD(TAG, "Config I2C pins mask=0x%llx", (unsigned long long)io_conf.pin_bit_mask);
            gpio_config(&io_conf);
        }
    }
#endif

    /* SPI pins. Same compile-time reasoning as the I2C block above: all three
       masks come from safe_pin_mask() with a macro literal, so each pin needs
       the preprocessor `>= 0` test to keep a -1 sentinel out of the shift. */
#if defined(PDL_PIN_SPI_MOSI) && (PDL_PIN_SPI_MOSI >= 0) && \
    defined(PDL_PIN_SPI_MISO) && (PDL_PIN_SPI_MISO >= 0) && \
    defined(PDL_PIN_SPI_SCLK) && (PDL_PIN_SPI_SCLK >= 0)
    memset(&io_conf, 0, sizeof(io_conf));
    {
        uint64_t mosi_mask = safe_pin_mask(PDL_PIN_SPI_MOSI, "SPI_MOSI");
        uint64_t miso_mask = safe_pin_mask(PDL_PIN_SPI_MISO, "SPI_MISO");
        uint64_t sclk_mask = safe_pin_mask(PDL_PIN_SPI_SCLK, "SPI_SCLK");
        if (mosi_mask == 0 || miso_mask == 0 || sclk_mask == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        io_conf.pin_bit_mask = mosi_mask | miso_mask | sclk_mask;
        io_conf.mode = GPIO_MODE_INPUT_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_LOGD(TAG, "Config SPI pins mask=0x%llx", (unsigned long long)io_conf.pin_bit_mask);
        gpio_config(&io_conf);
    }
#endif

    /* Display control pins. D/C is required; RST is optional -- a board that
       ties the panel's RESET to CHIP_PU (ES3C40P rig) carries the -1 sentinel
       here, and the display driver resets the panel over SPI instead. The
       mask is built from whichever pins exist so the rig's gpio_config()
       never sees a shift of a negative value. Both pins use the preprocessor
       `>= 0` test for the reason given at safe_pin_mask(): a sentinel literal
       must never reach the shift, even guarded only by a runtime check. */
#if defined(PDL_PIN_DISPLAY_DC) && (PDL_PIN_DISPLAY_DC >= 0)
    memset(&io_conf, 0, sizeof(io_conf));
    {
        uint64_t dc_mask = safe_pin_mask(PDL_PIN_DISPLAY_DC, "DISPLAY_DC");
        if (dc_mask == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        uint64_t rst_mask = 0;
#if defined(PDL_PIN_DISPLAY_RST) && (PDL_PIN_DISPLAY_RST >= 0)
        rst_mask = safe_pin_mask(PDL_PIN_DISPLAY_RST, "DISPLAY_RST");
        if (rst_mask == 0) {
            return ESP_ERR_INVALID_ARG;
        }
#endif
        io_conf.pin_bit_mask = dc_mask | rst_mask;
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_LOGD(TAG, "Config display ctrl mask=0x%llx", (unsigned long long)io_conf.pin_bit_mask);
        gpio_config(&io_conf);
#if defined(PDL_PIN_DISPLAY_RST) && (PDL_PIN_DISPLAY_RST >= 0)
        board_gpio_set_level(PDL_PIN_DISPLAY_RST, 1, "PDL_PIN_DISPLAY_RST");
#endif
    }
#endif

    /* Backlight: deliberately NOT configured here.
     *
     * PDL_PIN_DISPLAY_BL (GPIO8 on V4, GPIO45 on the ES3C40P rig) belongs to
     * LEDC channel 0 / timer 0, which
     * `HAL_Backlight_Init()` (through hil_backlight_init() from
     * svc_backlight_start()) sets up: ledc_channel_config() routes the PWM
     * signal onto the pad and enables its output. Configuring it as a plain
     * GPIO output and driving it high here would be a second owner of the same
     * pad -- the level write would race the first duty update, and the "lit at
     * board init" it bought was a placebo that hid the duty-0 trap behind a
     * panel that looked alive.
     *
     * The consequence is honest: the panel is dark from reset until the first
     * hil_backlight_set() (a few hundred ms, after the display is initialised,
     * because a backlight with nothing drawn on it is just a grey rectangle).
     * svc_backlight_start() always applies a level before returning, and
     * app_main() calls it before the first frame is produced. If the backlight
     * pin were ever needed as a plain GPIO again, it would have to be
     * configured (and un-routed from LEDC) by that owner, not here.
     */
#ifdef PDL_PIN_DISPLAY_BL
    ESP_LOGD(TAG, "Display BL (GPIO%d) left for LEDC (HAL_Backlight_Init)",
             (int)PDL_PIN_DISPLAY_BL);
#endif

    /* Amplifier SD_MODE (MAX98357A pin 4, GPIO2).
     *
     * Driven LOW during board init, before any audio code can run, so the
     * amplifier is in hardware shutdown (0.6 uA, high-Z outputs) from the
     * earliest firmware instruction: a boot can never produce a click/pop, and
     * nothing is amplified until the audio HAL releases shutdown at playback
     * time. R15 already pulls the net low; the explicit drive removes any
     * window between reset release and the first HAL_Audio_AmpSetEnabled()
     * call, and makes the state independent of the resistor. */
#if defined(PDL_PIN_AUDIO_SD_MODE) && (PDL_PIN_AUDIO_SD_MODE >= 0)
    memset(&io_conf, 0, sizeof(io_conf));
    {
        uint64_t sd_mask = safe_pin_mask(PDL_PIN_AUDIO_SD_MODE, "AUDIO_SD_MODE");
        if (sd_mask == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        io_conf.pin_bit_mask = sd_mask;
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_LOGD(TAG, "Config AUDIO_SD_MODE mask=0x%llx", (unsigned long long)io_conf.pin_bit_mask);
        esp_err_t sd_cfg_err = gpio_config(&io_conf);
        if (sd_cfg_err != ESP_OK) {
            /* Deliberately NOT fatal. An un-drivable SD_MODE means no adhan,
               not a dead clock: the boot continues, and the failure is
               reported loudly at the first playback --
               HAL_Audio_AmpSetEnabled() retries gpio_config() and fails,
               svc_audio publishes EVENT_AUDIO_ERROR (stage=HAL_INIT, class
               3a'). Same policy as HAL_I2C_Init(): optional subsystem, the
               clock still keeps time. */
            ESP_LOGE(TAG, "AUDIO_SD_MODE gpio_config failed: %s -- audio will "
                          "report stage=HAL_INIT at the first adhan",
                     esp_err_to_name(sd_cfg_err));
        } else {
            board_gpio_set_level(PDL_PIN_AUDIO_SD_MODE, 0, "PDL_PIN_AUDIO_SD_MODE");
        }
    }
#endif

    /* RTC interrupt pin */
#if defined(PDL_PIN_RTC_INT) && (PDL_PIN_RTC_INT >= 0)
    memset(&io_conf, 0, sizeof(io_conf));
    {
        uint64_t rtc_mask = safe_pin_mask(PDL_PIN_RTC_INT, "RTC_INT");
        if (rtc_mask == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        io_conf.pin_bit_mask = rtc_mask;
        io_conf.mode = GPIO_MODE_INPUT;
        io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_NEGEDGE;
        ESP_LOGD(TAG, "Config RTC_INT mask=0x%llx", (unsigned long long)io_conf.pin_bit_mask);
        gpio_config(&io_conf);
    }
#endif

    ESP_LOGI(TAG, "Board pins configured");
    return ESP_OK;
}

/* Public init called by chronolink_hal during HAL_Init */
esp_err_t pdl_board_init(void)
{
    ESP_LOGI("HWINIT", "pdl_board_init start");

    log_pindbg_line();
    if (validate_pdl_pins() != ESP_OK) {
        return ESP_ERR_INVALID_ARG;
    }

    if (pdl_board_config_pins() != ESP_OK) {
        ESP_LOGE("HWINIT", "pdl_board_init failed during pin configuration");
        return ESP_ERR_INVALID_ARG;
    }

#if PDL_HAS_RTC_DS3231M
    ESP_LOGI(TAG, "RTC DS3231M capability enabled");
    /* RTC driver init is handled by hal_rtc_ds3231m.c. Informational only: the
       driver probes 0x68 either way and soft-fails when nothing answers, so a
       0 here does not stop a breakout that is actually wired from working. */
#endif

    /* No display capability log: the panel is selected by the Kconfig display
       backend choice (CHRONOLINK_HAL_DISPLAY_BACKEND_*), not by a PDL_HAS_*
       flag. PDL_HAS_DISPLAY_ST7796 was deleted on 2026-12-14 with the other
       zero-consumer capability flags (see pdl_pins_v4.h). */

    ESP_LOGI("HWINIT", "pdl_board_init done");
    return ESP_OK;
}