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

## 2. Audio chain

The rest of §2 (§2.1, §2.2) is the **V4** chain (MAX98357A). The rig is a
different chain -- ES8311 codec into an amplifier -- and is documented
separately in **§2.3**.

V4 I2S pins (authoritative source: `pdl_pins_v4.h`, reached through the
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

### 2.1 Firmware SD_MODE control (V4, implemented)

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

### 2.2 Clock-stop order (V4)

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
> Confirm against the schematic before relying on them. (They are not the rig's
> R24/R25 below -- different board, different schematic sheet.)

### 2.3 ES3C40P rig audio chain (ES8311 codec -> amplifier)

The rig is a **different** audio chain from the V4: an ES8311 codec into an
FM8002E amplifier. Both are driven by `hal_audio_es8311.c` since 2026-12-24
(branch `feat/audio-es8311-backend`; the rig's `PDL_AUDIO_BACKEND_ES8311`), which
replaced the `PDL_AUDIO_BACKEND_NONE` / `hal_audio_none.c` honest stub the rig
carried while neither chip had a driver -- that file is deleted. Sources named
per fact: the LCDWiki `4.0inch_ESP32-S3_Display` page, the ES3C40P user manual
(section numbers as cited), the board schematic, the **FM8002E datasheet**
(gain, power, wake time, coupling caps) and the **ES8311 datasheet** (DAC
output level, register traps, clock manager).

**THE CODEC SEQUENCE IS THE VENDOR'S SINCE 2026-12-26.** The hand-rolled
register table (park + reset hold, a clock manager derived for MCLK = 256 x fs,
the two-stage VMID charge, a read-back proof of every byte written, the asserted
trap bytes and the percent -> `0x32` mapping) is **REMOVED** -- it never
produced sound on the rig. The ES8311 is driven by **espressif/esp_codec_dev**
(1.x, a managed component: `components/chronolink_hal/idf_component.yml`), the
same stack a working project on the **identical board** runs -- same ES8311,
same FM8002E, same pins, same I2C address:

> <https://github.com/rooyster/es3c40p-rtsp-viewer/blob/main/main/audio.c>

`hal_audio_es8311.c` now owns only the parts the vendor does not: the I2S
channel and its pins, the chip-id probe, the FM8002E gate with its `T_D` wait,
the chunking / cooperative stop of a mono buffer, the volume percentage call and
the bring-up / teardown order. Everything about the codec's registers is the
vendor driver's (`es8311_codec_new` / `esp_codec_dev_open` /
`esp_codec_dev_write` / `esp_codec_dev_set_out_vol` / `esp_codec_dev_close`).
Two deliberate differences from the reference are recorded at the end of this
section (the `pa_pin` and `ctrl_if` decisions).

| Signal | GPIO | Source / note |
|---|---|---|
| Amp enable (`/SHUTDOWN`) | **1** | LCDWiki *ESP32 Pin Parameters*: amp enable, **ACTIVE LOW**. Manual §3.2 item 4 (p12): "SHUTDOWN ... 低电平使能，默认状态为高电平" -- **LOW enables, HIGH is shutdown**, and HIGH is the part's default state. R26 pulls the net up, so the amplifier is **disabled at boot** while firmware leaves GPIO1 alone. `PDL_PIN_AUDIO_AMP_EN` (GPIO1, ACTIVE LOW, golden assert in the board header); the driver drives it LOW to enable, and `PDL_PIN_AUDIO_SD_MODE` stays the `-1` sentinel because the MAX98357A driver models active-HIGH SD_MODE (wrong polarity for this part) |
| I2S MCLK | **4** | LCDWiki pin table. `PDL_PIN_I2S_MCLK`, read by `hal_audio_es8311.c`; the driver creates the channel itself (`i2s_new_channel` + `i2s_channel_init_std_mode`) with `mclk = 4` and `mclk_multiple = 256` (`MCLK = 256 x fs = 11 289 600 Hz`), the ratio the vendor's coefficient table has a row for at 44.1 kHz |
| I2S BCLK | 5 | `PDL_PIN_I2S_BCLK` |
| I2S DOUT | **8** | `PDL_PIN_I2S_DOUT` -- ESP32 TX -> ES8311 **DSDIN** (the codec's DAC data IN). Fixed 2026-12-26: the manual's "I2S_DI = 8" is named from the codec's side (direction note below) |
| I2S WS (LRCLK) | 7 | `PDL_PIN_I2S_WS`; **high = right channel** |
| I2S DIN | **6** | `PDL_PIN_I2S_DIN` -- ES8311 **ASDOUT** (the codec's mic ADC data OUT), the manual's codec-side "I2S_DO = 6"; **unused** in this firmware (playback only, the driver passes `I2S_GPIO_UNUSED`) |
| I2C SCL / SDA | 15 / 16 | `PDL_PIN_I2C_SCL` / `PDL_PIN_I2C_SDA` (the shared bus, §5) |

**DOUT / DIN direction (2026-12-26).** The ES3C40P manual's I2S_DO = 6 /
I2S_DI = 8 are named from the **ES8311's** perspective: the codec's data
output (ASDOUT, mic ADC) lands on ESP32 GPIO6 and its data input (DSDIN, DAC
data) on ESP32 GPIO8, so the ESP32 **transmits on GPIO8** and would receive on
GPIO6. Authority: LCDWiki's own xiaozhi package, `board quandong-s3-dev/config.h`
(`AUDIO_I2S_GPIO_DOUT = 8`, `AUDIO_I2S_GPIO_DIN = 6`, identical in v1.7.6 /
v2.0.2 / v2.1.0), corroborated by the LCDWiki ES3C40P page and ESP-IDF issue
19052 comment 18 (the identical silence symptom, fixed by the swap).
Counter-evidence on record so it is not re-litigated blind:
rooyster/es3c40p-rtsp-viewer `board_pins.h` uses DOUT = 6 / DIN = 8.
**The acceptance gate for this change is SOUND AT BOOT on the rig, not a green
suite**: with the pair swapped the ESP32 TX feeds the codec's data output pin
and the codec's data input is undriven -- silence with no error anywhere.

**Slot layout (2026-12-26).** The channel is 16-bit Philips slots with
`slot_mode = I2S_SLOT_MODE_MONO`, 44.1 kHz, MCLK = 256 x fs, `auto_clear` on --
the reference's configuration. The firmware's PCM is mono (the MP3 path
downmixes) and stays mono end to end: `esp_codec_dev_write()` takes the mono
buffer unchanged and the vendor data interface narrows a 1-channel stream to
the **LEFT** slot, which is the one `0x09` `SDP_IN_SEL` = 0 feeds the DAC from.
There is no STEREO-slot arrangement on this board, so neither `hal_audio_i2s.c`
nor its mono contract is touched for it: the rig creates its own channel and the
helper stays V4-only. The V4 MAX98357A keeps MONO slots, where the ESP32-S3 TX
peripheral repeats the active slot on the inactive one.

**Bring-up order the driver implements** (`HAL_Audio_Init()`, which
`HAL_Audio_OutputStart()` is): I2S channel + MCLK up (16-bit MONO slots,
44.1 kHz, 256 x fs, pins from the PDL, `din` unused) -> liveness probe (`0xFD` =
`0x83`, `0xFE` = `0x11`; a mismatch is `HAL_ERR_DEV` and the vendor stack is
**never created**, so not one register of its sequence is written) ->
`es8311_codec_new()` (the vendor's power-up and clock sequence), the I2S data
interface, `esp_codec_dev_new()` -> `esp_codec_dev_open()` (16-bit, 1 channel,
44.1 kHz: the channel is enabled, the codec enabled and its DAC unmuted) ->
the init level armed (`esp_codec_dev_set_out_vol(80)`, the reference-proven
level) while the amplifier is still in shutdown -> drive the amp enable
**LOW** -> wait `T_D` (>= 100 ms;
120 ms used). Teardown is the reverse: mute the DAC
(`esp_codec_dev_set_out_mute(true)`), amp enable **HIGH**,
`esp_codec_dev_close()` (which also disables the channel), free the vendor
objects, delete the channel handle. Volume is the hardware DAC register `0x32`
(below), written by the vendor driver: 0 % also sets the `0x31` mute bits (the
vendor's `0x32` floor is `0x00` = -95.5 dB, not silence), 1..100 % is handed to
`esp_codec_dev_set_out_vol()` unchanged and clamped at 100, and `play()` passes
the samples through **untouched** (the opposite of the V4 software-volume
path).

- **Codec: ES8311 at I2C `0x18`** (manual §3.2 item 16, p20), on the **same
  I2C0 bus** as the FT6336U touch controller at **`0x38`** (manual §3.2 item 3,
  p11). The bus is owned by `hal_i2c_esp32.c`, not by either client:
  `HAL_I2C_Init()` is already idempotent (`i2c_ready` guard, mutex created
  once, `ESP_ERR_INVALID_STATE` treated as ready) and every `HAL_I2C_Read()` /
  `HAL_I2C_Write()` calls it lazily (`hal_i2c_esp32.c:230`, `:255`).
  The eager callers today are the boot path (`hal_init.c:118`, non-fatal: "continuing
  without RTC/sensors") and `HAL_TOUCH_Init()` (`hal_touch_ft6336u.c:170`). The
  codec driver must therefore use `HAL_I2C_*` and must not perform its own bus
  init -- see the OPEN design question below about who owns that init. Since
  2026-12-26 that rule covers the VENDOR codec driver too: it reaches the bus
  only through the `audio_codec_ctrl_if_t` adapter in `hal_audio_es8311.c`
  (`es8311_ctrl_read_reg` / `es8311_ctrl_write_reg` -> `HAL_I2C_Read` /
  `HAL_I2C_Write`), so every register access it makes is still behind the HAL's
  bus mutex and error mapping.
- **Amp gain (FM8002E datasheet, 功能说明 / 桥路设置 -- the BTL output stage):**
  **`A_VD = 2 x (Rf / Ri)`**. With the rig's **R24 = R25 = R28 = 20K**
  (schematic PDF), `Rf / Ri = 20K / 20K = 1`, so **`A_VD = 2` (+6 dB) -- NOT
  unity.** The typical-application diagram labels only the FIRST stage
  `AV = -1`; the bridge delivers twice the single-ended swing. The earlier
  "roughly 1:1" reading of `R28 / R24` was wrong -- it took the first-stage
  label for the whole amplifier. Manual §3.2 item 4 (reducing R24 / R25 with R28
  fixed raises the volume) is consistent with `Rf / Ri`, not with a fixed gain.
- **Amp output power -- design to 1 % THD, not the headline.** FM8002E datasheet:
  **1.1 W into 8 ohm, 1.6 W into 4 ohm at 1 % THD**; the 10 % THD / max figures
  are **1.6 W / 2.4 W**. The manual's **1.5 W into 8 ohm / 2 W into 4 ohm**
  (manual §3.1 item 16, p8) are the near-10 % numbers, so a ceiling derived from
  them is a clipping ceiling. **Not 3 W** in any case -- the wiki's 3 W is the
  module supply rating, not the amplifier's output.
- **Amp enable timing:** FM8002E **`T_D` = 100 ms** (芯片唤醒时间) from
  `/SHUTDOWN` low to usable output -- **over ten times** the MAX98357A `tON` of
  7-7.5 ms the V4 driver guards for (§2.2, `HAL_AUDIO_AMP_TON_GUARD_MS` = 10 ms).
  `output_start()` must wait **>= 100 ms** after driving SHUTDOWN low before
  the first sample; use **120-150 ms** of margin,
  the datasheet gives only a typical value. In shutdown (HIGH) the part draws
  **4.2 uA**, and the datasheet **recommends** the external pull-up -- the rig
  already has it (**R26**), so HIGH at reset is the intended idle state.
- **Amp input caps -- SOURCE CONFLICT: manual prose vs schematic drawing.**
  The vendor manual, **§3.2 item 4 (p11-12)**, states "C41、C48、C49为输入耦合电容。
  C44、C45为滤波电容" (EN edition: "C41, C48, and C49 are input coupling
  capacitors. C44 and C45 are filtering capacitors"), and names U6 as the
  **FM8002E**. Every page number in this section is the **中文版** (21 pp,
  CR2025-MI6874); the English edition (24 pp, CR2025-MI6875) prints the same
  sentences one page later (this item on p13). **The schematic contradicts it.**
  Read from the drawing
  (`http://www.lcdwiki.com/res/ES3C40P/4.0inch_ESP32-S3_Display_Schematic.pdf`
  -- LCDWiki "Hardware schematic diagram", Altium plot, single sheet, **not in
  this repo**): **C41 1 uF = BYPASS**, U6 pin 2 -> GND, i.e. the datasheet's
  `CB`; **C48 1 uF + C49 10 uF = VDD bulk decoupling**, pin 6 -> GND;
  **C44 / C45 0.39 uF = the input coupling caps `Ci`**; **C42 / C43 / C46 /
  C47** are the RC compensation around the **R24 / R25 / R28** gain network.
  **Recovery method, so this can be re-verified:** the PDF is encrypted with an
  empty user password, and the connectivity above was obtained by extracting
  the plot's vector line segments and tracing wire contiguity around U6 plus
  the component pin-number labels -- **a geometry trace of the drawing, NOT a
  parsed netlist**. Treat it as a strong reading, not a machine-checked one;
  re-trace (or buzz the board) before it gates a decision.
  **We follow the SCHEMATIC**, on two independent corroborations: it reproduces
  the FM8002E typical application exactly (`Ci` 0.39 uF, `CB` 1.0 uF, supply
  bulk -- the datasheet recommends Ci 0.1-0.39 uF with CB 1 uF), and its pin
  numbering matches the datasheet pin table (1 SHUTDOWN, 2 BYPASS, 3 +IN,
  4 -IN, 5 VO1, 6 VDD, 7 GND, 8 VO2) pin for pin. **The earlier pop-suspect
  bullet is WITHDRAWN:** `Ci` is *inside* the recommended 0.1-0.39 uF, so the
  oversize-coupling-cap pop premise is unsupported and no hardware pop defect
  is assumed. Pop control rests on **sequencing** -- `T_D` >= 100 ms after
  SHUTDOWN low, and the codec unmuted **before** the amp is enabled -- not on a
  hardware trait. If the rig still pops, measure it before blaming the caps.
  **U6 stays OPEN:** the schematic symbol says **SC8002B**, the manual (and the
  wiki) say **FM8002E**; documents do not settle it, the board marking does.
- **Audio rail:** a separate audio LDO, **ME6217C33M5G, 800 mA** (manual §3.1
  item 11).
- **ES8311 DAC volume:** register **`0x32`**, **-95.5 dB to +32 dB in 0.5 dB
  steps**; `0xBF` = 0 dB, `0xBE` = -0.5 dB, `0x00` = -95.5 dB (the reset
  default). Mute bits live in **`0x31`**; DRC in **`0x33` / `0x34`**. Formula:
  `reg = (dB + 95.5) * 2`.
- **ES8311 full-scale analog output:** **AVDD / 3.3 Vrms** (ES8311 datasheet
  §7, "DAC Analog Output") -> **1.0 Vrms at AVDD 3.3 V**. The table does not say
  whether that is per pin or differential -- **that is the remaining ambiguity**,
  and it is the one assumption the provisional ceiling below turns on.
- **What the vendor driver writes, and what the hand-rolled table had chosen
  differently (2026-12-26).** The traps below were the hand-rolled driver's; they
  are **no longer asserted anywhere**, because the writes are the vendor's. They
  are kept here as the record of what CHANGED, and the last one is a correction
  of a conclusion this document used to state:
  - **`SDP_IN_WL` (`0x09` bits 4:2) defaults to 24-bit**, so 16-bit I2S needs
    `WL = 3`. The vendor driver sets it per stream in `es8311_set_bits_per_sample`
    (called from `es8311_set_fs` at `esp_codec_dev_open`, 16-bit from our
    `fs.bits_per_sample`) -- same value the hand-rolled table wrote (`0x0C`),
    reached a different way.
  - **`DRC_EN` (`0x34` bit 7)**: the hand-rolled table wrote `0x34 = 0x00` to
    keep it 0. The vendor driver does **not write `0x34` at all** -- it relies on
    the reset default (`0x00`). Untested-by-us, untested-by-them; watch it if the
    volume slider is ever suspected.
  - **`HPSW` (`0x13` bit 4) -- the hand-rolled "trap 3" was WRONG.** That table
    wrote `0x13 = 0x00` on the reasoning that `HPSW = 1` feeds only the headphone
    driver and silences the line-out pins the FM8002E sits on. **The vendor
    driver writes `0x13 = 0x10`** (`es8311_open`), and the reference on the
    identical board runs the vendor driver unmodified -- so `0x10` is what a
    working ES3C40P build uses, and the `0x00` this tree insisted on is the most
    likely reason the hand-rolled sequence was silent. `0x13 = 0x10` stands until
    a bench measurement says otherwise; the `0x00` hypothesis is withdrawn.
  - **`0x0D` analog power-up:** the hand-rolled two-stage VMID charge
    (`0x37` -> 100 ms -> `0x36`) is the vendor's `es8311_start` value **`0x01`**
    now (no two stages, no explicit wait). `0x12` is written `0x00` in DAC mode
    (the hand-rolled table used `0x01`); `0x14` is written `0x1A` (capture-path
    value the hand-rolled table deliberately overwrote with `0x00`); `0x0C` is
    written `0x00`; `0x44` (GPIO) is written twice plus `0x58` for the internal
    reference. All of that is the vendor's, including the parts this document
    once recorded as "deliberately not written".
  - **Liveness probe: `0xFD` = `0x83`, `0xFE` = `0x11`.** Read both **before**
    the vendor stack is created: that is what separates "codec not answering"
    from "codec answering with the wrong settings". **The vendor driver does
    NOT probe**: `es8311_open()` reads `0x0D`, writes its sequence and reports
    success on anything that ACKs at `0x18` (`"Work in Slave mode"`). This is
    the one codec-side check that stayed in `hal_audio_es8311.c`, and the host
    suite pins that a mismatched id means the vendor stack is never created.
- **Bench supply:** the wiki rates the module **600 mA / 3 W** with display +
  speaker + charging; manual §3.3 warns about Type-C cable current limits.

**THE CEILING IS THE VENDOR'S HARDWARE-GAIN TERM SINCE 2026-12-26 -- PROVISIONAL,
an assumption set, not an answer.** `es8311_codec_cfg_t.hw_gain` is set to
**`pa_voltage = 5.0 V`** (the FM8002E rail) and **`codec_dac_voltage = 3.3 V`**
(AVDD), `pa_gain = 0`. The vendor turns that into
`hw_gain = 20 log10(3.3 / 5.0) = -3.6 dB` (`esp_codec_dev_col_calc_hw_gain`) and
subtracts it from the requested level in `es8311_set_vol`, so:
**100 % = 0 dB requested -> +3.6 dB on the DAC -> `0x32` = `0xC6` (198)**,
0 % = `0x00` (-95.5 dB, plus the mute bits for real silence), linear in dB
between (0.5 dB per register step; `esp_codec_dev`'s curve is -50 dB .. 0 dB).
The old hand-derived **-4.0 dB / `0xB7`** ceiling is **superseded** -- it was a
software cap the hand-rolled driver applied, and with the vendor stack 100 %
lands **7.6 dB above** it.

That is not 7.6 dB more sound: `0x32` is a *requested* DAC gain, and the ES8311
saturates at its own full-scale output (~1.0 Vrms, AVDD/3.3), so what 100 %
really means is "drive the DAC into its limit and let the analog stage clip".
The electrical basis of the old figure still bounds what the SPEAKER may see --
full scale **1.0 Vrms per pin -> 2.0 Vrms differential** (the ambiguity above),
**`A_VD = 2`**, **4 ohm** on JP3: 1.6 W into 4 ohm at 1 % THD needs
`sqrt(1.6 x 4) = 2.53 Vrms` at the load -> `2.53 / 2 = 1.27 Vrms` from the codec
-> `20 log10(1.27 / 2.0) = -4.0 dB` -> `0x32` = `0xB7`. At 8 ohm (1.1 W) the
need is only **-2.6 dB**. **The 1.1 W / 1.6 W figures are 标准值 (typical): the
datasheet gives no MIN output power.** So the open question is a *measurement*:
at 100 % (`0xC6`) does the rig's speaker stay inside its rated power and the
FM8002E inside 1 % THD? If not, cap it in software -- a percentage ceiling in
`HAL_Audio_SetVolume` or a `esp_codec_dev_set_vol_curve` on the device. **Marked
PROVISIONAL pending the U6 marking** (SC8002B vs FM8002E -- every amp number
here is the FM8002E's), **the JP3 impedance** and **a bench measurement at
100 %**. Until that measurement, `HAL_Audio_Init()` arms **80 %**
(`ES8311_VOL_INIT_PCT`) -- the reference project's own level on the identical
board, reference-proven -- and 100 % stays the API clamp ceiling
(`ES8311_VOL_CEIL_PCT`), which maps to ~+3.6 dB via `hw_gain{5.0, 3.3}`,
7.6 dB above the old -4.0 dB ceiling and unverified against the FM8002E rail.

**OPEN, bench -- these still gate the rig ceiling (the provisional figure above
is an assumption set, not a closure):**

1. The schematic labels **U6 as SC8002B**, while the manual (§3.2 item 4, p12:
   "U6 为 FM8002E 音频功放 IC") and the wiki say **FM8002E**.
   Different parts, different power ratings, and **every amp number in this
   section is the FM8002E's**. **Documents do not settle it** -- read the
   marking on the actual board.
2. **Speaker impedance on JP3** (4 or 8 ohm) -- decides 1.6 W vs 1.1 W at 1 %
   THD and whether the 4 ohm or the 8 ohm case sets the ceiling.
3. **ES8311 full-scale analog output: per pin or differential?** The DS value
   is now known (AVDD / 3.3 Vrms -> 1.0 Vrms); the ambiguity is a factor of two
   in the ceiling. Confirm with a scope, codec at 0 dB.

**OPEN, design -- the ES8311 PR landed the driver; these two questions are still
open (it follows the lazy path):**

- **Who owns the I2C0 bus init.** `hal_i2c_esp32.c` should own it -- the HAL owns
  the bus, the FT6336U and the ES8311 are both clients, and neither client may
  make audio depend on touch having initialised first (that is backwards
  layering: a disabled or absent touch panel must not cost the speaker). Today
  the HAL is already idempotent and lazily self-initialising from every
  `HAL_I2C_Read()` / `HAL_I2C_Write()`, with two eager callers (boot at
  `hal_init.c:118`, touch at `hal_touch_ft6336u.c:170`) -- so the codec can be
  written against it without any touch dependency, but "lazy init on first
  transfer" versus "one explicit init at boot" (already true in `hal_init.c`) is
  still undecided, and a third caller has to fit whichever answer is chosen.
  What the landed driver does: every register access goes through
  `HAL_I2C_Write()` / `HAL_I2C_Read()` and it **never calls `HAL_I2C_Init()`**
  (the host suite asserts that call count stays zero), so the codec rides the
  lazy path and has no touch dependency; it does not re-init the bus, per A8.
  Since 2026-12-26 the register accesses are the vendor driver's and reach the
  HAL through the control adapter described above, which preserves both
  properties (no `HAL_I2C_Init()`, one route through the HAL's bus).
- **What happens to audio when touch fails.** The latch is narrow today:
  `i2c_disabled` is set **only** by pin validation (`hal_i2c_esp32.c:95-97`), so
  a bad pin configuration disables the bus for everyone -- including the codec
  and the RTC -- until reboot, while a failed `param_config()` /
  `driver_install()` (`:118-131`) is NOT latched and is retried on the next
  call. Both return `HAL_ERR_INIT`, so a consumer cannot tell them apart.
  Tracked as **DEFERRED_WORK A8**, which carries the two options (clear the
  latch on a successful retry, or separate config from transfer errors in the
  status codes) -- the ES8311 PR inherits that decision rather than inventing
  its own answer: any non-OK status from an I2C access fails the bring-up with
  `HAL_ERR_DEV` and nothing is left running (the channel is stopped, the
  amplifier never enabled).

**The write sequence is the vendor's now and lives in esp_codec_dev
(`device/es8311/es8311.c`: `es8311_open` + `es8311_start` +
`es8311_config_sample`), NOT in this tree.** The hand-rolled table that this
section used to list step by step (park + 5 ms reset hold, clock manager
`0x01`-`0x08` derived for MCLK = 256 x fs, `0x00` = `0x80` last so the state
machine started on a complete tree, two-stage VMID charge, `0x34` = `0x00`,
`0x32` = `0xB7`, `0x31` = `0x00`, "`0x0C` / `0x0E` / `0x0A` deliberately not
written") was **REMOVED on 2026-12-26** with its read-back proof and its
`PDL_STATIC_ASSERT`ed trap bytes. The bytes that changed with the switch are
listed in the "what the vendor driver writes" bullet above; the rest --
including the capture-path registers this section once listed as deliberately
not written -- is the vendor's business, and the vendor reference on the
identical board uses all of it.

**The host suite no longer asserts any codec register value.** It cannot: the
register sequence is not compiled into that binary. What it asserts is the
contract this tree still owns -- the codec configuration handed to
`es8311_codec_new()`, the stream handed to `esp_codec_dev_open()`, the volume
percentage handed to `esp_codec_dev_set_out_vol()`, the mono buffer handed to
`esp_codec_dev_write()`, the order of the probe / codec / open / volume / amp /
`T_D` sequence and of the teardown, the idle-stop and failure refusals, and the
control adapter's routing to `HAL_I2C_Write()` / `HAL_I2C_Read()`.

**TWO DELIBERATE DIFFERENCES FROM THE REFERENCE (2026-12-26):**

1. **`pa_pin = -1`, not GPIO1.** The reference hands the FM8002E's `/SHUTDOWN`
   to the vendor driver (`es8311_codec_cfg_t.pa_pin`, `pa_reverted = true`),
   which drives it inside `es8311_pa_power` with no `T_D` wait and *before* it
   unmutes the DAC (`es8311_enable`: `es8311_pa_power(ES_PA_ENABLE)` then
   `es8311_set_mute(false)`). This tree keeps the gate in
   `HAL_Audio_AmpSetEnabled()` -- it owns the `T_D` >= 100 ms wait and the
   "codec unmuted, then amplifier" order above, and it is a public HAL call.
   Two owners for GPIO1 is not an option, so the vendor side is off and
   `gpio_if` is `NULL`; `pa_reverted = true` stays as the recorded polarity.
2. **`ctrl_if` is a local `audio_codec_ctrl_if_t` adapter, not
   `audio_codec_new_i2c_ctrl()`.** `hal_i2c_esp32.c` owns I2C0 with the LEGACY
   IDF driver (`driver/i2c.h`): a port and a bus mutex, no
   `i2c_master_bus_handle_t`. There is therefore no bus handle to hand to the
   vendor's I2C control interface, and its alternatives were both wrong here --
   a new-driver handle would mean migrating every HAL I2C client, and
   `CONFIG_CODEC_I2C_BACKWARD_COMPATIBLE` talks to the raw port *behind* the
   HAL's mutex. The adapter (`es8311_ctrl_read_reg` / `es8311_ctrl_write_reg`)
   forwards to `HAL_I2C_Read()` / `HAL_I2C_Write()` and reports the 7-bit
   address `0x18` on port 0, so the codec has exactly one route to the bus.

Both are the kind of thing to revisit if the rig ever needs the vendor's PA
timing or a shared new-driver bus; until then they are the two places where
this tree's documented hardware rules beat the reference's configuration.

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
   X/Y to **319/479** -- the panel's own 320x480 portrait frame, measured
   2026-12-26 (the measurement is item (a) below). **A press that the clamp cuts
   still logs one `W` line per press** (`press (raw_x,raw_y) clamped to (x,y) by
   the 320x480 panel frame`): the clamp is the one place the reported coordinate
   is destroyed, so without that line a reported y of 470 and a reported y of
   319 arrive upstairs as the same 319. With the frame measured it is now a
   regression guard -- it firing in the middle of the glass means a different
   panel or a different bonding in the build, not an un-tuned rotation. The HIL
   (`components/hil/include/touch_api.h`, `hil_touch_*`) flattens the event to
   0..3 and keeps a cached finger-down flag; `touch_api.c` `_Static_assert`s
   that its `HIL_TOUCH_MAX_X/Y` pair still equals `HAL_TOUCH_MAX_X/Y`.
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
   driver: 320x480 at rotation 0/180, 480x320 at 90/270. Defaults (rotation 0,
   no mirror) are the identity mapping, so the published point is the one the
   panel reported until an installer tunes it -- **the rig's installed setting
   is rotation 1, no mirror** (measured, see below). The three settings are read
   through `svc_config` (so they persist in NVS and are on `GET`/`POST
   /api/config`) and re-read once a second by the poll task — a web write takes
   effect within ~1 s, no reboot. A `DOWN` also logs its raw -> published pair at
   **info** level (one line per press; it was `ESP_LOGD`, which
   `CONFIG_LOG_MAXIMUM_LEVEL=3` compiles out of the shipped image), which is the
   quickest way to pick the right rotation on glass. The first consumer is `ui_producer` (Slice 1 + Slice 2c,
   `night-lamp-design.md` §3.1): since 2026-12-02 it hit-tests positioned
   buttons against exactly this frame — the clock face's corner SET zone and the
   six rows of the CONTROL page — and the portal's Touch Panel card (Slice 2b)
   sets the mapping. INT
   (GPIO5) is unused: the HIL does not expose the level read, so the service is
   polled, not interrupt-driven.

**Measured on hardware, ES3C40P rig, 2026-12-26.** (a) **The module reports the
panel's native 320 x 480 portrait frame**, not the 480 x 320 the ST7796S is
driven in: `HAL_TOUCH_MAX_X/Y` and `HIL_TOUCH_MAX_X/Y` are **319 / 479**. The
evidence is the `svc_touch` DOWN pair, not the clamp line -- the clamp never
fired, because every raw coordinate the session produced was inside 479/319:

| tap on glass | `svc_touch` DOWN raw | rot 1 -> published | lands on |
|---|---|---|---|
| row 0 `Backlight +` | (53,135) | (344,53) | row 0 (y 44..76), `[+]` x 308..356 |
| row 0 `Backlight +` | (56,150) | (329,56) | row 0, `[+]` |
| row 1 `Adhan volume +` | (99,144) | (335,99) | row 1 (y 80..112), `[+]` |
| row 1 `Adhan volume +` | (98,140) | (339,98) | row 1, `[+]` |

Four independent taps on two known 48 px-wide buttons all land inside the `[+]`
column only under `display_x = 479 - raw_y`; `display_y = raw_x` puts them on
rows 0 and 1 in the order the operator tapped them (Backlight first, Adhan
volume last). So (b) is answered too: **`touch_rotation = 1`, no mirror** --
the panel frame turned a quarter turn clockwise, publishing 480 x 320. Before
the swap the menu logged all four as `-> background (btn -1, settings page)`:
the pre-fix mapping sent a tap at display x 344 to published x 135, i.e. the
empty label column. A tap at raw (0,51) -- display (428,0) under rot 1, the
top-right corner zone but 2 px left of its x0 = 430 -- did **not** open the menu,
which is consistent with the same arithmetic and is the one coordinate in the
session that cannot be checked against the header.

A `touch_rotation` of 0 or 2 on this board publishes 320 x 480 over a 480 x 320
display, so the mapping is a real board setting, not a preference. V4, whose
display keeps the panel's portrait axes, stays at rot 0.

**Still unverified on hardware:** (c) whether the module fits its own pull-up on
INT, since the driver only enables the ESP32 internal one (~45 kR), which is
fine for a short trace and weak for a long one; (d) whether a real `UP` event
ever arrives in practice (`svc_touch` handles both cases); (e) the `MOVE` rate
under load.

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

