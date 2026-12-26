/*
 * hal_audio_es8311.c
 *
 * ChronoLink V4 OS — ES8311 codec -> FM8002E amplifier (ES3C40P rig)
 *
 * The rig's audio chain is two parts in series (docs/hardware.md section 2.3):
 *
 *   ESP32-S3 --I2S--> ES8311 codec --analog--> FM8002E amplifier --> speaker
 *   BCLK 5, WS 7,          I2C 0x18 on the         /SHUTDOWN on GPIO1
 *   DOUT 8, MCLK 4         shared I2C0 bus         (ACTIVE LOW, R26 pull-up)
 *   (DIN 6 = ES8311 ASDOUT, the codec's mic data -- unused: playback only.
 *    DOUT/DIN are named from the ESP32's side; the manual's I2S_DO/I2S_DI are
 *    the codec's. See the direction note in pdl_pins_es3c40p.h.)
 *
 * ADOPTED THE VENDOR CODEC DRIVER (2026-12-26). The ES8311 register sequence is
 * no longer written here: it is espressif/esp_codec_dev (`es8311_codec_new` /
 * `esp_codec_dev_open` / `esp_codec_dev_write` / `esp_codec_dev_set_out_vol` /
 * `esp_codec_dev_close`), fetched as a managed component by the idf_component.yml
 * beside the CMakeLists. The hand-rolled register table (park, clock manager
 * 0x01-0x08 derived for MCLK = 256 x fs, the two-stage VMID charge, the
 * read-back proof, the asserted trap bytes and the percent -> 0x32 mapping) was
 * REMOVED with it: it never produced sound on the rig, and a working reference
 * on the IDENTICAL board -- same ES8311, same FM8002E, same pins, same I2C
 * address -- runs the vendor driver:
 *
 *   https://github.com/rooyster/es3c40p-rtsp-viewer/blob/main/main/audio.c
 *
 * The configuration below is that reference's, with the pin values taken from
 * the PDL instead of the reference's own board header (docs/hardware.md 2.3):
 *
 *   i2s_new_channel(I2S_NUM_0, I2S_ROLE_MASTER), auto_clear = true
 *   std mode: I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(16BIT, I2S_SLOT_MODE_MONO),
 *             44.1 kHz, mclk_multiple = 256, mclk/bclk/ws/dout from pdl_pins.h,
 *             din = I2S_GPIO_UNUSED
 *   es8311_codec_cfg_t: codec_mode = DAC, master_mode = false (the ESP32-S3 is
 *             the clock master), use_mclk = true, hw_gain = 5.0 V / 3.3 V
 *   esp_codec_dev_open(bits = 16, channel = 1, rate = 44100)
 *   esp_codec_dev_write(mono samples, untouched)
 *
 * TWO DELIBERATE DIFFERENCES FROM THE REFERENCE, both reported with their
 * reason in docs/hardware.md 2.3:
 *
 *   1. pa_pin = -1, not GPIO1. The reference lets es8311_codec_cfg_t.pa_pin
 *      drive the FM8002E's /SHUTDOWN. This tree keeps the gate in
 *      HAL_Audio_AmpSetEnabled() below, because that gate carries two
 *      requirements the vendor's `es8311_pa_power` does not implement: the
 *      FM8002E T_D >= 100 ms wake-up wait (vendor: none) and the pop-control
 *      ORDER this tree documents (codec unmuted first, amplifier second --
 *      the vendor's `es8311_enable` enables the PA *before* it unmutes the
 *      DAC). Driving the pin from both places would be two owners of one pad,
 *      so the vendor side is switched off with pa_pin = -1 and GPIO1 stays
 *      this file's alone. pa_reverted = true is kept as the recorded polarity.
 *   2. The ctrl_if is a LOCAL audio_codec_ctrl_if_t adapter over
 *      HAL_I2C_Write() / HAL_I2C_Read() (es8311_ctrl_* below) instead of
 *      audio_codec_new_i2c_ctrl(). hal_i2c_esp32.c owns I2C0 with the LEGACY
 *      IDF driver (`driver/i2c.h`, a port, no `i2c_master_bus_handle_t`), so
 *      there is no bus handle to hand over, and esp_codec_dev's own ctrl_if
 *      would need either a new-driver handle (a full HAL migration) or
 *      CODEC_I2C_BACKWARD_COMPATIBLE, which talks to the raw port BEHIND the
 *      HAL's bus mutex. The adapter keeps ONE route to the codec: the HAL's
 *      bus, its mutex and its error mapping (DEFERRED_WORK A8 -- the HAL owns
 *      the bus, the codec never calls HAL_I2C_Init()).
 *
 * WHAT THIS FILE STILL OWNS: the I2S channel (created here, handed to
 * esp_codec_dev as `tx_handle`), the pins and their PDL source, the 44.1 kHz /
 * 256 x fs clock facts, the chip-id probe (esp_codec_dev's ES8311 driver does
 * NOT read 0xFD/0xFE -- it logs "Work in Slave mode" and writes), the
 * FM8002E gate and its T_D wait, the chunking and cooperative stop of a mono
 * buffer (HAL_AUDIO_CHUNK_SAMPLES / HAL_Audio_Stop), the volume percentage ->
 * esp_codec_dev_set_out_vol() call (plus the 0 % mute, because the vendor maps
 * 0 % to 0x00 = -95.5 dB, not to silence), and the bring-up / teardown order.
 *
 * The mono buffer stays mono: the vendor data interface writes it to a MONO-slot
 * channel unchanged -- no duplication, no scaling. Volume is the codec's DAC
 * register (0x32), written by the vendor driver.
 *
 * Rig-only backend: the whole file sits behind
 * #if defined(PDL_AUDIO_BACKEND_ES8311), which pdl_pins_es3c40p.h sets and
 * pdl_pins_v4.h does not. A board that selects another backend compiles this
 * translation unit to one harmless declaration.
 *
 * Dispatch: the public HAL_Audio_* functions below ARE the backend's
 * hal_audio_ops_t entries (no wrapper thunks), and hal_audio_selector.c is the
 * one place that table is named (hal_audio_get_ops()).
 *
 * Copyright (c) 2026 ChronoLink Project
 */
/* The board header FIRST: it is what defines PDL_AUDIO_BACKEND_ES8311 and the
   pins this driver reads. Reached through board_pins.h -> pdl_pins.h ->
   pdl_pins_<board>.h, so backend selection and pin values arrive from the one
   board fact source. */
#include "board_pins.h"

#if defined(PDL_AUDIO_BACKEND_ES8311)

#include "hal_audio.h"
/* HAL_AUDIO_CHUNK_SAMPLES: the chunk size play() writes at, kept as ONE source
   even though the channel itself is no longer hal_audio_i2s.c's on this board. */
#include "hal_audio_i2s.h"
#include "hal_i2c.h"
/* The ES8311 datasheet facts this file still needs: the I2C address (0x18) and
   the chip-id pair the probe reads. The register map itself belongs to
   esp_codec_dev now. */
#include "es8311_regs.h"
#include "esp_log.h"
#include "driver/gpio.h"
/* I2S_MCLK_MULTIPLE_256 / I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG: the channel is
   created here (the vendor data interface takes the handle), so the MCLK ratio
   the codec's clock manager divides is stated here. */
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
/* The vendor codec stack. esp_codec_dev_defaults.h brings the I2S data
   interface (audio_codec_new_i2s_data); es8311_codec.h the ES8311 interface.
   Both are the real managed component in firmware and the stand-ins under
   hal_audio_host_tests/stubs in the host suite -- this file is identical in
   both. */
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"

static const char *TAG = "HAL_AUDIO";

/* The codec cannot work without a real master clock (it divides MCLK in its
   clock manager; it never derives one from BCLK on this board), so a board
   that selects this backend and carries no MCLK pin is a build error rather
   than a silent no-sound image. */
#if !defined(PDL_PIN_I2S_MCLK) || (PDL_PIN_I2S_MCLK < 0)
#error "PDL_AUDIO_BACKEND_ES8311 needs a real MCLK pin (PDL_PIN_I2S_MCLK)"
#endif
#if !defined(PDL_PIN_AUDIO_AMP_EN)
#error "PDL_AUDIO_BACKEND_ES8311 needs PDL_PIN_AUDIO_AMP_EN (the FM8002E gate)"
#endif

/* ---- the chain's fixed facts (docs/hardware.md section 2.3) -------------- */

#define ES8311_RATE_HZ           44100  /* same rate the V4 backend and the
                                           adhan assets use                    */
/* MCLK = 256 x fs, the row the vendor's coefficient table has for 44.1 kHz
   ({11289600, 44100, ...} in esp_codec_dev's es8311.c) and the ratio the I2S
   channel is asked for. 11 289 600 Hz. */
#define ES8311_MCLK_MULT         256
#define ES8311_MCLK_HZ           (ES8311_RATE_HZ * ES8311_MCLK_MULT)  /* 11289600 */
PDL_STATIC_ASSERT(ES8311_MCLK_HZ == 11289600,
                  "MCLK = 256 x 44100 = 11.2896 MHz is a row of the vendor's coefficient table");

/* The hardware gain the vendor driver compensates (esp_codec_dev_vol.h:
   MAX_GAIN = 20 log10(Vpa / Vdac)). 5.0 V PA rail / 3.3 V codec AVDD =
   +3.6 dB, so esp_codec_dev_set_out_vol(100) asks the DAC for 0 dB and the
   vendor writes 0x32 = 0xC6 (+3.6 dB) -- 7.6 dB above the old -4.0 dB
   ceiling and unverified against the FM8002E rail. Init therefore arms 80,
   the reference-proven level. See the ceiling note in docs/hardware.md 2.3:
   the bench gate that note names is still open. */
#define ES8311_PA_VOLTAGE        5.0f
#define ES8311_CODEC_DAC_VOLTAGE 3.3f

/* FM8002E T_D = 100 ms (chip wake-up time, datasheet) from /SHUTDOWN low to
   usable output -- over ten times the MAX98357A tON the V4 driver guards for.
   docs/hardware.md section 2.3 says wait >= 100 ms and use 120-150 ms of
   margin (the datasheet gives only a typical value): 120 ms is that margin.
   Paid inside HAL_Audio_AmpSetEnabled(true), i.e. before the first sample. */
#define HAL_AUDIO_AMP_TD_GUARD_MS  120

/* The longest register burst the control adapter forwards. hal_i2c_esp32.c
   builds its transmit frame in a 64-byte stack buffer (register byte + data),
   so 63 data bytes is the hard limit there; every ES8311 register access is
   one byte anyway. */
#define ES8311_CTRL_MAX_DATA_LEN   63

/* 100 % is the API clamp ceiling (the vendor's hw_gain-compensated 0 dB). */
#define ES8311_VOL_CEIL_PCT        100u

/* The level Init arms: 80 is the reference-proven level on this exact board
   (rooyster/es3c40p-rtsp-viewer, VOLUME 80); 100 maps to ~+3.6 dB via
   hw_gain{5.0, 3.3}, 7.6 dB above the old -4.0 dB ceiling and unverified
   against the FM8002E rail (docs/hardware.md 2.3). */
#define ES8311_VOL_INIT_PCT        80u

/* ---- state --------------------------------------------------------------- *
 * One channel, one codec stack, one FM8002E gate.
 *   RIG_IDLE      nothing created: Init has not run, or teardown finished.
 *   RIG_BUILDING  HAL_Audio_Init() is part-way; the unwind is the same
 *                 es8311_teardown() the stop uses.
 *   RIG_OPEN      up and accepting plays.
 * s_amp_enabled / s_amp_gpio_ready are the FM8002E gate's own state, with the
 * same discipline as the MAX98357A's SD_MODE: disable iff we enabled. */
typedef enum {
    RIG_IDLE = 0,
    RIG_BUILDING,
    RIG_OPEN
} rig_state_t;

static rig_state_t s_state = RIG_IDLE;
static i2s_chan_handle_t s_tx = NULL;              /* the TX channel we created */
static const audio_codec_if_t *s_codec_if = NULL;  /* es8311_codec_new()        */
static const audio_codec_data_if_t *s_data_if = NULL;
static esp_codec_dev_handle_t s_dev = NULL;        /* esp_codec_dev_new()       */
static bool s_stop_requested = false;              /* HAL_Audio_Stop() flag     */
static uint8_t s_volume_pct = 80;                  /* last applied percentage   */

/* Return codes of the vendor bring-up steps, captured so HAL_Audio_Init() can
   print ONE summary line at the end (observability, 2026-12-26). The two
   functions that answer with a pointer (es8311_codec_new, esp_codec_dev_new)
   are recorded as ESP_CODEC_DEV_OK when they returned one and
   ESP_CODEC_DEV_DRV_ERR when they returned NULL, so every step the summary
   names has a numeric code. ES8311_RC_NOT_REACHED is the pre-bring-up value. */
#define ES8311_RC_NOT_REACHED (-999)
static int s_rc_codec_new = ES8311_RC_NOT_REACHED; /* es8311_codec_new()        */
static int s_rc_dev_new   = ES8311_RC_NOT_REACHED; /* esp_codec_dev_new()       */
static int s_rc_open      = ES8311_RC_NOT_REACHED; /* esp_codec_dev_open()      */
static int s_rc_set_vol   = ES8311_RC_NOT_REACHED; /* esp_codec_dev_set_out_vol */


#if defined(PDL_PIN_AUDIO_AMP_EN) && (PDL_PIN_AUDIO_AMP_EN >= 0)
static bool s_amp_enabled = false;
static bool s_amp_gpio_ready = false;
#endif

/* True while this driver is holding the FM8002E's /SHUTDOWN low. */
static bool amp_is_enabled(void)
{
#if defined(PDL_PIN_AUDIO_AMP_EN) && (PDL_PIN_AUDIO_AMP_EN >= 0)
    return s_amp_enabled;
#else
    return false;
#endif
}

/* ---- control interface: the HAL's I2C bus as an audio_codec_ctrl_if_t ----- *
 * The vendor ES8311 driver talks to the codec ONLY through this vtable
 * (read_reg / write_reg), so this adapter is the ONE place the codec touches
 * the bus -- and it goes through HAL_I2C_Write() / HAL_I2C_Read(), which own
 * the bus mutex and map every failure. It never calls HAL_I2C_Init(): the HAL
 * owns the bus and self-initialises lazily (DEFERRED_WORK A8).
 *
 * "is_open" is therefore not a bus state: the HAL's bus exists for the life of
 * the image. It is the adapter's own open/close bracket, which es8311_codec_new()
 * requires (it refuses a ctrl_if that reports closed) and which the teardown
 * closes again.
 *
 * The stack instance is static: no heap, nothing to free, and it outlives
 * audio_codec_delete_codec_if(), whose es8311_close() still writes registers
 * through it. */
typedef struct {
    audio_codec_ctrl_if_t base;
    bool                  is_open;
} es8311_ctrl_t;

static es8311_ctrl_t s_ctrl;

static int es8311_ctrl_open(const audio_codec_ctrl_if_t *ctrl, void *cfg, int cfg_size)
{
    (void)cfg;        /* there is nothing to configure: the address and the
                         bus are board facts, not a runtime parameter */
    (void)cfg_size;
    if (ctrl == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    ((es8311_ctrl_t *)ctrl)->is_open = true;
    return ESP_CODEC_DEV_OK;
}

static bool es8311_ctrl_is_open(const audio_codec_ctrl_if_t *ctrl)
{
    return (ctrl != NULL) && ((const es8311_ctrl_t *)ctrl)->is_open;
}

static int es8311_ctrl_close(const audio_codec_ctrl_if_t *ctrl)
{
    if (ctrl == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    ((es8311_ctrl_t *)ctrl)->is_open = false;
    return ESP_CODEC_DEV_OK;
}

/* One-byte register address (reg_len == 1) -- the ES8311 has no 16-bit
   registers, so a wider address is a caller bug, refused not truncated. */
static int es8311_ctrl_write_reg(const audio_codec_ctrl_if_t *ctrl, int reg,
                                 int reg_len, void *data, int data_len)
{
    if (ctrl == NULL || data == NULL || reg_len != 1 || reg < 0 || reg > 0xFF ||
        data_len <= 0 || data_len > ES8311_CTRL_MAX_DATA_LEN) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (!es8311_ctrl_is_open(ctrl)) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    hal_status_t st = HAL_I2C_Write(ES8311_I2C_ADDR, (uint8_t)reg,
                                    (const uint8_t *)data, (uint16_t)data_len);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "ES8311 register write 0x%02X failed (%d) -- the HAL bus refused it",
                 (unsigned)reg, (int)st);
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    return ESP_CODEC_DEV_OK;
}

static int es8311_ctrl_read_reg(const audio_codec_ctrl_if_t *ctrl, int reg,
                                int reg_len, void *data, int data_len)
{
    if (ctrl == NULL || data == NULL || reg_len != 1 || reg < 0 || reg > 0xFF ||
        data_len <= 0 || data_len > ES8311_CTRL_MAX_DATA_LEN) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (!es8311_ctrl_is_open(ctrl)) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    hal_status_t st = HAL_I2C_Read(ES8311_I2C_ADDR, (uint8_t)reg,
                                   (uint8_t *)data, (uint16_t)data_len);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "ES8311 register read 0x%02X failed (%d) -- the HAL bus refused it",
                 (unsigned)reg, (int)st);
        return ESP_CODEC_DEV_READ_FAIL;
    }
    return ESP_CODEC_DEV_OK;
}

/* The identity the vendor's reference manager keys on (addr + port): the 7-bit
   address this tree uses on the HAL's bus (I2C_NUM_0). */
static int es8311_ctrl_get_info(const audio_codec_ctrl_if_t *ctrl, audio_codec_ctrl_info_t *info)
{
    if (ctrl == NULL || info == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    info->type = AUDIO_CODEC_CTRL_I2C;
    info->i2c.addr = ES8311_I2C_ADDR;
    info->i2c.port = 0;   /* I2C_NUM_0: the port hal_i2c_esp32.c installs */
    return ESP_CODEC_DEV_OK;
}

static void es8311_ctrl_setup(void)
{
    s_ctrl.base.open      = es8311_ctrl_open;
    s_ctrl.base.is_open   = es8311_ctrl_is_open;
    s_ctrl.base.read_reg  = es8311_ctrl_read_reg;
    s_ctrl.base.write_reg = es8311_ctrl_write_reg;
    s_ctrl.base.get_info  = es8311_ctrl_get_info;
    s_ctrl.base.close     = es8311_ctrl_close;
    s_ctrl.is_open        = false;
}


/* ---- liveness probe: BEFORE the codec stack is built --------------------- *
 * 0xFD = 0x83 and 0xFE = 0x11. espressif/esp_codec_dev's ES8311 driver does
 * NOT read them: es8311_open() reads 0x0D, writes its power-up sequence and
 * reports success on every part that ACKs at 0x18, so a wrong or absent codec
 * that NACKs nothing would be reported as "Work in Slave mode". Reading the
 * chip-id pair first is what separates "codec not answering" from "codec
 * answering with the wrong settings", and it is why this probe stays here
 * (2026-12-26: kept, because the vendor driver has no equivalent).
 *
 * A mismatch is HAL_ERR_DEV and NOTHING is configured: the vendor stack is
 * never created, so not one register of its sequence is written. */
static hal_status_t es8311_probe(void)
{
    uint8_t id1 = 0, id2 = 0;

    if (HAL_I2C_Read(ES8311_I2C_ADDR, ES8311_REG_FD_CHIPID1, &id1, 1) != HAL_OK ||
        HAL_I2C_Read(ES8311_I2C_ADDR, ES8311_REG_FE_CHIPID2, &id2, 1) != HAL_OK) {
        ESP_LOGE(TAG, "ES8311 liveness probe: no answer at 0x%02X -- codec NOT configured",
                 (unsigned)ES8311_I2C_ADDR);
        return HAL_ERR_DEV;
    }

    if (id1 != ES8311_CHIPID1_EXPECTED || id2 != ES8311_CHIPID2_EXPECTED) {
        ESP_LOGE(TAG, "ES8311 liveness probe failed: 0xFD = 0x%02X (want 0x%02X), "
                      "0xFE = 0x%02X (want 0x%02X) -- codec NOT configured",
                 (unsigned)id1, (unsigned)ES8311_CHIPID1_EXPECTED,
                 (unsigned)id2, (unsigned)ES8311_CHIPID2_EXPECTED);
        return HAL_ERR_DEV;
    }
    return HAL_OK;
}

/* ---- the FM8002E gate ---------------------------------------------------- *
 * /SHUTDOWN on PDL_PIN_AUDIO_AMP_EN (GPIO1), ACTIVE LOW: a LOW level ENABLES
 * the amplifier, HIGH is shutdown (manual 3.2 item 4, p12: "SHUTDOWN ...
 * 低电平使能，默认状态为高电平"), and HIGH is the part's default state -- R26
 * pulls the net up, so with firmware not driving GPIO1 the amplifier is
 * disabled from reset. That is the opposite polarity to the MAX98357A's
 * active-high SD_MODE, which is why this is PDL_PIN_AUDIO_AMP_EN and not the
 * -1 SD_MODE sentinel the rig header still carries for the V4 part.
 *
 * This gate is NOT the vendor's pa_pin: es8311_codec_cfg_t.pa_pin is -1 in
 * es8311_codec_stack_start() so the vendor never touches GPIO1. Two reasons,
 * both in this tree's contract: the T_D wait below (the vendor has none) and
 * the pop-control order (codec unmuted before the amplifier is enabled). */
hal_status_t HAL_Audio_AmpSetEnabled(bool en)
{
#if defined(PDL_PIN_AUDIO_AMP_EN) && (PDL_PIN_AUDIO_AMP_EN >= 0)
    /* Idempotent, and does NOT restart the T_D guard: a second enable must
       not add another 120 ms. */
    if (en == s_amp_enabled) {
        return HAL_OK;
    }

    /* ACTIVE LOW: en = true -> drive LOW (amplifier enabled). */
    const uint32_t level = en ? 0u : 1u;

    if (!s_amp_gpio_ready) {
        /* The level is put in the output latch BEFORE the pad is switched to
           output, so the enable line never carries a level nobody chose: the
           first call here is always an enable (amp_release() only runs after
           an enable), and a 1 -> 0 glitch on an ACTIVE LOW line is a click. */
        esp_err_t pre_err = gpio_set_level((gpio_num_t)PDL_PIN_AUDIO_AMP_EN, level);
        if (pre_err != ESP_OK) {
            ESP_LOGE(TAG, "amp enable GPIO%d pre-set failed: %s",
                     (int)PDL_PIN_AUDIO_AMP_EN, esp_err_to_name(pre_err));
            return HAL_ERR_DEV;
        }
        gpio_config_t amp_conf = {
            .pin_bit_mask = (1ULL << PDL_PIN_AUDIO_AMP_EN),
            /* INPUT_OUTPUT, not OUTPUT: the bring-up summary reads this pad
               back with gpio_get_level() to prove the enable line really is
               LOW. A plain GPIO_MODE_OUTPUT disables the input buffer, so the
               read-back would report 0 whatever the pad carries -- a fake
               proof. The input buffer costs nothing on a static gate line and
               makes the summary a measurement of the pad, not of the latch. */
            .mode = GPIO_MODE_INPUT_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t cfg_err = gpio_config(&amp_conf);
        if (cfg_err != ESP_OK) {
            ESP_LOGE(TAG, "amp enable GPIO%d config failed: %s",
                     (int)PDL_PIN_AUDIO_AMP_EN, esp_err_to_name(cfg_err));
            return HAL_ERR_DEV;
        }
        s_amp_gpio_ready = true;
    } else {
        esp_err_t lvl_err = gpio_set_level((gpio_num_t)PDL_PIN_AUDIO_AMP_EN, level);
        if (lvl_err != ESP_OK) {
            ESP_LOGE(TAG, "amp enable GPIO%d set %u failed: %s",
                     (int)PDL_PIN_AUDIO_AMP_EN, (unsigned)level,
                     esp_err_to_name(lvl_err));
            return HAL_ERR_DEV;
        }
    }

    s_amp_enabled = en;

    if (en) {
        /* Paid AFTER the line goes LOW and BEFORE the first sample: the
           amplifier needs T_D (100 ms) to wake up, so anything written sooner
           is truncated. The codec is already open and unmuted and its clocks
           are already running at this point (HAL_Audio_Init() opens the codec
           first), which is what keeps the wake-up silent. */
        TickType_t guard = pdMS_TO_TICKS(HAL_AUDIO_AMP_TD_GUARD_MS);
        if (guard == 0) {
            guard = 1;   /* tick rate too coarse to express 120 ms */
        }
        vTaskDelay(guard);
        ESP_LOGI(TAG, "amp enable GPIO%d LOW -- FM8002E enabled (waited %d ms for T_D >= 100 ms)",
                 (int)PDL_PIN_AUDIO_AMP_EN, HAL_AUDIO_AMP_TD_GUARD_MS);
    } else {
        ESP_LOGI(TAG, "amp enable GPIO%d HIGH -- FM8002E in shutdown",
                 (int)PDL_PIN_AUDIO_AMP_EN);
    }
    return HAL_OK;
#else
    /* ES8311 selected but the board has no amplifier-enable pin: firmware
       cannot silence the amplifier, so it does not claim to (Constitution
       section 12). */
    ESP_LOGW(TAG, "ES8311 selected but PDL_PIN_AUDIO_AMP_EN is not driven (pin %d) "
                  "-- amplifier state unchanged", (int)PDL_PIN_AUDIO_AMP_EN);
    (void)en;
    return HAL_ERR_DEV;
#endif
}

/* Put the amplifier back into shutdown iff this driver enabled it. */
static hal_status_t amp_release(void)
{
    if (!amp_is_enabled()) {
        return HAL_OK;
    }
    return HAL_Audio_AmpSetEnabled(false);
}

/* ---- (1) the I2S channel ------------------------------------------------- *
 * Created here rather than by hal_audio_i2s.c: the vendor data interface
 * (audio_codec_new_i2s_data) takes a `tx_handle` and owns the channel from
 * then on -- it reconfigures the slot/clock in esp_codec_dev_open() and
 * enables/disables the channel with the codec. The settings below are the
 * reference's, with the pins from the PDL: 16-bit Philips slots, MONO (the
 * vendor data interface narrows a 1-channel stream to the LEFT slot, which is
 * the one 0x09 SDP_IN_SEL = 0 feeds the DAC from -- no upmix is needed or
 * done), 44.1 kHz, MCLK = 256 x fs, auto_clear so a stalled write emits
 * silence instead of the last DMA buffer.
 *
 * The channel is left DISABLED here: esp_codec_dev_open() enables it after the
 * codec has its format, which is what keeps BCLK/LRCK from running ahead of
 * the codec's clock manager. */
static hal_status_t es8311_channel_start(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;

    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s -- codec not configured", esp_err_to_name(err));
        s_tx = NULL;
        return HAL_ERR_INIT;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(ES8311_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = (gpio_num_t)PDL_PIN_I2S_MCLK,
            .bclk = (gpio_num_t)PDL_PIN_I2S_BCLK,
            .ws   = (gpio_num_t)PDL_PIN_I2S_WS,
            .dout = (gpio_num_t)PDL_PIN_I2S_DOUT,
            .din  = I2S_GPIO_UNUSED,   /* playback only: no capture path */
        },
    };
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;   /* MCLK = 256 x fs */

    err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s -- codec not configured",
                 esp_err_to_name(err));
        esp_err_t del = i2s_del_channel(s_tx);
        if (del != ESP_OK) {
            ESP_LOGE(TAG, "i2s_del_channel failed: %s -- the handle is kept", esp_err_to_name(del));
            return HAL_ERR_INIT;   /* s_tx stays set: the next Init refuses, see below */
        }
        s_tx = NULL;
        return HAL_ERR_INIT;
    }
    return HAL_OK;
}

/* ---- (2) the vendor codec stack ----------------------------------------- *
 * es8311_codec_new() runs the vendor's es8311_open() (its power-up and clock
 * sequence, 0x09 WL = 16-bit at open time, 0x32 at the reset volume); the
 * DAC unmute and the 0x32 volume write happen later, in esp_codec_dev_open()
 * and esp_codec_dev_set_out_vol(). */
static hal_status_t es8311_codec_stack_start(void)
{
    es8311_ctrl_setup();
    if (es8311_ctrl_open(&s_ctrl.base, NULL, 0) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "codec control adapter could not open -- codec not configured");
        return HAL_ERR_DEV;
    }

    es8311_codec_cfg_t ec = {
        .ctrl_if     = &s_ctrl.base,     /* the HAL's bus, through the adapter above */
        .gpio_if     = NULL,             /* pa_pin = -1: the vendor drives no pad */
        .codec_mode  = ESP_CODEC_DEV_WORK_MODE_DAC,   /* playback only */
        .pa_pin      = -1,               /* GPIO1 is HAL_Audio_AmpSetEnabled()'s (see top) */
        .pa_reverted = true,             /* ACTIVE LOW, recorded; inert while pa_pin = -1 */
        .master_mode = false,            /* the ESP32-S3 drives BCLK/LRCK */
        .use_mclk    = true,             /* the codec divides the MCLK pin (256 x fs) */
        .invert_mclk = false,
        .invert_sclk = false,
        .digital_mic = false,
        .hw_gain     = {
            .pa_voltage        = ES8311_PA_VOLTAGE,
            .codec_dac_voltage = ES8311_CODEC_DAC_VOLTAGE,
            .pa_gain           = 0.0f,   /* the FM8002E's A_VD is in the analog path, not
                                            a vendor hw_gain term */
        },
        .no_dac_ref  = false,
        .mclk_div    = ES8311_MCLK_MULT, /* 256: the ratio the I2S channel is set to */
    };

    s_codec_if = es8311_codec_new(&ec);
    s_rc_codec_new = (s_codec_if == NULL) ? ESP_CODEC_DEV_DRV_ERR : ESP_CODEC_DEV_OK;
    if (s_codec_if == NULL) {
        ESP_LOGE(TAG, "bring-up step 3 (es8311_codec_new) failed: rc %d -- codec not reachable at 0x%02X?",
                 s_rc_codec_new, (unsigned)ES8311_I2C_ADDR);
        return HAL_ERR_DEV;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port      = I2S_NUM_0,
        .rx_handle = NULL,
        .tx_handle = s_tx,
        .clk_src   = 0,      /* default clock source, as the reference leaves it */
    };
    s_data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (s_data_if == NULL) {
        ESP_LOGE(TAG, "audio_codec_new_i2s_data failed -- output not started");
        return HAL_ERR_DEV;
    }

    esp_codec_dev_cfg_t dc = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = s_codec_if,
        .data_if  = s_data_if,
    };
    s_dev = esp_codec_dev_new(&dc);
    s_rc_dev_new = (s_dev == NULL) ? ESP_CODEC_DEV_DRV_ERR : ESP_CODEC_DEV_OK;
    if (s_dev == NULL) {
        ESP_LOGE(TAG, "bring-up step 3 (esp_codec_dev_new) failed: rc %d -- output not started",
                 s_rc_dev_new);
        return HAL_ERR_DEV;
    }
    return HAL_OK;
}


/* ---- (3) the volume: percent -> the vendor's DAC volume ----------------- *
 * esp_codec_dev_set_out_vol() maps the percentage through its volume curve
 * (0 % = -50 dB, 100 % = 0 dB, linear in dB), the ES8311 driver then subtracts
 * the hw_gain it derived from pa_voltage / codec_dac_voltage and writes
 * 0x32 = calc_reg(-95.5 dB .. +32 dB). With hw_gain = 20 log10(3.3 / 5.0) =
 * -3.6 dB, 100 % lands on 0x32 = 0xC6 (+3.6 dB) -- the ceiling is the vendor's
 * hw_gain term now, not a number derived here (docs/hardware.md 2.3).
 *
 * 0 % is NOT expressible in 0x32 (the vendor's floor is 0x00 = -95.5 dB), so
 * 0 % is the codec's mute bits (0x31, written by esp_codec_dev_set_out_mute)
 * and anything above 0 % unmutes them again -- the same split the hand-rolled
 * driver had. A percentage above 100 is clamped: the ceiling is the ceiling. */
static hal_status_t es8311_apply_volume(uint8_t pct)
{
    int rc = esp_codec_dev_set_out_vol(s_dev, (int)pct);
    s_rc_set_vol = rc;
    if (rc != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_set_out_vol(%u %%) failed (%d) -- still at %u %%",
                 (unsigned)pct, rc, (unsigned)s_volume_pct);
        return HAL_ERR_DEV;
    }
    rc = esp_codec_dev_set_out_mute(s_dev, pct == 0u);
    if (rc != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_set_out_mute(%s) failed (%d)",
                 (pct == 0u) ? "true" : "false", rc);
        return HAL_ERR_DEV;
    }
    s_volume_pct = pct;
    ESP_LOGI(TAG, "ES8311 volume %u %% -> esp_codec_dev_set_out_vol(%u)%s",
             (unsigned)pct, (unsigned)pct, (pct == 0u) ? ", DAC muted" : "");
    return HAL_OK;
}

/* ---------------------------------------------------------------------------
 * Bring-up: the ONE order this chain works in (docs/hardware.md 2.3)
 *
 *   1. I2S channel + MCLK   the codec divides MCLK, so the clock must exist
 *                           before the codec is asked anything; 256 x fs is
 *                           the ratio its coefficient row is written for
 *   2. liveness probe      0xFD = 0x83, 0xFE = 0x11 -- BEFORE the vendor stack
 *                           is created; a mismatch is HAL_ERR_DEV and not one
 *                           register of the vendor's sequence is written
 *   3. vendor stack         es8311_codec_new() (its clock/power sequence, and
 *                           0x09 = 16-bit words), the I2S data interface,
 *                           esp_codec_dev_new()
 *   4. esp_codec_dev_open() the channel is enabled, the codec is enabled and
 *                           its DAC unmuted -- the codec is LIVE before the
 *                           amplifier is switched on; that order, not the
 *                           caps, is the pop control
 *   5. volume = 80 %        the init level is armed while the amp is still in
 *                           shutdown, so nothing is heard at an old level
 *   6. amp enable LOW       GPIO1, then wait T_D (>= 100 ms, 120 used)
 *
 * A failure in 1-5 unwinds through es8311_teardown(): the channel is deleted,
 * the vendor objects freed and the adapter closed, with the amplifier still in
 * shutdown (it was never enabled).
 * ------------------------------------------------------------------------- */

/* Defined below: the reverse of the bring-up, used by HAL_Audio_OutputStop(),
   HAL_Audio_Deinit() AND by every failure path above -- one unwind, so a
   half-built stack cannot be left behind by a different code path. */
static hal_status_t es8311_teardown(void);

hal_status_t HAL_Audio_Init(void)
{
    if (s_state == RIG_OPEN) {
        return HAL_OK;   /* already up: nothing is re-done */
    }
    if (s_state == RIG_BUILDING || s_tx != NULL) {
        ESP_LOGE(TAG, "HAL_Audio_Init: a previous attempt left state behind -- "
                      "retry HAL_Audio_Deinit() first");
        return HAL_ERR_INIT;
    }

    s_state = RIG_BUILDING;

    /* Fresh capture for this bring-up: every step the summary below names is
       recorded again, and a step that is never reached keeps NOT_REACHED. */
    s_rc_codec_new = ES8311_RC_NOT_REACHED;
    s_rc_dev_new   = ES8311_RC_NOT_REACHED;
    s_rc_open      = ES8311_RC_NOT_REACHED;
    s_rc_set_vol   = ES8311_RC_NOT_REACHED;

    /* Every failure below unwinds through es8311_teardown() and returns the
       BRING-UP's status, not the teardown's: a teardown that succeeded does not
       turn a failed start into a HAL_OK. */
    hal_status_t st = es8311_channel_start();
    if (st != HAL_OK) {
        (void)es8311_teardown();   /* nothing was created: the unwind is a no-op */
        return st;
    }

    /* (2) Liveness probe, before the vendor stack exists. */
    st = es8311_probe();
    if (st != HAL_OK) {
        (void)es8311_teardown();
        return st;
    }

    /* (3) The vendor codec stack. */
    st = es8311_codec_stack_start();
    if (st != HAL_OK) {
        (void)es8311_teardown();
        return st;
    }

    /* (4) Open the device: the channel is enabled and the codec unmuted. */
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel         = 1,               /* mono: no upmix, the LEFT slot feeds the DAC */
        .channel_mask    = 0,               /* the data interface fills it in */
        .sample_rate     = ES8311_RATE_HZ,
        .mclk_multiple   = ES8311_MCLK_MULT,
    };
    s_rc_open = esp_codec_dev_open(s_dev, &fs);
    if (s_rc_open != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "bring-up step 4 (esp_codec_dev_open) failed: rc %d -- output not started",
                 s_rc_open);
        (void)es8311_teardown();
        return HAL_ERR_DEV;
    }

    /* (5) Arm the init level while the amplifier is still in shutdown. */
    st = es8311_apply_volume((uint8_t)ES8311_VOL_INIT_PCT);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "bring-up step 5 (set_out_vol(%u)) failed: vendor rc %d, HAL status %d "
                      "-- output not started",
                 (unsigned)ES8311_VOL_INIT_PCT, s_rc_set_vol, (int)st);
        (void)es8311_teardown();
        return st;
    }

    /* (6) Amplifier on (ACTIVE LOW) and wait T_D out -- the last act. */
    st = HAL_Audio_AmpSetEnabled(true);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "bring-up step 6 (amp enable, GPIO%d) failed: HAL status %d -- output not started",
                 (int)PDL_PIN_AUDIO_AMP_EN, (int)st);
        (void)es8311_teardown();
        return st;
    }

    s_state = RIG_OPEN;
#if defined(PDL_PIN_AUDIO_AMP_EN) && (PDL_PIN_AUDIO_AMP_EN >= 0)
    int amp_level = gpio_get_level((gpio_num_t)PDL_PIN_AUDIO_AMP_EN);
#else
    int amp_level = -1;
#endif
    ESP_LOGI(TAG, "ES8311 ready (esp_codec_dev, MCLK %d Hz = %d x %d Hz, MONO slots, "
                  "hw_gain %.1f V / %.1f V), FM8002E enabled",
             ES8311_MCLK_HZ, ES8311_MCLK_MULT, ES8311_RATE_HZ,
             (double)ES8311_PA_VOLTAGE, (double)ES8311_CODEC_DAC_VOLTAGE);
    /* ONE summary of the vendor bring-up: every return code captured above,
       plus the amp gate read back from the pad (ACTIVE LOW: 0 = enabled).
       DEBUG, not INFO: `ES8311 ready ...` above is the boot line an operator
       reads; the return codes are for the bench (CONFIG_LOG_DEFAULT_LEVEL). */
    ESP_LOGD(TAG, "ES8311 bring-up summary: es8311_codec_new=%d esp_codec_dev_new=%d "
                  "esp_codec_dev_open=%d set_out_vol(%u)=%d amp GPIO%d level=%d",
             s_rc_codec_new, s_rc_dev_new, s_rc_open,
             (unsigned)ES8311_VOL_INIT_PCT, s_rc_set_vol,
             (int)PDL_PIN_AUDIO_AMP_EN, amp_level);
    return HAL_OK;
}

/* Output lifecycle. There is one order for this chain and it lives in
   HAL_Audio_Init(); OutputStart is therefore that call -- a second copy of the
   sequence here would be a second place to get it wrong. */
hal_status_t HAL_Audio_OutputStart(void)
{
    return HAL_Audio_Init();
}

/* Teardown: the reverse of the bring-up, in the order hardware.md 2.3 gives --
 * mute the DAC, drive the amp enable HIGH, close the codec (which also stops
 * the I2S channel), free the vendor objects, delete the channel handle. The mute
 * comes first so the codec's output is already silent when the amplifier
 * switches off: a live output into a closing amplifier is the pop the
 * sequencing avoids.
 *
 * Every step runs even when an earlier one failed, and the FIRST failure is
 * what is returned: an amplifier left on is a current drain and a channel
 * handle left allocated blocks the next Init.
 *
 * Idle (nothing created, amplifier never enabled) returns HAL_OK and touches
 * nothing at all: "there is nothing to stop" is a success, and a codec that
 * was never brought up must not be written to. */
static hal_status_t es8311_teardown(void)
{
    if (s_state == RIG_IDLE && !amp_is_enabled() &&
        s_tx == NULL && s_dev == NULL && s_codec_if == NULL && s_data_if == NULL &&
        !es8311_ctrl_is_open(&s_ctrl.base)) {
        return HAL_OK;
    }

    hal_status_t status = HAL_OK;

    /* (1) Mute the DAC -- only when the device was opened: on a failure unwind
       before esp_codec_dev_open() there is nothing to mute, and the close below
       still runs. */
    if (s_dev != NULL && s_state == RIG_OPEN) {
        int rc = esp_codec_dev_set_out_mute(s_dev, true);
        if (rc != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "output stop: DAC mute failed (%d) -- amp still to be shut down", rc);
            status = HAL_ERR_DEV;
        }
    }

    /* (2) Amplifier into shutdown (HIGH) iff this driver enabled it. */
    hal_status_t amp = amp_release();
    if (amp != HAL_OK) {
        ESP_LOGW(TAG, "output stop: amplifier shutdown failed (%d)", (int)amp);
        if (status == HAL_OK) {
            status = amp;
        }
    }

    /* (3) Close the vendor device: it mutes and suspends the codec and disables
       the I2S channel (data_if->enable(false) -> i2s_channel_disable). */
    if (s_dev != NULL) {
        int rc = esp_codec_dev_close(s_dev);
        if (rc != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "output stop: esp_codec_dev_close failed (%d)", rc);
            if (status == HAL_OK) {
                status = HAL_ERR_DEV;
            }
        }
        /* (4) The vendor objects. esp_codec_dev_delete() is idempotent; the
           codec interface's close() writes its suspend sequence through the
           control adapter, which is why the adapter is closed LAST. */
        esp_codec_dev_delete(s_dev);
        s_dev = NULL;
    }
    if (s_codec_if != NULL) {
        if (audio_codec_delete_codec_if(s_codec_if) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "output stop: the codec interface reported a failed close");
        }
        s_codec_if = NULL;
    }
    if (s_data_if != NULL) {
        if (audio_codec_delete_data_if(s_data_if) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "output stop: the data interface reported a failed close");
        }
        s_data_if = NULL;
    }
    if (es8311_ctrl_is_open(&s_ctrl.base)) {
        (void)es8311_ctrl_close(&s_ctrl.base);
    }

    /* (5) The channel handle, unconditionally: it must not be leaked by a
       failure above. A delete that IDF refuses keeps the handle, and the next
       HAL_Audio_Init() then refuses with HAL_ERR_INIT rather than allocating a
       second channel -- loud, never silent. */
    if (s_tx != NULL) {
        esp_err_t del = i2s_del_channel(s_tx);
        if (del != ESP_OK) {
            ESP_LOGE(TAG, "output stop: i2s_del_channel failed: %s -- the handle is kept, "
                          "retry HAL_Audio_Deinit()", esp_err_to_name(del));
            s_state = RIG_IDLE;
            return (status == HAL_OK) ? HAL_ERR_DEV : status;
        }
        s_tx = NULL;
    }

    s_stop_requested = false;
    s_state = RIG_IDLE;
    return status;
}

hal_status_t HAL_Audio_OutputStop(void)
{
    return es8311_teardown();
}

hal_status_t HAL_Audio_Deinit(void)
{
    /* Same sequence on purpose: the driver's own teardown contract IS the
       backend's output_stop(), so there is no second path that could differ. */
    return es8311_teardown();
}

/* play(): THE MONO SAMPLES GO THROUGH UNTOUCHED -- one 16-bit mono buffer in,
 * the same bytes on the wire (esp_codec_dev_write() -> the data interface ->
 * i2s_channel_write() on a MONO-slot channel). No scaling (the level lives in
 * the codec's DAC register, written by esp_codec_dev_set_out_vol()) and no
 * duplication: the LEFT slot is what 0x09 SDP_IN_SEL = 0 feeds the DAC from,
 * and the vendor data interface narrows a 1-channel stream to exactly that
 * slot. This is the opposite of hal_audio_max98357a.c, whose play() scales in
 * place because that part has no volume control at all.
 *
 * What this wrapper adds on top of the vendor write is the part of the
 * hal_audio_i2s.c contract that survives here: the buffer is written in
 * HAL_AUDIO_CHUNK_SAMPLES chunks (bounded cooperative-stop latency, ~23 ms at
 * 44.1 kHz) and HAL_Audio_Stop() is honoured between chunks -- a requested
 * stop is not a failure, it returns HAL_OK with the remaining samples
 * unwritten.
 *
 * Return contract:
 *   HAL_OK       every sample was written, OR a stop was requested (the
 *                remaining samples are dropped, not an error).
 *   HAL_ERR_INIT the output is not open (HAL_Audio_OutputStart() first), or
 *                the vendor reported the device in the wrong state.
 *   HAL_ERR_DEV  pcm == NULL, samples == 0, or the vendor write was refused.
 *                (A DMA timeout inside the vendor's i2s_channel_write() comes
 *                back as ESP_CODEC_DEV_DRV_ERR, so it lands here as HAL_ERR_DEV
 *                rather than HAL_ERR_BUS -- the vendor does not propagate the
 *                IDF timeout code.) */
hal_status_t HAL_Audio_Play(int16_t *pcm, size_t samples)
{
    if (s_state != RIG_OPEN || s_dev == NULL) {
        ESP_LOGE(TAG, "HAL_Audio_Play: the output is not open -- call HAL_Audio_OutputStart() first");
        return HAL_ERR_INIT;
    }
    if (pcm == NULL || samples == 0) {
        return HAL_ERR_DEV;
    }

    s_stop_requested = false;

    size_t done = 0;
    while (done < samples) {
        if (s_stop_requested) {
            s_stop_requested = false;
            ESP_LOGI(TAG, "ES8311 play stopped by request after %u of %u samples",
                     (unsigned)done, (unsigned)samples);
            return HAL_OK;
        }
        size_t n = samples - done;
        if (n > HAL_AUDIO_CHUNK_SAMPLES) {
            n = HAL_AUDIO_CHUNK_SAMPLES;
        }
        int rc = esp_codec_dev_write(s_dev, (void *)(pcm + done), (int)(n * sizeof(int16_t)));
        if (rc != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "esp_codec_dev_write failed (%d) after %u of %u samples",
                     rc, (unsigned)done, (unsigned)samples);
            return (rc == ESP_CODEC_DEV_WRONG_STATE) ? HAL_ERR_INIT : HAL_ERR_DEV;
        }
        done += n;
    }
    return HAL_OK;
}

hal_status_t HAL_Audio_Stop(void)
{
    /* Cooperative stop: the flag HAL_Audio_Play() checks between chunks. NO
       CALLER as of 2026-12-24 -- the HIL exposes no stop and svc_audio lets a
       playback finish (docs/DEFERRED_WORK.md A7); kept, not removed. It never
       touches the channel: doing so would race the write on the other task. */
    if (s_state != RIG_OPEN) {
        return HAL_ERR_INIT;
    }
    s_stop_requested = true;
    return HAL_OK;
}

/* Hardware volume: 0..100 (clamped; > 100 means the ceiling, not more).
 *
 * THE CODEC MUST BE OPEN: the volume IS a register write, and both the vendor
 * codec driver and esp_codec_dev itself refuse a write while the device is
 * closed (ESP_CODEC_DEV_WRONG_STATE). That is a change from the hand-rolled
 * driver, which wrote 0x32 over I2C whether or not the output had been started;
 * the refusal is honest and reported as HAL_ERR_DEV with the percentage left at
 * what it was, never a silent HAL_OK. svc_audio's order (audio_output_start()
 * first, audio_set_volume() second) already respects it, and HAL_Audio_Init()
 * arms the ceiling itself, so an output that is started and never set is at
 * 100 %, not at the vendor's reset volume. */
hal_status_t HAL_Audio_SetVolume(uint8_t vol)
{
    if (s_state != RIG_OPEN || s_dev == NULL) {
        ESP_LOGE(TAG, "HAL_Audio_SetVolume(%u): the output is not open -- refusing, the "
                      "volume was not changed (still %u %%)",
                 (unsigned)vol, (unsigned)s_volume_pct);
        return HAL_ERR_DEV;
    }
    uint8_t pct = (vol > 100u) ? (uint8_t)ES8311_VOL_CEIL_PCT : vol;
    return es8311_apply_volume(pct);
}

/* There is no software attenuation step on this backend, so there is nothing
   for this function to do. It refuses rather than pretending: HAL_ERR_DEV
   means "no per-sample scaling here", not "no volume" -- the volume is the
   codec's register. HAL_Audio_Play() above does NOT call it (nothing in the
   tree calls it outside the host suite), and the buffer is left exactly as
   passed. */
hal_status_t HAL_Audio_ApplyVolume(int16_t *pcm, size_t samples)
{
    (void)pcm;
    (void)samples;
    ESP_LOGW(TAG, "ES8311 volume is the hardware DAC register (0x32) -- "
                  "there is no software scaling step on this backend");
    return HAL_ERR_DEV;
}

/* ---------------------------------------------------------------------------
 * The backend table. Every entry is the public HAL_Audio_* function itself --
 * NO wrapper thunks, so the table cannot drift from the driver and a direct
 * call in a test is the same code path as a table call. Only
 * hal_audio_selector.c names this symbol (hal_audio_get_ops()).
 *
 * Init / Deinit / AmpSetEnabled are deliberately absent: they are the driver's
 * bring-up contract, not per-board verbs (hal_audio.h). So is HAL_Audio_Stop()
 * (DEFERRED_WORK A7).
 * ------------------------------------------------------------------------- */
const hal_audio_ops_t hal_audio_es8311_ops = {
    .name         = "ES8311",
    .output_start = HAL_Audio_OutputStart,
    .output_stop  = HAL_Audio_OutputStop,
    .play         = HAL_Audio_Play,
    .set_volume   = HAL_Audio_SetVolume,
};

#else
/* ES8311 not selected (PDL_AUDIO_BACKEND_ES8311 absent from the board header):
   this translation unit contributes nothing. One harmless declaration keeps it
   a valid C translation unit. */
typedef int hal_audio_es8311_not_selected_t;
#endif


