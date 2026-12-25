/*
 * test_volume.cpp
 *
 * Host-side checks for the audio HAL (components/chronolink_hal/src/
 * hal_audio_*.c): the MAX98357A backend's board-derived software-volume
 * ceiling, the percent -> Q15 mapping, the in-place multiply, its
 * output-bring-up order, the ES3C40P rig's ES8311 codec backend (register init
 * over an I2C seam, the two register traps, the hardware volume register, the
 * FM8002E gate and its T_D guard), and the selector that chooses between the
 * two. Design references: docs/audio-adhan-design.md section 3.1 (V4) and
 * docs/hardware.md section 2.3 (rig).
 *
 * The Makefile compiles the REAL drivers (as C) three times -- 12 dB JP1 strap
 * (the shipped V4 default), 15 dB strap, and the same V4 map with SD_MODE read
 * as "not under firmware control" (the only build where the volume step fails
 * on a valid buffer) -- plus the rig's real hal_audio_es8311.c, plus ONE
 * selector object built for V4, and links them against the doubles
 * below. No ceiling, multiplier or sample loop is re-implemented here: every
 * number asserted comes out of a driver -- through HAL_Audio_SetVolume() /
 * HAL_Audio_ApplyVolume() on V4, and through the captured I2C register writes
 * on the rig.
 *
 * Since 2026-12-24 the volume is applied INSIDE play(): the apply_volume verb
 * left hal_audio_ops_t (it is the MAX98357A's software-scaling step, not a
 * capability every backend has). HAL_Audio_ApplyVolume() is still public and
 * still the arithmetic these checks measure, but the contract the suite pins
 * for the table is that HAL_Audio_Play() scales the caller's buffer in place
 * BEFORE the I2S write -- test_play_applies_the_stored_volume() reads the
 * samples back off the seam double to see that order.
 *
 * How the ceiling is MEASURED rather than read back out of a macro: feeding
 * INT16_MIN through a multiplier g yields exactly -g, because
 * ((-32768 * g) + 16384) >> 15 == floor(-g + 0.5) == -g for every integer g
 * below 32768. So HAL_Audio_ApplyVolume() on a single INT16_MIN sample reads
 * the stored Q15 multiplier out of the driver, and the value the board
 * actually compiled (-19074, -13503, ...) is observed, not assumed.
 *
 * The multiply itself is checked against an independent oracle: the driver's
 * `(x*g + 16384) >> 15` is floor(x*g/32768 + 0.5), computed here in double
 * (exact: |x*g| < 2^31 and 32768 is a power of two), so a change to the
 * rounding term or the shift shows up as a mismatch instead of agreeing with
 * itself.
 *
 * Output: ok / FAIL lines and the summary go to stdout; the driver's own
 * ESP_LOG lines go to stderr (stubs/esp_log.h), so the result stays readable.
 *
 * Since 2026-12-23 the channel itself is the shared hal_audio_i2s.c, so this
 * file also checks that boundary: the V4 driver's Init passes
 * I2S_GPIO_UNUSED for MCLK (the MAX98357A needs none), din is unused (TX-only
 * helper), and a DIRECT hal_audio_i2s_start() with mclk_pin = 4 reaches the
 * seam as 4 -- the check that fails if the helper ever hardcodes MCLK again.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>

#include "hal.h"
#include "hal_audio.h"
#include "hal_audio_i2s.h"
#include "hal_i2c.h"       /* the I2C seam the ES8311 backend talks through */
#include "board_pins.h"
#include "volume_probe.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"

/* ---- doubles ----------------------------------------------------------- */

static int      g_chan_new      = 0;   /* i2s_new_channel() calls            */
static int      g_chan_deleted  = 0;   /* i2s_del_channel() calls            */
static int      g_chan_enabled  = 0;
static uint32_t g_got_rate      = 0;   /* clk_cfg.sample_rate_hz the driver  */
static int      g_got_mclk_multiple = 0; /* clk_cfg.mclk_multiple the driver  */
static int      g_got_mclk      = -2;  /* asked for, and the pins. mclk/din  */
static int      g_got_bclk      = -1;  /* are captured into -2 sentinels, not */
static int      g_got_ws        = -1;  /* -1, because I2S_GPIO_UNUSED IS -1   */
static int      g_got_dout      = -1;
static int      g_got_din       = -2;
static size_t   g_bytes_written = 0;   /* PCM bytes that crossed the I2S seam */
/* What actually crossed the seam, first SEAM_MAX samples: HAL_Audio_Play() now
   scales BEFORE the write (the apply_volume verb is gone), so the suite has to
   be able to see the bytes that were written, not only how many. */
#define SEAM_MAX 8
static int16_t  g_seam_buf[SEAM_MAX];
static size_t   g_seam_samples = 0;

static int      g_gpio_cfg      = 0;   /* gpio_config() calls                */
static int      g_gpio_set      = 0;   /* gpio_set_level() calls             */
static int      g_gpio_pin      = -1;  /* last pin driven                    */
static int      g_gpio_level    = -1;  /* last level driven                  */
static int      g_delay_ms      = 0;   /* vTaskDelay() total, via pdMS_TO_TICKS */

static char     g_handle;              /* opaque TX-handle storage            */

/* Call-order log across the I2S/GPIO/I2C seam. The bring-up and teardown
   ORDER is pinned here because the drivers own it: on V4 the tON (7-7.5 ms,
   datasheet EC table) is waited out between SD_MODE going high and the first
   sample, and the amplifier is back in shutdown before the clocks stop; on the
   rig the ES8311 probe runs before ANY register write, the DAC is unmuted
   before the FM8002E is enabled, and the mute is the first thing the teardown
   does. The doubles below record what the driver asked for in the order it
   asked:
     A = gpio_set_level(amp gate, 1)   a = gpio_set_level(amp gate, 0)
     N = i2s_new_channel              I = i2s_channel_init_std_mode
     E = i2s_channel_enable           D = i2s_channel_disable
     X = i2s_del_channel
     w = HAL_I2C_Write (register write)     r = HAL_I2C_Read (probe)
     z = vTaskDelay (ms kept in g_seq_ms for that entry)
   test_output_start_*, test_output_stop_* and the ES8311 tests read the order
   off this log. */
#define SEQ_MAX 192
static char     g_seq[SEQ_MAX];
static int      g_seq_ms[SEQ_MAX];   /* ms for a 'z' entry, 0 otherwise */
static int      g_seq_n = 0;

static void seq_mark(char c)
{
    if (g_seq_n < SEQ_MAX - 1) {
        g_seq_ms[g_seq_n] = 0;
        g_seq[g_seq_n++]  = c;
        g_seq[g_seq_n]    = '\0';
    }
}

static void seq_mark_delay(int ms)
{
    int at = g_seq_n;
    seq_mark('z');
    if (at < SEQ_MAX - 1) {
        g_seq_ms[at] = ms;
    }
}

/* First position of c in the log, or -1 when the seam never saw it. */
static int seq_first(char c)
{
    for (int i = 0; i < g_seq_n; i++) {
        if (g_seq[i] == c) return i;
    }
    return -1;
}

/* Last position of c in the log, or -1 when the seam never saw it. */
static int seq_last(char c)
{
    for (int i = g_seq_n - 1; i >= 0; i--) {
        if (g_seq[i] == c) return i;
    }
    return -1;
}

/* The i2c register-write / probe seam. HAL_I2C_Write()/HAL_I2C_Read() are what
   the ES8311 driver calls (it never calls HAL_I2C_Init(), which is asserted by
   counting that call). Every write is captured with the address it went to so
   the suite can check a register VALUE, not only that a write happened; reads
   are answered from the two chip-id latches below, which the probe tests set
   to a wrong value on purpose. */
#define I2C_LOG_MAX 96
typedef struct {
    uint8_t addr;
    uint8_t reg;
    uint8_t val;      /* write data, or the byte returned for a read */
    bool    is_read;
} i2c_log_t;

static i2c_log_t g_i2c[I2C_LOG_MAX];
static int       g_i2c_n        = 0;
static int       g_i2c_writes   = 0;
static int       g_i2c_reads    = 0;
static int       g_i2c_inits    = 0;   /* HAL_I2C_Init() calls -- must stay 0 */
static uint8_t   g_i2c_id1      = 0x83;  /* what 0xFD answers */
static uint8_t   g_i2c_id2      = 0x11;  /* what 0xFE answers */
static bool      g_i2c_fail     = false; /* fail every transfer (unplugged) */

static void i2c_log(uint8_t addr, uint8_t reg, uint8_t val, bool is_read)
{
    if (g_i2c_n < I2C_LOG_MAX) {
        g_i2c[g_i2c_n].addr    = addr;
        g_i2c[g_i2c_n].reg     = reg;
        g_i2c[g_i2c_n].val     = val;
        g_i2c[g_i2c_n].is_read = is_read;
    }
    g_i2c_n++;
}

/* Last value written to `reg`, or -1 when it was never written. */
static int i2c_last_write(uint8_t reg)
{
    for (int i = g_i2c_n - 1; i >= 0; i--) {
        if (i < I2C_LOG_MAX && !g_i2c[i].is_read && g_i2c[i].reg == reg) {
            return (int)g_i2c[i].val;
        }
    }
    return -1;
}

extern "C" {

esp_err_t i2s_new_channel(const i2s_chan_config_t *cfg,
                          i2s_chan_handle_t *ret_tx, i2s_chan_handle_t *ret_rx)
{
    (void)cfg;
    g_chan_new++;
    seq_mark('N');
    if (ret_tx) *ret_tx = (i2s_chan_handle_t)&g_handle;
    if (ret_rx) *ret_rx = NULL;
    return ESP_OK;
}

esp_err_t i2s_channel_init_std_mode(i2s_chan_handle_t handle,
                                    const i2s_std_config_t *std_cfg)
{
    (void)handle;
    if (!std_cfg) return ESP_ERR_INVALID_ARG;
    g_got_rate = std_cfg->clk_cfg.sample_rate_hz;
    g_got_mclk_multiple = std_cfg->clk_cfg.mclk_multiple;
    g_got_mclk = (int)std_cfg->gpio_cfg.mclk;
    g_got_bclk = (int)std_cfg->gpio_cfg.bclk;
    g_got_ws   = (int)std_cfg->gpio_cfg.ws;
    g_got_dout = (int)std_cfg->gpio_cfg.dout;
    g_got_din  = (int)std_cfg->gpio_cfg.din;
    seq_mark('I');
    return ESP_OK;
}

esp_err_t i2s_channel_enable(i2s_chan_handle_t handle)
{
    (void)handle;
    g_chan_enabled++;
    seq_mark('E');
    return ESP_OK;
}

esp_err_t i2s_channel_disable(i2s_chan_handle_t handle)
{
    (void)handle;
    if (g_chan_enabled > 0) g_chan_enabled--;
    seq_mark('D');
    return ESP_OK;
}

esp_err_t i2s_del_channel(i2s_chan_handle_t handle)
{
    (void)handle;
    g_chan_deleted++;
    seq_mark('X');
    return ESP_OK;
}

esp_err_t i2s_channel_write(i2s_chan_handle_t handle, const void *src,
                            size_t size, size_t *bytes_written,
                            uint32_t timeout_ms)
{
    (void)handle;
    (void)timeout_ms;
    g_bytes_written += size;
    if (src) {
        const int16_t *pcm = (const int16_t *)src;
        size_t n = size / sizeof(int16_t);
        for (size_t i = 0; i < n && g_seam_samples < SEAM_MAX; i++) {
            g_seam_buf[g_seam_samples++] = pcm[i];
        }
    }
    if (bytes_written) *bytes_written = size;
    return ESP_OK;
}

esp_err_t gpio_config(const gpio_config_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    g_gpio_cfg++;
    return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level)
{
    g_gpio_set++;
    g_gpio_pin   = (int)gpio_num;
    g_gpio_level = (int)level;
    seq_mark(level ? 'A' : 'a');
    return ESP_OK;
}

void vTaskDelay(TickType_t ticks)
{
    int ms = (int)pdTICKS_TO_MS(ticks);
    g_delay_ms += ms;
    seq_mark_delay(ms);
}

/* The I2C seam (hal_i2c.h). The ES8311 driver talks to the codec ONLY through
   these two calls -- it must never call HAL_I2C_Init(), so that one is counted
   and asserted to stay zero. The bus itself (driver installation, pull-ups,
   the shared-bus mutex) is hal_i2c_esp32.c's and is not modelled here: what
   this double fakes is the codec at 0x18. */
hal_status_t HAL_I2C_Init(void)
{
    g_i2c_inits++;
    seq_mark('i');
    return HAL_OK;
}

hal_status_t HAL_I2C_Write(uint8_t dev_addr, uint8_t reg, const uint8_t *data,
                           uint16_t len)
{
    g_i2c_writes++;
    seq_mark('w');
    if (g_i2c_fail || !data || len == 0) {
        return HAL_ERR_DEV;
    }
    for (uint16_t i = 0; i < len; i++) {
        i2c_log(dev_addr, (uint8_t)(reg + i), data[i], false);
    }
    return HAL_OK;
}

hal_status_t HAL_I2C_Read(uint8_t dev_addr, uint8_t reg, uint8_t *buf,
                          uint16_t len)
{
    g_i2c_reads++;
    seq_mark('r');
    if (g_i2c_fail || !buf || len == 0) {
        return HAL_ERR_DEV;
    }
    for (uint16_t i = 0; i < len; i++) {
        uint8_t r = (uint8_t)(reg + i);
        uint8_t v = 0x00;
        if (r == 0xFD) v = g_i2c_id1;
        else if (r == 0xFE) v = g_i2c_id2;
        buf[i] = v;
        i2c_log(dev_addr, r, v, true);
    }
    return HAL_OK;
}

} /* extern "C" */

/* ---- harness ----------------------------------------------------------- */

static int g_checks = 0;
static int g_fails  = 0;

static void check(bool cond, const char *what)
{
    g_checks++;
    if (cond) {
        printf("ok   %s\n", what);
    } else {
        g_fails++;
        printf("FAIL %s\n", what);
    }
}

static void check_eq(int got, int want, const char *what)
{
    g_checks++;
    if (got == want) {
        printf("ok   %s (%d)\n", what, got);
    } else {
        g_fails++;
        printf("FAIL %s: got %d, want %d\n", what, got, want);
    }
}

static void reset_doubles(void)
{
    g_chan_new = g_chan_deleted = g_chan_enabled = 0;
    g_got_rate = 0;
    g_got_mclk_multiple = 0;
    g_got_mclk = g_got_din = -2;
    g_got_bclk = g_got_ws = g_got_dout = -1;
    g_bytes_written = 0;
    g_seam_samples = 0;
    memset(g_seam_buf, 0, sizeof(g_seam_buf));
    g_gpio_cfg = g_gpio_set = 0;
    g_gpio_pin = g_gpio_level = -1;
    g_delay_ms = 0;
    g_seq_n = 0;
    g_seq[0] = '\0';
    g_i2c_n = 0;
    g_i2c_writes = g_i2c_reads = 0;
    g_i2c_inits = 0;
    g_i2c_id1 = 0x83;
    g_i2c_id2 = 0x11;
    g_i2c_fail = false;
}

/* The two ceilings the driver's table holds, as the design document states
   them. Spelled out here so a change to either constant fails a named check
   instead of silently re-defining "correct". */
static const int CEIL_12DB = 19074;   /* -4.7 dBFS, JP1 1-2 fitted */
static const int CEIL_15DB = 13503;   /* -7.7 dBFS, JP1 2-3        */

/* The rig's pins, as the ES8311 tests expect them. This translation unit is
   compiled with -DBOARD_V4 (so pdl_pins.h hands it the V4 map), therefore the
   rig values cannot come from PDL_PIN_* here -- they are the literals
   pdl_pins_es3c40p.h golden-asserts (PDL_PIN_I2S_MCLK == 4, PDL_PIN_I2S_BCLK
   == 5, PDL_PIN_I2S_WS == 7, PDL_PIN_I2S_DOUT == 6, PDL_PIN_AUDIO_AMP_EN == 1),
   and a mismatch with them fails the firmware build, not this suite. */
static const int RIG_MCLK_PIN   = 4;
static const int RIG_BCLK_PIN   = 5;
static const int RIG_WS_PIN     = 7;
static const int RIG_DOUT_PIN   = 6;
static const int RIG_AMP_EN_PIN = 1;   /* FM8002E /SHUTDOWN, ACTIVE LOW */

/* Independent oracle for the driver's ((x * g) + 16384) >> 15. */
static int oracle(int x, int gain_q15)
{
    return (int)floor(((double)x * (double)gain_q15) / 32768.0 + 0.5);
}

/* The multiplier a driver copy currently holds, read out of it: INT16_MIN
   passes through with its magnitude unchanged for any g < 32768 (see header). */
static int stored_gain(hal_status_t (*apply)(int16_t *, size_t))
{
    int16_t s = INT16_MIN;
    if (apply(&s, 1) != HAL_OK) return -1;
    return -(int)s;
}

/* ---- checks ------------------------------------------------------------ */

/* The ceiling is a derived number, not a taste: it is the multiplier that
   puts 0 dBFS exactly at the rail limit the design document computes. This
   recomputes both rows from their dBFS figures so the constants in the driver
   and the numbers in docs/audio-adhan-design.md section 3.1 cannot drift. */
static void test_ceiling_matches_design(void)
{
    check_eq((int)floor(32768.0 * pow(10.0, -4.7 / 20.0)), CEIL_12DB,
             "12 dB strap: floor(32768 * 10^(-4.7/20)) is the V4 ceiling");
    check_eq((int)floor(32768.0 * pow(10.0, -7.7 / 20.0)), CEIL_15DB,
             "15 dB strap: floor(32768 * 10^(-7.7/20)) is the 15 dB ceiling");

    /* 0.5821 of full scale is the figure the derivation quotes. */
    check(CEIL_12DB * 10000 <= 5821 * 32768,
          "12 dB ceiling stays at or below 0.5821 of full scale");
    check((CEIL_12DB + 1) * 10000 > 5821 * 32768,
          "12 dB ceiling is the largest such multiple (floor, not a round-down)");
    check(CEIL_15DB * 10000 <= 4121 * 32768,
          "15 dB ceiling stays at or below 0.4121 of full scale");
}

/* Init is the reset point: whatever volume the previous adhan asked for, the
   next HAL_Audio_Init() hands out the ceiling again (so a volume of 20 left
   over from yesterday's adhan cannot make today's silent). */
static void test_init_arms_the_ceiling(void)
{
    reset_doubles();
    check(HAL_Audio_Init() == HAL_OK, "HAL_Audio_Init() returns HAL_OK");

    check_eq(g_got_rate, 44100, "I2S clock is 44.1 kHz");
    check_eq(g_got_mclk_multiple, 256,
             "V4: the driver names mclk_multiple = 256 (no MCLK pin; the default, stated)");
    check_eq(g_got_bclk, PDL_PIN_I2S_BCLK, "BCLK is the board pin");
    check_eq(g_got_ws,   PDL_PIN_I2S_WS,   "WS is the board pin");
    check_eq(g_got_dout, PDL_PIN_I2S_DOUT, "DOUT is the board pin");
    /* The MAX98357A has no MCLK pin (it derives its clock from BCLK), and the
       helper is TX-only. Both are the CALLER's statements through the cfg:
       these two fail if the driver stops saying so or the helper overrides
       them. */
    check_eq(g_got_mclk, (int)I2S_GPIO_UNUSED,
             "V4: the driver passes MCLK = I2S_GPIO_UNUSED (part needs none)");
    check_eq(g_got_din, (int)I2S_GPIO_UNUSED,
             "V4: din is I2S_GPIO_UNUSED (TX-only helper, no capture)");
    check_eq(g_gpio_pin, PDL_PIN_AUDIO_SD_MODE, "amplifier gate is SD_MODE");
    check_eq(g_gpio_level, 1, "amplifier is out of shutdown while playing");
    check(g_delay_ms >= 10, "tON guard waited at least 10 ms");

    check_eq(stored_gain(HAL_Audio_ApplyVolume), CEIL_12DB,
             "a caller that sets no volume gets the ceiling (100 %)");

    /* 100 % is the ceiling, and it never reaches digital full scale. */
    int16_t top = INT16_MAX;
    check(HAL_Audio_ApplyVolume(&top, 1) == HAL_OK,
          "apply on a full-scale sample succeeds");
    check_eq(top, CEIL_12DB - 1,
             "INT16_MAX at 100 % maps just under the ceiling");
    check(top < INT16_MAX, "100 % is NOT digital full scale");

    check(HAL_Audio_Deinit() == HAL_OK, "HAL_Audio_Deinit() returns HAL_OK");
    check_eq(g_chan_deleted, 1, "the TX channel was released");
}

/* The percent -> Q15 mapping, and 0 % == silence (not a "+-1 residual"). */
static void test_percent_mapping(void)
{
    static const int16_t src[8] = { 0, 1, -1, 12345, -12345, INT16_MAX,
                                    INT16_MIN, 32767 };

    reset_doubles();
    HAL_Audio_Init();

    /* 0 %: every sample becomes exactly 0, positive, negative and edge alike. */
    check(HAL_Audio_SetVolume(0) == HAL_OK, "HAL_Audio_SetVolume(0) succeeds");
    int16_t buf[8];
    memcpy(buf, src, sizeof(buf));
    check(HAL_Audio_ApplyVolume(buf, 8) == HAL_OK, "apply at 0 % succeeds");
    bool all_zero = true;
    for (int i = 0; i < 8; i++) {
        if (buf[i] != 0) all_zero = false;
    }
    check(all_zero, "0 % zeroes every sample including INT16_MIN");
    check_eq(stored_gain(HAL_Audio_ApplyVolume), 0, "0 % stores a zero multiplier");

    /* 50 %: exactly half the ceiling (19074 is even, so the halving is exact). */
    HAL_Audio_SetVolume(50);
    check_eq(stored_gain(HAL_Audio_ApplyVolume), CEIL_12DB / 2,
             "50 % stores half the ceiling");
    check_eq(2 * (CEIL_12DB / 2), CEIL_12DB,
             "half of the 12 dB ceiling is exact, no stray count");

    HAL_Audio_SetVolume(100);
    check_eq(stored_gain(HAL_Audio_ApplyVolume), CEIL_12DB,
             "100 % stores the full ceiling");

    /* Monotone, and every step recomputed independently: pct * ceiling / 100. */
    static const int pcts[] = { 0, 1, 5, 25, 33, 50, 66, 75, 99, 100 };
    bool monotone = true;
    bool mapping_ok = true;
    int prev = -1;
    for (size_t i = 0; i < sizeof(pcts) / sizeof(pcts[0]); i++) {
        int pct = pcts[i];
        HAL_Audio_SetVolume((uint8_t)pct);
        int g = stored_gain(HAL_Audio_ApplyVolume);
        if (g < prev) monotone = false;
        prev = g;
        if (g != (pct * CEIL_12DB) / 100) mapping_ok = false;
    }
    check(monotone, "the multiplier never decreases as the volume rises");
    check(mapping_ok, "each percent maps to pct * ceiling / 100 (integer)");

    HAL_Audio_Deinit();
}

/* Above 100 % is clamped, not rejected and not a second, louder gain:
   HAL_Audio_SetVolume() answers HAL_OK and stores the ceiling. */
static void test_clamp_above_100(void)
{
    reset_doubles();
    HAL_Audio_Init();

    HAL_Audio_SetVolume(100);
    int at_100 = stored_gain(HAL_Audio_ApplyVolume);
    check_eq(at_100, CEIL_12DB, "100 % is the reference point");

    check(HAL_Audio_SetVolume(101) == HAL_OK, "101 % is accepted (clamped)");
    check_eq(stored_gain(HAL_Audio_ApplyVolume), at_100,
             "101 % stores the same multiplier as 100 %");

    check(HAL_Audio_SetVolume(200) == HAL_OK, "200 % is accepted (clamped)");
    check_eq(stored_gain(HAL_Audio_ApplyVolume), at_100,
             "200 % stores the same multiplier as 100 %");

    check(HAL_Audio_SetVolume(255) == HAL_OK, "255 % is accepted (clamped)");
    check_eq(stored_gain(HAL_Audio_ApplyVolume), at_100,
             "255 % stores the same multiplier as 100 % (no uint8 wrap)");

    HAL_Audio_Deinit();

    /* State only: the setter works with the driver de-initialised, which is
       what lets the service set volume before it opens the channel. */
    check(HAL_Audio_SetVolume(40) == HAL_OK, "SetVolume works before Init");
    check_eq(stored_gain(HAL_Audio_ApplyVolume), (40 * CEIL_12DB) / 100,
             "the multiplier set while idle is the one ApplyVolume uses");
}

/* A volume left over from the previous adhan must not survive the
   Deinit/Init pair: Init re-arms the ceiling. */
static void test_reinit_rearms_ceiling(void)
{
    reset_doubles();
    HAL_Audio_Init();
    HAL_Audio_SetVolume(20);
    check_eq(stored_gain(HAL_Audio_ApplyVolume), (20 * CEIL_12DB) / 100,
             "20 % is stored while playing");
    HAL_Audio_Deinit();

    reset_doubles();
    HAL_Audio_Init();
    check_eq(stored_gain(HAL_Audio_ApplyVolume), CEIL_12DB,
             "the next Init() re-arms the ceiling");
    HAL_Audio_Deinit();
}

/* Every sample at every volume stays inside the ceiling: the multiply needs no
   clamp because the multiplier is below 32768, and this is the check that the
   claim in the driver comment still holds. */
static void test_full_scale_stays_under_ceiling(void)
{
    static const int16_t edges[] = { 0, 1, -1, 2, -2, 16384, -16384,
                                     INT16_MAX, INT16_MAX - 1,
                                     INT16_MIN, INT16_MIN + 1 };

    reset_doubles();
    HAL_Audio_Init();

    int worst = 0;
    bool inside = true;
    bool oracle_ok = true;

    for (int pct = 0; pct <= 100; pct++) {
        HAL_Audio_SetVolume((uint8_t)pct);
        int g = stored_gain(HAL_Audio_ApplyVolume);
        for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
            int16_t s = edges[i];
            HAL_Audio_ApplyVolume(&s, 1);
            int r = (int)s;
            if (r > worst)  worst = r;
            if (-r > worst) worst = -r;
            if (r > g || -r > g) inside = false;      /* never over the ceiling */
            if (r != oracle((int)edges[i], g)) oracle_ok = false;
        }
    }
    check(inside, "no sample leaves the +-ceiling band at any volume");
    check(oracle_ok, "every product matches floor(x*g/32768 + 0.5)");
    check(worst <= CEIL_12DB, "the largest magnitude seen is the ceiling itself");

    /* The int32 product cannot overflow: 32768 * 19074 = 625 016 832 << 2^31. */
    check((long long)32768 * CEIL_12DB < 2147483647LL,
          "the Q15 product fits in int32 without overflow");

    HAL_Audio_Deinit();
}

/* Rounding symmetry: a sample and its negation may differ by one count, never
   more, so a symmetric waveform does not pick up a DC step. */
static void test_negative_symmetry(void)
{
    reset_doubles();
    HAL_Audio_Init();

    bool ok = true;
    int  worst = 0;
    static const int gains[] = { 0, 1, 33, 50, 66, 99, 100 };
    for (size_t gi = 0; gi < sizeof(gains) / sizeof(gains[0]); gi++) {
        HAL_Audio_SetVolume((uint8_t)gains[gi]);
        for (int x = 1; x <= 4096; x += 37) {
            int16_t a = (int16_t)x;
            int16_t b = (int16_t)(-x);
            HAL_Audio_ApplyVolume(&a, 1);
            HAL_Audio_ApplyVolume(&b, 1);
            int err = (int)a + (int)b;
            if (err < 0) err = -err;
            if (err > worst) worst = err;
            if (err > 1) ok = false;
        }
        /* And the top of the range: 32767 and its negation. */
        int16_t hi = INT16_MAX, lo = (int16_t)(-32767);
        HAL_Audio_ApplyVolume(&hi, 1);
        HAL_Audio_ApplyVolume(&lo, 1);
        int err = (int)hi + (int)lo;
        if (err < 0) err = -err;
        if (err > worst) worst = err;
        if (err > 1) ok = false;
    }
    check(ok, "apply(x) + apply(-x) is within one count at every volume");
    check(worst <= 1, "the largest asymmetry observed is at most one count");

    HAL_Audio_Deinit();
}

/* Random input against the double oracle: catches a wrong shift, a missing
   rounding term or an off-by-one that the fixed edge list happens to miss. */
static void test_random_against_oracle(void)
{
    reset_doubles();
    HAL_Audio_Init();

    uint32_t seed = 0x1234567u;
    bool ok = true;
    int  checked = 0;
    static const int gains[] = { 0, 7, 25, 50, 75, 100 };

    for (size_t gi = 0; gi < sizeof(gains) / sizeof(gains[0]); gi++) {
        HAL_Audio_SetVolume((uint8_t)gains[gi]);
        int g = stored_gain(HAL_Audio_ApplyVolume);
        for (int n = 0; n < 500; n++) {
            seed = seed * 1664525u + 1013904223u;
            int16_t s = (int16_t)(seed >> 16);
            int16_t orig = s;
            HAL_Audio_ApplyVolume(&s, 1);
            if ((int)s != oracle((int)orig, g)) ok = false;
            checked++;
        }
    }
    check(ok, "3000 random samples match the oracle exactly");
    check_eq(checked, 3000, "samples checked");

    HAL_Audio_Deinit();
}

/* Length handling: a whole buffer is scaled in place, the same samples scaled
   one at a time agree, and the memory either side is untouched. */
static void test_in_place_and_bounds(void)
{
    enum { N = 64, GUARD = 8 };
    int16_t buf[N + 2 * GUARD];

    reset_doubles();
    HAL_Audio_Init();
    HAL_Audio_SetVolume(70);
    int g = stored_gain(HAL_Audio_ApplyVolume);

    for (int i = 0; i < N + 2 * GUARD; i++) buf[i] = (int16_t)(1234 + i);
    int16_t head[GUARD];
    int16_t tail[GUARD];
    memcpy(head, buf, sizeof(head));
    memcpy(tail, buf + GUARD + N, sizeof(tail));

    check(HAL_Audio_ApplyVolume(buf + GUARD, N) == HAL_OK,
          "apply on a 64-sample buffer succeeds");
    check(memcmp(head, buf, sizeof(head)) == 0 &&
          memcmp(tail, buf + GUARD + N, sizeof(tail)) == 0,
          "the samples either side of the buffer are untouched");

    bool batch_ok = true;
    for (int i = 0; i < N; i++) {
        int16_t single = (int16_t)(1234 + GUARD + i);
        HAL_Audio_ApplyVolume(&single, 1);
        if (single != buf[GUARD + i]) batch_ok = false;
        if ((int)buf[GUARD + i] != oracle(1234 + GUARD + i, g)) batch_ok = false;
    }
    check(batch_ok, "a batch equals the same samples scaled one at a time");

    HAL_Audio_Deinit();
}

/* Argument checks: an honest HAL_ERR_DEV for a null buffer, and the in-place
   contract for the empty case (no error, nothing written). */
static void test_null_and_empty(void)
{
    reset_doubles();
    HAL_Audio_Init();
    HAL_Audio_SetVolume(80);

    check(HAL_Audio_ApplyVolume(NULL, 16) == HAL_ERR_DEV,
          "a null buffer is HAL_ERR_DEV");
    check(HAL_Audio_ApplyVolume(NULL, 0) == HAL_ERR_DEV,
          "a null buffer with zero samples is still HAL_ERR_DEV");

    int16_t sentinel = 12345;
    check(HAL_Audio_ApplyVolume(&sentinel, 0) == HAL_OK,
          "zero samples is not an error");
    check_eq(sentinel, 12345, "zero samples leaves the buffer untouched");

    HAL_Audio_Deinit();
}

/* play() CARRIES THE VOLUME (2026-12-24: the apply_volume verb left
   hal_audio_ops_t). The check that matters now is that HAL_Audio_Play() scales
   the buffer it was handed AND that what crossed the I2S seam is the SCALED
   sample, not the caller's input: the seam double copies what it was given, so
   the ORDER of the two steps is observable. A scale applied after the write
   would leave the seam holding the raw samples and fail the seam checks, and a
   play() that forgot to scale at all would fail the in-place checks. */
static void test_play_applies_the_stored_volume(void)
{
    enum { N = 8 };
    static const int16_t src[N] = { 0, 1000, -1000, 12345, -12345,
                                    INT16_MAX, INT16_MIN, 7 };
    int16_t buf[N];

    reset_doubles();
    HAL_Audio_Init();
    HAL_Audio_SetVolume(60);
    int g = stored_gain(HAL_Audio_ApplyVolume);

    memcpy(buf, src, sizeof(buf));
    check(HAL_Audio_Play(buf, N) == HAL_OK, "play on a mutable buffer succeeds");

    bool in_place_ok = true;
    for (int i = 0; i < N; i++) {
        if ((int)buf[i] != oracle((int)src[i], g)) in_place_ok = false;
    }
    check(in_place_ok, "play scales every sample in place by the stored multiplier");
    check(memcmp(buf, src, sizeof(buf)) != 0,
          "the caller's buffer is consumed, not preserved");

    check_eq((int)g_seam_samples, N, "the seam received the whole buffer");
    check(memcmp(g_seam_buf, buf, sizeof(buf)) == 0,
          "the seam saw the scaled bytes");
    check(memcmp(g_seam_buf, src, sizeof(src)) != 0,
          "the written bytes are not the input (scaled BEFORE the write)");
    check_eq((int)g_bytes_written, (int)(N * sizeof(int16_t)),
             "the byte count crossing the seam is unchanged by the scaling");

    /* 0 %: silence, in the caller's buffer and at the seam alike. The seam
       capture is first SEAM_MAX samples since the reset, so clear it before the
       second write or the old, scaled samples would still be sitting there. */
    g_seam_samples = 0;
    memset(g_seam_buf, 0, sizeof(g_seam_buf));
    HAL_Audio_SetVolume(0);
    memcpy(buf, src, sizeof(buf));
    check(HAL_Audio_Play(buf, N) == HAL_OK, "play at 0 % succeeds");
    bool silent = true;
    for (int i = 0; i < N; i++) {
        if (buf[i] != 0 || g_seam_buf[i] != 0) silent = false;
    }
    check(silent, "0 %: silence is written, in the buffer and at the seam");

    HAL_Audio_Deinit();
}

/* play() MUST NOT FALL BACK TO UNATTENUATED OUTPUT (2026-12-24). If the volume
   step fails, the play() returns that status and NOTHING is written: a backend
   that cannot attenuate must not emit samples at an unknown level, because
   full-scale PCM into the strapped 12 dB gain sits 4.7 dB above the -4.7 dBFS
   ceiling -- ~7.4 W demanded against the 2.5 W rail. On a V4 build the runtime
   way to fail the step is a NULL buffer (HAL_Audio_ApplyVolume() returns
   HAL_ERR_DEV for pcm == NULL); note this test therefore exercises
   HAL_Audio_ApplyVolume()'s argument guard feeding Play's refusal branch, not a
   missing volume path -- that is test_play_refuses_a_valid_buffer_without_a_
   volume_path(), on the SD_MODE-strapped build. The trailing successful play is
   the control: it proves the channel was up, so the refusal above came from the
   volume step and not from a dead output, and that the refused call left the
   seam untouched (no partial write, no stray sample). */
static void test_play_refuses_when_the_volume_step_fails(void)
{
    int16_t buf[4] = { 1000, -1000, 0, 7 };

    reset_doubles();
    check(HAL_Audio_Init() == HAL_OK,
          "refusal check: the output comes up first");
    HAL_Audio_SetVolume(60);

    check_eq((int)HAL_Audio_Play(NULL, 4), (int)HAL_ERR_DEV,
             "play() returns the volume step's status, HAL_ERR_DEV");
    check_eq((int)g_bytes_written, 0,
             "the I2S seam saw ZERO bytes when the volume step failed");
    check_eq((int)g_seam_samples, 0, "no sample reached the seam");

    check(HAL_Audio_Play(buf, 4) == HAL_OK,
          "a valid buffer on the same open channel still plays");
    check(g_bytes_written == (size_t)4 * sizeof(int16_t),
          "the control play proves the channel was up during the refusal");

    HAL_Audio_Deinit();
}

/* The refusal with a VALID buffer. On the shipped 12 dB / 15 dB builds
   HAL_Audio_ApplyVolume() can only fail for pcm == NULL, so the test above
   reaches the refusal through that argument guard. The other way to reach it --
   a MAX98357A board whose SD_MODE is not under firmware control, where the
   volume block is compiled out and the apply is HAL_ERR_DEV for ANY buffer --
   is the third compilation of the same driver (driver_v4_nosd.c,
   PDL_PIN_AUDIO_SD_MODE overridden to -1). What that build does with a valid
   buffer is the whole point: refuse, leave the caller's samples unscaled (never
   a half-applied scale) and write nothing.

   SHARED-STATICS INVARIANT: that copy shares hal_audio_i2s.c's one channel
   object with the V4 object, so it is never initialised here -- Play() refuses
   before the write, and "the seam saw nothing at all" is what proves the shared
   channel (and the amplifier gate) was not touched. */
static void test_play_refuses_a_valid_buffer_without_a_volume_path(void)
{
    static const int16_t src[4] = { 1000, -1000, 0, 7 };
    int16_t buf[4];

    reset_doubles();

    check(nosd_set_volume(60) == HAL_ERR_DEV,
          "no volume path: set_volume is HAL_ERR_DEV (the volume block is compiled out)");

    memcpy(buf, src, sizeof(buf));
    check(nosd_play(buf, 4) == HAL_ERR_DEV,
          "no volume path: play() on a VALID buffer returns HAL_ERR_DEV");
    check(memcmp(buf, src, sizeof(buf)) == 0,
          "no volume path: the buffer leaves byte-identical (no scaling at all)");
    check_eq((int)g_bytes_written, 0,
             "no volume path: the I2S seam saw ZERO bytes");
    check_eq(g_seq_n, 0,
             "no volume path: no I2S/GPIO call at all (the shared channel was not touched)");
}

/* Output bring-up ORDER: the MAX98357A tON is 7-7.5 ms (datasheet EC table), so
   the driver waits it out between SD_MODE going high and the first sample;
   the amplifier must be out of shutdown BEFORE i2s_channel_enable(). Asserted
   off the doubles' call-order log (A = SD_MODE high, E = i2s_channel_enable),
   not off a comment. */
static void test_output_start_amp_before_clocks(void)
{
    reset_doubles();
    check(HAL_Audio_OutputStart() == HAL_OK,
          "HAL_Audio_OutputStart() returns HAL_OK");

    int amp_at   = seq_first('A');     /* SD_MODE driven high */
    int clock_at = seq_first('E');     /* i2s_channel_enable  */
    check(amp_at >= 0, "OutputStart drove SD_MODE high");
    check(clock_at >= 0, "OutputStart enabled the I2S channel");
    check(amp_at >= 0 && clock_at >= 0 && amp_at < clock_at,
          "OutputStart enables the amplifier BEFORE i2s_channel_enable()");
    check_eq(g_gpio_set, 1,
             "the amp is driven once, not again by HAL_Audio_Init (idempotent)");
    check(g_delay_ms >= 10,
          "the tON guard ran before the first clock edge");

    check(HAL_Audio_OutputStop() == HAL_OK,
          "HAL_Audio_OutputStop() after a start returns HAL_OK");
    check_eq(g_chan_deleted, 1, "OutputStop released the TX channel");
}

/* Teardown ORDER: the amplifier goes back into shutdown BEFORE the clocks
   stop (and before the channel handle is freed). Asserted off the same log
   (a = SD_MODE low, D = i2s_channel_disable, X = i2s_del_channel). */
static void test_output_stop_amp_before_channel(void)
{
    reset_doubles();
    check(HAL_Audio_OutputStart() == HAL_OK,
          "the output starts before the stop sequence is measured");

    /* Measure only what OutputStop does, not the start above. */
    g_seq_n = 0;
    g_seq[0] = '\0';

    check(HAL_Audio_OutputStop() == HAL_OK, "HAL_Audio_OutputStop() returns HAL_OK");

    int amp_at = seq_first('a');       /* SD_MODE driven low   */
    int dis_at = seq_first('D');       /* i2s_channel_disable  */
    int del_at = seq_first('X');       /* i2s_del_channel      */
    check(amp_at >= 0, "OutputStop drove SD_MODE low");
    check(del_at >= 0, "OutputStop deleted the I2S channel");
    check(amp_at >= 0 && del_at >= 0 && amp_at < del_at,
          "OutputStop disables the amplifier BEFORE i2s_del_channel()");
    check(dis_at >= 0 && del_at >= 0 && dis_at < del_at,
          "the clocks stop before the channel handle is freed");
    check_eq(g_gpio_level, 0, "the amplifier is left in shutdown");
}

/* The second compilation: same driver, JP1 strap read as 15 dB. The ceiling
   must follow PDL_AUDIO_GAIN_DB (13503) and be quieter than the 12 dB one. */
static void test_gain15_ceiling(void)
{
    reset_doubles();
    check(gain15_init() == HAL_OK, "the 15 dB copy initialises");

    check_eq(stored_gain(gain15_apply_volume), CEIL_15DB,
             "the 15 dB copy arms the 13503 ceiling, not 19074");
    check(CEIL_15DB < CEIL_12DB, "the 15 dB ceiling is quieter than the 12 dB one");

    check(gain15_set_volume(50) == HAL_OK, "15 dB: set 50 % succeeds");
    int half = stored_gain(gain15_apply_volume);
    check_eq(half, (50 * CEIL_15DB) / 100, "15 dB: 50 % stores half the ceiling");
    check(2 * half - CEIL_15DB >= -1 && 2 * half - CEIL_15DB <= 1,
          "15 dB: 50 % is half the odd ceiling to within one count");

    gain15_set_volume(100);
    int16_t top = INT16_MAX;
    gain15_apply_volume(&top, 1);
    check_eq(top, CEIL_15DB, "15 dB: INT16_MAX at 100 % lands on the ceiling");

    gain15_set_volume(0);
    int16_t muted = 12345;
    gain15_apply_volume(&muted, 1);
    check_eq(muted, 0, "15 dB: 0 % is silence");

    check(gain15_deinit() == HAL_OK, "the 15 dB copy de-initialises");
}

/* ---- the ES3C40P rig's backend: PDL_AUDIO_BACKEND_ES8311 ------------------
 * The rig's chain is an ES8311 codec (I2C 0x18 on the shared bus) into an
 * FM8002E amplifier (ACTIVE LOW /SHUTDOWN on GPIO1). hal_audio_es8311.c is
 * compiled a second time into driver_rig.c (its public symbols renamed rig_*)
 * because there is ONE selector object in this binary and it was built for V4.
 * Everything below is driven through those renamed entry points, plus two
 * checks on the table itself (rig_hal_audio_es8311_ops).
 *
 * The I2C seam (HAL_I2C_Write / HAL_I2C_Read doubles) captures every register
 * write, so what is asserted is the value that would reach the chip -- 0x09 =
 * 0x0C, DRC_EN = 0, volume = 0xB7 -- and the order: the chip-id probe reads
 * 0xFD/0xFE before ANY write, the DAC is unmuted before the amplifier is
 * enabled, and the T_D delay comes after the enable. SHARED-STATICS INVARIANT:
 * hal_audio_i2s.c is one channel for the whole binary, so every test here
 * leaves it DOWN again. */

/* Probe first, and a mismatch refuses: two wrong answers, each with "no
   register was written and nothing was driven". The probe is what separates
   "codec not answering" from "codec answering with the wrong settings", so a
   driver that wrote its init table anyway would be configuring a codec it had
   not identified. */
static void test_es8311_probe_runs_first_and_refuses_on_mismatch(void)
{
    reset_doubles();
    g_i2c_id1 = 0x00;   /* 0xFD answers the wrong chip id */
    check(rig_init() == HAL_ERR_DEV,
          "probe: a wrong chip id at 0xFD is HAL_ERR_DEV");
    check_eq(g_i2c_writes, 0,
             "probe: NO register was written after a failed probe");
    check_eq(g_gpio_set, 0, "probe: the amplifier gate was never driven");
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN,
          "probe: the I2S channel was released again after the refusal");
    check(g_i2c_n >= 2 && g_i2c[0].is_read && g_i2c[0].reg == 0xFD &&
          g_i2c[0].addr == 0x18,
          "probe: the first transfer is a read of 0xFD at 0x18");
    check(g_i2c_n >= 2 && g_i2c[1].is_read && g_i2c[1].reg == 0xFE,
          "probe: the second transfer is a read of 0xFE");
    {
        int en_at = seq_first('E');   /* i2s_channel_enable  */
        int rd_at = seq_first('r');   /* the probe's I2C read */
        check(en_at >= 0 && rd_at >= 0 && en_at < rd_at,
              "probe: I2S (and its MCLK) comes up BEFORE the probe reads the codec");
    }

    reset_doubles();
    g_i2c_id2 = 0x22;   /* 0xFE answers the wrong chip id */
    check(rig_init() == HAL_ERR_DEV,
          "probe: a wrong second chip id at 0xFE is HAL_ERR_DEV too");
    check_eq(g_i2c_writes, 0, "probe: still no register written");
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN,
          "probe: the channel is down after the second refusal");
}

/* The init sequence: the derived clock-manager values, the two traps, the
   power-up registers, the ceiling in 0x32, the unmute in 0x31 -- and the order
   they land in relative to the I2S/GPIO seam. */
static void test_es8311_init_writes_the_derived_registers(void)
{
    reset_doubles();
    check(rig_init() == HAL_OK, "ES8311: rig_init() returns HAL_OK");

    /* the clock manager, derived for MCLK = 256 x 44100 = 11 289 600 Hz */
    check_eq(i2c_last_write(0x01), 0x3F, "0x01 CLKMGR1 = 0x3F (MCLK pin, all branches on)");
    check_eq(i2c_last_write(0x02), 0x00, "0x02 CLKMGR2 = 0x00 (DIV_PRE = 1, MULT = x1)");
    check_eq(i2c_last_write(0x03), 0x10, "0x03 CLKMGR3 = 0x10 (ADC single speed, OSR 0x10)");
    check_eq(i2c_last_write(0x04), 0x10, "0x04 CLKMGR4 = 0x10 (DAC OSR 0x10)");
    check_eq(i2c_last_write(0x05), 0x00, "0x05 CLKMGR5 = 0x00 (ADC_DIV = DAC_DIV = 1)");
    check_eq(i2c_last_write(0x06), 0x03, "0x06 CLKMGR6 = 0x03 (BCLK_INV 0, DIV_BCLK = 4 - 1)");
    check_eq(i2c_last_write(0x07), 0x00, "0x07 CLKMGR7 = 0x00 (LRCK divider 256 - 1: high)");
    check_eq(i2c_last_write(0x08), 0xFF, "0x08 CLKMGR8 = 0xFF (LRCK divider 256 - 1: low)");

    /* the two traps, explicitly */
    check_eq(i2c_last_write(0x09), 0x0C, "TRAP 1: 0x09 SDP_IN = 0x0C (16-bit, I2S, left, unmuted)");
    check_eq(i2c_last_write(0x09) & 0x1C, 0x0C, "0x09 WL (bits 4:2) is 3 = 16-bit");
    check((i2c_last_write(0x34) & 0x80) == 0, "TRAP 2: 0x34 DRC_EN (bit 7) is 0");
    check_eq(i2c_last_write(0x34), 0x00, "0x34 written explicitly, not left to a reset default");

    /* power-up, and the volume the init arms */
    check_eq(i2c_last_write(0x12), 0x00, "0x12 SYS8 = 0x00 (PDN_DAC = 0: DAC on)");
    check_eq(i2c_last_write(0x0D), 0x01, "0x0D SYS3 = 0x01 (analog powered, VMIDSEL = 1)");
    check_eq(i2c_last_write(0x13), 0x10, "0x13 SYS9 = 0x10 (HPSW output mode)");
    check_eq(i2c_last_write(0x32), 0xB7, "0x32 DAC volume = 0xB7 (PROVISIONAL -4.0 dB ceiling)");
    check_eq(i2c_last_write(0x31), 0x00, "0x31 = 0x00: the DAC is unmuted (last register write)");

    /* 27 register writes (2 park + 24 init + 1 unmute) and 2 probe reads, all
       of them at 0x18 -- nothing else on the bus */
    check_eq(g_i2c_writes, 27, "the whole register table landed: 27 writes");
    check_eq(g_i2c_reads, 2,
             "the probe read exactly two registers (0xFD, 0xFE) and nothing else");
    bool all_codec = (g_i2c_n > 2 && g_i2c_n <= I2C_LOG_MAX);
    for (int i = 0; i < g_i2c_n && i < I2C_LOG_MAX; i++) {
        if (g_i2c[i].addr != 0x18) all_codec = false;
    }
    check(all_codec, "every register access went to the codec at 0x18");

    /* order: the two chip-id reads are the first two transfers, every write
       follows; the unmute is the last write and the amp is enabled after it */
    check(g_i2c_n >= 3 && g_i2c[0].is_read && g_i2c[0].reg == 0xFD &&
          g_i2c[1].is_read && g_i2c[1].reg == 0xFE &&
          !g_i2c[2].is_read,
          "order: 0xFD and 0xFE are read FIRST, then the register writes");
    {
        int last_w  = seq_last('w');    /* last register write: the unmute  */
        int amp_at  = seq_last('a');    /* GPIO1 driven LOW: amp enabled    */
        check(last_w >= 0 && amp_at >= 0 && last_w < amp_at,
              "order: every register write (the unmute last) precedes the amp enable");
        int td_ms = 0;
        for (int i = amp_at + 1; i < g_seq_n; i++) {
            if (g_seq[i] == 'z') td_ms += g_seq_ms[i];
        }
        check(amp_at >= 0 && td_ms >= 100,
              "order: T_D (>= 100 ms) is waited AFTER the amp is driven LOW");
    }

    /* the amp gate: ACTIVE LOW, driven once, on the rig's pin */
    check_eq(g_gpio_pin, RIG_AMP_EN_PIN, "amp gate is PDL_PIN_AUDIO_AMP_EN (GPIO1)");
    check_eq(g_gpio_level, 0, "amp enable is ACTIVE LOW: enabled by driving 0");
    check_eq(g_gpio_cfg, 1, "the amp pin was configured once");

    /* the I2S side: MCLK pin and ratio are the codec's facts */
    check_eq(g_got_rate, 44100, "ES8311: I2S rate 44.1 kHz");
    check_eq(g_got_mclk, RIG_MCLK_PIN, "ES8311: MCLK is the board pin (GPIO4)");
    check_eq(g_got_mclk_multiple, 256, "ES8311: mclk_multiple = 256 (MCLK = 256 x fs)");
    check_eq(g_got_bclk, RIG_BCLK_PIN, "ES8311: BCLK is the board pin (GPIO5)");
    check_eq(g_got_ws,   RIG_WS_PIN,   "ES8311: WS is the board pin (GPIO7)");
    check_eq(g_got_dout, RIG_DOUT_PIN, "ES8311: DOUT is the board pin (GPIO6)");
    check_eq(g_got_din, (int)I2S_GPIO_UNUSED, "ES8311: din unused (playback only)");
    check_eq(g_i2c_inits, 0,
             "the driver never calls HAL_I2C_Init(): the HAL's bus owns the init (A8)");

    /* the backend table */
    check(rig_hal_audio_es8311_ops.name != NULL &&
          strcmp(rig_hal_audio_es8311_ops.name, "ES8311") == 0,
          "ES8311: the backend table is named ES8311");
    check(rig_hal_audio_es8311_ops.output_start != NULL &&
          rig_hal_audio_es8311_ops.output_stop != NULL &&
          rig_hal_audio_es8311_ops.play != NULL &&
          rig_hal_audio_es8311_ops.set_volume != NULL,
          "ES8311: the table carries all four verbs");

    check(rig_deinit() == HAL_OK, "ES8311: rig_deinit() returns HAL_OK");
    check_eq(g_chan_deleted, 1, "ES8311: the shared TX channel was released");
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN, "ES8311: channel down again");
}

/* The percent -> register mapping. 0 % is the 0x31 mute bits (0x32 = 0x00 is
   -95.5 dB, not silence); 1..100 is floor(pct * ceil_reg / 100) in 0x32, the
   same floor rule the ceiling uses; 100 % is the PROVISIONAL ceiling 0xB7 =
   -4.0 dB; above 100 % is clamped to it, never louder. */
static void test_es8311_volume_mapping(void)
{
    reset_doubles();
    check(rig_init() == HAL_OK, "volume: the rig output comes up first");

    reset_doubles();
    check(rig_set_volume(0) == HAL_OK, "volume: 0 % is accepted");
    check_eq(i2c_last_write(0x31), 0x60, "volume: 0 % sets the 0x31 mute bits (DSM | DEM)");
    check_eq(i2c_last_write(0x32), -1,
             "volume: 0 % does NOT write 0x32 (0x00 would be -95.5 dB, not silence)");

    reset_doubles();
    check(rig_set_volume(100) == HAL_OK, "volume: 100 % is accepted");
    check_eq(i2c_last_write(0x32), 0xB7, "volume: 100 % -> 0x32 = 0xB7 (183)");
    check_eq(i2c_last_write(0x31), 0x00, "volume: a non-zero volume clears the mute bits");
    check_eq(i2c_last_write(0x32) * 5 - 955, -40,
             "volume: 0xB7 decodes to -4.0 dB by reg = (dB + 95.5) * 2 (tenths of a dB)");

    static const int pcts[] = { 1, 5, 10, 25, 33, 50, 66, 75, 90, 99, 100 };
    bool mapping_ok = true;
    bool monotone   = true;
    bool capped     = true;
    int  prev       = -1;
    for (size_t i = 0; i < sizeof(pcts) / sizeof(pcts[0]); i++) {
        int pct = pcts[i];
        reset_doubles();
        if (rig_set_volume((uint8_t)pct) != HAL_OK) mapping_ok = false;
        int reg = i2c_last_write(0x32);
        if (reg != (pct * 183) / 100) mapping_ok = false;
        if (reg < prev) monotone = false;
        if (reg > 0xB7) capped = false;
        prev = reg;
    }
    check(mapping_ok, "volume: each percent maps to floor(pct * 183 / 100) in 0x32");
    check(monotone, "volume: the register never decreases as the volume rises");
    check(capped, "volume: no percent reaches above the 0xB7 ceiling");

    /* 50 % is the dB midpoint -49.75 dB -> floored to 91 -> -50.0 dB. */
    reset_doubles();
    rig_set_volume(50);
    check_eq(i2c_last_write(0x32), 91, "volume: 50 % -> 91 = 0x5B (floor of the dB midpoint)");
    check_eq(i2c_last_write(0x32) * 5 - 955, -500,
             "volume: 91 decodes to -50.0 dB (the floor rule puts it on the quiet side)");

    /* Above 100 %: clamped, accepted, never louder than the ceiling. */
    static const int over[] = { 101, 150, 200, 255 };
    bool clamp_ok = true;
    for (size_t i = 0; i < sizeof(over) / sizeof(over[0]); i++) {
        reset_doubles();
        if (rig_set_volume((uint8_t)over[i]) != HAL_OK) clamp_ok = false;
        if (i2c_last_write(0x32) != 0xB7) clamp_ok = false;
    }
    check(clamp_ok, "volume: 101 / 150 / 200 / 255 all clamp to 0xB7 with HAL_OK");

    /* A failed transfer is reported, never swallowed. */
    reset_doubles();
    g_i2c_fail = true;
    check(rig_set_volume(50) == HAL_ERR_DEV,
          "volume: a failed register write is HAL_ERR_DEV, not a silent HAL_OK");
    g_i2c_fail = false;

    check(rig_deinit() == HAL_OK, "volume: the rig output tears down");
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN, "volume: channel down again");
}

/* play() CARRIES NO SCALING on this backend: the volume is the codec's
   register, so the samples cross the I2S seam exactly as they were handed in.
   This is the opposite of the V4 check (test_play_applies_the_stored_volume)
   and both pin the same contract from the two sides. */
static void test_es8311_play_leaves_the_samples_untouched(void)
{
    enum { N = 8 };
    static const int16_t src[N] = { 0, 1, -1, 1000, -1000, 12345, INT16_MAX, INT16_MIN };
    int16_t buf[N];

    reset_doubles();
    check(rig_init() == HAL_OK, "play: the rig output comes up first");
    check(rig_set_volume(40) == HAL_OK, "play: 40 % is accepted");

    memcpy(buf, src, sizeof(buf));
    g_seam_samples = 0;
    memset(g_seam_buf, 0, sizeof(g_seam_buf));
    check(rig_play(buf, N) == HAL_OK, "play: succeeds on a mutable buffer");
    check(memcmp(buf, src, sizeof(buf)) == 0,
          "play: the caller's buffer is byte-identical afterwards (NO software scaling)");
    check_eq((int)g_seam_samples, N, "play: the whole buffer crossed the I2S seam");
    check(memcmp(g_seam_buf, src, sizeof(src)) == 0,
          "play: what crossed the seam is the input, untouched");
    check_eq((int)g_bytes_written, (int)(N * sizeof(int16_t)),
             "play: the byte count is unchanged by the volume");
    check_eq(i2c_last_write(0x32), (40 * 183) / 100,
             "play: the level lives in 0x32 (40 % -> 73), not in the samples");

    int16_t s = 12345;
    check(rig_apply_volume(&s, 1) == HAL_ERR_DEV,
          "apply_volume: there is no software scaling step on the ES8311 backend");
    check_eq(s, 12345, "apply_volume: the buffer is left exactly as passed");

    check(rig_deinit() == HAL_OK, "play: the rig output tears down");
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN, "play: channel down again");
}

/* Output lifecycle on the rig: output_start IS the bring-up sequence (it has
   no separate copy), and output_stop is the reverse order hardware.md 2.3
   gives -- mute the DAC, drive the amp enable HIGH, stop I2S. Asserted off the
   seam log (w = the mute write, A = gate HIGH, D = channel disable, X =
   channel delete). */
static void test_es8311_output_stop_order(void)
{
    reset_doubles();
    check(rig_output_start() == HAL_OK,
          "start: rig_output_start() succeeds (it is the Init sequence)");
    check_eq(g_gpio_level, 0, "start: the amplifier was enabled (ACTIVE LOW) by the start");

    /* Measure only what the stop does. */
    reset_doubles();

    check(rig_output_stop() == HAL_OK, "stop: rig_output_stop() returns HAL_OK");

    check_eq(i2c_last_write(0x31), 0x60, "stop: the DAC is muted (0x31 mute bits)");
    check_eq(g_gpio_pin, RIG_AMP_EN_PIN, "stop: on the amp enable pin");
    check_eq(g_gpio_level, 1, "stop: the amp gate is left HIGH (shutdown)");
    check_eq(g_chan_deleted, 1, "stop: the TX channel was released");
    check_eq(g_i2c_n, 1, "stop: exactly one register write (the mute), nothing else");

    {
        int mute_at = seq_first('w');   /* the mute write            */
        int amp_at  = seq_first('A');   /* gate driven HIGH          */
        int dis_at  = seq_first('D');   /* i2s_channel_disable       */
        int del_at  = seq_first('X');   /* i2s_del_channel           */
        check(mute_at >= 0 && amp_at >= 0 && mute_at < amp_at,
              "stop: the DAC mute precedes driving the amp gate HIGH");
        check(amp_at >= 0 && del_at >= 0 && amp_at < del_at,
              "stop: the amp is shut down BEFORE the I2S channel is freed");
        check(dis_at >= 0 && del_at >= 0 && dis_at < del_at,
              "stop: the clocks stop before the channel handle is freed");
    }
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN, "stop: channel down afterwards");
}

/* An idle stop -- nothing was ever started -- must not touch the codec or the
   amplifier gate: it reports success for "there is nothing to stop" (the same
   contract hal_audio_i2s_stop() has), and the seam sees no call at all. */
static void test_es8311_idle_stop_touches_nothing(void)
{
    reset_doubles();
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN,
          "idle stop: the shared channel is down to begin with");
    check(rig_output_stop() == HAL_OK,
          "idle stop: nothing to stop is HAL_OK, not an error");
    check_eq(g_i2c_writes, 0, "idle stop: no register write (the codec is not touched)");
    check_eq(g_gpio_set, 0, "idle stop: the amp gate is not driven");
    check_eq(g_seq_n, 0, "idle stop: the whole seam saw nothing at all");
}

/* ---- the selector, on the one board it was built for ---------------------
 * hal_audio_get_ops() on V4 must resolve to the MAX98357A table. Two things are
 * pinned: every entry IS the public HAL_Audio_* symbol itself (the table has no
 * wrapper thunks, so a table call cannot drift from a direct call), and a call
 * through the table really drives the driver (a multiplier stored through the
 * table is the one a direct HAL call reads back). Leaves the channel DOWN. */
static void test_v4_selector_dispatches_to_the_driver(void)
{
    const hal_audio_ops_t *ops = hal_audio_get_ops();

    check(ops != NULL, "selector: hal_audio_get_ops() is never NULL");
    check(ops != NULL && strcmp(ops->name, "MAX98357A") == 0,
          "selector: V4 resolves to the MAX98357A backend");

    check(ops->output_start == HAL_Audio_OutputStart,
          "selector: output_start is HAL_Audio_OutputStart itself (no thunk)");
    check(ops->output_stop == HAL_Audio_OutputStop,
          "selector: output_stop is HAL_Audio_OutputStop itself");
    check(ops->play == HAL_Audio_Play,
          "selector: play is HAL_Audio_Play itself");
    check(ops->set_volume == HAL_Audio_SetVolume,
          "selector: set_volume is HAL_Audio_SetVolume itself");

    reset_doubles();
    check(ops->output_start() == HAL_OK,
          "selector: output_start() through the table starts the output");
    check_eq(g_chan_enabled, 1,
             "selector: the I2S channel came up through the table");

    check(ops->set_volume(50) == HAL_OK,
          "selector: set_volume(50) through the table succeeds");
    check_eq(stored_gain(HAL_Audio_ApplyVolume), CEIL_12DB / 2,
             "selector: the multiplier set through the table is the driver's");

    /* There is no apply_volume slot to call any more: the volume reaches the
       samples through the table's play(), which IS HAL_Audio_Play. */
    int16_t via_table = 12345;
    int16_t direct    = 12345;
    check(ops->play(&via_table, 1) == HAL_OK,
          "selector: play through the table succeeds with the half ceiling armed");
    HAL_Audio_ApplyVolume(&direct, 1);
    check(via_table == direct,
          "selector: the table's play() scales a sample as ApplyVolume does");
    check_eq((int)g_seam_samples, 1,
             "selector: the table's play() wrote the scaled sample to the seam");

    check(ops->output_stop() == HAL_OK,
          "selector: output_stop() through the table tears the output down");
    check_eq(g_chan_deleted, 1, "selector: the channel was released");
}

/* The helper takes MCLK from the caller -- so drive the helper DIRECTLY with
   mclk_pin = 4 (the ES8311's clock pin on the rig) and read the seam. This is
   the check that catches a re-hardcode: the V4 checks above would still pass
   with `I2S_GPIO_UNUSED` baked back into hal_audio_i2s.c, because that is what
   the MAX98357A driver passes; only a caller asking for a real MCLK can tell
   the difference. Run last: it creates the one shared channel itself and stops
   it again, so the helper is DOWN for whatever runs next. */
static void test_helper_takes_the_callers_mclk(void)
{
    reset_doubles();
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN,
          "helper: the shared channel is down before the direct start");

    hal_audio_i2s_cfg_t cfg = {
        .mclk_pin       = 4,
        .bclk_pin       = 5,
        .ws_pin         = 6,
        .dout_pin       = 7,
        .sample_rate_hz = 48000,
        .mclk_multiple  = I2S_MCLK_MULTIPLE_512,
    };
    check(hal_audio_i2s_start(&cfg) == HAL_OK,
          "helper: hal_audio_i2s_start() with mclk_pin = 4 returns HAL_OK");
    check_eq(g_got_mclk, 4, "helper: the seam saw mclk = 4, not I2S_GPIO_UNUSED");
    check_eq(g_got_mclk_multiple, 512,
             "helper: the seam saw the caller's mclk_multiple (512), not the default 256");
    check_eq(g_got_bclk, 5, "helper: the seam saw the caller's bclk (5)");
    check_eq(g_got_ws,   6, "helper: the seam saw the caller's ws (6)");
    check_eq(g_got_dout, 7, "helper: the seam saw the caller's dout (7)");
    check_eq((int)g_got_rate, 48000, "helper: the seam saw the caller's rate");
    check_eq(g_got_din, (int)I2S_GPIO_UNUSED,
             "helper: din stays I2S_GPIO_UNUSED (TX only, no capture path)");

    check(hal_audio_i2s_stop() == HAL_OK,
          "helper: hal_audio_i2s_stop() releases the channel");
    check_eq(g_chan_deleted, 1, "helper: the channel was deleted (shared state down)");
    check(hal_audio_i2s_state() == HAL_AUDIO_I2S_DOWN,
          "helper: the shared channel is down again afterwards");
}

int main(void)
{
    printf("=== audio HAL (MAX98357A volume, 15 dB, ES8311 backend, selector, "
           "output order, I2S helper) ===\n");

    /* V4 (MAX98357A): software volume below a board-derived ceiling */
    test_ceiling_matches_design();
    test_init_arms_the_ceiling();
    test_percent_mapping();
    test_clamp_above_100();
    test_reinit_rearms_ceiling();
    test_full_scale_stays_under_ceiling();
    test_negative_symmetry();
    test_random_against_oracle();
    test_in_place_and_bounds();
    test_null_and_empty();
    test_play_applies_the_stored_volume();
    test_play_refuses_when_the_volume_step_fails();
    test_play_refuses_a_valid_buffer_without_a_volume_path();
    test_output_start_amp_before_clocks();
    test_output_stop_amp_before_channel();
    test_gain15_ceiling();
    test_v4_selector_dispatches_to_the_driver();  /* leaves the channel down */

    /* rig (ES8311 codec + FM8002E): hardware volume, register init, probe */
    test_es8311_probe_runs_first_and_refuses_on_mismatch();  /* leaves it down */
    test_es8311_init_writes_the_derived_registers();         /* leaves it down */
    test_es8311_volume_mapping();                            /* leaves it down */
    test_es8311_play_leaves_the_samples_untouched();         /* leaves it down */
    test_es8311_output_stop_order();                         /* leaves it down */
    test_es8311_idle_stop_touches_nothing();                 /* leaves it down */

    test_helper_takes_the_callers_mclk();   /* leaves the shared channel down */

    printf("\n%s (%d checks, %d failure(s))\n",
           g_fails == 0 ? "PASSED" : "FAILED", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}






