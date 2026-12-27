/*
 * hal_touch_ft6336u.c
 *
 * ChronoLink V4 OS -- FocalTech FT6336U capacitive touch controller
 *
 * The controller hangs off the shared I2C0 bus at 0x38 and adds the two touch
 * GPIOs from pdl_pins.h: RST (GPIO3, active-low output) and INT (GPIO5,
 * active-low input).
 *
 * Layering: this file is HAL, so it may configure those two pads, but every
 * byte on the wire goes through HAL_I2C_Read() from hal_i2c.h. There is
 * deliberately no driver/i2c.h and no driver/i2c_master.h include here -- the
 * shared bus has one owner (hal_i2c_esp32.c) and one mutex, and a second
 * client talking to the peripheral directly would bypass that mutex and
 * corrupt RTC or sensor transfers.
 *
 * No GPIO interrupt is installed (no gpio_install_isr_service(), no
 * gpio_isr_handler_add()). An ISR cannot take the I2C bus mutex, and taking it
 * is what makes the shared bus safe; a 200 ms blocking take from an ISR would
 * be wrong, and a deferred task is exactly what a poll loop already is. So
 * consumers read HAL_TOUCH_IsInterruptAsserted() and call HAL_TOUCH_Read()
 * from their own task, and the I2C transfer runs in task context.
 */
#include "hal_touch_ft6336u.h"
#include "hal_i2c.h"
#include "pdl_pins.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "HAL_TOUCH";

/* FT6336U reset sequence: RST low for at least 1 ms once the supply is good,
   then >= 300 ms before the first I2C access (datasheet, "Power on reset").
   10 ms on the low pulse is a comfortable margin and is exactly one tick at the
   project's 100 Hz tick rate. */
#define TOUCH_RESET_LOW_MS      10u
#define TOUCH_RESET_SETTLE_MS   300u

/* Presence probing. The controller ACKs almost immediately after the settle
   delay; the retries exist for a boot where the RTC or a sensor is holding the
   shared bus. */
#define TOUCH_PROBE_ATTEMPTS    3
#define TOUCH_PROBE_GAP_MS      50u

#if defined(PDL_PIN_TOUCH_RST) && (PDL_PIN_TOUCH_RST >= 0) && \
    defined(PDL_PIN_TOUCH_INT) && (PDL_PIN_TOUCH_INT >= 0)
#define TOUCH_PINS_PRESENT 1
#else
#define TOUCH_PINS_PRESENT 0
#endif

static bool s_inited = false;

#if TOUCH_PINS_PRESENT
/* One clip warning per press (see HAL_TOUCH_Read). Cleared on every sample that
   is not clipped, so a gesture that stays outside the frame logs its first
   clipped sample only and one that leaves the frame starts over. Single writer:
   the one task that polls HAL_TOUCH_Read(). Inside the pin guard: a board with
   no touch pins must not carry an unused static (the read path here is the only
   user, and it is inside the same guard). */
static bool s_clip_logged = false;

/* Single forwarding wrapper, the same shape as hal_sensor_bme280.c: one place
   that knows the device address, and nothing below it knows the bus.
   Only reads are used. The controller's MODE / G_MODE / power registers are
   left at their post-reset defaults (active mode, interrupt reporting), which
   is what polling wants; a write helper would be dead code today. */
static hal_status_t touch_read_reg(uint8_t reg, uint8_t *buf, uint16_t len)
{
    return HAL_I2C_Read(HAL_TOUCH_I2C_ADDR, reg, buf, len);
}

/* Configure one of the two touch pads. Routing both through one helper keeps
   the pull / interrupt settings in a single place, and every caller checks the
   result: a pad whose configuration failed is never driven. No interrupt is
   ever enabled here -- see the file header. */
static hal_status_t touch_config_pin(int pin, gpio_mode_t mode, gpio_pullup_t pullup,
                                     const char *what)
{
    const gpio_config_t conf = {
        .pin_bit_mask = 1ULL << pin,
        .mode = mode,
        .pull_up_en = pullup,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_err_t err = gpio_config(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s GPIO%d config failed: %s", what, pin, esp_err_to_name(err));
        return HAL_ERR_DEV;
    }
    return HAL_OK;
}

static hal_status_t touch_set_rst(int level)
{
    const esp_err_t err = gpio_set_level((gpio_num_t)PDL_PIN_TOUCH_RST, level);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RST GPIO%d set %d failed: %s", (int)PDL_PIN_TOUCH_RST, level,
                 esp_err_to_name(err));
        return HAL_ERR_DEV;
    }
    return HAL_OK;
}

static void touch_delay_ms(uint32_t ms)
{
    TickType_t ticks = pdMS_TO_TICKS(ms);
    if (ticks == 0) {
        ticks = 1;   /* tick rate too coarse to express the delay */
    }
    vTaskDelay(ticks);
}
#endif /* TOUCH_PINS_PRESENT */

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

hal_status_t HAL_TOUCH_Init(void)
{
#if TOUCH_PINS_PRESENT
    if (s_inited) {
        return HAL_OK;
    }

    /* 1. Load the RST output latch HIGH *before* the pad becomes an output.
          The ESP32-S3 output latch resets to 0, so enabling the driver first
          would pulse RST low for an indeterminate time; writing the latch
          while the pad is still an input costs nothing and removes that. */
    hal_status_t hs = touch_set_rst(1);
    if (hs != HAL_OK) {
        return hs;
    }
    hs = touch_config_pin(PDL_PIN_TOUCH_RST, GPIO_MODE_OUTPUT, GPIO_PULLUP_DISABLE, "RST");
    if (hs != HAL_OK) {
        return hs;
    }

    /* 2. INT as a floating input while the controller is in reset. The
          controller drives INT open-drain and its state during reset is not
          specified; a pull-up here would only fight an undefined output. */
    hs = touch_config_pin(PDL_PIN_TOUCH_INT, GPIO_MODE_INPUT, GPIO_PULLUP_DISABLE, "INT");
    if (hs != HAL_OK) {
        return hs;
    }

    /* 3. Reset pulse: RST low 10 ms, then high, then 300 ms settle. */
    hs = touch_set_rst(0);
    if (hs != HAL_OK) {
        return hs;
    }
    touch_delay_ms(TOUCH_RESET_LOW_MS);

    hs = touch_set_rst(1);
    if (hs != HAL_OK) {
        return hs;
    }
    ESP_LOGI(TAG, "reset pulse on RST GPIO%d: low %u ms, high, %u ms settle",
             (int)PDL_PIN_TOUCH_RST, (unsigned)TOUCH_RESET_LOW_MS,
             (unsigned)TOUCH_RESET_SETTLE_MS);
    touch_delay_ms(TOUCH_RESET_SETTLE_MS);

    /* 4. INT into its steady state: input with the internal pull-up. INT is
          open-drain active-low, so the pin needs a pull-up to read high while
          the controller is idle. Modules that fit an external pull-up make
          this redundant; the internal one keeps a bare module readable. */
    hs = touch_config_pin(PDL_PIN_TOUCH_INT, GPIO_MODE_INPUT, GPIO_PULLUP_ENABLE, "INT");
    if (hs != HAL_OK) {
        return hs;
    }

    /* 5. The bus. Propagate a failure rather than probing: HAL_I2C_Read()
          would only repeat it, and the caller must not be told "no controller"
          when the bus itself never came up. */
    hs = HAL_I2C_Init();
    if (hs != HAL_OK) {
        ESP_LOGE(TAG, "HAL_I2C_Init failed (%d) -- touch controller unusable", (int)hs);
        return hs;
    }

    /* 6. Presence probe. An I2C ACK is the presence test; the ID values are
          logged for the bench and never compared, because a module with a
          different ID revision is still the same controller. */
    hal_status_t last = HAL_ERR_DEV;
    for (int attempt = 1; attempt <= TOUCH_PROBE_ATTEMPTS; ++attempt) {
        uint8_t vendor = 0;
        uint8_t chip = 0;
        last = touch_read_reg(HAL_TOUCH_REG_VENDOR_ID, &vendor, 1);
        if (last == HAL_OK) {
            last = touch_read_reg(HAL_TOUCH_REG_CHIP_ID, &chip, 1);
            if (last == HAL_OK) {
                s_inited = true;
                ESP_LOGI(TAG, "FT6336U present at 0x%02x: vendor ID 0x%02x, chip ID 0x%02x "
                              "(probe %d/%d; presence is the ACK, not the values)",
                         HAL_TOUCH_I2C_ADDR, vendor, chip, attempt, TOUCH_PROBE_ATTEMPTS);
                ESP_LOGI(TAG, "%u x %u clamp, INT on GPIO%d, polled (no GPIO ISR)",
                         (unsigned)HAL_TOUCH_MAX_X + 1u,
                         (unsigned)HAL_TOUCH_MAX_Y + 1u, (int)PDL_PIN_TOUCH_INT);
                return HAL_OK;
            }
        }

        ESP_LOGW(TAG, "FT6336U probe %d/%d failed (%d)%s", attempt, TOUCH_PROBE_ATTEMPTS,
                 (int)last, (attempt < TOUCH_PROBE_ATTEMPTS) ? " -- retrying" : "");
        if (attempt < TOUCH_PROBE_ATTEMPTS) {
            touch_delay_ms(TOUCH_PROBE_GAP_MS);
        }
    }

    /* Every attempt failed. Return what actually happened: HAL_ERR_DEV is a
       NACK (no controller), HAL_ERR_BUS is contention on the shared bus and
       HAL_ERR_INIT means the bus went away mid-probe. Collapsing all three
       into "absent" would hide a bus problem behind a hardware conclusion.
       RST is left high so a later retry succeeds without reconfiguring.

       Logged at W, not E: on a bare dev kit the panel is simply not fitted, so
       a red line at every boot is noise. Same level as HAL_RTC's "DS3231M not
       detected" and HAL_SENSORS' "Init FAIL"; the return value still carries
       the distinction, and main.c reports it at W as well. */
    ESP_LOGW(TAG, "FT6336U not responding at 0x%02x after %d probes -> %d (%s); "
                  "continuing without touch",
             HAL_TOUCH_I2C_ADDR, TOUCH_PROBE_ATTEMPTS, (int)last,
             (last == HAL_ERR_BUS)  ? "shared bus contended, not absent" :
             (last == HAL_ERR_INIT) ? "I2C bus unavailable" :
                                      "no ACK");
    return last;
#else
    /* No touch panel on this board. Returning HAL_OK would claim a controller
       that HAL_TOUCH_Read() can never sample. */
    ESP_LOGW(TAG, "HAL_TOUCH_Init: this board has no touch pins "
                  "(PDL_PIN_TOUCH_RST/PDL_PIN_TOUCH_INT < 0)");
    return HAL_ERR_DEV;
#endif
}

hal_status_t HAL_TOUCH_Read(uint16_t *x, uint16_t *y, hal_touch_event_t *ev)
{
    if (!x || !y || !ev) {
        return HAL_ERR_DEV;
    }
    if (!s_inited) {
        return HAL_ERR_INIT;
    }

#if TOUCH_PINS_PRESENT
    /* One 5-byte burst: 0x02 TD_STATUS plus 0x03..0x06 (touch point 1).
       HAL_I2C_Read() holds the bus mutex across the register write and the
       read, so all five bytes belong to one sample; a split read could pair an
       X from one frame with a Y from the next while another task uses the bus. */
    uint8_t buf[5] = {0};
    const hal_status_t hs = touch_read_reg(HAL_TOUCH_REG_TD_STATUS, buf, sizeof(buf));
    if (hs != HAL_OK) {
        /* HAL_ERR_BUS here means the bus-mutex take timed out: contention, not
           absence. It is passed through unchanged so the caller can tell the
           two apart and choose to skip a frame instead of retrying. */
        return hs;
    }

    if ((buf[0] & 0x0Fu) == 0u) {
        *ev = HAL_TOUCH_NONE;
        s_clip_logged = false;   /* a lift ends the press the flag belonged to */
        return HAL_OK;   /* *x / *y untouched: the last position stays readable */
    }

    /* Only point 1 is decoded. TD_STATUS counts the points the controller sees
       (a resting palm reports more than one); multi-touch is out of scope. */
    switch ((buf[1] >> 6) & 0x03) {
    case 0: *ev = HAL_TOUCH_DOWN; break;                 /* press down */
    case 1: *ev = HAL_TOUCH_UP;   break;                 /* lift up */
    case 2: *ev = HAL_TOUCH_MOVE; break;                 /* contact */
    default: *ev = HAL_TOUCH_NONE; break;                /* 3: reserved */
    }

    const uint16_t raw_x = (uint16_t)(((uint16_t)(buf[1] & 0x0Fu) << 8) | buf[2]);
    const uint16_t raw_y = (uint16_t)(((uint16_t)(buf[3] & 0x0Fu) << 8) | buf[4]);

    /* Clamp to the panel's own frame (320x480 portrait, measured -- see
       hal_touch_ft6336u.h). A controller that reports outside it (stray
       capacitance at the panel edge) would otherwise hand a consumer a
       coordinate that cannot be hit-tested against anything. */
    const bool clip_x = raw_x > HAL_TOUCH_MAX_X;
    const bool clip_y = raw_y > HAL_TOUCH_MAX_Y;
    *x = clip_x ? (uint16_t)HAL_TOUCH_MAX_X : raw_x;
    *y = clip_y ? (uint16_t)HAL_TOUCH_MAX_Y : raw_y;

    /* A clipped press is the one thing this clamp must not hide: it is the only
       place a reported coordinate is destroyed, so without a line for it a
       reported y of 470 and a reported y of 319 arrive upstairs as the same
       319 and nothing downstream can tell the two apart. So a press that lost a
       coordinate says so, once -- s_clip_logged keeps it to the first clipped
       sample of a press whether or not a DOWN event was seen (svc_touch
       handles a press whose DOWN was missed, so a MOVE-only gesture must still
       report), and a press inside the frame logs nothing.

       The frame itself is settled (docs/hardware.md 5.1): the bonded FT6336U
       reports 320x480 portrait and these bounds are that frame, so a line on a
       press at the rim of the glass is the edge noise the clamp exists for, and
       a line on a press in the middle of the glass means a different panel (or
       a different bonding) in the build -- re-measure before touching
       HAL_TOUCH_MAX_X/Y, and move HIL_TOUCH_MAX_X/Y with them (touch_api.h). */
    const bool clipped = clip_x || clip_y;
    if (clipped && !s_clip_logged) {
        ESP_LOGW(TAG, "press (%u,%u) clamped to (%u,%u) by the %ux%u panel frame: "
                      "edge noise, or this panel reports another frame "
                      "(docs/hardware.md 5.1)",
                 (unsigned)raw_x, (unsigned)raw_y,
                 (unsigned)*x, (unsigned)*y,
                 (unsigned)HAL_TOUCH_MAX_X + 1u, (unsigned)HAL_TOUCH_MAX_Y + 1u);
    }
    s_clip_logged = clipped;
    return HAL_OK;
#else
    return HAL_ERR_INIT;
#endif
}

hal_status_t HAL_TOUCH_Deinit(void)
{
    if (!s_inited) {
        return HAL_ERR_INIT;
    }

#if TOUCH_PINS_PRESENT
    /* Hold the controller in reset. RST low is the only state in which the part
       is guaranteed to stop scanning and stop pulling INT low; leaving it
       running after the driver is gone would keep a pad active that nothing
       reads. */
    const hal_status_t hs = touch_set_rst(0);
    if (hs != HAL_OK) {
        /* Still "inited": the pin is not in the state Deinit promised, so
           reporting success would be a lie and a retry must be possible. */
        return hs;
    }
    ESP_LOGI(TAG, "FT6336U held in reset (RST GPIO%d low)",
             (int)PDL_PIN_TOUCH_RST);
    s_clip_logged = false;   /* next init starts with a clean warning gate */
#endif

    s_inited = false;
    return HAL_OK;
}

bool HAL_TOUCH_IsInterruptAsserted(void)
{
#if TOUCH_PINS_PRESENT
    /* Active low, open-drain on the controller side: asserted == line low. */
    return gpio_get_level((gpio_num_t)PDL_PIN_TOUCH_INT) == 0;
#else
    return false;
#endif
}
