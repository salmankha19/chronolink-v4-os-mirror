# Hardware notes

Facts here are copied from the tree (`components/chronolink_hal/include/pdl_pins.h`
and the selected board header, `pdl_pins_v4.h`, `sdkconfig.defaults`,
`docs/STATUS.md`) or are datasheet facts about the parts.
If a line disagrees with the schematic, the schematic wins — fix this file.

The bench procedure that exercises everything below, in order and with pass
criteria, is [bringup.md](bringup.md). The "unverified on hardware" notes in this
file are the items that checklist closes.

---

## 1. Module and platform

The ChronoLink V4 PCB carries **exactly one** module (lead architect, TRM Rev
1.0, December 2026):

| Board | Module | Flash | PSRAM | LCSC |
|---|---|---|---|---|
| ChronoLink V4 PCB | ESP32-S3-WROOM-1-**N16R8** | 16 MB | **8 MB octal fitted, enabled 2026-12-17 (Phase 0)** | **C2913202** |

There is **no second module variant** and no 2 MB-PSRAM part in this project, so
the N16R8 **is** the production part -- it is not "bench only". PSRAM is fitted
and **enabled since 2026-12-17** by LVGL migration Phase 0: `sdkconfig.defaults`
sets the six `CONFIG_SPIRAM*` lines (octal, 80 MHz, `IGNORE_NOTFOUND`), every
persisted `sdkconfig.<env>` mirrors them, and `HAL_Init()` logs the heap
(`PSRAM: total=... KB`; the Phase 0 bench gate **passed on the ES3C40P rig**
2026-12-17, `serial-logs/boot-COM11-20261217-171009.log`; the **V4 unit's** own
`PSRAM: total=8192 KB` line is the one sub-item still open — [STATUS.md](STATUS.md)
"Open item — V4-unit PSRAM confirmation") --
see [LVGL_MIGRATION_PLAN.md](LVGL_MIGRATION_PLAN.md). Nothing allocates from the
PSRAM heap yet: `MALLOC_CAP_DMA` (the display scratch) still resolves to
internal SRAM, so no code may assume a PSRAM allocation has a consumer until a
phase owns a bench run. §1.1 keeps the 2026-12-12 deferral record and what
reopened it; §1.2 records the pins the fitted PSRAM takes away permanently.

The one "runs on more than one board" constraint is a **platform** question,
not a BOM one: the ES3C40P test rig is a generic ESP32-S3 dev board used for
bring-up while no V4 board is on the bench ([bringup.md](bringup.md) §1).
Supporting it is a board definition, not a module choice -- and it is now a real
one. The firmware uses **board-specific pin headers selected by PlatformIO
build flags**: `components/chronolink_hal/include/pdl_pins.h` is a dispatcher
that includes `pdl_pins_v4.h` or `pdl_pins_es3c40p.h` according to the
environment's `-D BOARD_V4` / `-D BOARD_ES3C40P_RIG` in `build_flags`. Each
board header is the only place that target's pin numbers are defined, and
`board_pins.h` / `pdl_board_esp32.c` (`Architecture.md` layer 1,
[CONFIGURATION_RULES.md](CONFIGURATION_RULES.md) §3) read the resolved macros.
Board selection is a build-flag choice, never a Kconfig entry and never a
pin-map edit. Kconfig is for build-time preferences that apply to every board
(the console, `CONFIG_ESP_CONSOLE_*`; the display backend choice; the I2C
frequency `PDL_I2C_FREQ_HZ`), not for which board is being built. The header also carries the board's **capability facts**
(`PDL_HAS_*`, `PDL_BOARD_ID`, `PDL_BOARD_NAME`) -- there is no
`pdl_capabilities.h` since 2026-12-14 -- and there is no Kconfig pin menu
either (`main/Kconfig.projbuild` was deleted the same day). Both headers are
populated: the rig map comes from ES3C40P spec §4.2 / the IO-allocation
worksheet / `board_connections`, with a `-1` sentinel for every function the
rig does not have (TFT RST tied to CHIP_PU, SD CS, amp gate, status LED, RTC
INT, safe-mode button); it has **not** been verified on real rig hardware yet.
See [boards.md](boards.md) for the full multi-board model.

Consequence for the adhan path: `svc_audio`'s buffers and the libhelix decoder
state are internal RAM only. Moving them into PSRAM is a feature change with a
bench run attached (§1.1), not a tidy-up.

### 1.1 PSRAM: deliberate deferral (2026-12-12) — reopened 2026-12-17

**Not a defect.** The N16R8's 8 MB **octal** PSRAM is fitted. It was
deliberately unused from 2026-12-12 until LVGL migration Phase 0 enabled it
(2026-12-17) — the deferral record and the conditions for revisiting it are
kept below; the **current** state is the paragraph above and
[LVGL_MIGRATION_PLAN.md](LVGL_MIGRATION_PLAN.md).

- **What the module carries.** ESP32-S3-WROOM-1-**N16R8** (LCSC C2913202):
  16 MB flash + **8 MB octal PSRAM**. There is no other module variant.
- **What the build resolves.** `platformio.ini` selects `board =
  esp32-s3-devkitc-1`, and the PlatformIO 7.0.1 board manifest resolves it as
  **"Espressif ESP32-S3-DevKitC-1-N8 (8 MB QD, No PSRAM)"**
  (`~/.platformio/platforms/espressif32/boards/esp32-s3-devkitc-1.json`). Every
  build prints that name at the `PLATFORM:` line (local, git-ignored logs --
  `pio_scheduler_build.log:5` is the most recent). `board_upload.flash_size =
  16MB` corrects only the flash size -- it does not enable PSRAM. That board
  name is the one stale fact in the build, not a variant decision.
- **What the image configured until 2026-12-17.** `sdkconfig.defaults` set no
  SPIRAM symbol, so the option took its default (off), and the persisted build
  artifact `sdkconfig.single_mcu` (git-ignored; regenerated from the defaults)
  carried `# CONFIG_SPIRAM is not set` at `:1820`, inside the "ESP PSRAM" group
  that starts at `:1816`, so no PSRAM heap was linked and `esp_heap_caps` could
  never return a PSRAM block. `CONFIG_SOC_SPIRAM_SUPPORTED=y` (`:364`) is a
  SoC-capability fact, not a setting. **Since Phase 0 (2026-12-17)**
  `sdkconfig.defaults` and every persisted `sdkconfig.<env>` carry the six
  `CONFIG_SPIRAM*` lines in that group (`:1820-1825`) instead.
- **No production code allocated from it until Phase 0.** `MALLOC_CAP_SPIRAM`
  appeared nowhere under `components/` or `main/`; the only occurrence in the
  tree was the host double `gfx_font_host_tests/stubs/esp_heap_caps.h:27`. The
  one production reader today is `hal_init.c`'s boot log
  (`heap_caps_get_total_size` / `heap_caps_get_free_size` with
  `MALLOC_CAP_SPIRAM`) -- a query, not an allocation. The display path's only
  heap allocations are `heap_caps_malloc(..., MALLOC_CAP_DMA)` at
  `components/chronolink_hal/src/hal_display_st7796s.c:496` (the persistent
  fill scratch) and `:548` (the per-transfer temp in `st7796s_send_data_raw`), and
  `MALLOC_CAP_DMA` resolves to **internal SRAM** -- it would **not** be served
  from PSRAM even with `CONFIG_SPIRAM=y`. `hal_gfx.c`, `display_manager`,
  `ui_producer` and `display_faces` make no heap allocations; `font_engine.c`
  mentions `malloc` only in a comment.
- **Therefore enabling PSRAM is a feature decision, not a correctness fix.**
  What it buys is a full framebuffer, double buffering or larger assets
  (`DEFERRED_WORK.md` D3: 480x480 RGB565 is 460 KB, more than the S3's 320 KB
  of internal SRAM). **Deferred** from 2026-12-12; **taken on 2026-12-17** for
  the LVGL migration (Phase 0, `docs/LVGL_MIGRATION_PLAN.md`). The rule that
  still stands: do not move an existing internal-RAM buffer into PSRAM without
  a bench run of its own.
- **As revisited (Phase 0):** the fitted PSRAM is octal, so
  `CONFIG_SPIRAM_MODE_OCT` is the correct and unambiguous mode -- no quad mode
  and no auto-detect, the part is 8 MB octal. Phase 0 sets it with
  `CONFIG_SPIRAM_SPEED_80M` (the top OCT speed without `IDF_EXPERIMENTAL_FEATURES`),
  `CONFIG_SPIRAM_BOOT_INIT`, `CONFIG_SPIRAM_USE_MALLOC` and
  `CONFIG_SPIRAM_IGNORE_NOTFOUND` (absent chip = warning, not a boot abort),
  and leaves `SPIRAM_MALLOC_ALWAYSINTERNAL` / `SPIRAM_MALLOC_RESERVE_INTERNAL`
  at the IDF defaults. `CONFIG_SOC_MEMSPI_CORE_CLK_SHARED_WITH_PSRAM=y`
  (`sdkconfig.single_mcu:582`) couples the flash and PSRAM clocks, so the flash
  mode/speed (DIO, 80 MHz today), the 16 MB size override and the panel's
  20 MHz SPI clock are re-validated together on the bench as the Phase 0 gate.
  No allocation policy may assume 8 MB until that run passes.
- **Pins.** The fitted PSRAM occupies IO35/36/37 whether or not firmware enables
  it; §1.2 widens the blanket prohibition to IO33-IO37 (IO33/IO34 have no module
  pad at all) and reserves IO39-IO42 for the DNI J3 header.

### 1.2 IO33-IO37 and IO39-IO42 are never available

The N16R8's octal PSRAM is wired to **IO33-IO37** inside the module (Espressif's
module datasheet lists GPIO33-GPIO37 as connected to the integrated flash/PSRAM
on octal-PSRAM variants, "not recommended for other uses"; the S3 IO_MUX assigns
that whole span to the octal bus, SPIIO4-SPIIO7 + SPIDQS). PSRAM being disabled
in firmware does **not** free any of those pads: the wiring is in the module, not
in `sdkconfig`. The two sub-cases differ in why:

- **IO35/36/37** carry the fitted PSRAM's own data/termination lines, so the
  pads are occupied by the part rather than by firmware.
- **IO33/IO34** are additionally **not broken out at all** -- the WROOM-1 pin
  list has no pad for them, so they cannot be reached even with a module rework.

There is no PSRAM-less part on this board on which they would become usable, so
the prohibition is unconditional -- not "usable only on a no-PSRAM part". Keep
them out of `pdl_pins_v4.h`, out of every Kconfig pin list and off the PCB netlist.

**IO39-IO42 are reserved for J3** (`JTAG_01x06`, **DNI**), reached through
**R16-R19 (100 R)**. The ESP32-S3 also exposes JTAG over the same native USB
used for the console (§1.3), so a fitted J3 is redundant -- and firmware must
not claim these four pads for a function, or a populated J3 plus probe would
contend with it. Keep them out of `pdl_pins_v4.h` and every Kconfig pin list too.

### 1.3 Serial and debug connectors

Three connectors exist on the V4 PCB and **exactly one is populated**.

| Ref | Part | State | Signals | Notes |
|---|---|---|---|---|
| J1 | USB-C 16P | **fitted** | D+/D-, CC1/CC2 | CC1/CC2 are pulled to GND through **R1/R2 (5.1 kR)** each -- the sink advertisement. D+/D- reach **IO20 / IO19** through **U1** |
| J2 | `UART_01x04` | **DNI** | IO44 (RX) / IO43 (TX) | No bridge feeds it. Using it requires populating J2 **and** an external USB-TTL adapter |
| J3 | `JTAG_01x06` | **DNI** | IO39-IO42 | Through **R16-R19 (100 R)**. Optional: the SoC exposes JTAG on native USB as well (§1.2) |

U1 is a **TPD2EUSB30A** -- a low-capacitance TVS array for ESD protection, and
**only** that. It is **not** a USB-UART bridge, so nothing translates USB traffic
to a UART: D+/D- are the SoC's own USB PHY pins (TRM 4.1 / 4.5), which is why
the console and JTAG both appear as a native USB device.

**Consequence: USB-Serial-JTAG on IO19/IO20 is the only populated serial path.**
Every serial function -- console output, log capture, flashing, debugging --
leaves the board through J1. J2 is not a fallback unless it is populated and a
USB-TTL adapter is wired in, and J3 is not needed for JTAG because the same port
is already on J1.

---

## 2. Audio chain (MAX98357A)

I2S pins (authoritative source: `pdl_pins_v4.h`, reached through the
`pdl_pins.h` dispatcher):

| Signal | Pin | Notes |
|---|---|---|
| `PDL_PIN_I2S_BCLK` | 47 | bit clock |
| `PDL_PIN_I2S_WS` | 48 | LRCLK / word select |
| `PDL_PIN_I2S_DOUT` | 21 | data into the amplifier |
| `PDL_PIN_AUDIO_SD_MODE` | **2** | GPIO2 through R27 (56K 1%) into the R15 (10 kR) pull-down: high = running (0.46V typ, (L/2 + R/2)), low = shutdown (0.6 uA) |

GPIO1 is **not** SD_MODE on this board: it drives the WS2812B night lamp
through R26 (100 R) as `PDL_PIN_WS2812B_DIN`, and GPIO3/GPIO5 are the FT6336U
touch reset/interrupt (`PDL_PIN_TOUCH_RST` / `PDL_PIN_TOUCH_INT`). The final
PCB moved SD_MODE from the pre-final revision's GPIO1 to GPIO2. Full pin map:
`docs/hal.md` §4.

The channel is configured 16-bit, **mono**, 44.1 kHz, Philips standard
(`I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(..., I2S_SLOT_MODE_MONO)`). `slot_mask` is
never written in firmware, and on ESP32-S3 the macro's target-guarded `#else`
arm sets `slot_mask = I2S_STD_SLOT_BOTH` (the `I2S_STD_SLOT_LEFT` ternary is
the ESP32/ESP32-S2 branch). The driver's copy-mono path
(`is_copy_mono` -> `i2s_ll_tx_enable_mono_mode`) then sets
`tx_mono = tx_chan_equal = 1`, so the **TX peripheral duplicates the mono
sample into both slots**. The amplifier is strapped for (L/2 + R/2) (see the
strap paragraph below), so both halves of the sum carry the same sample and the
output is at full level — there is no single-slot loss as built. Requirement
was "left or both", so this is compliant. (`docs/audio-adhan-design.md` §4.1
records the earlier "LEFT slot only" report as a wrong-target read.)

**SD_MODE strap.** **GPIO2 drives SD_MODE (U7 pin 4) through R27 (56K 1%),
and R15 (10 kR) pulls the SD_MODE node directly to GND on the amplifier side of
R27**; **R21 (0R to +3V3, a bench-only strap that hard-enables the amplifier
in left mode) is DNP**. So the amplifier is in hardware shutdown (0.6 uA,
high-Z outputs) whenever firmware is not driving the pin. Firmware drives it:
`pdl_board_init()` sets GPIO2 as an output and drives it **low** (silent
boot), and `HAL_Audio_AmpSetEnabled()` drives it high per playback.

The divider is **R27 : (R15 || internal R_PD)**, with R15 on the amp side of
R27 -- if R15 sat on the GPIO side, the only pull-down left on the SD_MODE node
would be the amplifier's own R_PD and 3.3V x 100/(56+100) = 2.12V would be the
**left** channel strap (> 1.4V), not the summed window. As built, GPIO2 high
puts **0.46V typ** on SD_MODE -- **0.428-0.495V worst case** over VDDIO +/-5%,
the amplifier's internal R_PD (92-108k) in parallel with R15, and the +/-1%
R27/R15 pair. That sits inside the **guaranteed** (L/2 + R/2) window from the
datasheet EC table (0.355V B0 max < V(SD_MODE) < 0.65V B1 min), not merely the
typical 0.16-0.77V trip points. Channel selection is therefore fixed in
hardware and does not depend on `slot_mask` -- and today it costs nothing,
because the S3 TX peripheral drives **both** slots with the same mono sample
(paragraph above), so (L/2 + R/2) reproduces it at full level. **Conditional:**
summed mode would cost 6 dB only if `slot_mask` were ever set explicitly to a
single slot. The software ceiling is a separate matter and now a board fact:
`AUDIO_VOLUME_MAX_Q15` in the audio HAL is derived from `PDL_AUDIO_GAIN_DB`
(Q15 **19074** / -4.7 dBFS at 12 dB, **13503** / -7.7 dBFS at 15 dB; a strap
with no row is an `#error`) -- see `docs/audio-adhan-design.md` §3.1 and the
"Audio software volume" section of `docs/hal.md`.

**Gain strap.** Gain is set by **JP1** (`SolderJumper_3_Bridged12`), not by
firmware: the default strap (1-2 bridged) is **12 dB**; moving the blob to 2-3
gives 15 dB. `PDL_AUDIO_GAIN_DB` in `pdl_pins_v4.h` records the fitted default
and is read by the audio HAL, which turns it into that software ceiling.

### 2.1 Firmware SD_MODE control (implemented)

1. `components/chronolink_hal/include/pdl_pins_v4.h` (via the `pdl_pins.h`
   dispatcher) defines `PDL_PIN_AUDIO_SD_MODE 2`. **This is the only pin source**;
   `docs/hal.md` §4, `pdl_board_esp32.c`'s pin dump and this section follow it.
2. `pdl_board_init()` (`pdl_board_esp32.c`) configures GPIO2 as an output and
   drives it low before anything else touches audio. It also validates the pin
   as output-capable and includes it in the `PINDBG` dump. A `gpio_config()`
   failure here is logged and **not** fatal: the clock still has to keep time,
   and the failure reappears as class 3a'/3a at the first adhan
   (`audio_output_start()` false).
3. `HAL_Audio_AmpSetEnabled(bool)` (`hal_audio_max98357a.c`) is the only writer
   of the pin after board init. Services reach the amplifier through
   `HAL_Audio_OutputStart()` / `HAL_Audio_OutputStop()` (HIL
   `audio_output_start()` / `audio_output_stop()`), which own the
   enable-before-clocks order. The HIL has no wrapper for the raw setter any
   more (`audio_amp_set_enabled()` had zero callers and was removed 2026-12-23).
   It keeps `s_amp_enabled` so nothing can disable an
   amplifier it did not enable.
4. Wait **>= 10 ms** after releasing shutdown before the first sample: the
   MAX98357A tON is 7-7.5 ms (datasheet EC table), and before that the
   amplifier is not fully out of shutdown, so the adhan's attack would be
   truncated. This is `HAL_AUDIO_AMP_TON_GUARD_MS` inside the enable call, i.e.
   before any channel exists. The call is idempotent, so `HAL_Audio_Init()`'s
   internal enable adds no second wait. The guard is ours by choice, not a
   hard datasheet sequencing rule: at our BCLK (1.4112 MHz = 44.1 kHz x 32) the
   datasheet's click-and-pop section says clock/SD_MODE sequencing does not
   affect click-and-pop; "clocks must not precede enable" belongs to the
   256 kHz BCLK mode, which this build does not use.
5. Shutdown order at the end of a playback: silence flush -> drive SD_MODE low ->
   delete the I2S channel (`svc_audio`, design §4.5).

### 2.2 Clock-stop order

"Never remove LRCLK while BCLK is still running." `HAL_Audio_Deinit()` disables
and deletes the I2S channel, which stops both clocks together, and `svc_audio`
writes >= 2048 digital-zero samples through `audio_play_pcm()` and then drives
SD_MODE low before the channel is touched, so SDIN is already zero when the
clocks stop. Stopping BCLK puts the amplifier into automatic standby with
high-Z outputs (340-400 uA); driving SD_MODE low then takes it to shutdown
(0.6 uA), which is the state the device idles in. Idle hiss is impossible by
construction either way — it is the amplifier that is off, not merely the data
that is zero.

The strength of these rules is not uniform. ONLY the clock/SD_MODE order is a
preference: Click-and-Pop (p28) says click-and-pop is "unaffected by power-up
or power-down sequencing" at our BCLK (1.4112 MHz = 44.1 kHz x 32), and the
"clocks cannot be applied before the part is enabled" requirement is item 1 of
the BCLK = 256 kHz list (p18), which this build does not use. The
LRCLK-while-BCLK rule above remains a prohibition (LRCLK Polarity p16, repeated
I2S/LJ Mode p19), satisfied by `HAL_Audio_Deinit()` stopping both clocks from
one channel disable. Ramping SDIN down before power-down is a recommendation
(Click-and-Pop p28), honoured by `svc_audio`'s `silence_flush()`. The one free
teardown choice is amp-off before channel-delete: stopping the clocks with
SD_MODE still high merely enters standby (340-400 uA, outputs high-Z), so the
conservative order is kept regardless.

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

**One LED, not a strip (TRM 4.5).** The board carries a **single** WS2812B,
**LED1**; its `DOUT` is **NC**, so a chain is physically impossible on this PCB
-- there is no far end. The firmware default is `HIL_NIGHTLAMP_LED_COUNT` =
**1** (`components/hil/include/led_api.h:26`), so one frame is a single 24-bit
pixel: three bytes on the wire, describing exactly the fitted hardware. The
ES3C40P rig environments set the same value explicitly (`-D
HIL_NIGHTLAMP_LED_COUNT=1`, `platformio.ini`), matching the single fitted
pixel on the rig (DIN on GPIO42). It stays an `#ifndef` default, so a strip
clipped onto a rig or a future board that routes `DOUT` overrides it with
`-DHIL_NIGHTLAMP_LED_COUNT=n` plus a rebuild. `main/main.c`'s "whole lamp"
wording is about the HIL's broadcast policy, not about the fitted count.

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
   `HIL_NIGHTLAMP_LED_COUNT` LEDs (default 1 -- the single fitted LED1, so a
   frame is 3 bytes; override with `-DHIL_NIGHTLAMP_LED_COUNT=n` for a strip
   clipped onto the rig). The frame buffer is static, because
   `rmt_transmit()` rejects payloads outside internal RAM.
5. The lamp stays dark until the first valid frame: `pdl_board_init()` drives
   only GPIO2 (SD_MODE) and leaves GPIO1 as an undriven input, and a WS2812B
   latches a level only after a reset pulse. The 300 us latch after every frame
   is what commits the colour.

**Unverified on hardware:** WS2812B `VIH` is specified around 0.7·VDD (3.5 V at
a 5 V supply), above the ESP32-S3's 3.3 V logic high. The parts used on this
build switch well below that threshold and the 100 R series resistor keeps the
edge clean, but the first lamp test must confirm it. A wrong colour or flicker
on LED1 is a level-shift question, not a firmware one. (A strip clipped onto the
rig adds a far-end question on top; the V4 board has one LED and no chain.)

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
| `PDL_PIN_TOUCH_INT` | 5 | active-low interrupt, open drain on the controller. Plain GPIO, no strapping role |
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
   (GPIO5) is unused: the HIL does not expose the level read, so the service is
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
pin stay here (§6 for the panel, §4 for the lamp on `PDL_PIN_WS2812B_DIN`,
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

---

## 7. RTC (DS3231SN, U6)

The board fits a **DS3231SN** (TRM 4.3 / U6): the **±2 ppm** grade, about
**63 s per year** worst case. It is **not** the DS3231M (±5 ppm, about 158 s per
year). Those are different orderable parts, so a BOM substitution to the M grade
would roughly double the uncorrected drift -- BOM-relevant, not cosmetic. The
hourly `svc_time` correction hides either grade while the network is up; the
grade decides how well the clock holds time with no NTP.

Driver naming (code wins; rename queued in a later PR): the HAL driver is
`components/chronolink_hal/src/hal_rtc_ds3231m.c`, its symbols are `DS3231M_*`
and `PDL_HAS_RTC_DS3231M`, its log tag is `HAL_RTC`, and its log strings read
`DS3231M ready` / `DS3231M not detected at 0x68`. Those names describe the
driver, not the fitted part; they do not change the DS3231SN above.

