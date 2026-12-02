# Hardware notes

Facts here are copied from the tree (`components/chronolink_hal/include/pdl_pins.h`,
`sdkconfig.defaults`, `docs/STATUS.md`) or are datasheet facts about the parts.
If a line disagrees with the schematic, the schematic wins — fix this file.

The bench procedure that exercises everything below, in order and with pass
criteria, is [bringup.md](bringup.md). The "unverified on hardware" notes in this
file are the items that checklist closes.

---

## 1. Module variants (bench vs production)

| Board | Module | Flash | PSRAM |
|---|---|---|---|
| Bench | ESP32-S3-WROOM-1-**N16R8** | 16 MB | 8 MB present, **disabled** |
| Production BOM | ESP32-S3-WROOM-1-**N16R2** | 16 MB | 2 MB present, **disabled** |

PSRAM stays disabled in `sdkconfig.defaults`, so **one image runs on both**
modules and no code may assume PSRAM exists. `docs/boot.md` and `docs/STATUS.md`
record the variant question; this table is the answer for the audio/prayer
work: the bench part is an R8, production is an R2, and the firmware does not
care because nothing allocates from PSRAM.

Consequence for the adhan path: `svc_audio`'s buffers and the libhelix decoder
state are internal RAM only. Do not "optimise" them into PSRAM later without
re-testing on the N16R2 production part.

---

## 2. Audio chain (MAX98357A)

I2S pins (authoritative source: `pdl_pins.h`):

| Signal | Pin | Notes |
|---|---|---|
| `PDL_PIN_I2S_BCLK` | 47 | bit clock |
| `PDL_PIN_I2S_WS` | 48 | LRCLK / word select |
| `PDL_PIN_I2S_DOUT` | 21 | data into the amplifier |
| `PDL_PIN_AUDIO_SD_MODE` | **2** | GPIO2, firmware-controlled: high = running, low = shutdown (0.6 uA) |

GPIO1 is **not** SD_MODE on this board: it drives the WS2812B night lamp
through R26 (100 R) as `PDL_PIN_WS2812B_DIN`, and GPIO3/GPIO11 are the FT6336U
touch reset/interrupt (`PDL_PIN_TOUCH_RST` / `PDL_PIN_TOUCH_INT`). The final
PCB moved SD_MODE from the pre-final revision's GPIO1 to GPIO2. Full pin map:
`docs/hal.md` §4.

The channel is configured 16-bit, **mono**, 44.1 kHz, Philips standard
(`I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(..., I2S_SLOT_MODE_MONO)`), which sets
`slot_mask = I2S_STD_SLOT_LEFT`: mono PCM occupies the **LEFT slot only**.
Requirement was "left or both", so this is compliant.

**SD_MODE strap.** **R21 is DNP and R15 (10 kR) pulls SD_MODE low**, so the
amplifier is in hardware shutdown (0.6 uA, high-Z outputs) whenever firmware is
not driving the pin. Firmware drives it: `pdl_board_init()` sets GPIO2 as an
output and drives it **low** (silent boot), and `HAL_Audio_AmpSetEnabled()`
drives it high per playback. SD_MODE high selects the amplifier's (L+R)/2 mode;
with a left-slot-only stream that costs about 6 dB, which is why `svc_audio`
applies a 0.70 (-3.1 dB) software ceiling instead of digital full scale
(`docs/audio-adhan-design.md` §3.1).

### 2.1 Firmware SD_MODE control (implemented)

1. `components/chronolink_hal/include/pdl_pins.h` defines
   `PDL_PIN_AUDIO_SD_MODE 2`. **This is the only pin source**;
   `docs/hal.md` §4, `pdl_board_esp32.c`'s pin dump and this section follow it.
2. `pdl_board_init()` (`pdl_board_esp32.c`) configures GPIO2 as an output and
   drives it low before anything else touches audio. It also validates the pin
   as output-capable and includes it in the `PINDBG` dump. A `gpio_config()`
   failure here is logged and **not** fatal: the clock still has to keep time,
   and the failure reappears as class 3a' at the first adhan.
3. `HAL_Audio_AmpSetEnabled(bool)` (`hal_audio_max98357a.c`) is the only writer
   of the pin after board init, exposed to services as the HIL
   `audio_amp_set_enabled()`. It keeps `s_amp_enabled` so nothing can disable an
   amplifier it did not enable.
4. Wait **>= 10 ms** after releasing shutdown before starting BCLK/LRCLK: the
   MAX98357A tON is 7-7.5 ms and the first milliseconds are lost otherwise. This
   is `HAL_AUDIO_AMP_TON_GUARD_MS` inside the enable call, i.e. before any
   channel exists. The call is idempotent, so `HAL_Audio_Init()`'s internal
   enable adds no second wait.
5. Shutdown order at the end of a playback: silence flush -> drive SD_MODE low ->
   delete the I2S channel (`svc_audio`, design §4.5).

### 2.2 Clock-stop hazard

"Never remove LRCLK while BCLK is still running." `HAL_Audio_Deinit()` disables
and deletes the I2S channel, which stops both clocks together, and `svc_audio`
writes >= 2048 digital-zero samples through `audio_play_pcm()` and then drives
SD_MODE low before the channel is touched, so SDIN is already zero when the
clocks stop. Stopping BCLK puts the amplifier into automatic standby with
high-Z outputs (340-400 uA); driving SD_MODE low then takes it to shutdown
(0.6 uA), which is the state the device idles in. Idle hiss is impossible by
construction either way — it is the amplifier that is off, not merely the data
that is zero.

> **Unverified:** the architect's amendment cites 100 K pull-downs **R24/R25**
> on I2S_BCLK / I2S_LRCK. Those designators appear nowhere in this repository.
> Confirm against the schematic before relying on them.

---

## 3. Memory map and partitions

See `partitions.md` / `partitions.csv` (root). Audio on the device is a single
`/storage/adhan.mp3` on the FATFS `storage` partition; there is no SPIFFS and no
LittleFS anywhere in this project.

---

## 4. Night lamp (WS2812B)

DIN is `PDL_PIN_WS2812B_DIN` (GPIO1) through **R26, 100 R**, in series at the
ESP32 end of the data line -- the resistor damps the reflection at the first
LED so the pulse train stays clean.

### 4.1 Firmware path (implemented)

1. `HAL_WS2812B_Init()` (`components/chronolink_hal/src/hal_ws2812b.c`)
   allocates one RMT TX channel on GPIO1 with the ESP-IDF v5+/v6 RMT API
   (`rmt_new_tx_channel`), a `rmt_bytes_encoder` for the GRB bit stream and a
   `rmt_copy_encoder` carrying the latch pulse. It is **not** called from
   `HAL_Init()`: the channel exists only while the lamp is in use, the same
   resource discipline `svc_audio` applies to I2S.
2. Bit timing comes from the WS2812B datasheet and is generated from tick
   counts, not from `rmt_item32_t` constants. Resolution is 20 MHz (50 ns per
   tick, divider 4 from APB), so every datasheet value is exact:
   `'0'` = 400 ns high / 850 ns low, `'1'` = 800 ns high / 450 ns low, MSB
   first. At 10 MHz the 850 ns low would round to 800 or 900 ns.
3. `HAL_WS2812B_SetPixels(grb, len)` queues the frame and a 300 us low latch
   symbol, then blocks in `rmt_tx_wait_all_done()` until both are out. The two
   transactions share the channel mutex, so two tasks cannot interleave two
   frames into one bit stream (a WS2812B shifts one continuous stream; the
   second frame would land on the wrong LEDs).
4. The HIL (`components/hil/include/led_api.h`, `hil_nightlamp_*`) converts
   `0xRRGGBB` to **G,R,B** and broadcasts one colour to all
   `HIL_NIGHTLAMP_LED_COUNT` LEDs (default 8; override with
   `-DHIL_NIGHTLAMP_LED_COUNT=n`). The frame buffer is static, because
   `rmt_transmit()` rejects payloads outside internal RAM.
5. The strip stays dark until the first valid frame: `pdl_board_init()` drives
   only GPIO2 (SD_MODE) and leaves GPIO1 as an undriven input, and a WS2812B
   latches a level only after a reset pulse. The 300 us latch after every frame
   is what commits the colour.

**Unverified on hardware:** WS2812B `VIH` is specified around 0.7·VDD (3.5 V at
a 5 V supply), above the ESP32-S3's 3.3 V logic high. The parts used on this
build switch well below that threshold and the 100 R series resistor keeps the
edge clean, but the first strip test must confirm it. Noise or wrong colours at
the far end of the strip is a level-shift question, not a firmware one.

**Automation (planned, no code):** the lamp's modes, the Maghrib -> sunrise
window, the lux hysteresis and the colour phases are designed in
[night-lamp-design.md](night-lamp-design.md). Nothing in this section changes
because of it: the HAL and the HIL above are the finished hardware path, and the
new service only decides *when* to call `hil_nightlamp_set_color()`.

---

## 5. Capacitive touch (FT6336U)

| Signal | Pin | Notes |
|---|---|---|
| `PDL_PIN_TOUCH_RST` | 3 | active-low reset, push-pull output. GPIO3 is the JTAG-source strapping pin: sampled only at reset, so driving it as an output after boot is safe, but nothing may hold it low through a reset |
| `PDL_PIN_TOUCH_INT` | 11 | active-low interrupt, open drain on the controller. Plain GPIO, no strapping role |
| SDA / SCL | 18 / 17 | shared I2C0 with the RTC and the environmental sensors, 400 kHz |
| Address | - | 0x38 (7-bit, fixed by the part) |

### 5.1 Firmware path (implemented)

1. `HAL_TOUCH_Init()` (`components/chronolink_hal/src/hal_touch_ft6336u.c`)
   loads the RST output latch **high before** switching the pad to an output --
   the ESP32-S3 output latch resets to 0, so enabling the driver first would
   pulse reset for an indeterminate time -- then configures INT as a floating
   input (its state during reset is unspecified, and a pull-up would only fight
   an undefined output).
2. Reset pulse: RST **low for 10 ms**, driven high, then **300 ms** settle
   before the first I2C access (datasheet: >= 1 ms low, >= 300 ms before
   access).
3. INT then becomes an input with the internal pull-up, and `HAL_I2C_Init()` is
   called with its result propagated -- a bus that never came up is reported as
   such instead of as "no controller".
4. Presence is an I2C **ACK** on 0xA8 (vendor ID) and 0xA3 (chip ID), up to
   three attempts 50 ms apart. The values are logged only: FT6x36 revisions
   report different IDs and a value check would reject a working panel.
5. `HAL_TOUCH_Read()` does one 5-byte burst starting at 0x02 (`TD_STATUS` plus
   touch point 1), takes the event code from `TOUCH1_XH`[7:6] and clamps
   X/Y to 479/319. The HIL (`components/hil/include/touch_api.h`,
   `hil_touch_*`) flattens the event to 0..3 and keeps a cached finger-down flag.
6. **No GPIO interrupt is installed.** The I2C bus mutex cannot be taken from
   an ISR, so the consumer polls `HAL_TOUCH_IsInterruptAsserted()` as a level and
   reads the controller from task context, where blocking on the shared bus is
   allowed.
7. `svc_touch` (layer 5) is that consumer: it polls `hil_touch_read()` at 50 Hz
   (20 ms) on one task and publishes `EVENT_TOUCH_INPUT` (id 7) with a
   `touch_event_payload_t { x, y, event }` per edge. Because a release arrives
   as `NONE` rather than `UP` (item 5 above), the service keeps the previous
   sample and synthesises the UP itself; the full edge table is in
   `docs/STATUS.md` (`svc_touch`). **The coordinates it publishes are
   display-space**: before publishing, each sample is rotated by
   `svc_config.touch_rotation` (0..3 quarter turns clockwise), then mirrored by
   `touch_mirror_x` / `touch_mirror_y` in the rotated frame, then clamped. The
   output frame is derived from `HIL_TOUCH_MAX_X/Y`, not from the display
   driver: 480x320 at rotation 0/180, 320x480 at 90/270. Defaults (rotation 0,
   no mirror) are the identity mapping, so the published point is the one the
   panel reported until an installer tunes it. The three settings are read
   through `svc_config` (so they persist in NVS and are on `GET`/`POST
   /api/config`) and re-read once a second by the poll task — a web write takes
   effect within ~1 s, no reboot. A `DOWN` also logs its raw -> published pair at
   **debug** level, which is the quickest way to pick the right rotation on
   glass. The first consumer is `ui_producer` (Slice 1 + Slice 2c,
   `night-lamp-design.md` §3.1): since 2026-12-02 it hit-tests positioned
   buttons against exactly this frame — the clock face's corner SET zone and the
   six rows of the CONTROL page — and the portal's Touch Panel card (Slice 2b)
   sets the mapping. INT
   (GPIO11) is unused: the HIL does not expose the level read, so the service is
   polled, not interrupt-driven.

**Unverified on hardware:** (a) the coordinate frame the module reports -- the
clamp assumes 480x320 landscape, a module that reports 320x480 portrait needs
`HAL_TOUCH_MAX_X/Y` swapped (and `touch_rotation` 0 or 2 to keep the published
frame 320x480); (b) which `touch_rotation` / mirror combination actually lands
the published point under the finger on the fitted module -- that is a
one-session on-glass measurement with the debug log above, not an inference;
(c) whether the module fits its own pull-up on INT, since the driver only enables
the ESP32 internal one (~45 kR), which is fine for a short trace and weak for a
long one; (d) whether a real `UP` event ever arrives in practice (`svc_touch`
handles both cases); (e) the `MOVE` rate under load.

---

## 6. LCD backlight (PWM)

| Signal | Pin | Notes |
|---|---|---|
| `PDL_PIN_DISPLAY_BL` | 8 | gates the ST7796S module's LED string. Active high: higher duty = brighter, duty 0 = dark. PWM-only since 2026-12-01 -- `pdl_board_init()` does not touch the pad, `svc_backlight` owns it through LEDC. No strapping role |
| PWM | - | LEDC **timer 0 / channel 0**, `LEDC_LOW_SPEED_MODE`, **5 kHz**, **10-bit** (duty 0..1023), `LEDC_AUTO_CLK` |

The ST7796S has no brightness register -- a panel cannot dim its own backlight
-- so brightness is the duty cycle on BL. 5 kHz keeps the switching out of the
audible range and leaves resolution headroom (13 bits would fit at 5 kHz from
the 80 MHz APB clock); 10 bits gives 1024 steps, which is already finer than
the panel's own contrast curve.

**Where these numbers live (2026-12-02):** the portal's **Screen Brightness**
card deliberately states none of this — it describes what the setting does for
the person reading the time, in plain language. The rate, the bit depth and the
pin stay here (§6 for the panel, §4 for the strip on `PDL_PIN_WS2812B_DIN`,
§5 for the touch mapping). Do not move them back into
`components/svc_http/www/index.html`; §6.1, §4.1 and §5.1 are the firmware path
those numbers describe.

### 6.1 Firmware path (implemented)

1. `pdl_board_init()` no longer touches GPIO8. It used to configure it as a plain
   push-pull output and drive it **high** so the boot screen was lit with no
   backlight driver involved; that block was removed when `svc_backlight`
   landed (2026-12-01), because a plain GPIO write and LEDC would then be two
   owners of one pad. The pin stays undriven from reset until the LEDC path
   below applies a level.
2. `HAL_Backlight_Init()` (`components/chronolink_hal/src/hal_backlight.c`)
   configures LEDC timer 0 (5 kHz, `LEDC_TIMER_10_BIT`, `LEDC_AUTO_CLK`) and
   channel 0 (timer 0, GPIO8, duty 0, hpoint 0, no output inversion, interrupt
   left at `LEDC_INTR_DISABLE`). The channel configuration is what routes the
   pad onto the LEDC signal, so the pin starts at duty 0: **the panel is dark**
   until a level is set.
3. `HAL_Backlight_SetBrightness(percent)` clamps to 0..100, maps to duty
   0..1023 rounded to nearest, and calls `ledc_set_duty()` followed by
   `ledc_update_duty()`. `HAL_Backlight_Off()` is the 0 % wrapper.
4. The HIL (`components/hil/include/backlight_api.h`, `hil_backlight_init` /
   `_set` / `_off`) only turns `hal_status_t` into `bool`. It caches no level,
   persists nothing and applies no policy.
5. **`svc_backlight` (layer 5) is the only caller.** `svc_backlight_start()`
   runs from `app_main()` after `svc_config_start()` and before
   `ui_producer_start()`: it calls `hil_backlight_init()`, reads the persisted
   `backlight_percent` (default 100) and applies it **before returning**, so the
   duty-0 window in step 2 lasts milliseconds instead of the whole uptime.
   `svc_backlight_set_percent(0..100)` writes the PWM first and persists second,
   and is called from `POST /api/config`. A value above 100 is rejected, never
   clamped. `svc_backlight_set_auto()` switches the lux-driven AUTO mode
   (VEML7700 through `sensor_api.h`, 5 s sample, <= 5 %/s ramp, 3 % deadband,
   10..100 % floor/ceiling); what is still missing is policy, not plumbing:
   fades and the LCD night schedule.
5. **`LEDC_LOW_SPEED_MODE` is the only mode on this chip.**
   `SOC_LEDC_SUPPORT_HS_MODE` is not defined for the ESP32-S3, so
   `LEDC_HIGH_SPEED_MODE` is not a member of `ledc_mode_t` and naming it would
   not compile. Every LEDC call passes the low-speed mode explicitly.

**Unverified on hardware:** (a) whether 5 kHz produces an audible whine from
this panel's boost converter -- 20 kHz at 10 bits also fits the APB clock if it
does; (b) the dimming curve below ~10 %, which is non-linear on most panels and
may need a lookup table rather than a straight duty ratio; (c) that the module
carries no backlight driver of its own with an enable threshold, which would
clip the bottom of the duty range.

