# HAL and PDL Reference

Covers `components/chronolink_hal` (the HAL, which also contains the
PDL headers) and `components/chronolink_driver_sdk`.

Everything here describes the code as it is. Planned work is in
[STATUS.md](STATUS.md), not here. If a statement disagrees with the
code, the code wins - fix the document.

---

## 1. Responsibilities

**PDL (Platform/Board Definition)** - pin numbers, board identity,
capability flags, pin validation, initial pin direction and level.

Files: `pdl_pins.h` (the board **dispatcher**), the board headers it selects
(`pdl_pins_v4.h`, `pdl_pins_es3c40p.h`, ...), `pdl_partitions.h`,
`pdl_board.h` (the `pdl_board_id_t` enum and `pdl_board_info_t`), `pdl_compat.h`,
`board_pins.h`, `pdl_board_esp32.c`. Board
selection is a PlatformIO `-D BOARD_*` build flag; see [boards.md](boards.md).
The capability flags (`PDL_HAS_*`) live in the board headers since 2026-12-14
(the separate `pdl_capabilities.h` was deleted); `PDL_BOARD_NAME` and
`PDL_BOARD_ID` live there too.

**HAL (Hardware Abstraction Layer)** - drivers that touch hardware.
Never calls services, kernel, or application code.

The HAL does **not** currently do memory / PSRAM setup, hardware-profile
loading, a general device registry (other than sensors), or health
checks. Earlier docs listed `HAL_MemoryInit`, `HAL_BusInit`,
`HAL_LoadConfig`, `HAL_RegisterDevice`, `HAL_HealthCheck`, `HAL_Ready`.
**None of these exist.**

---

## 2. Status codes

```c
typedef enum {
    HAL_OK        =  0,
    HAL_ERR_INIT  = -1,   /* init failed, not initialised, or resource/slot problem */
    HAL_ERR_BUS   = -2,   /* bus busy / lock timeout / transfer timeout */
    HAL_ERR_DEV   = -3    /* device failure, invalid argument, or "not supported" */
} hal_status_t;

---

## 3. Init order

`HAL_Init()` (in `hal_init.c`), in order:

1. `pdl_board_init` - **fatal on failure**
2. `HAL_GPIO_Init()`
3. `HAL_I2C_Init()` - **fails cleanly if a `pdl_pins.h` pin is invalid**
   (`-1`, or outside `0..GPIO_NUM_MAX-1`). No fallback pins are
   substituted; the error is logged, the bus stays down, and the boot
   continues with the RTC and I2C sensors skipped
4. `HAL_SPI_Init()` - **fatal on failure**
5. `HAL_RTC_Init()` - soft-fail if no DS3231SN answers (the driver and its log
   strings keep the older DS3231M name); skipped when I2C is down
6. `HAL_Display_Init()` - **fatal on configured backend failure**
7. Sensor registration (per the `PDL_HAS_SENSOR_*` flags in the board header
   reached through `pdl_pins.h`) + `HAL_Sensors_Init()`
8. Audio is **not** initialised here. `svc_audio` (HIL `audio_output_start` ->
   `HAL_Audio_OutputStart`) brings the amplifier out of shutdown and then I2S
   up on its own task at the first adhan, and `audio_output_stop` takes both
   down afterwards, so no idle I2S channel exists between playbacks. The
   amplifier is the same story: `pdl_board_init()` leaves SD_MODE (GPIO2)
   driven low — shutdown, 0.6 uA — and the start enables it per playback. See
   [boot.md](boot.md) "HAL_Init() order" and
   [audio-adhan-design.md](audio-adhan-design.md) §4.1, §5-I2.
9. The WS2812B night lamp is **not** initialised here either.
   `hil_nightlamp_init()` (HIL) -> `HAL_WS2812B_Init()` claims the single RMT
   TX channel on GPIO1 only when a caller asks for a colour, so no enabled
   RMT channel sits idle between updates. The strip is dark until the first
   frame: `pdl_board_init()` leaves GPIO1 undriven and a WS2812B latches a
   level only after a reset pulse.
10. The FT6336U touch controller is **not** initialised here. `HAL_TOUCH_Init()`
    costs ~310 ms (10 ms reset low + 300 ms settle) plus the presence probe, and
    that cost belongs to the touch consumer's start-up, not to every boot. Until
    it runs, GPIO3 is left to the board's pull-up and GPIO5 is an unconfigured
    input, so the controller simply reports nothing.
11. The LCD backlight is **not** configured here either.
    `hil_backlight_init()` -> `HAL_Backlight_Init()` sets up LEDC timer 0 /
    channel 0 and routes GPIO8 onto it. The pad is **undriven out of reset** —
    `pdl_board_init()` no longer touches GPIO8 (that plain-output-high block was
    removed when `svc_backlight` landed) — so the panel is dark until the first
    level is written. `svc_backlight_start()` is the single owner of that
    sequence: it calls init, applies the persisted `backlight_percent` before
    returning, which is what closes the dark window inside boot rather than
    leaving it open for the uptime, and then creates its AUTO task (idle until
    `auto_brightness` is on). Costs no delay.

**Board-agnostic HAL.** The init order above never names a GPIO: every HAL driver
reads the `PDL_PIN_*` macros from the board header selected by `pdl_pins.h` --
directly in `hal_i2c_esp32.c`, `hal_spi_esp32.c`, `hal_backlight.c`,
`hal_ws2812b.c`, `hal_touch_ft6336u.c` and `hal_init.c`, and through
`board_pins.h` in `hal_display_st7796s.c` and `hal_audio_max98357a.c`. The board
header provides the values; a `-1` sentinel makes a driver return `HAL_ERR_DEV`
for a pin it needs, or skip it where the hardware allows (the display skips the
GPIO reset pulse and issues `SWRESET` when `PDL_PIN_DISPLAY_RST < 0`). Pin
validation is in section 4 and [boards.md](boards.md) "Pin Validation".

Full per-step rationale is in [boot.md](boot.md).

---

## 4. Pin map (V4, from `pdl_pins_v4.h` via `pdl_pins.h`)

The table is the V4 PCB map. The ES3C40P rig differs on many lines; its map is
`pdl_pins_es3c40p.h` and the side-by-side comparison is in
[bringup.md](bringup.md) §1. Both headers are reached through the `pdl_pins.h`
dispatcher; the board header supplies the values and the HAL drivers stay
board-agnostic.

| Function | Signal | GPIO |
|---|---|---|
| SPI2 (shared: TFT + SD) | SCLK | 12 |
| | MOSI | 11 |
| | MISO | 13 |
| TFT ST7796S | CS | 10 |
| | DC | 4 |
| | RST | 16 |
| | Backlight | 8 (PWM: LEDC ch0, 5 kHz, 10-bit) |
| SD card | CS | 9 (no driver yet) |
| I2C0 (RTC + sensors) | SCL | 17 |
| | SDA | 18 |
| Audio MAX98357A (I2S) | BCLK | 47 |
| | WS / LRCLK | 48 |
| | DOUT | 21 |
| | SD_MODE | 2 (GPIO2, firmware-controlled: high = running, low = shutdown) |
| Night lamp WS2812B | DIN | 1 (via R26, 100 R) |
| Touch FT6336U (I2C) | RST | 3 |
| | INT | 5 |
| BOOT / safe-mode button | | 0 (active low, dev only) |
| Status LED | | none (-1) |
| RTC INT (DS3231SN) | | 6 (input, internal pull-up, falling edge; no consumer yet) |

SPI2 sits on the ESP32-S3 **direct IOMUX** pads for that bus, which are fixed in
silicon rather than chosen: CS0 10, MOSI 11, SCLK 12, MISO 13
(`components/esp_hal_gpspi/esp32s3/include/soc/spi_pins.h` in the installed
framework). Only that exact assignment lets `spi_bus_initialize()` bypass the
GPIO matrix; any other combination still works, but through the matrix, capped
at ~40 MHz write-only / ~26 MHz full-duplex instead of 80 MHz. The panel runs at
20 MHz (`CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ`), so a transposed
SCLK/MISO would look perfect on the bench and silently remove the headroom.
The three signals the move displaced took the pads it released: `DC` 10 -> 4,
touch `INT` 11 -> 5, and the RTC `INT` line, previously unwired, is on 6.

CS and DC used to have a second source (`BOARD_LCD_CS` / `BOARD_LCD_DC` in
`main/Kconfig.projbuild`). That file was deleted on 2026-12-14; `board_pins.h`
resolves `BOARD_LCD_*` from `pdl_pins_v4.h` now and keeps its two
`PDL_STATIC_ASSERT`s so a stale persisted `sdkconfig` cannot win. See
[CONFIGURATION_RULES.md](CONFIGURATION_RULES.md) §3 and
[boards.md](boards.md).

### Audio I2S plumbing (generic, `hal_audio_i2s.h`)

Since 2026-12-23 the I2S TX channel itself is a separate, board-agnostic unit:
`components/chronolink_hal/include/hal_audio_i2s.h` +
`src/hal_audio_i2s.c`. It includes **no board header**, has no `#if BOARD_*`,
holds no chip logic (the only chip name in the file is the datasheet citation
for the two clock-order rules it enforces), and is internal to the component (no
service includes it; the public contract stays `hal_audio.h`).
`hal_audio_max98357a.c` calls it and keeps everything that is the part's.

| Item | Value |
|---|---|
| API | `hal_audio_i2s_start(cfg)` (idempotent), `hal_audio_i2s_write(pcm, samples)`, `hal_audio_i2s_request_stop()`, `hal_audio_i2s_stop()`, `hal_audio_i2s_state()` |
| Caller supplies | `hal_audio_i2s_cfg_t`: `mclk_pin`, `bclk_pin`, `ws_pin`, `dout_pin`, `sample_rate_hz` — the pins come from the board header in the *chip* driver; the rate is the part's legal-rate fact (MAX98357A: 8, 16, 32, 44.1, 48, 88.2, 96 kHz) |
| MCLK | `mclk_pin` is the caller's: "no MCLK" is a **chip** fact, not a generic one. MAX98357A passes `I2S_GPIO_UNUSED` (derives its clock from BCLK), the ES8311 passes a real pin (GPIO4 on the rig) and `mclk_multiple = I2S_MCLK_MULTIPLE_256` ("MCLK = 256 x fs" is the ratio its clock-manager values are derived for; 0 in that field leaves the helper's default). The helper never hardcodes `I2S_GPIO_UNUSED` |
| Fixed here | one standard-mode TX channel: `I2S_NUM_0`, `I2S_ROLE_MASTER`, `auto_clear` on, Philips slot, 16-bit, mono |
| Chunking | `HAL_AUDIO_CHUNK_SAMPLES` 1024 (worst-case stop latency ~23 ms at 44.1 kHz); `HAL_AUDIO_WRITE_TIMEOUT_MS` 1000 per chunk, `ESP_ERR_TIMEOUT` -> `HAL_ERR_BUS` |
| Stop flag | `hal_audio_i2s_request_stop()` sets it; `_write()` clears it at entry and checks it between chunks, returning `HAL_OK` (a requested stop is not a failure). **No trigger since 2026-12-23**: its only caller is `HAL_Audio_Stop()`, which nothing calls, and the `stop` vtable slot was removed -- kept, not deleted, see DEFERRED_WORK A7 |
| State | `HAL_AUDIO_I2S_DOWN` / `_UP` / `_HANDLE_STUCK`; the last is a handle `i2s_del_channel()` refused to free, so `start()` refuses `HAL_ERR_INIT` instead of overwriting and leaking it |
| Host tests | `hal_audio_host_tests/` compiles it **once** (no board flag) next to the three driver compilations (12 dB, 15 dB, NONE) and the one selector object; the I2S/GPIO doubles are the same ones. Pinned explicitly: the V4 driver hands it `mclk_pin = I2S_GPIO_UNUSED`, `din` stays unused, and a direct `hal_audio_i2s_start()` with `mclk_pin = 4` reaches the seam as 4 (so a re-hardcoded MCLK fails a named check). Since the object is shared, its statics are shared too — see the invariant in `hal_audio_host_tests/README.md` |

Where the datasheet constraints are enforced — the reason the split is drawn
where it is:

| Constraint | Source (MAX98357A datasheet) | Enforced in |
|---|---|---|
| Do not remove LRCLK while BCLK is present | LRCLK Polarity, I2S/LJ Mode | helper: `i2s_channel_disable()` before `i2s_del_channel()` in `hal_audio_i2s_stop()` |
| LRCLK must start within 1/2 LRCLK period of BCLK | Startup | helper: one `i2s_channel_enable()` for both clocks in `hal_audio_i2s_start()` |
| tON 7-7.5 ms before the part accepts data | EC table | chip: `HAL_AUDIO_AMP_TON_GUARD_MS` 10 ms in `HAL_Audio_AmpSetEnabled(true)` |
| No hardware ramp-down; caller ramps SDIN to zero first | audio signal path | chip order (`HAL_Audio_OutputStop()`) plus `svc_audio`'s `silence_flush()` |

Placement proposal: each row stays cited **where it is enforced** — the two
clock-order rows in `hal_audio_i2s.c`, the two amplifier rows in
`hal_audio_max98357a.c` — not collected in `hal_audio.h`. A constraint quoted in
the header that owns the API but not the code drifts as soon as either file
changes; the host suite pins the order instead (`E` after `A`, `a` before `D`,
`D` before `X` in the doubles' call-order log), so moving either half fails a
named check. `hal_audio.h` keeps the contract and points here.

### Audio backend selection (`PDL_AUDIO_BACKEND_*`, `hal_audio_selector.c`)

Since 2026-12-23 (branch `feat/audio-ops-vtable`) a board picks exactly one
audio backend in its pin header and the HAL dispatches through a const verb
table. The rule, the selector and the two backends:

| Item | Value |
|---|---|
| Board fact | `PDL_AUDIO_BACKEND_MAX98357A` (`pdl_pins_v4.h`) / `PDL_AUDIO_BACKEND_ES8311` (`pdl_pins_es3c40p.h`). Exactly one per board: `hal_audio_selector.c` `#error`s on zero or two, so the unselected macro must **not** be defined as `0` (`defined()` would count it). Never a Kconfig entry, never a build flag -- same class of fact as the pins |
| Table | `hal_audio_ops_t` in `hal_audio.h`: `name`, `output_start`, `output_stop`, `play`, `set_volume` -- a **coarse** contract: only the verbs every backend can answer **and something calls**. Two slots have already left it: `stop` on 2026-12-23 (no code reached it; `HAL_Audio_Stop()` has no caller, DEFERRED_WORK A7) and `apply_volume` on 2026-12-24 (it is the MAX98357A's software-scaling step, not a capability every backend has -- an ES8311 has a hardware volume register and needs no per-frame multiply, so forcing that slot would make it a lie). The scale now happens **inside** `play()`: `play(pcm, samples)` means "get these samples to the speaker at the configured volume", the software backends scale the caller's buffer in place before the write, a hardware-volume backend leaves the buffer untouched. `play()` does not fall back: if the volume step fails its status is returned and **nothing is written** -- a backend that cannot attenuate must not emit samples at an unknown level (full-scale PCM into the strapped 12 dB gain sits 4.7 dB above the -4.7 dBFS ceiling, ~7.4 W demanded against the 2.5 W rail) |
| Not in the table | `HAL_Audio_Init()`, `HAL_Audio_Deinit()`, `HAL_Audio_AmpSetEnabled()`: the driver's bring-up contract (a chip with no SD_MODE pin has no gate to set). They stay public HAL functions, compiled by the selected backend or stubbed by it. `HAL_Audio_Stop()` is not a verb either -- it stays public, and nothing calls it (the cooperative abort path has no trigger: DEFERRED_WORK A7). `HAL_Audio_ApplyVolume()` is public for the same class of reason: it is the arithmetic `HAL_Audio_Play()` is defined in terms of (and what the host suite measures), not a capability a backend must answer, so it has no slot |
| Getter | `const hal_audio_ops_t *hal_audio_get_ops(void)` returns the address of a const table: never NULL, never changes, valid before any Init. `audio_api.c` calls `hal_audio_get_ops()->verb()` directly -- no cached copy, no `s_ops` static, no NULL check |
| Tables | `hal_audio_max98357a_ops` in `hal_audio_max98357a.c` (each entry **is** the public `HAL_Audio_*` symbol, no wrapper thunks) and `hal_audio_es8311_ops` in `hal_audio_es8311.c` (`.name = "ES8311"`). Both are declared in `hal_audio_selector.c` and nowhere else -- selector-internal, not in `hal_audio.h`. The rig's honest-stub `hal_audio_none.c` (`PDL_AUDIO_BACKEND_NONE`) was deleted on 2026-12-24 with the ES8311 backend: no board selected it any more |
| File gate | the MAX98357A is V4-only hardware: the whole of `hal_audio_max98357a.c` is behind `#if defined(PDL_AUDIO_BACKEND_MAX98357A)`, with one harmless `typedef` in the `#else` so the TU is not empty. Its internal `PDL_PIN_AUDIO_SD_MODE >= 0` guards stay -- a board could select this chip with SD_MODE strapped to VDD -- and that `#else` branch now reads "MAX98357A selected but SD_MODE not under firmware control" |
| ES8311 backend | `hal_audio_es8311.c` (whole file behind `#if defined(PDL_AUDIO_BACKEND_ES8311)`), `.name = "ES8311"`: the chain is an ES8311 codec at I2C `0x18` into an FM8002E amplifier whose `/SHUTDOWN` gate is `PDL_PIN_AUDIO_AMP_EN` (ACTIVE LOW). **Since 2026-12-26 the codec is driven by the vendor stack, espressif/esp_codec_dev 1.x** (`components/chronolink_hal/idf_component.yml`; `es8311_codec_new` / `esp_codec_dev_open` / `_write` / `_set_out_vol` / `_set_out_mute` / `_close`) -- the hand-rolled register table, its read-back proof and its asserted trap bytes were removed with it, and the host suite asserts the WRAPPER (see `docs/hardware.md` 2.3). This driver owns: its own I2S channel (`i2s_new_channel` + `i2s_channel_init_std_mode`, 16-bit **MONO** slots, 44.1 kHz, `mclk_multiple` 256, `mclk_pin` 4 = `PDL_PIN_I2S_MCLK`, `din` unused, left for `esp_codec_dev_open()` to enable, `tx_handle` handed to the vendor data interface); the chip-id probe `0xFD`/`0xFE` (the vendor driver does NOT probe; mismatch = `HAL_ERR_DEV` and the vendor stack is never created); the `audio_codec_ctrl_if_t` adapter that keeps every vendor register access on `HAL_I2C_Write()` / `HAL_I2C_Read()` (there is no `i2c_master_bus_handle_t`: `hal_i2c_esp32.c` owns the LEGACY driver); the FM8002E gate with its `T_D` >= 100 ms wait (120 used), which is why `pa_pin = -1` -- the vendor must not drive GPIO1; the `HAL_AUDIO_CHUNK_SAMPLES` chunking and the `HAL_Audio_Stop()` flag in `play()`; and the order probe -> codec stack -> open -> init volume (80 %) -> amp LOW -> `T_D`. **Hardware volume**: `set_volume` -> `esp_codec_dev_set_out_vol(pct)` (unchanged, clamped at 100) + `esp_codec_dev_set_out_mute(pct == 0)`; 100 % is the vendor's hw_gain-compensated 0 dB (`pa_voltage` 5.0 V / `codec_dac_voltage` 3.3 V = +3.6 dB on `0x32`, the PROVISIONAL ceiling in `docs/hardware.md` 2.3); a `set_volume` while the output is closed is `HAL_ERR_DEV` (the vendor refuses a write on a closed device); `play()` hands the mono buffer to `esp_codec_dev_write()` **unscaled and unduplicated**; `HAL_Audio_ApplyVolume()` is the honest `HAL_ERR_DEV` "no software scaling step here". It never calls `HAL_I2C_Init()` (the HAL owns the bus, DEFERRED_WORK A8). Details: `docs/hardware.md` section 2.3 |
| Adding a backend | one term in the selector's count check, one extern, one `#elif` branch, plus the board-header macro and the driver. The ES8311 branch landed 2026-12-24 (`feat/audio-es8311-backend`); `hal_audio_i2s_cfg_t.mclk_multiple` is the field a codec that divides MCLK needs to state that ratio |
| Host tests | `hal_audio_host_tests/` compiles **one** selector object (`-DBOARD_V4`): `hal_audio_get_ops()` must be non-NULL, named `MAX98357A`, every entry must be the public `HAL_Audio_*` symbol (pointer identity) and a call through the table must agree with a direct HAL call. The rig's driver is compiled a second time with its public symbols renamed `rig_*` and driven directly (`rig_init()`, `rig_hal_audio_es8311_ops`) -- a second selector object would define `hal_audio_get_ops` twice. The rig's codec is the vendor esp_codec_dev stack, so the suite stands that whole API in (`hal_audio_host_tests/stubs/esp_codec_dev*.h` + doubles in `test_volume.cpp`) and asserts the WRAPPER: the codec configuration, the open stream, the volume percentage, the mono passthrough and its chunking, the start/stop order, the refusals, and the control adapter's routing to `HAL_I2C_Write()` / `HAL_I2C_Read()` (an I2C seam that now carries the probe and the adapter only). 295 checks |

### Audio SD_MODE (MAX98357A pin 4)

**GPIO2 drives SD_MODE (U7 pin 4) through R27 (56K 1%), and R15 (10 kR) pulls
the SD_MODE node directly to GND on the amplifier side of R27** (same node as
U7 pin 4); **R21 (0R to +3V3, bench-only hard-enable) is DNP**. The divider is
R27 : (R15 || internal R_PD ~100k), so GPIO2 high puts 0.46V typ
(0.428-0.495V worst case) on the pin -- the guaranteed (L/2 + R/2) summed-mono
window (0.355V < V(SD_MODE) < 0.65V) -- and the amplifier is in hardware
shutdown (0.6 uA, high-Z outputs) until firmware drives GPIO2 high. The pin is
under firmware control and `PDL_PIN_AUDIO_SD_MODE` is `2`. GPIO1 is the
WS2812B night-lamp data line on this board, not SD_MODE.

- `pdl_board_init()` (`pdl_board_esp32.c`) configures GPIO2 as an output and
  drives it **low** during board init: the amplifier is in shutdown from the
  first firmware instruction, so a boot cannot click. It also validates the pin
  as output-capable and prints it in the `PINDBG` dump.
- `HAL_Audio_AmpSetEnabled(bool)` is the only writer after board init. It
  keeps `s_amp_enabled`, waits `HAL_AUDIO_AMP_TON_GUARD_MS` (10 ms; MAX98357A
  tON is 7-7.5 ms, datasheet EC table) on the enable transition so the
  amplifier is fully out of shutdown before the first sample, and is
  idempotent.
  `HAL_Audio_Init()` enables the amplifier implicitly (I2S up with the amp in
  shutdown is silence); `HAL_Audio_Deinit()` releases it iff this driver
  enabled it, on both its exit paths.
- The HIL has no wrapper for it: the old `audio_amp_set_enabled()` had zero
  callers and was removed on 2026-12-23. Since 2026-12-22 the
  per-playback pair is `HAL_Audio_OutputStart()` / `HAL_Audio_OutputStop()`
  (HIL `audio_output_start()` / `audio_output_stop()`), which own the
  MAX98357A order: amplifier enable (blocking through the tON guard so the amp
  is fully out of shutdown before the first sample), then
  `HAL_Audio_Init()`; `amp_release()`, then `HAL_Audio_Deinit()`. `svc_audio`
  calls only that pair, so the order is not re-stated in a service, and a
  failed `Init` unwinds the amplifier inside the driver. Shutdown order:
  silence flush -> SD_MODE low -> channel delete (design §4.5). On a board
  whose SD_MODE is not under firmware control (`PDL_PIN_AUDIO_SD_MODE < 0`)
  fails the start `HAL_ERR_DEV` and touches no I2S at all: firmware cannot know
  whether the part is in shutdown, and a board with no amplifier this backend
  can drive selects another backend, so `svc_audio` skips the adhan.
  Since 2026-12-24 the ES3C40P rig selects `PDL_AUDIO_BACKEND_ES8311` instead
  (an ES8311 codec + FM8002E gated on `PDL_PIN_AUDIO_AMP_EN`, ACTIVE LOW), so
  no board selects a MAX98357A backend with `PDL_PIN_AUDIO_SD_MODE < 0` any
  more.
- A board with no control pin (`PDL_PIN_AUDIO_SD_MODE < 0`) gets
  `HAL_ERR_DEV` from the setter rather than a silent `HAL_OK`: the strap would
  decide the state, not the request.
### Audio software volume (Q15 ceiling)

The MAX98357A has no digital volume control: its gain is fixed by the SD_MODE
divider (12 dB strap on the shipped V4 PCB, JP1 1-2; 15 dB on JP1 2-3) and by
the part's own gain window. The only honest control is digital attenuation
**below** a ceiling derived from that strap, so the ceiling lives with the
driver, not with `svc_audio`.

| Item | Value |
|---|---|
| API | `hal_audio.h`: `HAL_Audio_SetVolume(uint8_t)` (state only), `HAL_Audio_ApplyVolume(int16_t *, size_t)` (in place, **not a vtable verb** since 2026-12-24 -- `HAL_Audio_Play()` calls it before the I2S write) |
| HIL | `audio_api.h`: `audio_set_volume()`, `audio_play_pcm(int16_t *, size_t)`; `svc_audio` is the only caller in a shipping build -- on `CONFIG_AUDIO_TEST_ENABLE` (rig) builds `main.c` is a second one, the boot chime's half-volume bracket (2026-12-28). `audio_apply_volume()` was deleted on 2026-12-24: with the scale folded into `play()` a service has no reason to reach for it, and leaving it exported would invite a second, silent attenuation. `audio_play_pcm()` returns `false` when the volume step fails, and the backend has written nothing |
| Ceiling | `AUDIO_VOLUME_MAX_Q15` in `hal_audio_max98357a.c`, from `PDL_AUDIO_GAIN_DB` (12 dB -> **19074** / -4.7 dBFS; 15 dB -> **13503** / -7.7 dBFS). A strap with no row is `#error` |
| Mapping | `q15 = (min(percent, 100) * AUDIO_VOLUME_MAX_Q15) / 100`; 0 % is exactly zero, 100 % is the ceiling, never digital full scale |
| Multiply | `((int32_t)sample * q15 + 16384) >> 15`; the `+16384` keeps `s` and `-s` within one count, and `q15 < 32768` means no clamp and no branch per sample |
| Storage | none: the caller's buffer is scaled in place, so the resident-RAM figures do not move |
| Re-arm | `HAL_Audio_Init()` restores the multiplier to the ceiling, so a playback never inherits the previous one's level |
| Guards | `#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0` -- the same guard as the SD_MODE state, so a MAX98357A board with SD_MODE tied to VDD has neither variables nor code for it (bare `#if` on an undefined macro would read `0 >= 0`, i.e. true). The ES3C40P rig does not compile this file at all (`PDL_AUDIO_BACKEND_NONE`). Known coupling (pre-existing, rev 6): the guard is the **pin**, the ceiling is `PDL_AUDIO_GAIN_DB` -- a board with SD_MODE strapped to VDD has a gain to attenuate below but no statics compiled; tracked as [DEFERRED_WORK.md](DEFERRED_WORK.md) C9 |

- The ceiling is `floor(x * 32768)`, not `round`: it is a hard limit, so the
  rounding error falls on the quiet side. Derivation (10.0 dBV rail limit at
  the speaker, MAX98357A 0 dBFS = 2.1 dBV, + 0.6 dB top of the EC-table gain
  window) is in `docs/audio-adhan-design.md` section 3.1.
- `HAL_Audio_SetVolume()` never fails on a board with an amplifier: it only
  stores a multiplier (no I2S call, no dependency on the channel state), so it
  is valid before or after `HAL_Audio_Init()`. Values above 100 are clamped, not
  rejected -- 100 already means "as loud as this board may safely go".
- A board with no amplifier strap under firmware control
  (`PDL_PIN_AUDIO_SD_MODE < 0` on a MAX98357A build), and every board that
  selects `PDL_AUDIO_BACKEND_NONE`, has no gain to derive a ceiling from: both
  entry points return `HAL_ERR_DEV` and the PCM buffer is left byte-identical
  -- never a half-applied scale and never a silent `HAL_OK`. Because
  `HAL_Audio_Play()` now returns that status **without writing**, such a board
  emits no audio at all: "no volume path" is a refusal, not a licence to play
  at full scale. On the ES3C40P rig `audio_output_start()` has already failed
  before a sample is decoded, so nothing observable changes there; no shipped
  board selects MAX98357A with `SD_MODE` under firmware control absent.
- Host-tested in `hal_audio_host_tests/` (295 checks): the real driver compiled
  three times (12 dB, 15 dB, and SD_MODE strapped to -1), the rig's
  `hal_audio_es8311.c` once against a stubbed espressif/esp_codec_dev, plus one
  selector object on V4 -- ceiling, Init re-arm, percent mapping, clamp above
  100, the multiply against a double oracle on edges and 3000 random samples,
  negative symmetry, guard samples, null/zero-length arguments, **that
  `HAL_Audio_Play()` scales the buffer in place before the write** (the seam
  double keeps a copy of the samples it was handed, so "scaled sample crossed
  the seam, not the input" is observable, and 0 % reaches the seam as silence),
  **that a failed volume step makes `HAL_Audio_Play()` return that error with
  zero bytes written** (and a control play on the same channel then succeeds),
  the output order (`OutputStart` enables the amp before
  `i2s_channel_enable()`, `OutputStop` disables it before
  `i2s_del_channel()`), the rig wrapper (chip-id probe first and its refusal
  before any vendor call, the codec configuration, the open stream, the volume
  percentage, the mono passthrough and its chunking, the bring-up / teardown
  order, the idle stop that touches nothing, the control adapter's routing to
  the I2C seam), the selector (non-NULL, named `MAX98357A`, entries
  pointer-identical to the public `HAL_Audio_*` symbols, table and direct call
  agreeing), and the helper boundary: V4 passes `MCLK = I2S_GPIO_UNUSED`,
  `din` is unused, and a direct `hal_audio_i2s_start()` with `mclk_pin = 4`
  reaches the seam as 4.

### Night lamp WS2812B (GPIO1)

`PDL_PIN_WS2812B_DIN` = GPIO1, in series with **R26 (100 R)** at the ESP32 end.
The strip needs a 800 kHz pulse train it can latch bit by bit, so it is driven
by the **RMT TX peripheral**, not by GPIO bit-banging and not by a timer ISR
that Wi-Fi can delay.

| Item | Value |
|---|---|
| API | `hal_ws2812b.h`: `HAL_WS2812B_Init`, `HAL_WS2812B_Deinit`, `HAL_WS2812B_SetPixels` |
| ESP-IDF API | v5+/v6 RMT: `rmt_new_tx_channel`, `rmt_transmit`, `rmt_bytes_encoder_config_t`, `rmt_tx_wait_all_done`. The legacy `rmt_write_items` API does not exist in IDF 6 |
| Clock | `RMT_CLK_SRC_DEFAULT` (APB, 80 MHz), `resolution_hz` = 20 MHz -> 50 ns per tick, divider exactly 4 |
| Bit timing | `'0'` = 400 ns high / 850 ns low (8 + 17 ticks), `'1'` = 800 ns high / 450 ns low (16 + 9 ticks), MSB first |
| Latch | copy encoder, one symbol: 300 us low (`duration0` = 6000 ticks), queued behind the frame |
| Channel | `mem_block_symbols` 48 (one full block), `trans_queue_depth` 4, no DMA, `init_level` 0, `eot_level` 0 |
| Locking | channel mutex, `HAL_WS2812B_LOCK_TIMEOUT_MS` = 500 ms; a frame and its latch are one critical section |

- `HAL_WS2812B_SetPixels(grb, len)` takes raw **GRB** bytes (3 per LED) and
  blocks until the frame and the latch pulse have been clocked out, so the
  caller may reuse the buffer. The buffer must live in internal RAM --
  `rmt_transmit()` rejects payloads outside it.
- `HAL_WS2812B_Init()` is idempotent and is **not** called by `HAL_Init()`: the
  channel exists only while the lamp is in use, the same discipline
  `svc_audio` applies to I2S.
- The HIL (`led_api.h`, `hil_nightlamp_*`) converts `0xRRGGBB` to GRB and
  broadcasts one colour to `HIL_NIGHTLAMP_LED_COUNT` LEDs (default **1**,
  matching the single fitted LED1 -- `hardware.md` §4).
- A board with no lamp pin (`PDL_PIN_WS2812B_DIN < 0`) gets `HAL_ERR_DEV` from
  Init rather than a silent `HAL_OK`.
- **Unverified on hardware:** WS2812B `VIH` is ~0.7·VDD (3.5 V at a 5 V
  supply), above the ESP32-S3's 3.3 V logic high. The parts used on this build
  switch well below that, and the 100 R series resistor plus a short run keeps
  the edge clean, but the first lamp test has to confirm it. Colour noise on a
  multi-LED strip at the far end is a level-shift question, not a firmware one
  (V4 fits a single LED and has no far end -- `hardware.md` §4).

### Capacitive touch FT6336U (GPIO3 / GPIO5, I2C 0x38)

The controller shares I2C0 with the RTC and the environmental sensors and needs
two GPIOs of its own.

| Item | Value |
|---|---|
| API | `hal_touch_ft6336u.h`: `HAL_TOUCH_Init`, `HAL_TOUCH_Deinit`, `HAL_TOUCH_Read`, `HAL_TOUCH_IsInterruptAsserted` |
| Bus | I2C0 at 400 kHz, 7-bit address 0x38, one 5-byte burst per sample |
| Reset | `PDL_PIN_TOUCH_RST` = GPIO3, output, active low: low **10 ms** -> high -> **300 ms** settle |
| Interrupt | `PDL_PIN_TOUCH_INT` = GPIO5, input, active low, open drain. Internal pull-up enabled after the reset pulse |
| Report | 0x02 `TD_STATUS` (count, low nibble), 0x03 `TOUCH1_XH` (event [7:6], X[11:8]), 0x04 X[7:0], 0x05 `TOUCH1_YH` (touch ID [7:4], Y[11:8]), 0x06 Y[7:0] |
| Presence | 0xA8 vendor ID, 0xA3 chip ID; up to 3 probes 50 ms apart. Presence is the I2C **ACK**, never the value |
| Clamp | X <= `HAL_TOUCH_MAX_X` (**319**), Y <= `HAL_TOUCH_MAX_Y` (**479**) -- the panel's own 320x480 portrait frame, measured 2026-12-26 (`docs/hardware.md` 5.1). A **clipped press** logs one `W` per press: `press (raw_x,raw_y) clamped to (x,y) by the 320x480 panel frame: edge noise, or this panel reports another frame` |
| Locking | only the I2C bus mutex (200 ms take). No GPIO interrupt is installed |

- Every byte goes through `hal_i2c.h` (`HAL_I2C_Read`). The file includes no
  `driver/i2c.h`, no `driver/i2c_master.h` and calls no `i2c_*` function, so the
  single bus owner (`hal_i2c_esp32.c`) keeps the only mutex there is.
- **Polled, deliberately.** `gpio_install_isr_service()` and
  `gpio_isr_handler_add()` are not used anywhere in the touch path: an ISR
  cannot take the I2C mutex, and that mutex is what keeps the RTC and sensor
  traffic intact. A consumer reads `HAL_TOUCH_IsInterruptAsserted()` (a plain
  level read, no bus traffic) and then calls `HAL_TOUCH_Read()` from its own
  task, where blocking on the bus is allowed.
- The 5-byte report is one `HAL_I2C_Read`, i.e. a register write plus a read
  under a single mutex hold, so the bytes form one sample -- two separate reads
  could pair an X from one frame with a Y from the next.
- A release is normally reported as `HAL_TOUCH_NONE` (count 0), not
  `HAL_TOUCH_UP`: the controller clears its touch count on the read after the
  finger leaves. A consumer that needs a release edge tracks `DOWN -> NONE`
  itself.
- **A clipped press is logged, once per press.** The clamp is the only place a
  reported coordinate is destroyed, and without a line for it a reported Y of
  470 and a reported Y of 319 arrive upstairs as the same 319 -- which is what
  the clamp line was added for while the panel frame was still an assumption
  (`docs/hardware.md` §5.1 (a), answered 2026-12-26: the module reports the
  panel's native 320x480, so the bounds are 319 / 479). A file-static
  `s_clip_logged` gate fires the `W` on the first clipped sample of a press only
  (a MOVE-only press included, since a consumer can miss the `DOWN`), is cleared
  on every sample inside the frame and on `HAL_TOUCH_NONE` (a lift ends the
  press), and is reset by `HAL_TOUCH_Deinit()`. Inside the pin guard, so a board
  without touch pins carries no unused static. It is now a regression guard: a
  line on a press in the middle of the glass means a different panel or bonding
  in the build, not a mis-set rotation.
- **The bounds are one fact in two files, and the build checks it.**
  `HIL_TOUCH_MAX_X/Y` (touch_api.h) and `HAL_TOUCH_MAX_X/Y`
  (hal_touch_ft6336u.h) are both 319 / 479, and `touch_api.c` `_Static_assert`s
  the two pairs equal -- a consumer hit-tests against the HIL pair while the HAL
  produces the coordinates, so a drift would put every touch target off by one
  panel edge with nothing to show for it.
- **`HAL_ERR_BUS` means contention, not absence.** `HAL_I2C_Read` returns it
  when the 200 ms bus-mutex take fails, on a bus shared with the RTC and three
  sensors. Callers must surface it (log it, skip the frame); spin-retrying a
  400 kHz shared bus only makes the contention worse. `HAL_TOUCH_Init()` passes
  it through unchanged for the same reason -- only an all-NACK outcome is
  reported as `HAL_ERR_DEV`.
- `HAL_TOUCH_Init()` blocks for ~310 ms (10 ms reset low + 300 ms settle) plus
  up to ~100 ms of probe retries, so it is **not** called by `HAL_Init()`; the
  touch consumer owns that call, the way `svc_audio` owns I2S. A failed call
  leaves RST high, so a retry is just another call.
- **Out of scope at this layer (service layer instead):** mapping raw panel
  coordinates onto the display (rotation, mirror, scaling) and publishing touch
  events on the kernel event bus. Both are implemented by `svc_touch` (50 Hz
  poll -> `EVENT_TOUCH_INPUT`, synthetic `NONE -> UP` release; see
  `docs/STATUS.md`). `svc_touch` applies the orientation from `svc_config`
  (`touch_rotation` 0..3 quarter turns clockwise, then `touch_mirror_x` /
  `touch_mirror_y`, then a clamp), so the coordinates it publishes are already
  display-space. The clamp bounds above are the **panel's** frame (320 x 480
  portrait, measured), which is the input, not the output: with `PANEL_W/H`
  now 320 x 480 the service publishes 320 x 480 at rotation 0/180 and 480 x 320
  at 90/270. **On the ES3C40P rig the installed setting is `touch_rotation = 1`,
  no mirror** -- `(479 - raw_y, raw_x)` for the 480x320 its ST7796S is driven in
  (`PDL_DISPLAY_ORIENTATION_LANDSCAPE`), see `docs/hardware.md` 5.1 for the
  measurement. V4 keeps the panel's portrait axes and therefore wants rotation
  0 (identity).

### Backlight PWM (GPIO8)

`PDL_PIN_DISPLAY_BL` = GPIO8 switches the ST7796S module's LED string. The
panel has no brightness command, so brightness is the duty cycle of that pin,
generated by the **LEDC** peripheral in hardware (no CPU, and no ISR once the
update call returns).

| Item | Value |
|---|---|
| API | `hal_backlight.h`: `HAL_Backlight_Init`, `HAL_Backlight_SetBrightness`, `HAL_Backlight_Off` |
| ESP-IDF API | `driver/ledc.h` (`esp_driver_ledc`): `ledc_timer_config`, `ledc_channel_config`, `ledc_set_duty`, `ledc_update_duty` |
| Speed mode | `LEDC_LOW_SPEED_MODE` only. The ESP32-S3 has no high-speed mode (`SOC_LEDC_SUPPORT_HS_MODE` is not defined in `soc_caps.h`), so `LEDC_HIGH_SPEED_MODE` is not even a member of `ledc_mode_t` on this part and would not compile |
| Timer | timer 0, `freq_hz` = **5000 Hz**, `duty_resolution` = `LEDC_TIMER_10_BIT`, `clk_cfg` = `LEDC_AUTO_CLK` |
| Channel | channel 0, `timer_sel` = timer 0, `gpio_num` = GPIO8, `duty` = 0, `hpoint` = 0, no output inversion, `sleep_mode` = `LEDC_SLEEP_MODE_NO_ALIVE_NO_PD` |
| Interrupt | `LEDC_INTR_DISABLE`. `intr_type` is a deprecated struct field in IDF 6, so it is left at its zero value (== `LEDC_INTR_DISABLE`) instead of being written. No fade, no callback |
| Range | percent 0..100 (clamped) -> duty 0..1023, rounded to nearest |

- 5 kHz is above the band where the module's inductor is audible, and at that
  frequency the 80 MHz APB clock supports 13 bits, so the 10 requested are
  accepted without `ledc_timer_config()` clamping the frequency down.
- 10 bits gives 1024 steps. 100 % maps to **1023**, not 1024: that is
  1023/1024 of full scale (invisible) and keeps the duty inside the counter
  range instead of relying on the comparator's out-of-range behaviour.
- `HAL_Backlight_Init()` is idempotent and is **not** called by `HAL_Init()`:
  the channel belongs to whichever service owns the panel. It leaves duty at
  **0 (off)**, so a caller must set a level next; §3 step 11 describes what
  happens to the boot-lit panel at that moment.
- `ledc_set_duty()` alone only loads the duty latch; `ledc_update_duty()` is
  what makes the comparator use it, so the two are always called as a pair.
- No Deinit: LEDC channel 0 / timer 0 is a single resource held for the whole
  uptime, and there is no second LEDC user on this board (the night lamp is
  RMT). Use `HAL_Backlight_Off()` to go dark.
- A board with no backlight pin (`PDL_PIN_DISPLAY_BL < 0`) gets `HAL_ERR_DEV`
  from Init rather than a silent `HAL_OK`.

I2C frequency: Kconfig default 100 kHz (`CONFIG_PDL_I2C_FREQ_HZ`).
The I2C driver currently does not honour it - see STATUS.md.

**Pin sources are consolidated (2026-12-14).** Every pin is a literal in
exactly one board header (`pdl_pins_v4.h` or `pdl_pins_es3c40p.h`), chosen by
the dispatcher in `pdl_pins.h` from the `-D BOARD_*` build flag. The Kconfig
overrides that used to sit on top - `CONFIG_PDL_PIN_I2C_*` (HAL Kconfig) and
`CONFIG_BOARD_*` (`main/Kconfig.projbuild`) - are gone, together with
`main/Kconfig.projbuild` itself: a Kconfig default cannot follow a build flag
that selects the board, and on the rig it would have driven V4 pads.
`board_pins.h` now aliases `BOARD_LCD_*` / `BOARD_I2C_*` straight onto the
resolved `PDL_*` macros and keeps two static asserts so a stale persisted
`sdkconfig` cannot silently win. `config/pins.example.json` is unused and lists
different pins.

**I2C device addresses:** DS3231SN `0x68`, SHT4x `0x44`, VEML7700 `0x10`,
BME280 `0x76`, FT6336U touch `0x38`.

---

## 5. Capability flags (board header, via `pdl_pins.h`)

Compile-time only. There is no runtime presence query. The flags live in the
selected board header (`pdl_pins_v4.h`, `pdl_pins_es3c40p.h`) - the old
`pdl_capabilities.h` was deleted on 2026-12-14 - and both headers must define
the same names.

| Flag | V4 | Rig | Meaning |
|---|---|---|---|
| `PDL_HAS_RTC_DS3231M` (symbol keeps the DS3231M name) | 1 | 0 | DS3231SN RTC fitted |
| `PDL_HAS_SENSOR_SHT4X` | 1 | 0 | SHT4x sensor fitted |
| `PDL_HAS_SENSOR_BME280` | 0 | 0 | BME280 not populated |
| `PDL_HAS_SENSOR_VEML7700` | 1 | 0 | VEML7700 sensor fitted |

`hal_init.c` registers a sensor driver only when its flag is 1. Driver
**source files compile unconditionally**; the flag controls whether the driver
is *registered* at boot. `pdl_board_esp32.c` derives every field of
`g_board_info` from these flags plus `PDL_BOARD_ID` / `PDL_BOARD_NAME`, so a
board cannot report a capability the rest of the HAL is not compiled for.

Deleted with the move (zero consumers): `PDL_HAS_DISPLAY_ST7796`,
`PDL_HAS_DISPLAY_MAX7219` (the panel is the Kconfig display backend choice,
never a capability flag), `PDL_HAS_WIFI`, `PDL_HAS_BLE` (SoC facts, identical
on both boards) and `PDL_HAS_AUDIO_MAX98357A` (nothing read it; the amp's
power gate is the pin `PDL_PIN_AUDIO_SD_MODE`, `-1` when firmware does not own
it). `PDL_HAS_DFPLAYER` was removed on 2026-12-15 for the same reason: nothing
read `g_board_info.has_dfplayer`, and no board carries a DFPlayer.

The rig has all four fitted-part flags at 0 because the RTC/sensor breakout is
not fitted there. The RTC driver still probes `0x68` and soft-fails when
nothing answers, so a wired breakout works without a rebuild; the sensor
drivers need the flag flipped to 1 (a board-header edit) before they are
registered.

---

## 6. Modules

| Module | Header(s) | Notes |
|---|---|---|
| GPIO | `hal_gpio.h`, `hal_gpio_safe.h` | `HAL_GPIO_Write/Read`; `board_gpio_*` range-checking wrappers |
| I2C | `hal_i2c.h` | One bus (I2C0), mutex-guarded, 100 ms transfer timeout, 200 ms lock timeout. Register read/write plus raw transmit / receive / transmit-receive |
| SPI | `hal_spi.h` | One shared bus (SPI2), mutex-guarded, 4 device slots, 8192-byte max transfer. `HAL_SPI_Transfer` is chip-select-addressed |
| RTC | `hal_rtc.h` | DS3231SN (driver `hal_rtc_ds3231m.c`, symbols `DS3231M_*`): get/set time, oscillator-stop (battery loss) detection and clear. Soft-fails at init if absent |
| Display | `hal_display.h` | Router + backends - see below |
| Graphics | `hal_gfx.h` | Clipped primitives (lines, rects, circles, round rects, blit) over the display router, RGB565 API. `HAL_GFX_Blit()` / `HAL_GFX_BlitRect()` send an unclipped bitmap as **one** `HAL_Display_BlitRect()` (one address window, native RGB565, no RGB888 round trip); a horizontally clipped bitmap, a `src_x != 0` sub-rectangle, or any bitmap on a backend whose ops table has no `blit_rect` (presence resolved once in `HAL_GFX_Init()` via `HAL_Display_HasBlitRect()`, and never counted as a failure) falls back to the per-row `BlitRow` path -- see "Rect blit" below. Every router return is captured into three failure counters (consecutive run, lifetime count, last error — plain integer types, because this header is reached from `display_faces.h` and must not pull in `hal.h`); `display_manager` reads the run and re-initialises the panel at `DM_RECOVERY_FAIL_THRESHOLD`, but only when `bool HAL_GFX_EverDrawn()` says this incarnation of the panel has drawn at least once (set by any routed success, cleared by `HAL_GFX_ClearFailureState()`, which a re-init calls -- the init's own full-screen clear is backend-internal and does **not** set it, so the bit is re-armed by the repaint that the generation bump forces, not by the re-init) -- a backend that has never drawn is a capability/build problem a re-init cannot fix, so it is declined with one `W` line instead of an endless cycle, and a re-init that succeeds is one shot per successful-draw epoch (if no draw follows, the next 8-failure run is declined; the ladder stays unbounded only while the re-init itself fails). Drawing signatures are still `void`. A bench-only `HAL_GFX_InjectFailures(n)` exists **only** under `CHRONOLINK_DEBUG_FORCE_PANEL_FAULT` (no declaration, no definition, no symbol otherwise) because an absent panel produces no router errors and so cannot drive the recovery path. Lives here for now; planned to move out |
| Font | `font_engine.h`, `font_ui_sans.h`, `font_builtin_8x8.h` | Runtime registry (FE_MAX_FONTS = 6). Two formats: `FONT_FORMAT_MONO_1BPP` (1-bit panels, per-pixel draw) and `FONT_FORMAT_RGB565` (colour panels, row blit via `HAL_GFX_BlitScaled`, scalable to a target height). Both first-class. `FONT_BUILTIN_8X8` (id 0) is the reference mono font. `FONT_UI_SANS` (id 1) is a placeholder RGB565 font pending the project TTF (Inter SemiBold, SIL OFL). `font_engine_draw_text()` renders MONO; `font_engine_draw_text_scaled()` renders RGB565. |
| Sensors | `hal_sensors.h` | Registry of up to 4 drivers; legacy aggregate read plus read-by-name and read-all |
| Audio | `hal_audio.h` (`hal_audio_i2s.h` internal) | MAX98357A over I2S, 44.1 kHz mono 16-bit, blocking play. The I2S channel itself — 1024-sample chunks (`HAL_AUDIO_CHUNK_SAMPLES`), 1000 ms per-chunk write timeout (`HAL_AUDIO_WRITE_TIMEOUT_MS`), the cooperative stop flag and the disable-before-delete teardown — is the board-agnostic `hal_audio_i2s.h` (`src/hal_audio_i2s.c`): it includes no board header and takes the three pins plus the rate from `hal_audio_i2s_cfg_t`, so a new amplifier driver reuses it as-is (see "Audio I2S plumbing" above). The MAX98357A file keeps the SD_MODE gate, the volume ceiling, the legal rate and the bring-up/teardown order. Blocking play; `HAL_Audio_Stop()` requests a cooperative stop from another task (worst-case latency ~23 ms). `HAL_Audio_AmpSetEnabled(bool)` drives SD_MODE (GPIO2): enable waits the 10 ms tON guard, disable returns the amp to 0.6 uA shutdown; `HAL_Audio_Init()`/`Deinit()` keep the amp consistent with the channel. `HAL_Audio_OutputStart()` / `HAL_Audio_OutputStop()` own the per-playback ORDER (amplifier enable, blocking through the tON guard, then I2S; amplifier into shutdown, then the clocks) and are what `svc_audio` calls through `audio_output_start()` / `audio_output_stop()`; which backend answers them is the board header's `PDL_AUDIO_BACKEND_*` (see "Audio backend selection" above): V4 links the MAX98357A driver, the ES3C40P rig links the ES8311 codec driver (`hal_audio_es8311.c`, since 2026-12-24). Software volume, not a gain control: `HAL_Audio_SetVolume(0..100)` stores a Q15 multiplier below a per-board ceiling derived from `PDL_AUDIO_GAIN_DB` (12 dB strap -> 19074 / -4.7 dBFS, 15 dB -> 13503 / -7.7 dBFS; a strap with no row fails the build), `HAL_Audio_ApplyVolume()` scales a mono buffer **in place** as `((int32_t)s * q15 + 16384) >> 15` and is called by `HAL_Audio_Play()` on every buffer it writes (since 2026-12-24; it is not a vtable verb -- an ES8311 with a hardware volume register needs no per-frame step), and 100 % is the ceiling, never digital full scale (`HAL_Audio_Init()` re-arms the multiplier to the ceiling) -- see "Audio software volume (Q15 ceiling)" above |
| Night lamp | `hal_ws2812b.h` | WS2812B strip on `PDL_PIN_WS2812B_DIN` (GPIO1 via R26 100 R). One RMT TX channel using the ESP-IDF v5+/v6 RMT API (`rmt_new_tx_channel` + `rmt_bytes_encoder` for T0H 400 / T0L 850 / T1H 800 / T1L 450 ns, MSB first, 20 MHz resolution, plus a `rmt_copy_encoder` latch symbol of 300 us low). `HAL_WS2812B_SetPixels()` sends raw GRB bytes (3 per LED) and blocks until the frame is out. Mutex-guarded. **Not** initialised by `HAL_Init()` |
| Touch | `hal_touch_ft6336u.h` | FT6336U on the shared I2C0 bus at 0x38, reset on `PDL_PIN_TOUCH_RST` (GPIO3) and interrupt on `PDL_PIN_TOUCH_INT` (GPIO5). Reset = 10 ms low + 300 ms settle; presence = I2C ACK on 0xA8/0xA3 with up to 3 probes 50 ms apart (the IDs are logged, never compared); one 5-byte burst from `TD_STATUS` 0x02 per sample, event from `TOUCH1_XH`[7:6], coordinates clamped to 319x479 (the panel's own 320x480 frame). Every transfer goes through `HAL_I2C_Read`; the file has no `i2c_*` call and installs no GPIO ISR (polled from task context). **Not** initialised by `HAL_Init()` -- the ~310 ms reset belongs to the touch consumer |
| Backlight | `hal_backlight.h` | LCD backlight PWM on `PDL_PIN_DISPLAY_BL` (GPIO8). LEDC **timer 0 / channel 0**, `LEDC_LOW_SPEED_MODE` (the only mode on the ESP32-S3), 5000 Hz, `LEDC_TIMER_10_BIT`, `LEDC_AUTO_CLK`, no output inversion, interrupt left disabled. `HAL_Backlight_SetBrightness(percent)` clamps 0..100 and maps to duty 0..1023 via `ledc_set_duty()` + `ledc_update_duty()`; `HAL_Backlight_Off()` is 0 %. Init is idempotent, leaves duty 0 (off) and takes GPIO8 over from the plain-high output `pdl_board_init()` left it at. **Not** initialised by `HAL_Init()`; no Deinit (single resource held for the uptime) |
| Driver SDK | `chronolink_driver_sdk.h` | Register one custom display driver at runtime |

Both panel families reach text through the font layer; the format
chosen (mono vs RGB565) is determined by the panel's native
capability, not by which fonts happen to be registered. The
ST7796S backend correctly declines `HAL_CAP_TEXT`; use the font
layer for real text rendering on any panel.

### Display router

`HAL_Display_*` calls are dispatched through a `display_backend_ops_t`
table selected at build time. Any function pointer may be NULL (the
router then returns `HAL_ERR_DEV`). Calls are serialised by a recursive
mutex (`CONFIG_CHRONOLINK_HAL_DISPLAY_MUTEX`, default on).

Selection priority: **mock > ST7796S > MAX7219 > remote > custom (SDK)**.
Because of this priority, the custom SDK driver is only used when no
built-in backend is selected, and enabling the mock **replaces** the
real backend (the Kconfig help text says "in addition"; the code says
"instead").

| Backend | Status |
|---|---|
| ST7796S 320x480 (SPI, RGB565) | Implemented: fill, fill-rect, pixel, row blit, rect blit (one address window per rectangle, native RGB565), MADCTL, hardware scroll. Panel-native 320x480; the **display frame** is 480x320 on a board whose header sets `PDL_DISPLAY_ORIENTATION_LANDSCAPE` (ES3C40P rig) — see "Orientation and the display frame" below. Text rendering is not implemented in the backend (use the font layer) |
| MAX7219 | **Stub: returns `HAL_ERR_DEV`, draws nothing** — including `blit_rect`, so it advertises presence and each dense blit counts one failure (its `BlitRow` refuses too, so no bitmap could reach it) |
| Remote | **Stub: returns `HAL_ERR_DEV`, sends nothing** — same presence caveat as MAX7219 |
| Mock | For host-less builds (`CONFIG_CHRONOLINK_USE_MOCK_DISPLAY`) |
| Custom (SDK) | Works; one driver at a time, register before `HAL_Display_Init()`. No rect op (the frozen driver struct has no member), so `HAL_Display_HasBlitRect()` is false and dense blits are drawn by `hal_gfx`'s row path — correctly, and with no failures |
| None (headless) | `HAL_Display_Init()` returns `HAL_OK`; later draw calls return `HAL_ERR_INIT` |

`HAL_Display_HasCapability` returns `HAL_OK` if supported, `HAL_ERR_DEV`
if not. Backlight brightness (`HAL_CAP_BRIGHTNESS`) is declared but not
implemented by any backend, and the router has no brightness path at all:
dimming is the separate module above (`hal_backlight.h`), which a
consumer drives directly or through `hil/backlight_api.h`.

### Orientation and the display frame

Two facts, resolved in `hal_display_st7796s.c` from one board fact:

- **Panel-native geometry** — `ST7796S_WIDTH`/`ST7796S_HEIGHT` (320x480,
  Kconfig `CONFIG_CHRONOLINK_HAL_ST7796S_WIDTH/_HEIGHT`, resolved in
  `hal_display_st7796s.h`). The glass's own scan frame; it stays 320x480 on
  every board.
- **Display frame** — `ST7796S_FRAME_W`/`ST7796S_FRAME_H` inside the driver,
  exposed upwards only through `HAL_Display_GetWidth/Height`
  (`get_width`/`get_height` in the ops table). It is the panel-native pair
  when the board header leaves `PDL_DISPLAY_ORIENTATION_LANDSCAPE` undefined
  (V4, host builds) and the transposed pair — 480x320 — when the header sets
  it to 1 (ES3C40P rig). `HAL_GFX_Init()`, `HAL_GFX_GetDisplayWidth/Height()`,
  `display_manager` and `ui_producer` all read the getters, so nothing above
  the HAL is board-aware.

The MADCTL byte is not a literal at a write site: the single table
`kSt7796sOrientMadctl` holds one row per orientation (native `0x48` =
`MX | BGR`; landscape `0xE8` = `MY | MX | MV | BGR`, measured on the rig
2026-12-16 — the seeded `0x68` was its horizontal mirror) and `ST7796S_ORIENT_ROW` —
chosen by the same `#if` that transposes `ST7796S_FRAME_W/H` — picks the row.
A `_Static_assert` fails the build if the active row does not carry MV, the bit
that swaps the controller's address space. `HAL_Display_SetMadctl()` remains a
raw write and does **not** re-resolve the frame; rotation is a board-header
edit (`pdl_pins_<board>.h`), never a runtime setting and never a Kconfig entry
(`docs/CONFIGURATION_RULES.md` section 2, `docs/boards.md`). The bench evidence
and the MX/MY confirmation table are in `docs/bringup.md` "ES3C40P orientation:
landscape display frame". Hardware scroll (`VSCRDEF`/`VSCSAD`) is untouched by
this and has no caller.

### Rect blit

`HAL_Display_BlitRect(x, y, w, h, const uint16_t *pixels16_native)` is an
appended member of `display_backend_ops_t` (after `get_height`), so every
existing backend's designated initializer keeps its meaning. A backend answers
it in one of three ways: implement it (`st7796s`), export a stub that returns
`HAL_ERR_DEV` (`max7219`, `remote` — an honest refusal rather than accepting
pixels they cannot show), or leave the member `NULL` (the custom SDK table,
whose frozen `chronolink_display_driver_t` has no rect member).

`NULL` is a capability answer, not a broken table, so callers can ask first:
`bool HAL_Display_HasBlitRect(void)` is a cold-path metadata query — true iff
the active table's `blit_rect` is non-NULL, no lock, no bus traffic, no side
effects. It is deliberately not `HAL_CAP_BITMAP`: that flag predates this op and
means "this backend has some bitmap/row path", which every colour backend
answers `HAL_OK` to, so it cannot distinguish a table with a rect op from one
without.

`hal_gfx` resolves the query **once**, in `HAL_GFX_Init()`, and gates its dense
path on it. Without the op a dense bitmap is drawn by the row path: identical
pixels, one address window per row instead of one for the whole rectangle, and
**zero failure ticks**. Absence must never feed `DM_RECOVERY_FAIL_THRESHOLD`,
because at the counter a capability answer is indistinguishable from a bus
fault, and re-initialising a healthy panel cannot create an op that is not
there. A genuine `HAL_ERR_DEV` from an implemented op is still counted, once per
bitmap. Panel recovery re-runs `HAL_GFX_Init()`, so a backend that comes back
onto a table without a rect op loses the fast path instead of starting to fail.

What the presence answer really is: the ops table's shape. `max7219` and
`remote` advertise presence by shipping a refusing stub, so their dense blits do
count one failure each — they refuse `BlitRow` too, so no bitmap was ever going
to reach them, and the row path would have cost one failure per row instead of
one per bitmap. The firmware mock accepts and discards (`HAL_OK`), matching its
own `DrawPixel` / `FillRect` / `BlitRow` convention.

- **Source format is native RGB565**, the same 16-bit layout
  `hal_gfx_color_t` uses. Callers never pre-swap bytes and never expand to
  24-bit RGB; the backend owns the wire order. The ST7796S writes the high
  byte first (`buf[2i] = c >> 8`, `buf[2i+1] = c & 0xFF`), which is the
  order `BlitRow` already produced and the order the panel's `RAMWR`
  expects.
- **One address window per rectangle.** `CASET` + `RASET` + one `RAMWR`,
  then every chunk of the payload continues that same write. The row path
  needs `h` windows for the same pixels and two conversions per pixel
  (RGB565 -> RGB888 -> RGB565); this needs one window and one shift/mask
  per pixel.
- **Chunking** reuses the fill scratch (`FILL_CHUNK_PIXELS`, 4096 pixels =
  8 KB at the Kconfig defaults) with the same `taskYIELD()` every 8 chunks,
  so a rect streams in the same transfers a fill does.
- **Clipping keeps the row stride.** A rect that runs past the panel is
  clamped, but the source is still read with `w` as the row stride, so the
  rows below a dropped column are not sheared. A rect whose columns were
  clamped cannot stream contiguously, so the driver walks rows within the
  open window instead — still one window.
- The ST7796S backend invalidates the fill cache after the blit, exactly as
  `BlitRow` does, because the rect rewrites the shared scratch.
- **`hal_gfx` decides when the op applies.** The op carries no stride
  parameter, so `HAL_GFX_BlitRect()` takes the rect path only when the backend
  has the op (resolved once, above) **and**
  `src_x == 0 && src_w_clip == src_w && out_w == src_w` (vertical clipping
  is free: the row pointer is offset and the height reduced); otherwise it
  falls back to the per-row path, ticking no failure counter.
  `HAL_GFX_Blit()` is now a call to
  `HAL_GFX_BlitRect()`, so existing callers get the fast path unchanged;
  `HAL_GFX_BlitScaled()` is deliberately untouched (it resamples per
  pixel).
- **Second caller (LVGL migration P1):** `components/ui_lvgl`'s flush callback
  calls `HAL_Display_BlitRect()` **directly** for each invalidated area, on the
  `PDL_UI_BACKEND_LVGL` board only (`ui_producer` is not started there, so
  `display_manager` / `hal_gfx` are not in the frame path). It is the level-2
  call the op is defined at — LVGL's colour depth and byte order are compiled
  against this contract (native RGB565, no swap) — and because it does not go
  through `hal_gfx`, a failed flush does **not** tick the router-failure
  counters that drive panel recovery. `lvgl_port_start()` checks
  `HAL_Display_HasBlitRect()` first and refuses to start (rather than falling
  back to a row path) on a backend without the op. Recorded as a HIL-bypass
  deviation in [Architecture.md](Architecture.md); an adapter belongs in
  `hil` before a second LVGL board exists.

Adding a backend: see [Architecture.md](Architecture.md) section 6.

### Sensors

| Driver | Provides | Notes |
|---|---|---|
| SHT4x (0x44) | temperature, humidity | CRC bytes are read but not verified |
| BME280 (0x76) | temperature, humidity, pressure | Disabled on this board |
| VEML7700 (0x10) | ambient light | Default config; lux scale factor needs verifying against the datasheet (STATUS.md) |

`HAL_Sensors_Read()` merges all initialised sensors into one struct,
with a `valid` bitmask. A failed probe at boot is **not** retried.

Sensor selection is done via the `PDL_HAS_SENSOR_*` flags in the board header
(`hal_init.c:145-152`, reached through `pdl_pins.h`). Some older comments
mention sensor Kconfig options; those options do not exist.

---

## 7. Thread safety

| Module | Protected by |
|---|---|
| I2C | bus mutex (but first-call lazy init is not locked) |
| SPI (`HAL_SPI_*`) | bus mutex |
| Display | router recursive mutex |
| ST7796S backend | **not** on the `HAL_SPI` mutex: it adds its own device to the bus and toggles DC itself |
| `hal_gfx` | none; clip state, row buffer and the failure counters are global (single consumer: `core1_task`) |
| Sensors, RTC | via the I2C mutex only |
| Night lamp (`HAL_WS2812B_*`) | channel mutex created in `HAL_WS2812B_Init()`; a frame plus its latch pulse is one critical section, so two tasks cannot interleave frames |
| Touch (`HAL_TOUCH_*`) | via the I2C bus mutex only. The two GPIOs are configured once in `HAL_TOUCH_Init()` and no interrupt handler exists, so a transfer can only ever run in task context |
| Backlight (`HAL_Backlight_*`) | no mutex. `ledc_set_duty()` + `ledc_update_duty()` touch one 20-bit duty latch, so two tasks setting different levels concurrently can only leave the channel at one of the two requested duties, never an invalid one. Init/Set/Off are safe from any task; nothing may call them from an ISR |

The ST7796S backend's shared DMA scratch is **single-consumer by contract**: the
display pump in `core1_task`, via `display_manager`. The router mutex serialises
access, which stops a data *race* but not a second *drawing* task interleaving its
chunks with the pump's and tearing the frame (and rebuilding `font_engine`'s
static tint table underneath it). Test-hook builds assert the contract:
`st7796s_scratch_claim()` records `xTaskGetCurrentTaskHandle()` on first use and
`assert()`s every later claim against it, from each function that reads, writes,
allocates or frees the scratch -- once per call, never per pixel. `Init()` and
`Deinit()` are the two hand-off points that release it, so what is enforced is
one consumer *at a time*, not one task for ever (the init clear legitimately runs
on the boot task). The gate is the plain `CHRONOLINK_TEST_HOOKS` macro
(`-DCHRONOLINK_TEST_HOOKS=1`, `[env:single_mcu_test]`), so the production
`[env:single_mcu]` image preprocesses the block away -- no owner store, no
compare -- while `gfx_font_host_tests` passes the same macro in its `CFLAGS` to
keep the block compiled and warning-checked (firmware CI builds only
`single_mcu`, so that suite is the only CI compile of it).

The eight `HAL_Display_ST7796S_TestHook_*` **probe definitions** carry a tighter
gate than the assert above: `#if defined(CHRONOLINK_TEST_HOOKS) &&
defined(ESP_PLATFORM)`. `ESP_PLATFORM` is the ESP-IDF build system's own compile
definition (`tools/cmakev2/project.cmake` appends it to every component's
definitions; `tools/cmake/build.cmake` sets the same property), so it is present
in every target translation unit and absent in any host build. The second half
is load-bearing: `gfx_font_host_tests` compiles this source twice --
`hal_display_st7796s.o` and `chunk4k_driver.c`, which `#include`s the same file
for its 4 KB-chunk copy and renames only the `HAL_Display_ST7796S_*` family.
The probes were not renamed, so both host objects defined them and the link
failed on eight multiple definitions. A host build has no panel and no
`/debug/panel`, so dropping the definitions there costs the suite nothing;
`[env:single_mcu_test]` and `[env:single_mcu_rig_test]` still compile all eight,
and `[env:single_mcu]` never had them.

---

## 8. Build configuration

- **Board selection and capabilities are not Kconfig.** The PlatformIO
  `-D BOARD_*` flag selects the board header ([boards.md](boards.md)); the
  header carries pins and `PDL_HAS_*` together (section 5). `hal_init.c:145-151`
  registers sensor drivers under `#if PDL_HAS_SENSOR_<x>`, and `g_board_info`
  (`pdl_board_esp32.c:151-158`) derives every field from the same macros.
  Kconfig holds only build-time preferences that apply to every board.
- Kconfig: `components/chronolink_hal/Kconfig` (display backend choice,
  mutex, ST7796S parameters, `PDL_I2C_FREQ_HZ`). It is the only local Kconfig
  menu left that touches hardware: `main/Kconfig.projbuild` (`BOARD_LCD_*`,
  `BOARD_AUDIO_*`) was deleted 2026-12-14 together with the two
  `PDL_PIN_I2C_*` entries in the HAL Kconfig, because pins are board-header
  facts and a Kconfig default cannot follow the `-D BOARD_*` board flag
  (docs/boards.md). `components/audio_test/Kconfig` still exists for the
  bench test tone.
- The ST7796S settings reach the driver **one way** since 2026-12-08:
  `hal_display_st7796s.c` (SPI host / clock / DMA chunk) and
  `hal_display_st7796s.h` (width / height) derive `ST7796S_*` from
  `CONFIG_CHRONOLINK_HAL_ST7796S_*` in `sdkconfig.h`, each behind an `#ifndef`,
  so a board header or a build flag that pre-defines one of them still wins. The
  HAL `CMakeLists.txt` used to pass the same five as private `-D` defines; that
  second route was deleted (DEFERRED_WORK A2) because a `-D` is expanded before
  the source is preprocessed, which made the derivation dead code — and the
  derivation was measured to produce identical values without it. Do not re-add
  it. The driver `_Static_assert`s its DMA
  chunk against `HAL_SPI_MAX_TRANSFER_SZ` (`hal_spi.h`), so a chunk larger than
  the shared bus can carry fails the build instead of the transfer.
- Every symbol in those two files, what it changes and how it was proven to
  reach code (audited 2026-12-08; the table with `file:line` evidence is in
  [STATUS.md](STATUS.md), under Implemented):

  | Symbol | Changes | Classification |
  |---|---|---|
  | `CHRONOLINK_HAL_DISPLAY_BACKEND_*` (choice) | which ops table `hal_display_select_ops()` returns; `NONE` = headless, `HAL_Display_Init()` returns OK | KEEP |
  | `CHRONOLINK_HAL_ALLOW_STUB_BACKENDS` | Kconfig only: exposes the MAX7219 / remote choice entries | KEEP (gate — a code reference is neither expected nor present) |
  | `CHRONOLINK_HAL_DISPLAY_MUTEX` | the router's recursive mutex; off = the variable does not exist and the lock helpers are no-ops | KEEP |
  | `CHRONOLINK_USE_MOCK_DISPLAY` | compiles `hal_display_mock.c`; MOCK then wins the backend priority order | KEEP |
  | `CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM` / `_SPI_CLOCK_MHZ` / `_DMA_CHUNK_KB` | `ST7796S_SPI_HOST`, `_SPI_CLOCK_HZ`, `_DMA_CHUNK_BYTES` in the driver | KEEP |
  | `CHRONOLINK_HAL_ST7796S_WIDTH` / `_HEIGHT` | `ST7796S_WIDTH`/`_HEIGHT`: **panel-native** size -- source of the display frame (via `ST7796S_FRAME_W/H`, transposed when the board header sets `PDL_DISPLAY_ORIENTATION_LANDSCAPE`), address window, bounds checks | KEEP |
  | `PDL_PIN_I2C_SCL` / `_SDA` | were the pins `HAL_I2C_Init()` hands to the driver | **removed 2026-12-14** (board-header literal now: V4 SCL 17 / SDA 18, rig SCL 15 / SDA 16 — effective V4 values unchanged) |
  | `PDL_I2C_FREQ_HZ` | nothing yet — the driver uses its own 400 kHz (`hal_i2c_esp32.c:46`) | WIRE (known issue 2) |
  | `BOARD_LCD_CS` / `_DC` / `_RST` / `_BL` (`main/Kconfig.projbuild`) | were the panel's control pins | **removed 2026-12-14** with `main/Kconfig.projbuild`; `board_pins.h` resolves them from `PDL_PIN_DISPLAY_*` / `PDL_PIN_SPI_CS_DISPLAY` (V4 10 / 4 / 16 / 8, unchanged) and its two asserts still catch a stale persisted sdkconfig |
  | `BOARD_I2C_SDA` / `_SCL` (`main/Kconfig.projbuild`) | nothing — always shadowed by `PDL_PIN_I2C_*` | **removed 2026-12-12** (duplicate pin source; the `board_pins.h` macros remain, resolved from the PDL symbols) |
  | `BOARD_AUDIO_I2S_*` / `BOARD_AUDIO_SD_MODE` | nothing | **removed 2026-12-14** — dead (known issue 12), deleted with `main/Kconfig.projbuild` |

- Ownership rules for any **new** setting — where it may live, the single
  resolution point, who may read it, and the mandatory change checklist:
  [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md). A symbol that appears in no
  C file is not automatically dead; see that document's section 4.
- Default (`sdkconfig.defaults`): ST7796S backend, mock disabled,
  16 MB flash.
