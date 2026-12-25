/*
 * hal_audio_es8311.c
 *
 * ChronoLink V4 OS — ES8311 codec -> FM8002E amplifier (ES3C40P rig)
 *
 * The rig's audio chain is two parts in series (docs/hardware.md section 2.3):
 *
 *   ESP32-S3 --I2S--> ES8311 codec --analog--> FM8002E amplifier --> speaker
 *   BCLK 5, WS 7,          I2C 0x18 on the         /SHUTDOWN on GPIO1
 *   DOUT 6, MCLK 4         shared I2C0 bus         (ACTIVE LOW, R26 pull-up)
 *
 * This file is the codec's driver and, because the FM8002E has no control bus
 * of its own (analog in, no registers), the amplifier's enable gate as well.
 * The I2S channel, its chunking, the write timeout, the stop flag and the
 * clock start/stop order are hal_audio_i2s.c, unchanged; this file adds only
 * what is the CHIPS': the MCLK pin and ratio the helper is asked for, the
 * liveness probe, the register init, the volume register, the amp gate and
 * the order this chain's bring-up and teardown must happen in.
 *
 * Volume is HARDWARE volume: `set_volume()` writes the codec's DAC register
 * 0x32 (and the mute bits in 0x31 for 0 %), and `play()` hands the caller's
 * samples to hal_audio_i2s_write() UNTOUCHED -- no scaling, no second pass
 * over the buffer. That is the opposite of hal_audio_max98357a.c, which has
 * no volume register at all and therefore scales every buffer in software
 * inside its own play(); both are the correct answer for their part, which is
 * why the vtable's `play()` verb is "get these samples to the speaker at the
 * configured volume" and not "apply volume" (hal_audio.h).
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
 * I2C: the codec is a client of the bus the HAL owns. Every register access
 * goes through HAL_I2C_Write() / HAL_I2C_Read() (components/chronolink_hal/
 * include/hal_i2c.h), which already lazily self-initialise and treat an
 * already-initialised bus as ready -- so this driver NEVER calls
 * HAL_I2C_Init() (DEFERRED_WORK A8: the bus is the HAL's, and audio must not
 * depend on touch having initialised it first). Every status is checked.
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
#include "hal_audio_i2s.h"
#include "hal_i2c.h"
#include "esp_log.h"
#include "driver/gpio.h"
/* I2S_MCLK_MULTIPLE_256 only: the channel itself is hal_audio_i2s.c's, but
   which MCLK ratio the codec's clock manager can divide is the CODEC's fact,
   so it is stated here and not defaulted in the plumbing. */
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

#define ES8311_I2C_ADDR          0x18   /* manual 3.2 item 16 (p20)            */
#define ES8311_RATE_HZ           44100  /* same rate the V4 backend and the
                                           adhan assets use                    */
/* MCLK = 256 x fs (the ratio the codec's clock table is written in), so
   11 289 600 Hz at 44.1 kHz. The register values in s_regs_init[] below are
   derived for exactly this ratio; hal_audio_i2s_cfg_t carries it so the
   helper cannot be pointed at another one without this file changing too. */
#define ES8311_MCLK_MULT         256
#define ES8311_MCLK_HZ           (ES8311_RATE_HZ * ES8311_MCLK_MULT)  /* 11289600 */
PDL_STATIC_ASSERT(ES8311_MCLK_HZ == 11289600,
                  "MCLK = 256 x 44100 = 11.2896 MHz is the value the divider arithmetic in s_regs_init[] is derived for");

/* FM8002E T_D = 100 ms (chip wake-up time, datasheet) from /SHUTDOWN low to
   usable output -- over ten times the MAX98357A tON the V4 driver guards for.
   docs/hardware.md section 2.3 says wait >= 100 ms and use 120-150 ms of
   margin (the datasheet gives only a typical value): 120 ms is that margin.
   Paid inside HAL_Audio_AmpSetEnabled(true), i.e. before the first sample. */
#define HAL_AUDIO_AMP_TD_GUARD_MS  120

/* ---- ES8311 register addresses (datasheet register map) ------------------ */

#define ES8311_REG00_RESET       0x00  /* chip state machine, master/slave     */
#define ES8311_REG01_CLKMGR1     0x01  /* clock source + branch enables        */
#define ES8311_REG02_CLKMGR2     0x02  /* pre-divider and pre-multiplier       */
#define ES8311_REG03_CLKMGR3     0x03  /* ADC fs mode + ADC oversampling       */
#define ES8311_REG04_CLKMGR4     0x04  /* DAC oversampling                     */
#define ES8311_REG05_CLKMGR5     0x05  /* ADC and DAC clock dividers           */
#define ES8311_REG06_CLKMGR6     0x06  /* BCLK invert + BCLK divider           */
#define ES8311_REG07_CLKMGR7     0x07  /* LRCK divider, high nibble            */
#define ES8311_REG08_CLKMGR8     0x08  /* LRCK divider, low byte               */
#define ES8311_REG09_SDPIN       0x09  /* DAC serial port (I2S in)             */
#define ES8311_REG0B_SYS1        0x0B
#define ES8311_REG0C_SYS2        0x0C
#define ES8311_REG0D_SYS3        0x0D  /* analog power up/down                 */
#define ES8311_REG0E_SYS4        0x0E  /* PGA / modulator power up/down        */
#define ES8311_REG10_SYS6        0x10
#define ES8311_REG11_SYS7        0x11
#define ES8311_REG12_SYS8        0x12  /* DAC enable (PDN_DAC = bit 1)         */
#define ES8311_REG13_SYS9        0x13  /* output mode (HPSW = bit 4)           */
#define ES8311_REG14_SYS10       0x14  /* line select + PGA gain               */
#define ES8311_REG31_DAC1        0x31  /* DAC mute (bits 6 = DSM, 5 = DEM)     */
#define ES8311_REG32_DAC2        0x32  /* DAC volume: reg = (dB + 95.5) * 2    */
#define ES8311_REG34_DAC4        0x34  /* DRC enable (bit 7) + window          */
#define ES8311_REG37_DAC6        0x37  /* DAC ramp rate / EQ bypass            */
#define ES8311_REG45_GP          0x45  /* GP control                           */
#define ES8311_REG_FD_CHIPID1    0xFD  /* liveness probe, expect 0x83          */
#define ES8311_REG_FE_CHIPID2    0xFE  /* liveness probe, expect 0x11          */
#define ES8311_CHIPID1_EXPECTED  0x83
#define ES8311_CHIPID2_EXPECTED  0x11

/* ---- TRAP 1: 0x09 SDP_IN word length ------------------------------------ *
 * SDP_IN_WL (0x09 bits 4:2) resets to 24-bit. The I2S channel is 16-bit, so
 * without WL = 3 every frame is misread -- the DAC takes the top 16 bits of a
 * 24-bit word it never received -- while every register write still ACKs and
 * nothing in a log says a word about it.
 *   0x0C = 0b0000_1100:
 *     bit7    SDP_IN_SEL  0  (DAC path)
 *     bit6    MUTE        0  (not muted; the DAC mute is 0x31)
 *     bit5    LRP         0  (left channel -- the mono slot lands here)
 *     bits4:2 WL          3  (16-bit)
 *     bits1:0 FMT         0  (standard I2S / Philips)
 * There is no runtime way to notice a wrong value: it must be written, and
 * the assert below is what stops the value drifting back to a default. */
#define ES8311_SDPIN_16BIT_I2S_LEFT_UNMUTED  0x0C
PDL_STATIC_ASSERT((ES8311_SDPIN_16BIT_I2S_LEFT_UNMUTED & 0x1C) == 0x0C,
                  "0x09 SDP_IN must carry WL = 3 (16-bit): the default 24-bit misreads every frame while I2C still ACKs");

/* ---- TRAP 2: 0x34 DRC_EN must stay 0 ------------------------------------ *
 * If DRC_EN (0x34 bit 7) is set, DAC_VOLUME (0x32) stops being a volume and
 * becomes the DRC's maximum gain: the slider silently stops doing anything
 * and the level is set by the DRC instead. Written explicitly (whole byte,
 * window bits 3:0 = 0) so the value in the chip is one this driver chose, not
 * a reset default it hoped for. */
#define ES8311_DAC4_DRC_OFF  0x00
PDL_STATIC_ASSERT((ES8311_DAC4_DRC_OFF & 0x80) == 0,
                  "0x34 DRC_EN (bit 7) must stay 0, or 0x32 stops being a volume control");

/* ---- the volume ceiling: PROVISIONAL ------------------------------------ *
 * 100 % maps to -4.0 dB, i.e. DAC register 0xB7; 0 % maps to silence (the
 * 0x31 mute bits -- 0x32 = 0x00 is only -95.5 dB, not silence).
 *
 * The -4.0 dB figure is the PROVISIONAL rig ceiling derived in
 * docs/hardware.md section 2.3: worst case 1.0 Vrms per pin -> 2.0 Vrms
 * differential, A_VD = 2 (Rf/Ri = 20K/20K), 4 ohm on JP3, 1.6 W at 1 % THD
 * needing 2.53 Vrms at the load -> 1.27 Vrms from the codec ->
 * 20 log10(1.27 / 2.0) = -4.0 dB -> 0xB7 = 183. It also covers 8 ohm (1.1 W
 * needs only -2.6 dB). IT IS AN ASSUMPTION SET, NOT A MEASUREMENT: every amp
 * number in it is the FM8002E's while the schematic labels U6 as SC8002B, the
 * speaker impedance on JP3 is unread, and the ES8311 full-scale output may be
 * 1.0 Vrms per pin or differential (a factor of two). Relax it after the
 * bench measurement; the open items are listed in hardware.md 2.3.
 *
 * Rounding: a ceiling FLOORS the register, never rounds to nearest. reg =
 * (dB + 95.5) * 2 rises with volume, so rounding up puts the cap above the
 * limit it encodes; floor keeps the error on the quiet side. -4.0 dB is exact
 * (reg = 183 = 0xB7), so the ceiling itself carries no rounding error, and
 * the same floor rule is applied to every step between (es8311_volume_reg()). */
#define ES8311_VOL_DB_CEIL_TENTHS  (-40)   /* -4.0 dB -- PROVISIONAL */
#define ES8311_VOL_CEIL_REG        ((uint8_t)(((ES8311_VOL_DB_CEIL_TENTHS) + 955) / 5))
PDL_STATIC_ASSERT(ES8311_VOL_CEIL_REG == 0xB7,
                  "the provisional -4.0 dB ceiling must be DAC register 0xB7: reg = (dB + 95.5) * 2 = (-4.0 + 95.5) * 2 = 183");

/* DAC mute bits (0x31): DSM = bit 6, DEM = bit 5 (the vendor driver ORs 0x60
   to mute and clears them to unmute). */
#define ES8311_DAC1_MUTE_BITS     0x60

/* ---- Register init: the clock manager, derived -------------------------- *
 * MCLK = 256 x fs = 256 x 44100 = 11 289 600 Hz (ES8311_MCLK_HZ above, and
 * the mclk_multiple the I2S helper is asked for). The clock manager 0x01-0x08
 * divides that master clock down to the ADC/DAC clocks and, in master mode,
 * to BCLK/LRCK. The arithmetic, register by register:
 *
 *   0x01 CLKMGR1 = 0x3F
 *     MCLK_SEL (bit 7) = 0 -> internal MCLK comes from the MCLK PIN (bit 7 = 1
 *                             would select BCLK instead)
 *     MCLK_ON (5), BCLK_ON (4), CLKADC_ON (3), CLKDAC_ON (2),
 *     ANACLKADC_ON (1), ANACLKDAC_ON (0) = 1 -> every clock branch on. The ADC
 *     branch is unused (playback only) and left on anyway: no reason to power
 *     a branch down, and 0x3F is the vendor value.
 *
 *   0x02 CLKMGR2 = 0x00
 *     DIV_PRE  (bits 7:5) = div - 1 = 1 - 1 = 0
 *     MULT_PRE (bits 4:3) = code for x1 = 0
 *     internal MCLK = MCLK / DIV_PRE x MULT_PRE = 11 289 600 / 1 x 1
 *                   = 11 289 600 Hz = 256 x fs -> no pre-scaling, because the
 *     pin clock is already 256 x fs.
 *
 *   0x03 CLKMGR3 = 0x10   ADC: fs_mode (7:6) = 0 (single speed), ADC_OSR = 0x10
 *   0x04 CLKMGR4 = 0x10   DAC: DAC_OSR = 0x10
 *     The oversampling setting assumes ADC (DAC) clock / LRCK = 256, which is
 *     exactly what the divider below produces; 0x10 is the vendor value for
 *     this MCLK/rate row.
 *
 *   0x05 CLKMGR5 = 0x00
 *     ADC_DIV (bits 7:4) = div - 1 = 1 - 1 = 0
 *     DAC_DIV (bits 3:0) = div - 1 = 1 - 1 = 0
 *     DAC clock = internal MCLK / DAC_DIV = 11 289 600 / 1 = 256 x fs.
 *
 *   0x06 CLKMGR6 = 0x03
 *     BCLK_INV (bit 5) = 0 -> data sampled on the rising BCLK edge, the
 *                            ESP-IDF standard Philips slot
 *     DIV_BCLK (4:0)   = bclk_div - 1 = 4 - 1 = 3
 *     bclk_div = 4 is the codec clock table's row for (11 289 600, 44100);
 *     that row's divider means 64 x fs, i.e. it assumes 32-bit slots. This
 *     channel runs 16-bit slots (BCLK = 32 x fs = 1.4112 MHz), so DIV_BCLK
 *     does NOT describe our BCLK -- and it is inert here: 0x00 bit 6 (MSC)
 *     = 0 makes the codec an I2S SLAVE, so BCLK and LRCK come from the
 *     ESP32-S3 and 0x06/0x07/0x08 are only used when the codec generates
 *     them. Written anyway (the table row, not a reset default); the live
 *     relationship is the pin one, BCLK = 1.4112 MHz = 32 x LRCK.
 *
 *   0x07 CLKMGR7 = 0x00   LRCK divider, high nibble
 *   0x08 CLKMGR8 = 0xFF   LRCK divider, low byte
 *     LRCK divider = MCLK / fs = 11 289 600 / 44 100 = 256
 *     register     = divider - 1 = 255 = 0x0FF
 *     0x07 (bits 3:0) = 0x0FF >> 8 = 0x0 ; 0x08 = 0x0FF & 0xFF = 0xFF
 *     (inert in slave mode, same reason as DIV_BCLK.)
 *
 * Every other value below is the ES8311 power-up sequence as the vendor
 * driver (espressif esp_codec_dev es8311.c: es8311_open + es8311_start +
 * es8311_config_sample) writes it, because docs/hardware.md 2.3 names only
 * the trap registers (0x09, 0x31, 0x32, 0x33, 0x34) and the chip-id pair --
 * the analog power-up registers are recorded there as an open doc gap. The
 * traps are re-stated here with asserts of their own, not left to the vendor
 * sequence.
 * ------------------------------------------------------------------------- */

typedef struct {
    uint8_t reg;
    uint8_t val;
} es8311_regval_t;

#define ES8311_RESET_HOLD_MS  5   /* reset asserted -> released: the vendor
                                     driver sleeps 5 ms (Linux: 5000-5500 us) */

/* Park the analog stages, then assert the digital reset. Written before
   anything else so the clock tree below is programmed into a chip whose
   outputs are down. */
static const es8311_regval_t s_regs_park[] = {
    { ES8311_REG0D_SYS3,    0xFA },   /* SYS3: PDN bits 7..3 set, VMIDSEL = 2
                                         -> analog stages off while the clocks
                                         are programmed (vendor value) */
    { ES8311_REG00_RESET,   0x1F },   /* state-machine reset (bits 4:0) */
};

/* Written after the reset hold: release the reset, program the clock tree,
   the serial port, and power the DAC up. Ends with the DAC volume at the
   PROVISIONAL ceiling -- Init arms it, so a level left over from yesterday's
   adhan cannot survive the Deinit/Init pair (same rule as the V4 backend).
   The DAC is still MUTED at the end of this table (0x31 is written by
   es8311_dac_unmute(), the step after this one). */
static const es8311_regval_t s_regs_init[] = {
    { ES8311_REG00_RESET,   0x80 },   /* leave reset: CSM_ON (bit 7) = 1,
                                         MSC (bit 6) = 0 -> I2S SLAVE: the
                                         ESP32-S3 is the clock master        */
    /* Muted from the first write: the DAC is unmuted only by
       es8311_dac_unmute(), after the whole table has landed and before the
       amplifier is enabled -- that order is the pop control (hardware.md 2.3),
       so the mute state must not depend on a reset default. */
    { ES8311_REG31_DAC1,    ES8311_DAC1_MUTE_BITS },
    { ES8311_REG01_CLKMGR1, 0x3F },   /* clock branches on, MCLK from the pin   */
    { ES8311_REG02_CLKMGR2, 0x00 },   /* DIV_PRE = 1, MULT_PRE = x1             */
    { ES8311_REG03_CLKMGR3, 0x10 },   /* ADC single speed, ADC_OSR = 0x10       */
    { ES8311_REG04_CLKMGR4, 0x10 },   /* DAC_OSR = 0x10                         */
    { ES8311_REG05_CLKMGR5, 0x00 },   /* ADC_DIV = 1, DAC_DIV = 1               */
    { ES8311_REG06_CLKMGR6, 0x03 },   /* BCLK_INV = 0, DIV_BCLK = 4 - 1         */
    { ES8311_REG07_CLKMGR7, 0x00 },   /* LRCK divider 256 - 1 = 0x0FF, high     */
    { ES8311_REG08_CLKMGR8, 0xFF },   /* LRCK divider 256 - 1 = 0x0FF, low      */
    /* TRAP 1, right here in the table: 16-bit I2S, left, unmuted. */
    { ES8311_REG09_SDPIN,   ES8311_SDPIN_16BIT_I2S_LEFT_UNMUTED },
    { ES8311_REG0B_SYS1,    0x00 },   /* vendor: minimum power-up time          */
    { ES8311_REG0C_SYS2,    0x00 },   /* vendor: minimum power-up time          */
    { ES8311_REG10_SYS6,    0x1F },   /* vendor: bias                           */
    { ES8311_REG11_SYS7,    0x7F },   /* vendor: bias                           */
    { ES8311_REG0E_SYS4,    0x02 },   /* SYS4: PDN_PGA (6) = 0, PDN_MOD (5) = 0
                                         -> analog PGA + modulator powered (the
                                         ADC is unused but the vendor value
                                         powers this block with the rest)     */
    { ES8311_REG12_SYS8,    0x00 },   /* SYS8: PDN_DAC (bit 1) = 0 -> DAC on    */
    { ES8311_REG13_SYS9,    0x10 },   /* SYS9: HPSW (bit 4) = 1, the vendor
                                         output-mode value                    */
    { ES8311_REG14_SYS10,   0x1A },   /* SYS10: line select + PGA gain, vendor */
    { ES8311_REG0D_SYS3,    0x01 },   /* SYS3: PDN_VMIDSEL (1:0) = 1 (startup
                                         normal speed), every PDN bit cleared
                                         -> analog powered up                 */
    { ES8311_REG37_DAC6,    0x08 },   /* DAC6: EQBYPASS (bit 3) = 1, ramp rate
                                         disabled (vendor)                    */
    { ES8311_REG45_GP,      0x00 },   /* GP control (vendor)                    */
    /* TRAP 2, right here in the table: DRC_EN (bit 7) = 0. If this byte ever
       grows a 0x80, 0x32 stops being the volume. */
    { ES8311_REG34_DAC4,    ES8311_DAC4_DRC_OFF },
    /* Volume = the PROVISIONAL ceiling (-4.0 dB, 0xB7 = 183). Init arms it. */
    { ES8311_REG32_DAC2,    ES8311_VOL_CEIL_REG },
};

/* ---- state --------------------------------------------------------------- *
 * s_amp_enabled / s_amp_gpio_ready: true only while this driver has driven
 * the FM8002E's /SHUTDOWN line LOW, and whether the one-time gpio_config()
 * has run. Same discipline as the MAX98357A's SD_MODE state: disable iff we
 * enabled.
 *
 * s_volume_pct: the last percentage stored by HAL_Audio_SetVolume() (100
 * after Init). It is state only -- the level itself lives in the codec's
 * 0x32 register, which is what makes this a HARDWARE volume backend. */
#if defined(PDL_PIN_AUDIO_AMP_EN) && (PDL_PIN_AUDIO_AMP_EN >= 0)
static bool s_amp_enabled = false;
static bool s_amp_gpio_ready = false;
#endif
static uint8_t s_volume_pct = 100;

/* ---- I2C seam ------------------------------------------------------------ *
 * Every access goes through the HAL's bus (hal_i2c.h): the HAL owns I2C0 and
 * self-initialises lazily, so there is no HAL_I2C_Init() call here (A8). A
 * failed transfer is reported, never swallowed: the caller aborts the
 * bring-up, because a codec that NACKed a register write is a codec whose
 * state is unknown. */
static hal_status_t es8311_write(uint8_t reg, uint8_t val)
{
    hal_status_t st = HAL_I2C_Write(ES8311_I2C_ADDR, reg, &val, 1);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "ES8311 write 0x%02X = 0x%02X failed (%d)",
                 (unsigned)reg, (unsigned)val, (int)st);
    }
    return st;
}

static hal_status_t es8311_read(uint8_t reg, uint8_t *val)
{
    hal_status_t st = HAL_I2C_Read(ES8311_I2C_ADDR, reg, val, 1);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "ES8311 read 0x%02X failed (%d)", (unsigned)reg, (int)st);
    }
    return st;
}

/* ---- liveness probe: BEFORE anything is configured ----------------------- *
 * 0xFD = 0x83 and 0xFE = 0x11. Reading both first is what separates "codec
 * not answering" from "codec answering with the wrong settings": the traps
 * above (0x09, 0x34) pass every I2C ACK, so a codec that ACKs the init writes
 * while the bus is talking to something else must be caught HERE, before any
 * register of ours is written. A mismatch is HAL_ERR_DEV and NOTHING is
 * configured -- no state is left half-set for the next attempt. */
static hal_status_t es8311_probe(void)
{
    uint8_t id1 = 0, id2 = 0;

    if (es8311_read(ES8311_REG_FD_CHIPID1, &id1) != HAL_OK) return HAL_ERR_DEV;
    if (es8311_read(ES8311_REG_FE_CHIPID2, &id2) != HAL_OK) return HAL_ERR_DEV;

    if (id1 != ES8311_CHIPID1_EXPECTED || id2 != ES8311_CHIPID2_EXPECTED) {
        ESP_LOGE(TAG, "ES8311 liveness probe failed: 0xFD = 0x%02X (want 0x%02X), "
                      "0xFE = 0x%02X (want 0x%02X) -- codec NOT configured",
                 (unsigned)id1, (unsigned)ES8311_CHIPID1_EXPECTED,
                 (unsigned)id2, (unsigned)ES8311_CHIPID2_EXPECTED);
        return HAL_ERR_DEV;
    }
    return HAL_OK;
}

static hal_status_t es8311_write_table(const es8311_regval_t *tbl, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        hal_status_t st = es8311_write(tbl[i].reg, tbl[i].val);
        if (st != HAL_OK) {
            return st;
        }
    }
    return HAL_OK;
}

/* Reset pulse, clock manager, serial port, power-up, DRC off, volume =
   ceiling. See the derivation on s_regs_init[] above. */
static hal_status_t es8311_register_init(void)
{
    hal_status_t st = es8311_write_table(s_regs_park,
                                         sizeof(s_regs_park) / sizeof(s_regs_park[0]));
    if (st != HAL_OK) {
        return st;
    }

    TickType_t hold = pdMS_TO_TICKS(ES8311_RESET_HOLD_MS);
    if (hold == 0) {
        hold = 1;   /* tick rate too coarse to express 5 ms */
    }
    vTaskDelay(hold);

    return es8311_write_table(s_regs_init,
                              sizeof(s_regs_init) / sizeof(s_regs_init[0]));
}

/* The unmute step: 0x31 = 0x00 clears both DAC mute bits (DSM bit 6, DEM
   bit 5). Its own step, after the init table and before the amplifier is
   enabled -- codec unmuted first, amp second (hardware.md 2.3). */
static hal_status_t es8311_dac_unmute(void)
{
    return es8311_write(ES8311_REG31_DAC1, 0x00);
}

/* The mute step, used by the teardown: 0x32 = 0x00 would be -95.5 dB, not
   silence, so silence is the 0x31 mute bits. */
static hal_status_t es8311_dac_mute(void)
{
    return es8311_write(ES8311_REG31_DAC1, ES8311_DAC1_MUTE_BITS);
}

/* ---- percent -> DAC register 0x32 ---------------------------------------- *
 * Linear in dB between -95.5 dB (0x00, the quietest step) and the PROVISIONAL
 * ceiling at 100 %, -4.0 dB (0xB7):
 *
 *   dB(pct) = -95.5 + pct/100 * (95.5 - 4.0) = pct * 0.915 - 95.5 dB
 *   reg     = (dB + 95.5) * 2 = pct * 1.83 = pct * 183 / 100
 *
 * Rounded DOWN, the same rule the ceiling uses, so no step is ever louder
 * than the dB it stands for:
 *   pct = 100 -> 183          -> 0xB7 -> -4.0 dB   (the ceiling, exact)
 *   pct =  50 -> floor(91.5)  = 91 -> 0x5B -> -50.0 dB
 *   pct =   1 -> floor(1.83)  =  1 -> 0x01 -> -95.0 dB
 *
 * 0 % is NOT in this table: 0x32 cannot express silence (0x00 is -95.5 dB),
 * so HAL_Audio_SetVolume(0) writes the 0x31 mute bits instead. */
static uint8_t es8311_volume_reg(uint8_t pct)
{
    return (uint8_t)(((uint32_t)pct * (uint32_t)ES8311_VOL_CEIL_REG) / 100u);
}

/* ---- the FM8002E gate ---------------------------------------------------- *
 * /SHUTDOWN on PDL_PIN_AUDIO_AMP_EN (GPIO1), ACTIVE LOW: a LOW level ENABLES
 * the amplifier, HIGH is shutdown (manual 3.2 item 4, p12: "SHUTDOWN ...
 * 低电平使能，默认状态为高电平"), and HIGH is the part's default state -- R26
 * pulls the net up, so with firmware not driving GPIO1 the amplifier is
 * disabled from reset. That is the opposite polarity to the MAX98357A's
 * active-high SD_MODE, which is why this is PDL_PIN_AUDIO_AMP_EN and not the
 * -1 SD_MODE sentinel the rig header still carries for the V4 part. */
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
            .mode = GPIO_MODE_OUTPUT,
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
           is truncated. The codec is already unmuted and its DAC clock is
           already running at this point (the bring-up order in
           HAL_Audio_Init()), which is what keeps the wake-up silent. */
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
#if defined(PDL_PIN_AUDIO_AMP_EN) && (PDL_PIN_AUDIO_AMP_EN >= 0)
    if (!s_amp_enabled) {
        return HAL_OK;
    }
    return HAL_Audio_AmpSetEnabled(false);
#else
    return HAL_OK;
#endif
}

/* ---------------------------------------------------------------------------
 * Bring-up: the ONE order this chain works in (docs/hardware.md 2.3)
 *
 *   1. I2S + MCLK up       the codec divides MCLK, so the clock must exist
 *                          before the codec is asked anything; 256 x fs is the
 *                          ratio the divider arithmetic above assumes
 *   2. liveness probe      0xFD = 0x83, 0xFE = 0x11 -- BEFORE a single register
 *                          of ours is written; a mismatch is HAL_ERR_DEV and
 *                          nothing is configured
 *   3. register init       reset, clock manager, SDP_IN (16-bit!), power-up,
 *                          DRC off, volume = ceiling
 *   4. unmute DAC          0x31 = 0x00 -- the codec is live BEFORE the
 *                          amplifier is switched on; that order, not the caps,
 *                          is the pop control (hardware.md 2.3)
 *   5. amp enable LOW      GPIO1, then wait T_D (>= 100 ms, 120 used)
 *
 * Steps 1-4 are inside HAL_Audio_Init(); step 5 is its last act. A failure in
 * 1-4 unwinds the I2S channel and returns, with the amplifier still in
 * shutdown (it was never enabled).
 * ------------------------------------------------------------------------- */

hal_status_t HAL_Audio_Init(void)
{
    /* Already up: everything below has run, nothing is re-done. */
    switch (hal_audio_i2s_state()) {
    case HAL_AUDIO_I2S_UP:
        return HAL_OK;
    case HAL_AUDIO_I2S_HANDLE_STUCK:
        ESP_LOGE(TAG, "HAL_Audio_Init: TX channel still allocated -- "
                      "retry HAL_Audio_Deinit() first");
        return HAL_ERR_INIT;
    case HAL_AUDIO_I2S_DOWN:
        break;
    }

    /* (1) I2S + MCLK. The pins and the MCLK ratio are the CHIPS' facts and
       are stated here; hal_audio_i2s.c includes no board header. */
    hal_audio_i2s_cfg_t i2s_cfg = {
        .mclk_pin       = PDL_PIN_I2S_MCLK,
        .bclk_pin       = PDL_PIN_I2S_BCLK,
        .ws_pin         = PDL_PIN_I2S_WS,
        .dout_pin       = PDL_PIN_I2S_DOUT,
        .sample_rate_hz = ES8311_RATE_HZ,
        .mclk_multiple  = I2S_MCLK_MULTIPLE_256,   /* MCLK = 256 x fs */
    };
    hal_status_t st = hal_audio_i2s_start(&i2s_cfg);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "I2S start failed (%d) -- codec not configured", (int)st);
        return st;   /* nothing allocated: hal_audio_i2s_start unwound it */
    }

    /* (2) Liveness probe, before any write. */
    st = es8311_probe();
    if (st != HAL_OK) {
        hal_audio_i2s_stop();
        return st;
    }

    /* (3) Register init. */
    st = es8311_register_init();
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "ES8311 register init failed (%d) -- output not started", (int)st);
        hal_audio_i2s_stop();
        return st;
    }

    /* (4) Unmute the DAC: the codec's output must be live before the
       amplifier is switched on, or the amp amplifies the unmute step. */
    st = es8311_dac_unmute();
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "ES8311 DAC unmute failed (%d) -- output not started", (int)st);
        hal_audio_i2s_stop();
        return st;
    }

    /* (5) Amplifier on (ACTIVE LOW) and wait T_D out. The wait happens inside
       the setter, so the first sample cannot reach the amp before it is
       awake. If the pin cannot be driven, the codec is already unmuted -- put
       it back into mute and release the channel, so a failed start leaves
       nothing live behind. */
    st = HAL_Audio_AmpSetEnabled(true);
    if (st != HAL_OK) {
        ESP_LOGE(TAG, "amp enable failed (%d) -- output not started", (int)st);
        (void)es8311_dac_mute();
        hal_audio_i2s_stop();
        return st;
    }

    s_volume_pct = 100;   /* Init re-arms the ceiling, as on the V4 backend */
    ESP_LOGI(TAG, "ES8311 ready (MCLK %d Hz = %d x %d Hz), DAC 0x32 = 0x%02X "
                  "(PROVISIONAL -4.0 dB ceiling), FM8002E enabled",
             ES8311_MCLK_HZ, ES8311_MCLK_MULT, ES8311_RATE_HZ,
             (unsigned)ES8311_VOL_CEIL_REG);
    return HAL_OK;
}

/* Output lifecycle. There is one order for this chain and it lives in
   HAL_Audio_Init(); OutputStart is therefore that call -- a second copy of the
   sequence here would be a second place to get it wrong. */
hal_status_t HAL_Audio_OutputStart(void)
{
    return HAL_Audio_Init();
}

/* Teardown: the reverse of the bring-up, in the order hardware.md 2.3 gives
   -- mute the DAC, drive the amp enable HIGH, stop I2S. The mute comes first
   so the codec's output is already silent when the amplifier switches off: a
   live output into a closing amplifier is the pop the sequencing avoids. */
static hal_status_t es8311_teardown(void)
{
    hal_status_t status = HAL_OK;

    /* (1) Mute the DAC -- only when the channel was up: on an idle deinit the
       codec was never brought up by this driver and a missing codec must not
       be reported as a teardown fault for an output that never ran. */
    if (hal_audio_i2s_state() != HAL_AUDIO_I2S_DOWN) {
        hal_status_t mute = es8311_dac_mute();
        if (mute != HAL_OK) {
            ESP_LOGW(TAG, "output stop: DAC mute failed (%d) -- amp still to be shut down",
                     (int)mute);
            status = mute;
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

    /* (3) Clocks and handle, unconditionally: BCLK/LRCLK must still stop when
       (1) or (2) failed (hal_audio_i2s_stop() disables before deleting, so
       both clocks stop together). */
    hal_status_t io = hal_audio_i2s_stop();
    if (io != HAL_OK) {
        ESP_LOGW(TAG, "output stop: I2S stop failed (%d)", (int)io);
        if (status == HAL_OK) {
            status = io;
        }
    }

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

/* play(): THE SAMPLES GO THROUGH UNTOUCHED. The volume of this backend is the
   codec's DAC register (0x32, written by HAL_Audio_SetVolume()); there is no
   software attenuation step and none is wanted -- scaling here would attenuate
   twice, and it would burn a pass over every buffer of a 44.1 kHz mono stream
   to do it. This is the OPPOSITE of hal_audio_max98357a.c, whose play() scales
   in place because that part has no volume control at all. Both are what
   `play()` means in hal_audio.h ("get these samples to the speaker at the
   configured volume").

   The chunking, the write timeout, the short-write check, the error mapping
   and the cooperative-stop check are hal_audio_i2s_write() (hal_audio_i2s.c):
   HAL_ERR_INIT when the channel is not up, HAL_ERR_DEV for a bad argument or a
   failed/short write, HAL_ERR_BUS on a write timeout, HAL_OK when a stop was
   requested. */
hal_status_t HAL_Audio_Play(int16_t *pcm, size_t samples)
{
    return hal_audio_i2s_write(pcm, samples);
}

hal_status_t HAL_Audio_Stop(void)
{
    /* Cooperative stop, the shared mechanism in hal_audio_i2s.c: sets the flag
       the write loop checks between chunks. NO CALLER as of 2026-12-24 -- the
       HIL exposes no stop and svc_audio lets a playback finish
       (docs/DEFERRED_WORK.md A7); kept, not removed. */
    return hal_audio_i2s_request_stop();
}

/* Hardware volume: 0..100 (clamped; > 100 means the ceiling, not more).
   0 % is the 0x31 mute bits (silence); 1..100 is 0x32 = es8311_volume_reg()
   (linear in dB below the PROVISIONAL ceiling, floored -- see the arithmetic
   above the function). Every status is checked: a NACKed volume write leaves
   the codec at a level nobody chose, so it is reported, never swallowed, and
   s_volume_pct is only updated when the write landed. */
hal_status_t HAL_Audio_SetVolume(uint8_t vol)
{
    uint32_t pct = (vol > 100u) ? 100u : (uint32_t)vol;
    uint8_t  prev = s_volume_pct;
    hal_status_t st;

    if (pct == 0u) {
        st = es8311_write(ES8311_REG31_DAC1, ES8311_DAC1_MUTE_BITS);
    } else {
        /* Level first, then unmute: 0x32 is the level that will be heard the
           moment the mute bits clear, so it must already be the new one. */
        st = es8311_write(ES8311_REG32_DAC2, es8311_volume_reg((uint8_t)pct));
        if (st == HAL_OK) {
            st = es8311_write(ES8311_REG31_DAC1, 0x00);
        }
    }

    if (st != HAL_OK) {
        ESP_LOGE(TAG, "hardware volume %u %% not applied (%d) -- still at %u %%",
                 (unsigned)pct, (int)st, (unsigned)prev);
        return HAL_ERR_DEV;
    }

    s_volume_pct = (uint8_t)pct;
    if (pct == 0u) {
        ESP_LOGI(TAG, "hardware volume 0 %% -> DAC muted (0x31 = 0x%02X)",
                 (unsigned)ES8311_DAC1_MUTE_BITS);
    } else {
        ESP_LOGI(TAG, "hardware volume %u %% -> DAC 0x32 = 0x%02X (was %u %%)",
                 (unsigned)pct, (unsigned)es8311_volume_reg((uint8_t)pct),
                 (unsigned)prev);
    }
    return HAL_OK;
}

/* There is no software attenuation step on this backend, so there is nothing
   for this function to do. It refuses rather than pretending: HAL_ERR_DEV
   means "no per-sample scaling here", not "no volume" -- the volume is the
   codec's register. HAL_Audio_Play() above does NOT call it (nothing in the
   tree calls it outside the V4 host suite), and the buffer is left exactly as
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
