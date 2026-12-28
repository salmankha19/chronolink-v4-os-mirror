# Hardware bring-up checklist

A bench procedure, stage by stage, for taking a ChronoLink board from "flashed
and booting" to "every peripheral proven". It is written for **two** boards:

- the **ChronoLink V4 PCB** (final revision, `chronolink-v4-hardware/`), and
- the **ES3C40P test rig** (a generic ESP32-S3 dev board used as a stand-in
  while no V4 board is on the bench).

There is no code in this document and nothing here changes behaviour. It is a
checklist: each stage has a goal, a procedure, the serial lines you should see,
pass criteria, known risks, and a result block to fill in **on the bench, with a
date**.

> **Authority.** If this document disagrees with the code, the code wins; fix
> this document. Pin numbers here are copied from the selected board header
> (`pdl_pins_v4.h` or `pdl_pins_es3c40p.h`), reached through the dispatcher
> `components/chronolink_hal/include/pdl_pins.h`; those headers are the only pin
> source (`.clinerules` "Pin sources", [boards.md](boards.md)).
> Peripheral behaviour is documented in
> [hardware.md](hardware.md), [hal.md](hal.md), [hil.md](hil.md) and
> [boot.md](boot.md); this file only sequences the bench work.

---

## 0. How to use this checklist

1. **Stages are ordered and each one is a gate.** Do not start stage N+1 on a
   board that failed stage N: a dead rail or a wedged SPI bus shows up as
   "three unrelated peripherals broken" two stages later.
2. **One board per column.** Fill the result block per board; the same stage is
   expected to pass on both, and a stage that does not apply to a board is marked
   **N/A** (stage 4 on the rig, stage 3 without a strip).
3. **A failure stops the line.** Record *what the serial log said*, not what you
   think it meant, then treat it as an open item. Do not "work around" a
   failure by editing a pin, a Kconfig default or `sdkconfig.*` — see the
   gotchas in §0.2.
4. **Write the result back.** Every stage names the `STATUS.md` matrix row(s) it
   closes and the section of `hardware.md` (or `night-lamp-design.md`) that owns
   the measured value. A stage is not finished until the value is recorded
   there — this file is the procedure, not the record.
5. **Do not re-derive.** Values already measured (RTC read/write, NVS, prayer
   maths) are marked *already verified* in the matrix; re-check them only as
   noted.

### 0.1 Building for a stage

```powershell
pio run -e single_mcu               # production-like image
pio run -e single_mcu -t upload
pio device monitor                  # the USB-Serial-JTAG COM port (V4 and rig)
```

Use the **PlatformIO-penv** core for all of these
(`$env:USERPROFILE\.platformio\penv\Scripts\pio.exe`). The system-Python core is
obsolete — do not run `python -m platformio`, and do not add `idf.py` steps to the
procedure (`.clinerules` "Project shape", [README.md](README.md) "Build quick
start").

Three environments matter here (from `platformio.ini` /
`platformio.local.ini`):

| Env | Extra flags | Use it for |
|---|---|---|
| `single_mcu` | none | every stage unless noted; this is what ships |
| `single_mcu_debug` | `-DCHRONOLINK_DEBUG_PRINT_TOKEN=1`, `-DCHRONOLINK_TEST_HOOKS=1`, `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT=1` | stage 0 on a board with no panel, stage 6 (AP passphrase + `GET /debug/ntp`), and the panel-recovery bench run (see `docs/STATUS.md`, "An absent panel is not a fault") |
| `single_mcu_test` | `-DCHRONOLINK_TEST_HOOKS=1` | `GET /debug/ntp` without the passphrase print; the panel harness is the rig's `single_mcu_rig_test` (see §0.1.1 and "Panel bring-up diagnostics" in stage 1) |

`platformio.local.ini` is **git-ignored**, so `env:single_mcu_debug` exists only
on a developer machine. `CHRONOLINK_DEBUG_PRINT_TOKEN` makes `svc_http` print
the API token and `svc_network` print the AP passphrase on the serial line; it is
compiled out entirely when undefined. `CHRONOLINK_DEBUG_FORCE_PANEL_FAULT` adds
the panel-failure injector (`HAL_GFX_InjectFailures()` plus one automatic
injection after the first frame), because an unplugged panel produces **no**
router errors and so cannot drive `display_manager`'s recovery cycle on its own;
it is compiled out the same way — no declaration, no definition, no symbol.
Never ship an image built from that env.

Console ports:

| Board | Console | Notes |
|---|---|---|
| V4 | Native USB-Serial-JTAG on IO19/20 (USB-C **J1** -> **U1** -> IO19/20; there is **no USB-UART bridge** on the board) | appears as a COM port; the baud rate is ignored by the CDC path. A reset re-enumerates the device |
| ES3C40P rig | Native USB-Serial-JTAG (GPIO19/20) | same path, same behaviour; a reset re-enumerates the device |

**Current firmware state (2026-12-12) -- resolved.** **USB-Serial-JTAG is the
primary console on both boards.** `sdkconfig.defaults` ends with
`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` (change dated 2026-12-12), which yields
`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED=y`,
`CONFIG_ESP_CONSOLE_UART_NUM=-1` and
`CONFIG_ESP_CONSOLE_ROM_SERIAL_PORT_NUM=4`. Verified in all three persisted
configs (`sdkconfig.single_mcu`, `..._debug`, `..._test`); UART is off, so ROM,
bootloader and app output all leave on the USB-C path (J1 -> U1 -> IO19/20, TRM
4.1 / 4.5) and nothing is routed to UART0 on the unpopulated J2.

- `esp_log` output (everything from `app_main` on) is visible on the
  USB-Serial-JTAG COM port, through the **primary** console;
- **ROM and second-stage bootloader output is too** -- it used to leave on UART0
  into the unpopulated J2 header.

`main/main.c` fails the build when the primary console is anything but
USB-Serial-JTAG (`#error` under `!defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)`),
so a stale persisted `sdkconfig` cannot silently produce a board with no visible
output. Do not compensate by probing J2 on a shipped board.

### 0.1.1 Multi-Board Builds (V4 and the ES3C40P rig)

The tree builds more than one hardware target from the same `src_dir`. Board
selection is a PlatformIO `build_flags` decision (`-D BOARD_V4`,
`-D BOARD_ES3C40P_RIG`) resolved by the dispatcher in
`components/chronolink_hal/include/pdl_pins.h`; each board's pins -- and since
2026-12-14 its `PDL_HAS_*` capability flags and `PDL_BOARD_ID`/`PDL_BOARD_NAME`
-- live in their own header (`pdl_pins_v4.h`, `pdl_pins_es3c40p.h`). The full
model, the board table and the "add a new board" steps are in
[boards.md](boards.md). There is no `pdl_capabilities.h` and no Kconfig pin
menu any more (`main/Kconfig.projbuild` was deleted 2026-12-14).

Pick the board by selecting its environment -- never by editing a pin, a
Kconfig default or `sdkconfig.*`:

```powershell
pio run -e single_mcu            # V4 production
pio run -e single_mcu_test       # V4 + test hooks
pio run -e single_mcu_debug      # V4 dev-only (platformio.local.ini)
pio run -e single_mcu_rig        # ES3C40P rig
pio run -e single_mcu_rig_test   # rig + test hooks
pio run -e single_mcu_rig_debug  # rig dev-only (platformio.local.ini)
```

The first lines of the boot log after the version banner name the target:
`Board: ChronoLink V4` or `Board: ES3C40P Rig` (`main/main.c` logs
`PDL_BOARD_NAME`).

**Why the rig build intentionally omits audio, SD and RTC (stage 1).** The
omissions are board facts, not missing firmware: the rig's audio chain is an
ES8311 codec feeding an FM8002E amplifier -- **driven since 2026-12-24**
(`hal_audio_es8311.c`, `PDL_AUDIO_BACKEND_ES8311`; the amp gate is
`PDL_PIN_AUDIO_AMP_EN` = GPIO1, ACTIVE LOW, owned by that driver, while
`PDL_PIN_AUDIO_SD_MODE` stays `-1` because that is the MAX98357A's pin);
the microSD slot is wired to SDMMC in 4-bit mode with no SD driver
(`PDL_PIN_SD_CS = -1`); and the RTC/sensor breakout is not fitted (all four
`PDL_HAS_*` flags are 0, `PDL_PIN_RTC_INT = -1`). The drivers that need a
sentinel pin answer `HAL_ERR_DEV` rather than driving a guessed GPIO -- see
[boards.md](boards.md) "Stage-2 Deferrals" for what unblocks each one.

In addition to the three V4-environment rows above, there are rig environments:
`single_mcu_rig` and `single_mcu_rig_test` (`platformio.ini`), plus the
dev-only `single_mcu_rig_debug` (`platformio.local.ini`). The rig pin map is
populated (2026-12-14) from ES3C40P spec §4.2 / the IO-allocation worksheet /
`board_connections`, with `-1` sentinels for the functions the rig does not
have and golden-reference asserts on every value. It has **not been verified on
a real rig yet**. The rig's `sdkconfig` is regenerated on the first build; a
stale `sdkconfig.single_mcu*` still carrying `CONFIG_BOARD_LCD_*` fails the two
asserts in `board_pins.h` -- delete it and rebuild. The rig's BOOT key is on
**GPIO0** (`PDL_PIN_SAFE_MODE`; ES3C40P spec §4.2 "Button IO0",
`board_connections.json` `"boot_active_low": 0`, IO worksheet GPIO0 = BOOT),
development/recovery only.

### 0.2 Build gotchas that will bite during bring-up

- Changing `platformio.ini` `build_flags` invalidates every object file: expect
  a 4–8 minute rebuild.
- Adding a component to `REQUIRES` in a component `CMakeLists.txt` does **not**
  trigger a CMake reconfigure. If a header appears "missing" after such an edit,
  bump the root `CMakeLists.txt` mtime and rebuild:
  `(Get-Item CMakeLists.txt).LastWriteTime = Get-Date`.
- Changing `sdkconfig.defaults` has **no effect** until `sdkconfig.single_mcu`
  (and ideally `.pio/build/single_mcu`) is deleted. The persisted file wins.
  This applies to every item in §0.3.
- Never add `-DCONFIG_*` to `build_flags`; if a build-time option is needed it
  must be a real Kconfig entry.

### 0.3 Switches you may need to flip (human, not the agent)

| Need | Where | Why |
|---|---|---|
| DEBUG log lines (`ESP_LOGD`) | `CONFIG_LOG_MAXIMUM_LEVEL=4` in `sdkconfig.single_mcu` | the persisted value is **3** (INFO), so `ESP_LOGD` is compiled out; `esp_log_level_set()` cannot bring it back at runtime. The touch `DOWN raw -> display` line is **INFO** since 2026-12-26 and does not need this |
| At least 240 MHz and a known clock | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y` in `sdkconfig.defaults`, then delete `sdkconfig.single_mcu` | the persisted file still says 160 until it is regenerated; record which is in force in stage 0 |
| A test tone instead of an MP3 | `CONFIG_AUDIO_TEST_ENABLE=y` (real Kconfig entry in `components/audio_test/Kconfig`) | bench harness only, off by default, not shipped |

---

## 1. V4 vs ES3C40P — what differs on the bench

Peripheral map for the V4 PCB vs the rig (copy of `pdl_pins_v4.h` /
`pdl_pins_es3c40p.h`, reached through `pdl_pins.h`; **the board headers win**):

| Function | V4 GPIO | Rig |
|---|---|---|
| SPI SCLK / MOSI / MISO / CS | 12 / 11 / 13 / 10 (the SPI2 IOMUX set) | 12 / 11 / 13 / 10 (same quartet) |
| TFT DC / BL | 4 / 8 | 46 / 45 (both strapping pins) |
| TFT RST | 16 | `-1` (tied to CHIP_PU — the driver uses SWRESET instead) |
| SD card CS | 9 (allocated, **no driver**) | `-1` (SDIO 4-bit, stage 2, no driver) |
| I2C SCL / SDA | 17 / 18 | 15 / 16 (the XTAL_32K_P/N pads) |
| I2S MCLK / BCLK / WS / DOUT | (none) / 47 / 48 / 21 | 4 / 5 / 7 / 6 (into the **ES8311 codec**; `hal_audio_es8311.c` since 2026-12-24) |
| Audio chain | MAX98357A, I2S + SD_MODE on GPIO2 | ESP32-S3 -I2S-> **ES8311** codec (I2C 0x18, MIC ADC in) -analog-> **FM8002E** amp -> speaker. Two different chips in series, **both** fitted (user manual §3.1 items 16/18, §3.2 items 4/16); both driven by `hal_audio_es8311.c` since 2026-12-24 (the FM8002E has no control bus: its `/SHUTDOWN` gate is the one line the driver drives) |
| MAX98357A SD_MODE | 2 | `-1` sentinel -- the FM8002E gate is `PDL_PIN_AUDIO_AMP_EN` (GPIO1, **ACTIVE LOW**: LOW enables, HIGH is shutdown, R26 pull-up holds it off at boot), driven by the ES8311 driver, not by the MAX98357A driver |
| WS2812B DIN | 1 (through R26, 100 R) | 42 |
| Touch RST / INT | 3 / 5 | 18 / 17 |
| RTC INT | 6 (input, pull-up, no consumer) | `-1` (breakout unfitted) |
| Status LED | `-1` (none) | `-1` (none) |
| BOOT / safe-mode button | 0 (development/recovery only, no firmware path reads it) | 0 — the BOOT key on GPIO0 (spec §4.2 "Button IO0", `board_connections.json` `"boot_active_low": 0`, IO worksheet GPIO0 = BOOT); "not exposed on the header" means no pin to wire, not absent |

Differences that change the *procedure*, not just the pin numbers:

| Topic | ChronoLink V4 | ES3C40P rig | Consequence for bring-up |
|---|---|---|---|
| Display reset | Dedicated `PDL_PIN_DISPLAY_RST` (GPIO16), pulsed by the driver | **None** — `BOARD_LCD_RST` is the `-1` sentinel; the panel's RESET is tied to CHIP_PU | The driver skips the GPIO pulse and, since 2026-12-14, issues a software reset (`SWRESET` 0x01 + the datasheet's 120 ms) after SPI init when `BOARD_LCD_RST < 0`. V4's GPIO pulse path is unchanged. If the rig still shows `Panel ID read failed` / a blank screen after a warm reset, power-cycle it |
| Audio | MAX98357A, I2S + SD_MODE on GPIO2 | Two chips in series, **both** fitted, **not** one substituted for the other (user manual §3.1 items 16/18, §3.2 items 4/16): ESP32-S3 -I2S (MCLK 4 / BCLK 5 / WS 7 / DOUT 8, DIN 6 unused)-> **ES8311** codec (I2C 0x18 on the shared bus, MIC ADC in) -analog-> **FM8002E** amplifier -> speaker. DOUT/DIN are the ESP32's names: the manual's I2S_DO = 6 / I2S_DI = 8 are the codec's, so the ESP32 transmits on GPIO8 (docs/hardware.md 2.3, fixed 2026-12-26). The codec's analog output feeds the amp (the FM8002E is not on the I2S bus); the FM8002E `/SHUTDOWN` is active low on GPIO1 (LOW enables, HIGH = shutdown; R26 pulls the line up, so the amplifier is disabled until something drives it low) and is driven by the ES8311 driver through `PDL_PIN_AUDIO_AMP_EN` (`PDL_PIN_AUDIO_SD_MODE` stays the `-1` sentinel -- that is the MAX98357A's active-HIGH pin) | Stage 4 on the rig is the ES8311 backend: `HAL_Audio_Init()`/`output_start()` bring I2S + MCLK up, probe the codec (`0xFD` = `0x83`, `0xFE` = `0x11`), let the vendor stack (espressif/esp_codec_dev) configure and unmute the DAC, arm 80 %, drive the amp enable LOW and wait `T_D` (>= 100 ms). `audio_test` on the rig logs `audio backend: ES8311` and prints one bring-up summary line with the vendor return codes and the amp-gate read-back (that summary is DEBUG level -- the boot line an operator reads is `ES8311 ready ...`). Do not put a GPIO in `PDL_PIN_AUDIO_SD_MODE` |
| SD storage | None used: FATFS lives on the internal `storage` partition | microSD wired to SDMMC | Ignore it. The firmware has no SD driver and must not grow one for bring-up; `/storage` is the internal FATFS partition on both boards |
| Console | Native USB-Serial-JTAG (IO19/20, USB-C J1 through U1); **no USB-UART bridge** | Native USB-Serial-JTAG (GPIO19/20) | **Same console path on both boards.** The port re-enumerates on reset, so the monitor may need reconnecting; no baud sensitivity. UART0 (IO43/44) is on **DNI J2**; **USB-Serial-JTAG is the *primary* console on both boards**, so the re-enumeration-on-reset behaviour above applies to both (§0.1) |
| Strapping pins | GPIO45/46 carry nothing on the board | GPIO45 (`VDD_SPI` select) and GPIO46 (boot mode) are **strapping** — and the rig pin map puts the TFT **backlight** on GPIO45 (LEDC ch0) and the TFT **D/C** line on GPIO46 (ES3C40P spec §4.2) | Neither net may hold the pin at a level that changes the reset-time strap before the first firmware write: GPIO45 high at reset selects 1.8 V VDD_SPI, GPIO46 participates in download-mode selection. `pdl_board_init()` configures DC as an output (idle low) and leaves the backlight pad to LEDC (`HAL_Backlight_Init`, duty 0). Check the reset levels with a scope before trusting a rig that will not boot. GPIO0 and GPIO3 are strapping on both boards |
| BOOT/EN buttons | SW1/SW2, inside the case | Available | Needed for flash-mode recovery on the rig |
| Night lamp | **One** WS2812B, LED1, DIN on GPIO1 through R26; `DOUT` -> NC, so no chain | One WS2812B pixel, DIN on GPIO42 (ES3C40P spec §4.2) | `HIL_NIGHTLAMP_LED_COUNT` is **1** on both boards (`platformio.ini` sets it explicitly for every rig env, matching the single fitted pixel). A strip can be clipped on if the rig has a free 5 V rail and the GPIO42 line, but that needs a rebuild with `-DHIL_NIGHTLAMP_LED_COUNT=n` |
| Module / PSRAM | ESP32-S3-WROOM-1-**N16R8** (LCSC C2913202), 8 MB octal PSRAM **enabled since 2026-12-17** (LVGL Phase 0: boot log `PSRAM: total=... KB`; Phase 0 bench gate **passed on the rig 2026-12-17**, V4-unit confirmation still open — `STATUS.md`) | The rig's own module — recorded as N16R8 (`boards.md`), **check the marking**, never assume the V4's | **No module variant exists on the V4**; the rig is a different *platform*, not a second BOM part. Phase 0 enables the PSRAM heap and logs it, but nothing allocates from it yet — no code may assume a PSRAM allocation succeeds until a later phase owns a bench run (`docs/LVGL_MIGRATION_PLAN.md`). **IO33-IO37 are never available** — the fitted octal PSRAM owns them whether or not `CONFIG_SPIRAM` is set (IO33/IO34 are not even broken out on the module); **IO39-IO42** are reserved for the DNI J3 JTAG header through R16-R19 (100 R). That last reservation is a **V4-module** fact: on the rig GPIO42 is the night-lamp data line (`PDL_PIN_WS2812B_DIN`) and the rig map also uses GPIO45/46, so re-check the rig module's marking before assuming any pad is free or taken |

**Provenance note.** The rig rows above are now also the contents of
`components/chronolink_hal/include/pdl_pins_es3c40p.h` (2026-12-14), whose
source is the ES3C40P specification §4.2, the manufacturer's IO-allocation
worksheet and `board_connections.json/md` — not the manufacturer's example
configurations, which disagree with the net list. They are still **unverified
on real hardware**: before wiring anything to the rig, confirm each row against
those documents or the silkscreen, and correct both this table and the header
if it is wrong. Any firmware change needed to run on the rig is an edit to
`pdl_pins_es3c40p.h` (or `pdl_pins_v4.h`) — not a `build_flags` override
(`.clinerules` "Pin sources").

---

## 2. Stage overview

Result codes: **PASS** / **FAIL** / **N/A** (not fitted on that board). Fill
these and the per-stage result blocks; the detail lives in each section.

| # | Stage | Goal | V4 | Rig | Closes (`STATUS.md` matrix row) | Result / date |
|---|---|---|---|---|---|---|
| 0 | Power & silent boot | Rails, current, no whine, boot log reaches the end | required | required | none directly — proves the PDL and `boot_manager` rows still hold | |
| 1 | Display / backlight | Panel ACKs, init sequence accepted, orientation recorded, backlight sane | required | required | `display router + ST7796S`; `backlight LEDC` | |
| 2 | Touch | FT6336U ACKs, DOWN/MOVE/UP behave, rotation x mirror chosen | required | required | `touch FT6336U`; `svc_touch`; the SET button + control page in `ui_producer` | |
| 3 | Night lamp | LED1 lights correctly (V4 fits one LED — no far end), modes + palette + web round-trip | required | required (one pixel on GPIO42), or N/A if the rig's pixel is not populated | `WS2812B (RMT)`; `svc_led` | |
| 4 | Audio (adhan) | MP3 decodes and plays, volume, amp returns to shutdown | required | ES8311 codec + FM8002E amp in series, `hal_audio_es8311.c` (`PDL_AUDIO_BACKEND_ES8311`; hardware volume in DAC register `0x32`, amp gate `PDL_PIN_AUDIO_AMP_EN` GPIO1 ACTIVE LOW) — **first sound not yet verified on the bench** | `audio ES8311` / `svc_audio` — the `audio-adhan-design.md` §7 figures, plus hardware.md §2.3 for the PROVISIONAL ceiling | |
| 5 | Sensors / RTC | Probe, plausible values, lux scale, RTC trust + NTP correction | required | attach the breakout to I2C 15/16 and flip the rig `PDL_HAS_*` flags to 1, or N/A | `SHT4x / BME280 / VEML7700`; re-check `RTC DS3231SN` | |
| 6 | Network / provisioning / OTA | AP join, portal, STA, NTP, token gating, OTA | required | required | `svc_network` (provisioning "hardware verification open"); `svc_http` OTA path | |
| 7 | Persistence | NVS round-trip, factory reset | required | required | `svc_config` re-check; `boot_manager` factory-reset path | |

Stages 1 and 2 are the only ones that need a human at the glass; 3 and 4 need
ears and an ear/microphone at 10 cm; 5–7 are scriptable.

---

## Stage 0 — power and silent boot

**Goal.** Both rails present and in tolerance, no audible or visible artefact at
power-up, and the boot log reaching its last milestone in order. Nothing about
the peripherals is judged here; this stage answers "is the board alive and
quiet?".

### Procedure

1. With the module **not** fitted, apply 5 V through the USB-C entry and measure
   `+5V_POST_FUSE` after D1/F1 (TVS + 1.5 A PTC) and the 3.3 V rail at the
   module footprint. Record both; add a scope reading of 3.3 V ripple if you
   have one (20 MHz bandwidth limit).
2. Fit the module, power up, and record the current draw at 5 V in three states:
   (a) idle after boot, no lamp; (b) backlight on (the default); (c) lamp lit at
   full white (V4 only). Use a bench supply with the limit raised above the
   expected peak — a 500 mA USB default will sag and mask a real fault.
3. Listen and watch at power-up: the MAX98357A must be silent (SD_MODE held low
   from board init, 0.6 uA shutdown — [hardware.md](hardware.md) §2), the
   WS2812B lamp (LED1) must stay dark ([hardware.md](hardware.md) §4.1 item 5),
   and the panel backlight must come on shortly after boot: `pdl_board_init()`
   does not touch the backlight pad, and `HAL_Backlight_Init()` leaves it dark
   (duty 0) until `svc_backlight_start()` applies the persisted level
   ([hardware.md](hardware.md) §6.1).
4. Capture the whole boot log to a file and check the milestones below against
   it. The times are **targets**, not measurements: only the order is
   contractual.
5. On a board with no panel (typical for the rig), build the matching debug env
   -- `single_mcu_debug` for V4, `single_mcu_rig_debug` for the rig -- so the AP
   passphrase and API token appear on the serial line; without that flag a
   headless board cannot be provisioned (see stage 6).

### Expected serial observations

| ~T+ | Line (as emitted today) | Source |
|---|---|---|
| 0.2 s | bootloader banner, `rst:0x1 (POWERON)` / `rst:0xc` after a software reset | ROM / 2nd stage |
| **0.5 s** | `ChronoLink v4 OS - ESP32-S3 Starting` | `main/main.c` |
| 0.5 s | `Board: ChronoLink V4` / `Board: ES3C40P Rig` | `main/main.c` (`PDL_BOARD_NAME` -- confirm the target before judging anything below) |
| 0.5 s | `Log level configured`, `NVS initialized`, `FATFS mounted at /storage` | `boot_manager` |
| 0.7 s | `HWINIT pdl_board_init start` followed by the `PINDBG` pin dump | PDL |
| 0.8 s | `I2C pins SDA=18 SCL=17` (V4) / `SDA=16 SCL=15` (rig), then `DS3231M ready` or `DS3231M not detected at 0x68` on tag `HAL_RTC` (driver strings still name the older grade — `hardware.md` §7; the rig has no RTC fitted, so "not detected" is expected there) | HAL |
| 0.9 s | `ST7796S backend init start` -> `Panel ID (RDDID): .. .. .. ..` -> `ST7796S backend initialized` | HAL display |
| 1.0 s | `Core OS init complete`, `event_dispatch_task started`, `Core OS start complete, tasks running` | `core_os` (handoff ~**1.2 s**) |
| 1.2 s | `UI producer started (... touch ...)`, `HTTP Server started on port 80` | UI / `svc_http` |
| ~3 s | `STA started, connecting...` -> `Associated to AP, waiting for IP...` -> `Got IP: <ip>` | `svc_network` |
| ~8 s | `NTP sync ok (...): UTC YYYY-MM-DD hh:mm:ss`, then `prayer times updated (...)`, `OTA image marked valid (rollback cancelled)` | `svc_time` / prayer engine / `main` |
| end | `ChronoLink initialized successfully` | `main` |

On a board with no saved WiFi credentials the ~3 s row is replaced by
`Starting provisioning AP (SSID: ChronoLink-XXXX)` (plus
`AP passphrase (bench debug): ...` on the debug build) and no NTP line appears.
That is correct behaviour, not a stage-0 failure — see [boot.md](boot.md)
"WiFi provisioning mode".

### Pass criteria

- 5 V and 3.3 V within module and panel datasheet tolerances, stable under (b)
  and (c): no sag that trips the brownout detector.
- The boot log reaches `ChronoLink initialized successfully` **once**, in order,
  with no `Brownout`, no `rst:` loop, no `abort()` / `Guru Meditation`.
- Nothing audible at 10 cm in a quiet room at power-up, and no lamp flash.
- Current recorded for all three states, so stages 3 and 4 can be compared later.

### Known risk points

- **Bench supply limit** — a 500 mA default on a USB port will brown out during
  a full-white lamp test or an adhan, and it looks exactly like a crash.
- **Persisted sdkconfig** — `sdkconfig.single_mcu` still says 160 MHz until it is
  deleted and regenerated, while `sdkconfig.defaults` says 240. Record which
  frequency was actually in force; every timing figure above assumes 240 MHz.
- **Silent boot is a hardware property** — if a click *is* heard at power-up, the
  cause is the SD_MODE strap (GPIO2 through R27 56K 1%, R15 10 kR to GND on the
  amp side of R27, R21 DNP) or a pad driven before firmware runs. Both are board
  faults, not firmware faults.
- **Debug-build leakage** — the token/passphrase print is bench-only. Do not
  leave `single_mcu_debug` flashed on a device in use.
- **Rig straps** — leave GPIO45/46 alone. An accidental pull changes VDD_SPI
  selection or boot mode and the board simply stops booting, with no log.
- **USB-CDC monitor** — on both boards the port disappears on reset (the CDC
  path re-enumerates). A monitor that lost its COM port is not proof of a hang.

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| 5 V / 3.3 V measured | | |
| Idle / backlight / lamp current | | |
| Time to `ChronoLink initialized successfully` | | |
| Audible or visible artefact (describe) | | |
| Notes (CPU frequency in force, reset reason) | | |

---

## Stage 1 — display and backlight

**Goal.** The panel ACKs on the SPI bus, accepts the ST7796S init sequence, shows
the boot screen in the right orientation and colour order, and the backlight is
usable across its range with no audible whine. Closes the matrix rows
`chronolink_hal — display router + ST7796S` and `chronolink_hal — backlight
LEDC`; the values belong in [hardware.md](hardware.md) §6.

The backlight is driven in normal operation now: `svc_backlight` (layer 5) owns
the level, persists it as `backlight_percent`, and is reachable from the web
portal (**Device** tab → **Screen Brightness**). The same card carries the
**Auto** (room light) switch, which maps the VEML7700 to the panel level — so
item 7 below is the shipped path for both modes, not a bench harness.

### Procedure

1. Boot with the panel connected and read the log. Three lines must appear in
   this order: `ST7796S backend init start`, `Panel ID (RDDID): xx xx xx xx`,
   `ST7796S backend initialized`. Then `Display manager ready (320x480, ...)`.
2. **Copy the RDDID bytes into the result block.** A non-zero value proves MISO
   is really connected and the panel is talking; a clone part may return a
   different value and that is *not* a failure — the driver logs the ID and never
   gates on it (`hal_display_st7796s.c`, "not fatal" comment).
3. If the log says `Panel ID all zero -- SPI miswired, or no panel`, treat it as
   a wiring fault, not a driver fault: check SCLK 12, MOSI 11, MISO 13, CS 10, DC 4
   in that order (MISO is the usual culprit — the boot screen still draws
   without it, which is why this is easy to miss). A good RDDID proves MISO is
   connected, not that the bus is on the IOMUX route: SCLK and MISO transposed
   in the *firmware* numbers, with the board wired to match, still returns an ID
   — through the GPIO matrix. On the rig check the equivalent pads from its
   pinout notes.
4. Look at the panel. The UI draws nothing until `svc_time` has a snapshot: it
   logs `time not yet valid` once and skips the frame. The first real frame is
   marked by `time valid, producing`. A panel that stays blank for ever while
   those two lines alternate is a display problem; one that draws nothing **and**
   never logs `time valid, producing` is a time problem (RTC + NTP, stage 5).
5. **Record the orientation.** The display frame is resolved from the **board
   header**, not from a bench setting. `pdl_pins_es3c40p.h` defines
   `PDL_DISPLAY_ORIENTATION_LANDSCAPE 1`, so on the rig the driver clears,
   clips and addresses a **480 wide x 320 high** frame and writes the landscape
   row of its MADCTL table (`0xE8` = `MY | MX | MV | BGR`); V4 leaves the macro
   undefined and stays panel-native **320 wide x 480 high** at `0x48`
   (`MX | BGR`). `ST7796S_WIDTH`/`ST7796S_HEIGHT` remain the panel's own 320x480
   on both boards — only the display frame is transposed. The boot log line
   `Display manager ready (480x320, ...)` on the rig (`(320x480, ...)` on V4) is
   that resolution read back through `HAL_Display_ST7796S_GetWidth/Height`. If
   the face is upside down or mirrored the error is the MX/MY bits of the rig
   row in `kSt7796sOrientMadctl` (`hal_display_st7796s.c`): change the row, not
   a call site. `HAL_Display_ST7796S_SetMadctl()` exists in the HAL but nothing
   above it calls it, and it does not re-resolve the frame — rotation is a
   board-header edit, not a bench setting.
6. **Record colour order.** `BGR` is set in the same `MADCTL` byte. If red and
   blue are swapped on the panel, record it (that is the `MADCTL` bit 3 question,
   not a UI issue).
7. **Dimming test — this is the real thing, not a bench harness.** The
   backlight is no longer driven as a plain GPIO. `pdl_board_init()` leaves
   GPIO8 completely alone, and `svc_backlight_start()` — called from
   `app_main()` after `svc_config_start()`, before `ui_producer_start()` —
   routes the pad onto LEDC channel 0 and applies the persisted
   `backlight_percent` **in the same call**. Expect on the log:

   ```text
   I (...) svc_backlight: backlight at 100% (persisted level), mode manual
   ```

   `default level` instead of `persisted level` means `svc_config` could not be
   read (fresh NVS / NVS fault) and the factory 100 % was used. `mode auto`
   means `auto_brightness` was already on and the panel will follow the light
   sensor instead of the slider. The panel is
   **dark from reset until that line**: that is the LEDC duty-0 window, not a
   fault, and it is exactly what the old plain-GPIO high used to paper over.
   If the line is missing altogether, look for
   `hil_backlight_init() failed` (no `PDL_PIN_DISPLAY_BL` on this board) or
   `svc_backlight_start failed: ...` from `main`.
   - Open the portal → **Device** tab → **Screen Brightness**, drag to 50 %,
     Save. The panel dims *inside* the request and `GET /api/config` reports
     `"backlight_percent":50`. No reboot.
   - Sweep 100 / 50 / 20 / 10 / 5 / 2 / 1 / 0 %, photograph each step and take
     a lux reading at a fixed distance. The curve is expected to flatten below
     ~10 % (`hardware.md` §6 "Unverified on hardware" (b)).
   - At 0 % the screen is dark and the clock keeps running: the 1 Hz/250 ms
     logs continue and `GET /api/prayers` still answers. That is the difference
     between "backlight off" and "firmware hung".
   - Power-cycle. The panel comes back at the saved level with no portal
     interaction — that is the persistence half of the test.
   - Out of range must be refused, not clamped:
     `curl -X POST -H "Content-Type: application/json" -H "X-Chronolink-Auth: Bearer <token>" -d "{\"backlight_percent\":101}" http://<ip>/api/config`
     answers **400** `{"error":"partial_apply",...}` and the panel keeps the
     level it had.
   - **Out of scope on this stage:** `brightness_mode` (named presets) still has
     no consumer — toggling it changes nothing and it may not be recorded as a
     pass. `auto_brightness` **is** in scope: see the next bullet.

   **Auto (room-light) mode.** Tick **Auto — match the room light** on
   the same card and Save. The slider greys out (the device ignores it while
   auto is on) and the panel is now driven by the VEML7700:
   - `GET /api/config` reports `"auto_brightness":true`, and the log shows
     `svc_backlight: auto ON: 5000 ms lux cadence, ramp <= 5 %/s, 3 % deadband`
     followed by `lux X.Y lx -> target N% (was M%)`.
   - **Cover the sensor** with a hand or a cloth and hold it. The panel must
     **dim smoothly** — no step, no flicker — reaching the 10 % floor in the
     dark. Roughly 18 s for a floor-to-ceiling change: the ramp is capped at
     5 %/s by design, so a slow transition is a pass, a jump is a failure.
   - **Uncover it** (room light or a phone torch). The panel brightens on the
     same ramp and stops at 100 % without overshoot.
   - Wave a hand over the sensor for a second and take it away: inside the 3 %
     deadband the panel must **not** twitch. A visible wobble at a fixed light
     level is a failure (record the lux figures — the anchors in
     `svc_backlight.h` are the calibration knob).
   - With auto on, set the slider to some level anyway and Save: the request
     must be accepted (`200`) and the panel must **not** move — auto owns the
     brightness and the value is only stored for later.
   - Untick **Auto** and Save. The panel must **not jump**: the device seeds
     `backlight_percent` from the duty already on the pad, logs
     `auto OFF: manual level N% (seeded from the panel)`, and a following
     `GET /api/config` reports that same N. Then move the slider: it applies
     immediately again, exactly like the manual test above.
   - Power-cycle with auto on. The panel comes up at the stored manual level and
     walks to the sensor's target within one sample (~5 s), never with a step.
   - A board **without** the VEML7700 (or with a failed I2C read) must log
     `lux read failed (N) -- holding X%` once every 60 samples and keep the last
     level. Auto must never read "no sensor" as "dark".
8. Whine check: at 50 % and at 10 %, listen at 10 cm in a quiet room. The PWM
   runs at 5 kHz, which some ears hear as a whistle. If audible, record it; the
   documented alternative is 20 kHz at the same 10-bit resolution if the APB
   clock allows it that high.
9. Deinit is not exercised in normal operation (`ST7796S deinitialized` only
   appears if something calls deinit); note whether it does.

### Panel bring-up diagnostics (`POST /debug/panel`)

Use this when the backlight is on and the panel is **black** (the ES3C40P rig's
symptom on 2026-12-16; root cause found the same day -- see "Rig panel bring-up:
root cause and resolution" below). It exists to replace guesswork with a
measurement: it reports what actually went on the SPI bus, not what the driver
meant to send.

**Build.** `pio run -e single_mcu_rig_test -t upload` -- the endpoint, the HIL
adapter (`hil_display_diag.h`) and the driver probes exist **only** when
`CHRONOLINK_TEST_HOOKS` is defined (`[env:single_mcu_test]` and its rig child;
the production `single_mcu` image contains neither the handler nor the string,
and CI greps for it). After the `hil` CMakeLists change, bump the root
`CMakeLists.txt` mtime first -- see §0.2.

**Why it pauses the pump.** The probe drives the panel from the HTTP task, not
from the core-1 drawing task. Without quiescing, `display_manager` would repaint
over the probe's pixels within 250 ms and the driver's test-build
scratch-ownership assert would fire (the driver probe hooks hand the scratch
over in `st7796s_probe_begin()`/`_end()`, and the one probe that goes through
the production fill path, `gfx`, brackets `display_fill()` with
`HAL_Display_ST7796S_TestHook_ReleaseScratch()`). The first probe therefore pauses the pump
(`HAL_Display_TestHookPause`) and the pump **stays paused** until `resume` -- so
a second probe is a like-for-like re-run. `resume` bumps the pump's panel
generation, the same signal the panel-recovery path uses, so `ui_producer`
repaints the whole face within 250 ms. Always finish the session with `resume`.

**Parked is a handshake, not a delay.** The pause flag is sampled by the pump
only at two stop points (`dm_pump()`'s top, and the boundary between two
commands), so the flag alone says nothing about a command already on the bus --
a full-panel fill is ~125 ms of synchronous SPI at 20 MHz. The pump therefore
**acknowledges** from each stop point (`HAL_Display_TestHookAckPause()`), and the
handler polls `hil_display_diag_pause_acked()` for up to **500 ms in 10 ms
steps** before running anything. Only the ack means no frame is executing: no
scratch claim and no bus transfer can follow until `resume`. If the ack does not
arrive, the handler **refuses to probe** and answers **503** with
`{"quiesced":false,"error":"pump did not park"}` -- a probe that overlapped a
frame in flight would produce a torn report that looks exactly like evidence.
The pump also caps its own park at 100 ms in test-hook builds (its idle
`xQueueReceive()` timeout is 1 s), so the ack and `resume` are noticed within
~100 ms instead of up to 1 s; the production image is untouched. `gfx` takes the
router's display mutex, so it would wait up to ~125 ms behind a fill in flight;
with the handshake the pump is parked and it returns at once.

```sh
IP=<board-ip>
D() { curl -s -X POST "http://$IP/debug/panel?action=$1"; echo; }

D raw?color=red        # full-panel fill straight through the ST7796S driver
D gfx?color=green      # the same fill through display_fill() (HIL -> router)
D id                   # RDDID readback  4 x FF = floating MISO
D wake                 # SLPOUT, 120 ms, DISPON
D reinit               # the whole HAL_Display_ST7796S_Init() sequence
D madctl?val=48        # MADCTL (0x36), hex
D colmod?val=55        # COLMOD (0x3A), hex; 0x55 = 16 bit/pixel
D dc?level=0           # hold DC low for a multimeter (1 = high, omit = toggle)
D resume               # release the pump, repaint the clock
```

No token: the harness is `CHRONOLINK_TEST_HOOKS`-gated and meant for a closed
LAN, the same policy as `/debug/ntp`. Unknown action, missing or out-of-range
operand -> **400** with a `reason`; a probe that fails returns **500** but still
carries its report; a pump that does not acknowledge the pause -> **503** and no
probe at all (see the handshake paragraph above).

**Reading the report.** Every probe response repeats the wire report:

| Field | Meaning |
|---|---|
| `cmds` | command bytes (DC low) in the order they were sent, e.g. `["0x2A","0x2B","0x2C"]` = CASET, RASET, RAMWR |
| `window` | `[x1,y1,x2,y2]` of the last address window programmed -- the **display frame**: `[0,0,319,479]` on V4 (panel-native) and `[0,0,479,319]` on the rig (landscape, MV set) for a full fill |
| `data_bytes` | payload bytes sent with DC high, every transfer counted: a full-frame RGB565 fill is **307208** in either orientation (4+4 bytes of CASET/RASET parameters + 153600 x 2 pixel bytes) |
| `pixels` | pixels the fill actually streamed (**153600** = complete full frame in either orientation; less = the transfer died mid-frame) |
| `dc` | DC pad level after the probe (`-1` = never driven) -- compare with a multimeter on the pad |
| `madctl` | the driver's cached MADCTL -- the active row of `kSt7796sOrientMadctl`: `0x48` = MX + BGR (V4, panel-native), `0xE8` = MY + MX + MV + BGR (rig, landscape -- measured 2026-12-16; the seeded `0x68` = MX + MV + BGR drew a horizontally mirrored image); `0xFF` = no init has written it yet |
| `initialized` | the driver's init flag |
| `readback` | RDDID bytes (`id` only) |
| `paused` | pump state when the response was built -- `true` until `resume` |
| `quiesced` | the pump acknowledged the pause before the probe ran: `true` on every probe of a healthy session, `false` on `resume` and on a 400. A probe report without `"quiesced":true` is not evidence |

`gfx` reports `color`/`width`/`height` and no `cmds`: the frame path is the
production one and the driver's probe log is not armed for it. Its evidence is
the panel itself.

#### Decision table

Read the row that matches what you see on the glass and in the report. Apply
**one** fix per row and re-run the same probe. Nothing in the driver is changed
on the strength of a guess: the one driver change this harness has led to is the
rig-gated init sequence (rows 4 and 5), and the `SWRESET -> 10 ms -> SLPOUT` gap
that was suspected first was **not** the fault.

| Observation | Verdict | Next step |
|---|---|---|
| `raw?color=red` fills, `gfx?color=green` does not | Driver and wiring are fine; the fault is **above** the driver (display router, `display_manager` pump, or the frame the producer submits) | Inspect the submit path: `DM_CMD_*` list built by `ui_producer`, `display_manager` pump, the "time not valid" skip |
| Neither fill lights, `id` = 4 x `FF` | MISO is floating or unwired. The write path does not use MISO, so this alone is not the fault | Check MISO, then row 4 |
| `cmds` lacks `0x2C`, or `pixels` far below 153600, or `status:error` with a `hal_status` | The transfer failed mid-way: a **bus** fault, not a panel fault | Check SCLK / MOSI / CS / DC continuity and the SPI host + pin map (`pdl_pins_es3c40p.h`); `dc?level=0` then `1` with a meter |
| `cmds` = `2A,2B,2C`, `window` = `[0,0,319,479]`, `data_bytes` = 307208, `pixels` = 153600, `dc` = 1, glass **still** black | Every byte the driver can send reached the bus and the panel ignored them: the bus, DC, CS and the address window are **not** the fault; the panel's init state is | `wake`, then `raw?color=red` -- that is row 5. **Seen on the rig 2026-12-16, resolved**: the init sequence wrote the extension registers outside the CSCON unlock -- see "Rig panel bring-up: root cause and resolution" below |
| Cold boot black, but `wake` + `raw?color=red` lights | The panel was asleep or wedged after init: it responds to SLPOUT/DISPON but the init sequence never left it in a drawing state | Raise the wait after the SWRESET in `st7796s_run_init_sequence()` to the datasheet's 120 ms (or drop the redundant second reset) and re-run stage 1. **On the rig (2026-12-16) the `wake` probe changed nothing**, which retired exactly that suspect: the panel was awake, and the fault was the init itself -- extension registers written outside the CSCON unlock. See "Rig panel bring-up: root cause and resolution" |
| `reinit` + `raw?color=red` lights, cold boot does not | The same init sequence run from the HTTP task works, so a software reset is enough and the fault is **ordering** at cold boot. Note `PDL_PIN_DISPLAY_RST` is `-1` on the rig, so SWRESET is the **only** reset the panel gets | Compare the `reinit` report's `cmds` with the boot log: something between `HAL_Display_ST7796S_Init()` and the first frame is undoing the init |
| `dc?level=0` -> ~0 V and `dc?level=1` -> ~3.3 V on a meter, yet every fill is black | DC is driven and CS is not the problem in the driver: the panel is not taking the data (CS stuck high at the glass, wrong SPI host, or the module's 3V3 missing while the backlight runs) | Scope CS and SCLK at the module; check the 3V3 rail at the panel |
| `dc` does not move the pad at all | Wrong pin in the board header, or the pad is never driven | Compare `PDL_PIN_DISPLAY_DC` in `pdl_pins_es3c40p.h` with the rig wiring, then check the stage 0 `g_board_info` dump |
| `madctl?val=` / `colmod?val=` accepted (`status:ok`) but nothing ever changes | Register writes reach nothing | Rows 3 and 7 |
| A fill lights but colours are inverted or red/blue swapped | MADCTL bit 3 (BGR) -- a colour-order question, not a bring-up failure | On the rig BGR was confirmed correct on 2026-12-16 (teal/gold preserved). If a panel disagrees, change bit 3 in the orientation-table row, never in the init sequence |
| `gfx?color=white` covers the whole glass (`pixels` = 153600, `window` = `[0,0,479,319]` on the rig) but the face is upside down or mirrored | The display frame and the MV bit are right; the row's MX/MY pair is not | Change the rig row of `kSt7796sOrientMadctl` to the candidate that fixes it -- `0x68` (MX), `0xA8` (MY), `0xE8` (MX+MY), `0x28` (neither), all with `MV \| BGR` -- rebuild, re-run `gfx` and `resume`; never touch a call site. **On the rig this happened on 2026-12-16: the seeded `0x68` mirrored horizontally (vertical correct) and `0xE8` is the upright row** |
| A landscape fill lands in a wrapped/offset band or only part of the glass lights | The address window is panel-native while MV is set: the image has MV but not the resolved display frame (that was the state of `single_mcu_rig_test` before 2026-12-16) | Confirm the flashed env is `single_mcu_rig*` and `pdl_pins_es3c40p.h` still defines `PDL_DISPLAY_ORIENTATION_LANDSCAPE 1`; see "ES3C40P orientation: landscape display frame" |

#### Record

Write the `IP`, the four probe reports (`raw`, `gfx`, `id`, `wake`), which rows
of the table matched, and the photograph of any fill that lit the panel. Every
report must read `"quiesced":true` -- one that does not is not evidence. That
record is what justifies the following driver change (if any) and is attached to
the PR.

#### Rig panel bring-up: root cause and resolution (2026-12-16)

The ES3C40P rig's glass stayed black with the backlight on. The evidence chain,
in the order it was gathered:

1. `raw?color=red` reported `"quiesced":true`, `status: ok`, `cmds` = `0x2A,
   0x2B, 0x2C`, `window` = `[0,0,319,479]`, `data_bytes` = 307208, `pixels` =
   153600 -- and the glass stayed blank. Every byte reached the bus and the
   panel ignored them (row 4).
2. `wake` (`0x11`, 120 ms, `0x29`) changed nothing, so the panel was not asleep
   or wedged (row 5). That retired the `SWRESET -> 10 ms -> SLPOUT` timing
   suspect the decision table opened with: the panel was awake all along.
3. The manufacturer's factory demo rendered correctly on the same panel, FPC,
   backlight and SPI wiring -- the hardware is healthy and the fault is in the
   firmware's init sequence.
4. Reading `st7796s_run_init_sequence()` against the ST7796S reference
   (`TFT_eSPI/TFT_Drivers/ST7796_Init.h`, Waveshare-validated) found the fault:
   the extension register set (`INVCTR` 0xB4, `DISFUNC` 0xB6, `DOCA` 0xE8,
   `PWCTR2/3` 0xC1/0xC2, `VMCTR1` 0xC5, `GMCTRP1/N1` 0xE0/0xE1) is only honoured
   after the `CSCON` unlock (`0xF0 0xC3`, `0xF0 0x96`), and the legacy sequence
   never sent it. The legacy block wrote those registers with another glass's
   values and this glass silently dropped every write -- so its LCD driver
   circuitry was never powered up.

**Fix.** `st7796s_run_init_sequence()` now has a `BOARD_ES3C40P_RIG` branch
that sends the reference order -- CSCON unlock, `INVCTR` / `DISFUNC` / `DOCA`,
`PWCTR2` / `PWCTR3` / `VMCTR1`, 120 ms, gamma +/- , 120 ms, CSCON lock --
reusing the existing `gamma_pos[]`/`gamma_neg[]` tables, which were already
byte-identical to the reference. `SWRESET` + its waits, `SLPOUT` + 120 ms,
`MADCTL` (the orientation row: 0x48 on V4, 0xE8 on the rig), `COLMOD` 0x55,
`INVON` and everything from the address window on (black clear, `NORON`,
`DISPON`) stay shared.

**Why gated, and what is deferred.** Only the rig's glass was benched: V4's
panel renders correctly from its own legacy table, so the V4 branch keeps that
text unchanged and `single_mcu` stays byte-identical. The gate is the board
flag (`BOARD_ES3C40P_RIG`, the same dispatcher rule as the pin headers), not a
Kconfig entry. Unifying the two glass tables -- one sequence or a per-panel
table -- needs the V4 panel on the bench and is deferred to that session.

#### ES3C40P orientation: landscape display frame (2026-12-16)

The rig's case mounts the 320x480 glass **landscape** (480 wide x 320 high).
The conversion is a board fact, not a runtime knob, and it is resolved in one
place per fact.

**What the bench established** (`single_mcu_rig_test`, `POST /debug/panel`,
every report `"quiesced":true`, `status: ok`, `cmds` = `["0x36"]` and the cache
echoing the value written):

1. **MV = 1 swaps the ST7796S address space to 480x320.** Writing `0x36` with
   bit 5 set is accepted by the glass, so the controller supports the
   landscape frame -- the panel is not limited to its reset scan direction.
2. **BGR (bit 3) stays set.** With bit 3 = 1 the face's teal/gold survive with
   no red/blue swap, so every landscape candidate keeps `BGR`.
3. **A runtime `madctl` + `resume` cannot give a clean landscape on the old
   image.** The HAL still programmed its window from the panel-native size
   (0..319 x 0..479) and streamed a 320x480 framebuffer, so with MV = 1 the
   data wrapped into a 180-degree stale band (confirmed with `0x28`). That is
   the **display frame**, not the MADCTL byte: the fix is to resolve the frame,
   which is what the change below does. `raw`, `gfx` and the `ui_producer` face
   path all share it.
4. **Second pass (same day, rebuilt image): the frame is right; the axis order
   is the row's MX/MY pair.** With the display frame resolved the fill covered
   the whole 480x320 glass (`pixels` = 153600, `window` = `[0,0,479,319]`) with
   no wrap and no stale residue, and the UI reflowed to landscape with no
   app-layer change. The seeded `0x68` (`MX | MV | BGR`) drew the face
   **horizontally mirrored** with the vertical correct. With MV set the
   controller exchanges the axes, so the horizontal address order is MY and the
   vertical is MX: `0xE8` (`MY | MX | MV | BGR`) is upright and unmirrored and
   is the rig row.

**What the change does.**

- `pdl_pins_es3c40p.h`: `#define PDL_DISPLAY_ORIENTATION_LANDSCAPE 1` (+ a
  golden assert). V4 carries no `0` twin -- the test is
  `#if defined(...) && (...)`, so absence means portrait and the V4 header is
  untouched. Board fact, board header, no Kconfig entry: same rule as the pins
  and `PDL_HAS_*` (`docs/boards.md`, `docs/CONFIGURATION_RULES.md` section 2/3).
- `hal_display_st7796s.c`: `ST7796S_ORIENT_ROW` and `ST7796S_FRAME_W/H` come from
  the same `#if`; `ST7796S_WIDTH/HEIGHT` stay the panel's own 320x480. The one
  MADCTL table `kSt7796sOrientMadctl` holds the rows -- native `0x48`
  (`MX | BGR`), landscape `0xE8` (`MY | MX | MV | BGR`) -- and a `_Static_assert`
  fails the build if the active row does not carry the MV bit that transposes
  the frame. Every address window, clear-pixel count, clip bound, the raw-fill
  probe and `HAL_Display_ST7796S_GetWidth/Height` read `ST7796S_FRAME_W/H`.
- Everything above the HAL follows the getters: `HAL_GFX_Init` and
  `HAL_GFX_GetDisplayWidth/Height`, `display_manager`, `ui_producer`. Touch
  calibration is a separate question (its published 480x320 frame and its
  rotation stay as they are until the rig tap test).

**Second bench pass -- the criteria and the result.** Flash `single_mcu_rig_test`
built from this change and check, in this order. The last column is the outcome
recorded on 2026-12-16 (seeded `0x68`, then `0xE8`).

| # | Check | Pass | Result (2026-12-16) |
|---|---|---|---|
| 1 | `reinit` report | `madctl` = the rig row, `cmds` contains `0x36` | met: `0x68` at the seed, `0xE8` settled |
| 2 | `gfx?color=white` report | `pixels` = **153600**, `window` = `[0,0,479,319]` | met |
| 3 | Glass, `gfx?color=white` | the whole 480x320 glass is lit, no stale band, no unlit margin (criterion 6) | met: full glass, no wrap, no residue |
| 4 | `resume`, then the clock face | origin top-left, X left-to-right, Y top-to-bottom, no mirror, teal/gold correct (criteria 1-5) | frame and reflow right, UI reflowed to landscape with no app-layer change; `0x68` **mirrored horizontally**, vertical correct |
| 5 | If 4 is upside down or mirrored | change only the rig row of `kSt7796sOrientMadctl` (`0x68` / `0xA8` / `0xE8` / `0x28`) and repeat from 1; criterion 7 is the row that survives | **`0xE8` (`MY` + `MX` + `MV` + `BGR`) survives**; `0x68` (`MX` + `MV` + `BGR`) is its horizontal mirror |

`0xFF` in `madctl` means no init has written MADCTL yet -- a probe on an
uninitialised driver, not a MADCTL value.

### Expected serial observations

```
I (...) st7796s: ST7796S backend init start
I (...) st7796s: Panel ID (RDDID): 00 80 96 96      <- value varies by module
I (...) st7796s: ST7796S backend initialized
I (...) display_manager: Display manager ready (320x480, queue depth=..., max cmds=...)
I (...) display_manager: Display manager ready (480x320, ...)   <- ES3C40P rig: landscape display frame from the board header
I (...) svc_backlight: backlight at 100% (persisted level), mode manual
I (...) svc_backlight: task started (prio 1, core 0, 5000 ms lux cadence)
```

Failure shapes and what they mean:

| Log | Meaning |
|---|---|
| `Panel ID all zero -- SPI miswired, or no panel` | panel absent, or MISO/CS/DC wiring wrong; non-fatal by design |
| `Panel ID read failed: ...` | the SPI transfer itself failed (bus, not panel) |
| `Panel init sequence failed` | `HAL_Display_Init()` fails and **boot aborts** — a configured backend that will not init is fatal |
| `No control pins defined for ST7796S` | `BOARD_LCD_DC`/`RST`/`BL` all missing in the pin map |
| `hil_backlight_init() failed` (from `svc_backlight`) | no `PDL_PIN_DISPLAY_BL` for this board — the panel stays dark; boot continues |
| `svc_backlight_start failed: ...` (from `main`) | the level could not be applied; `svc_http` still serves the portal and still stores `backlight_percent` |
| `rejected backlight_percent: not integral in [0,100]` | a `/api/config` POST asked for >100 or a non-integer; refused, not clamped |
| `lux read failed (N) -- holding X%` | AUTO is on but no VEML7700 (or the I2C read failed). The level is held, never driven to 0 — a pass, not a failure, on a board without the sensor |
| `config read failed (...) -- holding level and mode` | `svc_config` stopped answering; the panel keeps its level and its mode and the task retries at 1 Hz |

### Pass criteria

- RDDID non-zero and recorded, **or** an explained zero (panel draws, wiring
  proven by a scope) — either way the value is in the record.
- The boot screen is legible and its orientation and colour order are recorded
  as deliberate, not accidental.
- Backlight: the panel lights at boot at the persisted level, a portal save
  changes it **without a reboot**, the lowest usable level is recorded (this is
  the floor the AUTO curve is built on), and the level survives a power-cycle.
- AUTO: a covered sensor dims the panel **smoothly** to the 10 % floor and an
  uncovered one brightens it back, with no step, no flicker and no twitch inside
  the 3 % deadband; switching auto off does **not** move the panel and seeds
  `backlight_percent` to the level that was on screen.
- `backlight_percent: 101` is rejected with 400 `partial_apply`.
- No audible whine at 5 kHz, or a recorded "yes, audible, acceptable/rejected".

### Optional: raising the SPI clock to 40 MHz

The shipped value is **20 MHz**
(`CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ`, Kconfig default `20`). 40 MHz
halves the time a full-panel fill spends on the wire. It is **not** part of this
stage's pass criteria and it is not a code change: the default stays 20 until a
PR flips it *with* a record from this procedure attached.

1. Set `CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ=40` — either in
   `sdkconfig.defaults`, or in menuconfig → *ChronoLink HAL options* →
   *ST7796S Driver* → *SPI Clock Speed (MHz)*.
2. **Delete `sdkconfig.single_mcu`** before rebuilding (and ideally
   `.pio/build/single_mcu`). The persisted `sdkconfig` wins over
   `sdkconfig.defaults`, so without the delete the old 20 is silently kept and
   the experiment measures nothing — the same trap as
   `CONFIG_LWIP_SNTP_MAX_SERVERS` (known issue 13).
3. Rebuild, flash, and confirm the driver logged the new value:
   `I (...) HAL_ST7796S: SPI initialized host=1 clk=40000000`. A log that still
   says `clk=20000000` means the persisted config won. **`host=1` is correct for
   `CONFIG_..._SPI_HOST_NUM=2`**: the driver prints `(int)SPI2_HOST`, and IDF's
   `spi_host_device_t` is `SPI1_HOST = 0, SPI2_HOST = 1, SPI3_HOST = 2`
   (`esp_hal_gpspi/include/hal/spi_types.h`). `host=2` would mean the driver had
   bound to SPI3.
4. **Panel ID** still reads what this stage recorded (`Panel ID (RDDID): 00 80
   96 96`, or the clone's value). A read that turns to zeros or garbage is the
   first sign of a marginal clock — MISO samples late, and RDDID is the only
   read on the bus.
5. **Full-screen fill.** A power-cycle is enough: the init sequence ends with a
   full-panel clear, so one boot is one whole-panel fill at 40 MHz. Look at the
   panel for a torn or shifted band, a single wrong-colour line at a tile
   boundary, a stuck row, or a fill that stops short. Those are
   signal-integrity failures, not driver bugs.
6. Record the outcome in the block below either way.

Do **not** raise `CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB` past 8 KB without
raising `HAL_SPI_MAX_TRANSFER_SZ` in `hal_spi.h` in the same change: the driver
`_Static_assert`s its chunk against that cap, so a mismatched pair fails the
build instead of the transfer. That assert is the only thing standing between a
menuconfig experiment and a fill that dies inside `spi_master`.

### Known risk points

- **SPI clock 20 MHz by default** (`CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ`), with
  an 8 KB DMA chunk. Long or unshielded flex cables at 20 MHz give sporadic
  corruption; drop to 10 MHz to prove a wiring hypothesis, then record whether
  the shipped value works. Both settings reach the driver from Kconfig — see
  *Optional: raising the SPI clock to 40 MHz* above before changing either.
- **Shared SPI bus** — `HAL_SPI_Init()` owns SPI2 and the SD chip-select
  (GPIO9) is allocated in the pin map although nothing drives it. Do not add an
  SD device on the bench without reading [hal.md](hal.md) §"SPI".
- **The RST-less rig** — with no display reset line the driver skips the reset
  pulse entirely, so only a cold power-up is guaranteed to un-wedge a panel.
  Prefer power-cycling the rig to pressing its reset button.
- **Duty-0 window at boot** (item 7) — GPIO8 is undriven out of reset and
  `HAL_Backlight_Init()` starts LEDC at 0 %, so the panel is dark for the few
  milliseconds until `svc_backlight_start()` applies a level. It is a window,
  not a hang; a panel dark for *seconds* means that call failed (see the table).
- **`LEDC_LOW_SPEED_MODE` is the only mode** on the ESP32-S3; do not add a
  high-speed variant to fix a whine.
- **The AUTO curve is anchored to the lux scale, not to the light.** The
  VEML7700 driver multiplies raw counts by 0.0036 (`hal_sensor_veml7700.c`) and
  `STATUS.md` "Known issues" 1 says that may be ~16x low. The response is not to
  guess: cover/uncover the sensor, record the lux it reports and what the panel
  does, and move `SVC_BACKLIGHT_AUTO_LUX_FLOOR` / `_CEIL` in
  `svc_backlight.h` — the ramp, the deadband and the 10 % floor are independent
  of that calibration and should not be touched.

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| RDDID bytes | | |
| Orientation seen (upright / rotated 90 / 180) | | |
| Colour order (RGB / BGR) | | |
| Backlight: usable low end, curve notes | | |
| AUTO: lux covered / uncovered, dim+brighten smooth (Y/N) | | |
| AUTO: level with sensor covered, floor reached (%) | | |
| Portal save dims without reboot (Y/N) | | |
| Level survives power-cycle (Y/N) | | |
| Whine at 5 kHz (Y/N, level) | | |
| Notes (SPI clock used, PWM level steps) | | |

---

## Stage 2 — touch (FT6336U)

**Goal.** The controller ACKs at 0x38, the edge table behaves (DOWN / MOVE /
synthetic UP), and one `touch_rotation` x mirror combination puts the published
point under the finger. Closes the matrix rows `chronolink_hal — touch FT6336U`,
`svc_touch` and the touch/tap part of `ui_producer`; the winning combination is
recorded in [hardware.md](hardware.md) §5 and in `STATUS.md`.

### Procedure

1. Boot. Expect
   `FT6336U present at 0x38: vendor ID 0x.., chip ID 0x.. (probe 1/3; presence is the ACK, not the values)`.
   A panel that is not fitted is an expected absence on a bare dev kit, not a
   system failure, so the whole path logs at **W** — filter on `E` and it stays
   clean. Three failed probes give `FT6336U probe 3/3 failed (...)`, then
   `FT6336U not responding at 0x38 after 3 probes -> <status> (<reason>);
   continuing without touch` (HAL, once), then `svc_touch_init failed: ...
   -- continuing without touch` (main). A missing panel is non-fatal by design:
   the clock still runs, there is just no touch.
2. **Read the raw -> published pair.** `svc_touch` logs it at **info** level, once
   per press (since 2026-12-26; it was `ESP_LOGD`, which the persisted
   `CONFIG_LOG_MAXIMUM_LEVEL=3` compiles out of the shipped image, so nothing on
   the bench could see it without a sdkconfig edit and a full rebuild). No
   filter and no rebuild needed -- it prints on a stock build.
3. Tap once and read `DOWN raw (%u,%u) -> display (%u,%u)`. The left pair is what
   the panel reported (clamped to the panel's own frame, **319/479**); the right
   pair is what every consumer sees. `DOWN` is logged once per press, not per
   resting sample; a press whose first sample was a `MOVE` logs
   `DOWN (from MOVE) raw ...` instead.
   **The frame is settled (2026-12-26): the bonded FT6336U reports the panel's
   native 320x480 portrait, so `raw` runs x 0..319, y 0..479** — the measurement
   and the four taps that prove it are in [hardware.md](hardware.md) §5.1. On
   the rig the clamp `W` line
   (`press (raw_x,raw_y) clamped to (x,y) by the 320x480 panel frame`) is now a
   regression guard: a line on a tap at the very rim of the glass is the edge
   noise the clamp exists for and means nothing; a line on a tap **in the middle
   of the glass** means a different panel or a different bonding in the build —
   re-measure, and move `HAL_TOUCH_MAX_X/Y` and `HIL_TOUCH_MAX_X/Y` together
   (`touch_api.c` `_Static_assert`s they are equal). Do not answer it with a
   rotation: rotations cannot change the frame size.
4. **The orientation sweep** — only needed for a new panel or a new display
   orientation, because on the rig the answer is already recorded: **rotation 1,
   no mirror** publishes `(479 - raw_y, raw_x)`, i.e. 480x320, which is the frame
   the ST7796S is driven in. To re-run it anyway: for each of the 16 cells (4
   rotations x 4 mirror combinations) save the values from the portal's **Touch
   Panel card** (Device tab) or `POST /api/config`, wait ~1 s (the orientation is
   re-read once a second, no reboot), then tap the four corners and the centre
   and mark whether the logged `display (x,y)` corresponds to the finger.

   | rotation | no mirror | `touch_mirror_x` | `touch_mirror_y` | both |
   |---|---|---|---|---|
   | 0 | | | | |
   | 1 (90 CW) | **rig: correct** | | | |
   | 2 (180) | | | | |
   | 3 (270 CW) | | | | |

   Published frame size is part of the result: rotations 0 and 2 publish
   **320x480**, rotations 1 and 3 publish **480x320** (`HIL_TOUCH_MAX_X/Y` is
   319/479 and the frame is derived from it, not from the display driver). Only
   a rotation whose published frame matches the display's (480x320 on the rig)
   can be right at all.
5. Record the winner: rotation, both mirror flags, the frame size it publishes,
   and the four corner values. It lives in [hardware.md](hardware.md) §5.1
   ("Measured on hardware") and in `STATUS.md`.
6. Edge-table behaviour, with the winner in place:
   - one tap -> exactly one `DOWN` and one `UP` reaching the consumer (a single
     lamp-mode toggle in `ui_producer`, no double toggle);
   - a slow drag -> `MOVE` events, no repeated `DOWN` while the finger rests;
   - lift -> one synthetic `UP` at the last coordinates (`NONE` from the
     controller is normal — it clears `TD_STATUS`, so a real `UP` is rare).
7. `MOVE` rate under load: drag while the UI is redrawing. `ui_producer` drains
   its 8-deep queue once per 250 ms, so a long drag may drop samples; what must
   **not** appear is `Frame queue full` or touch read failures.

### Expected serial observations

```
I (...) HAL_TOUCH: FT6336U present at 0x38: vendor ID 0x.., chip ID 0x.. (probe 1/3; ...)
I (...) HAL_TOUCH: 320 x 480 clamp, INT on GPIO17, polled (no GPIO ISR)
I (...) svc_touch: initialised (panel frame 320x480 -> publishes 320x480, rot=0 ...)
I (...) svc_touch: orientation rot=1 mirror_x=0 mirror_y=0 -> publishes 480x320
I (...) svc_touch: DOWN raw (53,135) -> display (344,53)
W (...) HAL_TOUCH: press (340,467) clamped to (319,467) by the 320x480 panel frame: edge noise, or this panel reports another frame ...
```

On the rig the frame starts at `rot=0` (the stored default) and the menu's
`DOWN raw -> display` pair is transposed until `touch_rotation` is set to 1; that
first pairing is how the frame was measured (hardware.md §5.1).

The `orientation ...` line is printed every time the stored rotation or a mirror
flag actually changes — i.e. about one second after each save in step 4, without
a reboot. If a save does not produce it, the value did not reach `svc_config`.

Failure shapes: `FT6336U probe 1/3 failed` (retried 50 ms apart),
`%lu consecutive read failures (shared I2C0 contention, or the controller stopped
answering)` — logged once every 100 failures, i.e. about every 2 s — followed by
`touch reads recovered after %lu failures` when the bus comes back, and
`svc_touch_init failed: ESP_ERR_NOT_FOUND -- continuing without touch` when the
controller never ACKs at all.

### Pass criteria

- ACK at 0x38 on the first probe (or a recorded reason why it took three).
- The orientation recorded: on the ES3C40P rig that is **rotation 1, no mirror**
  (measured 2026-12-26, `hardware.md` §5.1); for a new panel or display
  orientation, all 16 cells of the grid marked and the winner committed to
  `hardware.md` §5.1 + `STATUS.md`.
- With the winner set: all four corners and the centre land under the finger, the
  face's SET button opens the control page from anywhere inside its zone, a tap
  outside it changes nothing, and a save applies within ~1 s with no reboot.
- No repeated read-failure lines in a quiet 5 minute soak.

### Known risk points

- **The frame is measured, the orientation is a setting.** The bonded FT6336U
  reports the panel's own **320x480 portrait** axes (`HAL_TOUCH_MAX_X/Y` =
  319/479, `docs/hardware.md` §5.1) while the ST7796S is driven **480x320**;
  `touch_rotation` is what turns one into the other, and on the rig it is 1. Do
  not "fix" a tap that lands in the wrong place by editing
  `HIL_TOUCH_MAX_X/Y`: a wrong rotation cannot be repaired by the clamp, and a
  wrong clamp cannot be repaired by a rotation. The HAL's clamp warning (step 3)
  is the guard for the second case: it firing mid-glass means the panel in the
  build is not the one that was measured.
- **Shared I2C0** — the FT6336U, the DS3231SN and all sensors share SCL 17 /
  SDA 18. The bus runs at **400 kHz** (`HAL_I2C_FREQ_HZ` in
  `hal_i2c_esp32.c`); `CONFIG_PDL_I2C_FREQ_HZ` / `PIN_I2C_FREQ_HZ` (100 kHz) are
  **not** what the HAL uses, so do not assume 100 kHz timing.
- **No GPIO interrupt** — INT (GPIO5) is polled, not an ISR, because the bus
  mutex cannot be taken from an ISR. Latency is at most one 20 ms poll; do not
  add an ISR to "fix" it.
- **INT pull-up** — the driver enables the ESP32 internal one (~45 kR), fine for
  a short trace and weak for a long one; whether the module fits its own is a
  board question (`hardware.md` §5 (c)).
- **GPIO3 is a strapping pin** (JTAG source select) and doubles as touch RST.
  Nothing may hold it low through a reset.
- **Rotation mid-gesture** — changing the rotation while a finger is down moves
  that press's `UP` into the new frame. Harmless for a tap, worth knowing for a
  drag; wait for the lift between cells.
- **Rig pin map** — if the rig's touch pads differ, the change is an edit to `pdl_pins_es3c40p.h`
  (reached through `pdl_pins.h`; the board headers are the only pin source). Do
  not add a second pin header or a Kconfig pin entry.

### Rig only — the LVGL touch menu (`ui_menu.c`)

On the ES3C40P rig the same touch feed drives an overlay over the clock face
(the legacy path's equivalent is the SET button + control page in
`ui_producer.c`; on this board `ui_producer` never starts):

1. **Open.** Long-press the clock face for >= 500 ms, or tap the **top-right
   50 x 50 px corner**. Both log `ui_menu: menu opened (long-press)` /
   `(corner tap)` -- ending `bg opa 240/255 (94%), 7 rows` (LVGL's opacity scale
   is 0..255; it was 204/255 = 80 % until the 2026-12-26 bench asked for a
   darker sheet) -- followed by `menu open: lvgl heap free ...`; the
   near-opaque "Settings" sheet appears over the face and the clock keeps
   ticking faintly behind it. A tap elsewhere on the face, and a drag of more
   than 24 px, open nothing.
2. **Controls.** `-` / `+` on **Backlight** and **Adhan volume** (10 % per tap,
   `ui_menu: backlight -> N%` / `adhan volume -> N%`), the **Adhan: OFF / FULL /
   SHORT** button cycles the mode (`adhan mode -> SHORT`), the **Night lamp**
   row's `Lamp: OFF / MANUAL / AUTO` button cycles the strip's `led_mode`
   (`night lamp -> MANUAL`; OFF -> MANUAL -> AUTO -> OFF, the enum's own order),
   the **Hijri date** row's `-` / `+` step `hijri_offset_days` by one day
   (`hijri offset -> +1`, clamped to +-3, and the row's own date changes with it),
   **Test adhan** queues
   a full playback of `/storage/adhan.mp3` (`test adhan queued`), **Device info**
   swaps the page, **Close** dismisses.
   Every press logs its hit test before it acts:
   `ui_menu: touch DOWN (x,y) -> <name> (btn N, settings page)`, where `<name>`
   is `background` (btn -1) or one of `backlight -`, `backlight +`,
   `adhan volume -`, `adhan volume +`, `adhan mode`, `night lamp`,
   `hijri date -`, `hijri date +`, `test adhan`, `device info`, `close`, `back`;
   the page word is `device info` on the second page. **A tap on the bare sheet,
   in the 4 px between two rows or outside the 480 x 320 frame must print
   `background` and change nothing** -- `menu_run_action()` is only reached for a
   real button. Read the printed
   pair back against where the finger was: coordinates that do not match the
   spot touched mean `touch_rotation` / `touch_mirror_x` / `touch_mirror_y` in
   `POST /api/config` are wrong for this board, not a hit-test fault. The panel's
   own frame is no longer a suspect: it is measured at 320x480
   (`HIL_TOUCH_MAX_X/Y` = 319/479) and the rig's installed setting is rotation 1,
   no mirror. `svc_touch`'s `DOWN raw (x,y) -> display (x,y)` line (INFO, one per
   press) is the other half of the comparison: `display` must be
   `(479 - raw_y, raw_x)` on this rig.
3. **Night lamp.** The row's label and the `night lamp -> <MODE>` log must agree
   with `GET /api/config`'s `led_mode` (0 OFF / 1 MANUAL / 2 AUTO) and survive a
   reboot. **MANUAL is the "on" state and it is the manual window that lights
   the strip** (`led_manual_on_min`..`led_manual_off_min`, default 20:00-07:00
   local): the status line prints the window it will be lit in
   (`night lamp MANUAL: on 20:00-07:00`), so a strip that stays dark on a
   daytime bench is the window, not a fault -- set the window over the web UI
   (or run the check in the evening) to see the LED come on. `svc_led_set_mode()`
   wakes `svc_led`, so the change lands in well under a second, not on the 30 s
   tick. AUTO is Maghrib -> sunrise plus the lux test: with no VEML7700 fitted
   (`PDL_HAS_SENSOR_VEML7700` is 0 on the rig) the read fails and `svc_led`
   holds the lamp dark -- a missing sensor is never read as darkness
   (`svc_led.c` compute_want()) -- so **MANUAL is the state to watch on the
   rig**; AUTO lights only with the sensor wired and a trusted clock.
4. **Hijri date.** The row prints `--` while the clock is untrusted (the same
   `valid && !rtc_untrusted` gate as the prayer rows) and a date such as
   `15 Dhul Hijjah 1448` once it is trusted. Each `+` tap moves the date one day
   forward and the status line repeats it (`Hijri 16 Dhul Hijjah 1448 (offset
   +1)`); the log prints `ui_menu: hijri offset -> +1`. The value must equal
   `GET /api/config`'s `hijri_offset_days`, survive a reboot, stay inside
   -3 .. +3 (a tap at the limit prints `Hijri offset is already at its limit`
   and logs nothing), and the clock face's own Hijri line must agree with the
   row within one 10 s poll (`lvgl_port.c` `lvgl_feed_hijri()`). Check with
   offset 0 that the row and the face still match the AlAdhan reference for
   today -- the offset is applied once, inside `svc_config_get_hijri_date()`,
   and applied twice would show as a two-day gap at +1.
5. **Device info.** The page shows `IP: <addr>` (or `IP: not connected`),
   `Firmware: <version>` + `Build: <date> <time>` from the app descriptor, the
   16-hex API token and a QR encoding `CHRONOLINK_TOKEN:<token>`. Scan it with a
   phone and check the text equals the token the web UI's Setup Authentication
   field shows; the token is the same value `api_token` prints on the bench
   console.
6. **Auto-dismiss.** With the sheet open and no touch for 10 s the log shows
   `auto-dismiss: no touch for 10 s` and then `menu closed (auto-dismiss)`; the
   face is back and no button was pressed. Any touch restarts the 10 s.
7. **Heap.** The `menu closed: lvgl heap free ...` figure must equal the face's
   build-time `lvgl heap: free ...` figure (ui_prayer_face.c) -- the overlay
   allocates nothing that outlives it.
8. **Setup screen wins.** If the provisioning AP comes up while the menu is open
   the port closes it (`menu closed (provisioning AP up)`) and the setup QR is
   not covered by a sheet.

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| Vendor ID / chip ID / probe count | | |
| Winning rotation / mirrors | | |
| Published frame (480x320 or 320x480) | | |
| Corner error at the winner (px) | | |
| Real `UP` ever seen? (Y/N) | | |
| Hijri row offset round-trip (-3..+3, row = face = `GET /api/config`) | | |
| Notes (MOVE rate, read failures) | | |

---

## Stage 3 — night lamp (WS2812B)

**Goal.** The lamp lights: on V4 that is **one** LED1 -- the board has no chain
and no far end (`hardware.md` §4) -- and it must show the commanded colour and
stay steady (the `VIH` question). OFF / MANUAL / AUTO, lux hysteresis, the
palette cycle, brightness and the web round-trip all behave. Closes the matrix
rows `chronolink_hal — WS2812B (RMT)` and `svc_led`, and items 1–14 of the
[night-lamp-design.md](night-lamp-design.md) §10 checklist. Item 12 also needs
stages 1 and 2 (a tap needs a panel); item 7 is re-checked in stage 7; item 8 is a
CPU measurement that may have to be recorded as "not measured" if the bench has
no profiler.

### Procedure

1. Before power: LED1's DIN comes from GPIO1 through **R26 (100 R)**, the LED is
   on the **5 V** rail (not 3.3 V) and grounds are common. The V4 board fits
   **one** WS2812B, LED1, with `DOUT` -> NC (TRM 4.5), so there is no chain to
   count. The firmware clocks `HIL_NIGHTLAMP_LED_COUNT` = **1** pixel, which is
   the fitted count: one frame is 3 bytes and nothing is clocked into a dangling
   pad. Do not pass `-DHIL_NIGHTLAMP_LED_COUNT` for this board during the run.
   Budget the current: one WS2812B at full white is ~60 mA worst case, on the
   same 1.5 A PTC as the panel and the amplifier. A strip clipped onto the rig
   is the only place a count mismatch can show itself, and it needs a rebuild
   with the strip's length: a chain **longer** than the constant leaves its tail
   stale, a **shorter** one is harmless.
2. Boot: the lamp must stay **dark**, and no `WS2812B on GPIO1: RMT TX ...`
   line appears — the RMT channel is claimed lazily on the first colour, so
   silence here is the pass condition (design §10 item 1).
3. From the portal's **Night Lamp card**, set mode MANUAL and a colour. Expect
   `mode OFF -> MANUAL`, `colour #...... -> #......`, then on the first frame
   `WS2812B on GPIO1: RMT TX @ ... Hz, T0H=... T0L=... T1H=... T1L=... ticks`,
   and `lamp ON (MANUAL ...)`. The change lands within about a second, no reboot
   (item 2).
4. Look at LED1: correct colour, steady, no flicker. That is the `VIH` question —
   WS2812B wants ~0.7 x VDD (3.5 V at 5 V) and the ESP32-S3 drives 3.3 V
   ([hardware.md](hardware.md) §4). If LED1 misbehaves the fix is a level shifter
   (e.g. 74AHCT1G125), not a pull-up and not a timing tweak. On a strip clipped
   onto the rig, the far end is the additional question.
5. Brightness 100 -> 50 -> 10 -> 0 %. At 50 % the latched frame is half of
   `led_color` per channel; at 0 % the lamp fades to black and the channel is
   released (`WS2812B released (the strip keeps its last latched colour)`) while
   `led_mode` stays MANUAL (item 10). 100 % restores the colour.
6. Palette cycle: enable `led_cycle_enable` with the four default colours. The
   colour advances one step every ~3.5 s (3516 ms) and closes the loop in about
   an hour; no visible stepping, no frame burst after a stall (item 11). Then set
   a 300 s period and four new colours: expect
   `cycle period 3600 s -> 300 s (step 3516 ms -> 293 ms)` and
   `palette[n] #...... -> #......`, visible stepping every ~0.3 s, loop in 5 min,
   and the phase restarting at entry 1 (item 14).
7. OFF: the lamp fades out, `lamp OFF`, then the channel is released (item 9).
   After release the lamp must **stay black** — a latched frame, not a floating
   data line.
8. AUTO needs a trusted snapshot and a trusted clock:
   - with a snapshot: `prayer window in use (Maghrib -> sunrise)`, lamp on after
     Maghrib and off after sunrise (item 3);
   - without one: `no usable prayer snapshot -- AUTO falls back to 18:00-06:00`
     and exactly one log line per transition (item 4);
   - with an untrusted clock: `no trusted time -- the lamp stays dark until the
     clock is valid`. The lamp staying dark is correct here, not a failure.
9. Lux hysteresis and dwell (items 5, 6): cover and uncover the VEML7700 by hand.
   Nothing toggles while the reading sits inside 10..20 lux, transitions are at
   least 5 s apart, and a 2 s shadow does not switch the lamp on. Watch for
   `lux read failed (...) -- holding lamp state`: a failed read must hold, not
   flip.
10. Web round-trip (item 13, doable without the lamp): the Night Lamp card saves
    `led_mode` / `led_color` / `led_brightness` / `led_cycle_enable` / the manual
    window / palette / period, a reload returns the new values, a POST without the
    token is 403, and each out-of-range case returns `400 partial_apply` with that
    field unchanged.
11. Panel control page (items 12 and 16) once stages 1 and 2 pass: the face's
    SET button opens the CONTROL page and BACK returns; `MODE` cycles
    OFF -> MANUAL -> AUTO -> OFF, `BRI-`/`BRI+` step the lamp brightness by 10 %,
    `CYCLE LAMP` and `BL` flip their switches, and each row's label follows; two
    taps 100 ms apart act once; a tap on the provisioning screen does nothing;
    a face tap outside the SET zone changes nothing.
12. Reboot mid-window (item 7): at a time inside the AUTO window, pull power and
    let it come back. Mode, colour, brightness and the cycle switch are re-read
    from NVS, so the lamp returns with the same look; with the cycle on it
    restarts at palette entry 1 rather than resuming mid-hue (the phase is not
    persisted). CPU cost (item 8): with the cycle running the lamp transmits
    roughly 1024 frames per hour (one per step, ~0.009 % of one core at the upper
    bound) and a static colour transmits nothing — measure it, or record that the
    bench could not.

### Expected serial observations

```
I (...) svc_led: started
I (...) svc_led: mode OFF -> MANUAL
I (...) svc_led: colour #2a1200 -> #ff8000
I (...) hal_ws2812b: WS2812B on GPIO1: RMT TX @ ... Hz, T0H=... T0L=... T1H=... T1L=... ticks, ...
I (...) svc_led: lamp ON (MANUAL, ...)
I (...) svc_led: lamp OFF (...)
I (...) hal_ws2812b: WS2812B released (the strip keeps its last latched colour)
```

Error shapes that matter: `hil_nightlamp_init failed (no RMT channel)`,
`hil_nightlamp_set_color failed -- retrying the same step` (once per retry, not a
storm), `config led_mode %u out of range -- treating as OFF`.

### Pass criteria

- Lamp dark at boot, dark after OFF and dark after channel release.
- LED1 correct at 100 %, 50 % and 10 %; on a rig strip every LED is identical and
  the far end is clean (V4 has no far end).
- MANUAL and AUTO reachable from the web and from a tap, applied within ~1 s, no
  reboot.
- Hysteresis and the 5 s dwell hold; a 2 s shadow does not light the lamp.
- No repeating `hil_nightlamp_* failed` in a 5 minute soak.

### Known risk points

- **`VIH` (3.3 V logic into a 5 V part)** — the documented open question
  (`hardware.md` §4). On V4 only LED1 answers it; a clipped-on rig strip adds
  the far end. Do not raise the data-line voltage or move the lamp to 3.3 V to
  compensate.
- **Supply sag** — full-white LED1 plus the panel plus the amplifier can brown
  out. Measure at the LED, not at the PSU.
- **LED count mismatch** — `HIL_NIGHTLAMP_LED_COUNT` is a build-time define
  (default **1**, `components/hil/include/led_api.h:26`); changing it is a
  rebuild. V4 cannot mismatch: one fitted LED and a default of 1. On a
  clipped-on rig strip a chain longer than the constant silently shadows its
  tail; a shorter one is harmless -- count the strip before the run and pass its
  length.
- **RMT channel discipline** — one TX channel, claimed on first use and released
  when the lamp goes dark; two frames never interleave (`SetPixels` holds the
  channel mutex, and a WS2812B shifts one continuous stream).
- **Brightness 0 is not OFF mode** — the channel is released but `led_mode` is
  unchanged; a test expecting OFF mode after a 0 % write is testing the wrong
  thing.
- **Not fitted on the ES3C40P rig** — record this stage **N/A** there unless a
  strip is deliberately clipped to a free GPIO (then the pin change is a
  `pdl_pins.h` edit and `HIL_NIGHTLAMP_LED_COUNT` must match that strip).

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| LED count fitted / HIL count | | |
| Far-end behaviour (rig strip only — V4 has no far end) | | |
| Lowest usable brightness | | |
| Cycle observed (step interval, loop time) | | |
| Hysteresis + dwell (fresh / covered / uncovered) | | |
| Notes (level shifter used? current at full white) | | |

---

## Stage 4 — audio / adhan (V4 only)

**Goal.** `/storage/adhan.mp3` decodes and plays through the MAX98357A at the
configured volume, the amplifier returns to shutdown afterwards, and the
resource figures in [audio-adhan-design.md](audio-adhan-design.md) §7 stop being
"pending build". Closes the `audio MAX98357A` / `svc_audio` rows.

> **On the ES3C40P rig the audio backend is the ES8311 codec + FM8002E amp.**
> Its audio chain is two different chips in series, **both** fitted (user
> manual §3.1 items 16/18, §3.2 items 4/16): ESP32-S3 -I2S (MCLK 4 / BCLK 5 /
> WS 7 / DOUT 8, DIN 6 unused)-> **ES8311** codec (I2C 0x18, MIC ADC in)
> -analog-> **FM8002E**
> amplifier -> speaker. Since 2026-12-24 `hal_audio_es8311.c`
> (`PDL_AUDIO_BACKEND_ES8311`) drives both: the codec over I2C (probe, then the
> vendor stack espressif/esp_codec_dev's register sequence, hardware volume in
> DAC register `0x32`, `play()` passing the samples
> through untouched) and the FM8002E gate on `PDL_PIN_AUDIO_AMP_EN` (GPIO1,
> ACTIVE LOW, `T_D` >= 100 ms). The log line is `ES8311 ready ...`, not
> `MAX98357A I2S ready`; `SD_MODE ...` never appears (that is the V4 part).
> This stage's MAX98357A acceptance text is V4-only in wording; the rig's
> audio row is stage 4 with the ES8311 backend and its **first sound is not yet
> verified on the bench**.

### Procedure

1. Put the asset in place. The host copy is `data/adhan.mp3`;
   `pio run -e single_mcu -t uploadfs` writes the whole FATFS `storage`
   partition, which is the only FATFS in the project (never SPIFFS/LittleFS).
   **`uploadfs` erases `storage`**: it removes `/storage/timetable.json` (which
   regenerates at the next boot) and any uploaded mosque calendar. Re-upload the
   calendar afterwards if the unit is a configured one.
2. Boot and confirm nothing audio-related happens: no `MAX98357A I2S ready`, no
   `SD_MODE GPIO2 high`. I2S is created at playback and deleted after it —
   silence at boot is the pass condition ([boot.md](boot.md) `HAL_Init()` step 8).
3. Trigger a playback. Any of:
   - wait for a real prayer time (the honest test, but slow);
   - run the test harness, which points the device at a mock NTP server and
     boots it at a scenario time so a prayer fires within seconds:
     `python test_harness/run_all.py --port COM7 --quick` or
     `python test_harness/run_all.py --port COM7 --only single_prayer`
     (see `test_harness/README.md`);
   - build with `CONFIG_AUDIO_TEST_ENABLE=y` for a **test tone** through the HAL
     (bench harness only, off in shipped images — it does not exercise
     `svc_audio`, the decoder or the volume path).
4. Read the playback: `%s adhan: mode=%s volume=%u free_heap=%u` ->
   `decoder opened: free heap ... -> ... (delta ... bytes)` ->
   `SD_MODE GPIO2 high -- amplifier enabled (waited ... ms for tON)` ->
   `MAX98357A I2S ready` -> `%s decode: N frame(s), mean ... us, max ... us` ->
   `%s adhan complete` -> `SD_MODE GPIO2 low -- amplifier in shutdown` ->
   `MAX98357A I2S deinitialized`.
5. Listen: no click at start (the amplifier is released and only then are the
   clocks started, with a >= 10 ms tON guard) and no click or tail at the end
   (digital silence is flushed before shutdown — [hardware.md](hardware.md) §2.2).
   Record whether the level at `adhan_volume: 100` is adequate for the room; the
   path is capped at the board's ceiling — Q15 **19074** (-4.7 dBFS) on the
   shipped 12 dB JP1 strap, **13503** (-7.7 dBFS) with JP1 2-3 bridged, both from
   `PDL_AUDIO_GAIN_DB` — and the amplifier has no digital gain, so loudness is a
   speaker/amp-gain question, not a config one.
6. Sweep `adhan_volume` (0 / 50 / 100) through the portal and confirm 0 is silent
   and the steps are audible but not doubled: the attenuation lives in the HAL
   (`HAL_Audio_SetVolume()` once per playback, `HAL_Audio_ApplyVolume()` per
   buffer), so the log reads `software volume 100 % -> Q15 19074 of ceiling 19074`
   and `software volume 50 % -> Q15 9537 of ceiling 19074` on the 12 dB board.
   Above 100 is clamped by the HAL, never louder.
7. Truncation and failure shapes: remove or rename the asset and confirm
   `%s is absent or unreadable -- adhan skipped` and that the clock keeps
   running. A corrupt file must end in
   `no decodable MP3 frame in the asset`, not a hang.
8. Record the §7 figures while you are here: free heap before/after the decoder,
   the stack high-water line (`stack high-water: %u bytes free of %d`), and
   whether an adhan completes without `EVENT_AUDIO_ERROR`.

### Expected serial observations

```
I (...) svc_audio: task started (core ..., stack ..., prio ...)
I (...) svc_audio: Dhuhr adhan: mode=FULL volume=80 free_heap=...
I (...) svc_audio: decoder opened: free heap ... -> ... (delta ... bytes)
I (...) max98357a: SD_MODE GPIO2 high -- amplifier enabled (waited ... ms for tON)
I (...) max98357a: MAX98357A I2S ready
I (...) max98357a: software volume 80 % -> Q15 15259 of ceiling 19074
I (...) svc_audio: Dhuhr decode: ... frame(s), mean ... us, max ... us, ...
I (...) svc_audio: Dhuhr adhan complete
I (...) max98357a: SD_MODE GPIO2 low -- amplifier in shutdown
I (...) max98357a: MAX98357A I2S deinitialized
```

### Pass criteria

- Silent boot: no I2S channel and no SD_MODE line until a playback.
- One adhan plays end to end, audible at a sensible level, with no click at
  either end and no truncation.
- The amp returns to shutdown and the I2S channel is deleted after playback
  (`deinitialized` line present). Idle current back to the stage-0 figure.
- Free heap and stack high-water recorded; a missing asset degrades to "skipped"
  with the clock unaffected.

### Known risk points

- **`uploadfs` wipes `/storage`** — timetable and uploaded calendars included.
  On a unit that is already commissioned, back the calendar up first.
- **Sample rate** — the decoder refuses a rate other than 44.1 kHz
  (`decoded sample rate %d Hz != %d Hz (no resampler)`); re-encode the asset
  rather than adding a resampler for bring-up.
- **Mono in both slots** — the channel is 16-bit mono, and on ESP32-S3 the
  target-guarded `#else` arm of `I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG` gives
  `slot_mask = I2S_STD_SLOT_BOTH`; the driver's copy-mono path then duplicates
  the sample into both slots. SD_MODE at 0.46V typ selects the amp's (L/2 +
  R/2) summed mode, so the output is at full level — there is no ~6 dB loss to
  explain a quiet adhan. Do not raise the software ceiling past the board's
  `AUDIO_VOLUME_MAX_Q15` (19074 at 12 dB, 13503 at 15 dB): it is derived from
  `PDL_AUDIO_GAIN_DB`, and a higher number would push the rail-limited
  speaker past the 10.0 dBV design limit that figure exists to enforce.
- **Brownout on the first adhan** — the amplifier pulls a transient on the 5 V
  rail; if the board resets mid-adhan, that is stage 0's current budget, not
  `svc_audio`.
- **A dead amplifier is not a boot failure** — it surfaces as class 3a'/3a at
  the first playback (`EVENT_AUDIO_ERROR`), by design.
- **Do not add audio to `HAL_Init()`** to make bring-up easier; the lazy lifecycle
  is a deliberate fix (no idle I2S channel, no Play-vs-Deinit race).

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| Asset size / duration / rate | | |
| Decoder free-heap delta | | |
| Stack high-water | | |
| Volume sweep (0 / 50 / 100) | | |
| Clicks at start / end (Y/N) | | |
| Notes (mode, `EVENT_AUDIO_ERROR`?) | | |

---

## Stage 5 — sensors and RTC

**Goal.** The DS3231SN and each fitted sensor ACK on I2C0, the lux scale is
measured (the ~16x question), and RTC trust behaves: an untrusted clock blocks
prayer times, an NTP sync corrects the RTC and clears the flag. Closes the
`SHT4x / BME280 / VEML7700` matrix row and re-checks `RTC DS3231SN`.

### Procedure

1. Boot and read the registry:
   `Registered sensor '<name>' caps=0x..` then `Init OK: <name>` for each part,
   or `Init FAIL: <name> (<code>)` for one that does not answer. Which drivers
   are registered is decided by the `PDL_HAS_SENSOR_*` flags in the selected
   board header (`pdl_pins.h` -> `pdl_pins_v4.h` / `pdl_pins_es3c40p.h`), so a
   part that is fitted but absent from that list will never be probed. All four
   rig flags are 0 today; flip them (board-header edit + rebuild) before
   attaching the breakout on the rig.
2. `DS3231M ready` or `DS3231M not detected at 0x68` on tag `HAL_RTC` (the
   driver's strings still name the M grade; the fitted part is a **DS3231SN**,
   `hardware.md` §7). If the bus itself is down
   the log shows `Invalid I2C pins from pdl_pins.h ...` and both the RTC and the
   sensors are skipped — fix the bus first (stage 2 already proves it if touch
   works).
3. **Lux scale** (the one sensor value with a visible consumer). In AUTO mode the
   lamp transition line carries the reading:
   `lamp ON (AUTO, %d.%d lux...)`. Put a phone lux meter next to the VEML7700,
   cover/uncover it and compare. A ratio near 16 is `STATUS.md` known issue 1
   (the default gain/integration config), not a wiring fault. Record the ratio.
4. **Temperature / humidity / pressure have no consumer today** — no screen, no
   endpoint, no log reads them. The pass criterion is therefore the `Init OK`
   line plus (optionally) a temporary harness call to `sensor_get_temperature()`
   / `_humidity()` / `_pressure()` and a sane reading. Do not add a portal
   endpoint for this during bring-up.
5. **RTC trust.** Power the board with the RTC's backup cell removed (or the
   oscillator stopped), so `OSF` is set. Expect
   `OSF set: RTC oscillator stopped since last check -- ...`, then the UI showing
   `--:--` (and the red warning banner once the device is more than 60 s past
   boot), and the prayer service logging
   `time is untrusted (OSF set or corrupt year) -- refusing to publish`.
   That is the pass condition: untrusted time must **not** produce prayer times.
6. Let NTP run (`NTP sync ok (...)`), then confirm the chain: the RTC is written
   and verified, the OSF flag is cleared
   (`hil_rtc_clear_lost_power_flag()`), the banner disappears, and
   `prayer times updated (...)` follows. If the write verification fails you will
   see `RTC write verification failed -- ...`.
7. Power-cycle with the cell fitted: the time must survive and the UI must **not**
   show the untrusted banner. Then check the hourly correction runs:
   `hourly correction: snapped system clock to RTC (drift ... s)`.
8. On the rig, sensors and RTC exist only if they are wired to the I2C header;
   record **N/A** otherwise. The rig's own I2C devices (if any) are not in the
   V4 pin map — pins come from the selected board header (`pdl_pins_v4.h` / `pdl_pins_es3c40p.h`) through `pdl_pins.h` only.

### Expected serial observations

```
I (...) hal_sensors: Registered sensor 'veml7700' caps=0x..
I (...) hal_sensors: Init OK: sht4x
I (...) hal_sensors: Init OK: bme280
I (...) hal_sensors: Init OK: veml7700
I (...) HAL_RTC: DS3231M ready
I (...) svc_led: lamp ON (AUTO, 12.4 lux...)          <- the only visible lux value
I (...) svc_time: NTP sync ok (...): UTC ....
I (...) svc_time: hourly correction: snapped system clock to RTC (drift ... s)
```

### Pass criteria

- Every fitted part reports `Init OK`; nothing reports `Init FAIL` that is
  actually fitted (a part in the list but missing from the board is a config
  question, record it).
- Lux ratio to a reference meter recorded (≈16x is known issue 1, not a fault).
- OSF set -> untrusted UI + no prayer times; NTP sync -> RTC written, OSF
  cleared, banner gone, prayer times published.
- Time survives a power cycle with the backup cell fitted, and no banner appears.

### Known risk points

- **I2C at 400 kHz, not 100 kHz** — `STATUS.md` known issue 2: the Kconfig value
  is ignored. A marginal pull-up (long trace, weak internal pull-up) fails at
  400 kHz while it would pass at 100 kHz; that is the first thing to check on a
  flaky sensor.
- **One bus, one mutex** — touch polling takes the bus 50 times a second. A
  sensor that stretches the clock can surface as intermittent
  `hil_touch_read failed` instead of a sensor error.
- **RTC INT is wired but unclaimed** (`PDL_PIN_RTC_INT` is 6, not `-1`): the
  board is on the updated PCB, `pdl_board_init()` configures IO6 as an input
  with the internal pull-up and `GPIO_INTR_NEGEDGE`, and nothing installs a
  GPIO ISR service, so the edge is latched at the peripheral and never
  dispatched. Do not read time off the square wave — the line is a wake-up
  hint at best, and no consumer exists yet.
- **The backup cell** — a dead cell makes every power-up an OSF event, and the
  untrusted banner is then correct behaviour, not a bug.
- **Don't "fix" the lux scale by scaling in `svc_led`** — the correction belongs
  in the VEML7700 driver's gain/integration config, and the ratio must be
  measured first.

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| Sensors fitted / `Init OK` list | | |
| Lux ratio vs reference meter | | |
| OSF path observed (Y/N) | | |
| NTP -> RTC write + OSF clear (Y/N) | | |
| Notes (`Init FAIL` parts, cell state) | | |

---

## Stage 6 — network, provisioning and OTA

**Goal.** The provisioning AP can be joined and used, credentials can be handed
over, STA + NTP work, the write endpoints are token-gated and the OTA upload
lands in the inactive slot. This clears the "hardware verification open" note on
the `svc_network` provisioning row in [STATUS.md](STATUS.md) and confirms the
`svc_http` OTA path. Behaviour reference: [boot.md](boot.md) "WiFi provisioning
mode", [Architecture.md](Architecture.md) §4.3,
[sessions/cr2-wifi-lockout-design.md](sessions/cr2-wifi-lockout-design.md).

### Procedure

1. **Headless board?** Build `single_mcu_debug` so the AP passphrase is printed
   (`AP passphrase (bench debug): <16 hex>`) right after
   `Starting provisioning AP (SSID: ChronoLink-XXXX)`. On a board with a panel,
   read it off the provisioning screen instead.
2. **Join the AP -- the setup page opens by itself.** SSID `ChronoLink-<last
   two STA MAC bytes>`, WPA2-PSK on channel 1, up to 4 clients, passphrase 16
   uppercase hex characters generated per entry. **OOBE captive portal
   (2026-12-26):** the phone raises its **"Sign in to network"** sheet within a
   second or two of joining -- the OS connectivity probe is answered twice
   over: UDP/53 hijack (`components/svc_network/src/captive_dns.c`, every A
   record -> the AP's own address, so the probe hostnames resolve to the
   device) and a 302 to `http://192.168.4.1/` for the probe URIs
   (`/generate_204`, `/gen_204`, `/hotspot-detect.html`,
   `/library/test/success.html`, `/connecttest.txt`, `/ncsi.txt`,
   `/redirect`) plus any other unmatched GET (`svc_http.c`). Tapping the sheet
   lands on the portal with no URL typed. Both halves are **AP-mode only**
   (`svc_network_is_ap_mode()`): on the site WiFi the same requests still get
   the stock 404. Browse to `http://192.168.4.1/` by hand if the sheet does
   not appear. Pass: the page loads **and does not half-render** (see the
   `httpd_sock_err` risk point below), the provisioning screen and the portal
   agree on SSID/passphrase/address, and `GET /api/config` answers **without**
   any token (reads are open in every mode).
3. **Write gating in AP mode.** `POST /api/wifi` (and `/api/config`,
   `/api/timetable`, `/api/reboot`) must work **without** the
   `X-Chronolink-Auth` header but **only** with `Content-Type: application/json`;
   a form-style POST is refused. Outside those four exempt paths every write
   needs `X-Chronolink-Auth: Bearer <device token>`.
4. **Hand over real credentials.** `POST /api/wifi` with the site SSID/password:
   expect `STA started, connecting...` -> `Associated to AP, waiting for IP...` ->
   `Got IP: <ip>`, and the AP going away. The clock face returns, NTP follows
   (`NTP sync ok (...)`), and the timetable is regenerated if the location or time
   changed.
5. **Recovery path (wrong password).** Save a wrong password. Expect
   `auth-class reason=..., consecutive=1..5` about 1/2/4/8 s apart, then
   `Starting provisioning AP (...)`, i.e. roughly **30 s** after boot. Join it,
   correct the password, then confirm the 10 minute cooldown (failures are not
   counted during it) and that `Got IP` clears it.
6. **Slow path (router off).** With a correct password but no AP in range:
   `Disconnected (reason=201 ...)` counts up to
   `AP unreachable (24 consecutive failures), ...` at roughly the 10 minute mark,
   then the same provisioning AP. Both counters must stay frozen while the AP is
   up.
7. **Timeouts.** With the AP up and no HTTP traffic it exits after 15 minutes
   idle; with steady traffic it still exits at 30 minutes absolute. On the setup
   path with **still no credentials stored** the device reboots (`esp_restart()`,
   log: `setup AP timed out with no credentials stored; rebooting for a clean
   setup AP`) and comes back with a **rotated** passphrase -- it does not cycle
   the link in place; when credentials WERE stored during the session the link
   stays down for 10 minutes and the re-entry worker's `start()` then takes STA.
   On the recovery path it returns to STA. Verify the
   power-cycle escape hatch: pulling power clears the counters, so the AP comes
   back in ~30 s on a still-wrong password.
8. **NTP endpoint.** On a `single_mcu_test` / `single_mcu_debug` image,
   `GET /debug/ntp` reports the time/sync state; the handler does not exist in the
   shipped image.
9. **OTA.** `POST /api/ota` requires **both** the device token and
   `X-OTA-Token: <OTA_SHARED_TOKEN>`. With the shipped default
   (`change-me-before-flashing`) the endpoint refuses with `403 ota_disabled` —
   verify that first, then rebuild with a real `-DOTA_SHARED_TOKEN=...` (a
   `build_flags` change, full rebuild) and upload a `.bin` from the portal: it
   streams to the inactive slot, sets the boot partition and reboots; the new
   image runs and `OTA image marked valid (rollback cancelled)` appears at the end
   of `app_main()`. A wrong or missing `X-OTA-Token` returns `401` and leaves the
   running image untouched.
10. **Rollback.** Upload an image that never marks itself valid (a deliberately
    broken build). The bootloader must revert on the next reset. An earlier
    rollback test left `stage3_rollback.log` and `firmware_v3_bad.bin` in the repo
    root — reuse the log format, but check that the artefact still matches the
    current partition layout before reusing the file.

### Expected serial observations

```
W (...) svc_network: Starting provisioning AP (SSID: ChronoLink-1A2B)
W (...) svc_network:  AP passphrase (bench debug): 0A1B2C3D4E5F6071   <- debug build only
I (...) svc_network: STA started, connecting...
I (...) svc_network: Associated to AP, waiting for IP...
I (...) svc_network: Got IP: 192.168.1.42
W (...) svc_network: auth-class reason=205, consecutive=1        <- wrong-password test
I (...) svc_network: setup re-entry: credentials now present, STA path taken
I (...) svc_http: HTTP Server started on port 80
W (...) svc_http: API token (debug): ...                        <- debug build only
W (...) svc_http: OTA rejected: shared token still set to default
```

### Pass criteria

- AP joinable from a phone and a laptop; portal usable; the provisioning screen
  and the AP identity agree.
- Credentials handed over without a token in AP mode, but only as
  `application/json`; a write to a non-exempt path without the token is 403.
- STA + IP + NTP in the expected order; both failure paths (wrong password,
  router off) end in the provisioning AP with the documented timings.
- 15 min idle / 30 min absolute exit observed. If the full wait is impractical,
  shorten the observation by reading the armed timers from the log and say so in
  the record.
- OTA with a real `OTA_SHARED_TOKEN` succeeds; with the default token it is
  refused; a bad token leaves the image running; a non-marking image rolls back.

### Known risk points

- **The AP passphrase and the API token are secrets.** The debug print exists so a
  headless board can be provisioned. Do not leave a `single_mcu_debug` image
  flashed, and never paste a captured log into a document or an issue.
- **OTA token default** — the compile-time default is in the public source tree,
  which is exactly why the endpoint refuses while it is unset. Set it per build.
- **`X-Chronolink-Auth` vs `X-OTA-Token`** — OTA needs both; the device token is
  the primary gate, the OTA token is defence in depth.
- **Channel 1 congestion** — the AP is fixed to channel 1; several boards flapping
  on one bench can look like an auth failure.
- **`httpd_sock_err: error in send : 11` (EAGAIN) during the page load** — the
  setup page is 94 763 B of HTML and 24 681 B of it gzipped (the form a browser
  is served; `GET /` picks the gzip array on `Accept-Encoding: gzip` and falls
  back to the raw one), and the httpd streams it through one blocking `send()`
  loop, so a send that cannot make progress inside the socket's send timeout
  aborts the response and the page half-renders. Since 2026-12-26 the session
  table is 13 (was 7), `send_wait_timeout` is 3 s (it was 5 s by default and
  10 s for a while — 10 s on a single-task server is how long one stalled
  client blocked every other one), and
  `sdkconfig.defaults` raises `CONFIG_LWIP_MAX_SOCKETS` 10 -> 16,
  `CONFIG_LWIP_TCP_SND_BUF_DEFAULT` / `CONFIG_LWIP_TCP_WND_DEFAULT`
  5760 -> 11520 (then 11520 -> 23040 on 2026-12-27, see the throughput bullet
  below) and `CONFIG_LWIP_TCP_RECVMBOX_SIZE` 6 -> 10 (then 10 -> 18, the
  Kconfig's own WND/MSS + 2 formula for the new window). A persisted
  `sdkconfig.<env>` wins over the defaults: the shipped `sdkconfig.single_mcu*`
  files must carry the same values, and a fresh clone regenerates them. If the
  error still appears, capture the log line and the phone model before touching
  the numbers again.
- **`GET /` headers answer in ~11 ms but the body trickles** -- fixed by Phase E
  (2026-12-27). What it was: one 24 681 B gzip body, and
  `req /: fd=… cli=… mode=… bytes=… build_us=… send_us=…` in the log splits the
  handler's own work from the socket write (see `docs/STATUS.md`,
  bulk-throughput diagnostics). A large `send_us` with a small `build_us` means
  the transport, not the handler; `GET /debug/bw` sends the same flash bytes with
  no handler logic at all and names the slow chunk. Both the `req` line and
  `/debug/bw` exist only in the test-hook builds (CI greps the production ELF for
  `debug/bw`, `build_us=` and `largest_dma=`), so the production image prints
  nothing per request at INFO.
  **Measured baseline (2026-12-27, rig, STA `192.168.68.108`, RSSI -32 dBm):**
  ping 11 ms average, `GET /` (94 763 B raw) ~506 B/s, `GET /debug/bw?n=24681`
  (4 KB chunks) 6.72 s ~3.6 KB/s. The synthetic stream was as slow as the real
  page, which exonerated the handler, cJSON, FATFS and NVS -- the bottleneck was
  the TCP/IP -> WiFi TX path or internal-RAM starvation of the WiFi TX buffer
  pool, and the console showed the driver failing to allocate a dynamic TX buffer
  (`wifi:alloc eb len=752 type=4 fail`).
  **The fix (Phase E, permanent in every build):** `keep_alive_enable = true` in
  `svc_http_start()`, `CONFIG_LWIP_TCP_SND_BUF_DEFAULT` /
  `CONFIG_LWIP_TCP_WND_DEFAULT` 23040 and `CONFIG_LWIP_TCP_RECVMBOX_SIZE` 18,
  `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y` (WiFi and LWIP allocations prefer
  PSRAM, freeing internal DMA RAM for the TX buffers) and `TCP_NODELAY` on the
  two bulk senders only (`httpd_sock_nodelay()`). `CONFIG_FREERTOS_HZ` was
  deliberately left alone. A persisted `sdkconfig.<env>` wins over
  `sdkconfig.defaults`, so the four lines must be mirrored into it on any clone
  that already carries one -- see `docs/STATUS.md`, "Phase E build steps".
  **Measured after (same rig, same tools):** `GET /` 0.195 s (~498 KB/s, ~1 000x
  the baseline), `GET /debug/bw?n=24681` 0.130 s (~197 KB/s), and the browser
  load is instant (keep-alive + no Nagle on the body). If throughput ever
  regresses, revert `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` first.
- **Captive portal needs BOTH halves.** A phone only raises the sign-in sheet
  if the DNS answer resolves the probe hostname **and** the HTTP probe is
  redirected; if the sheet does not appear, check for
  `captive_dns: captive DNS hijack up: every A query -> 192.168.4.1` on the
  console (a `bind(UDP/53) failed` line means another listener owns the port)
  and that `svc_network_is_ap_mode()` is true at that moment. The AP still
  answers at `http://192.168.4.1/` either way.
- **Timers are RAM-only** — a power cycle clears counters, cooldowns and guards,
  so "it recovered on its own after I pulled the plug" is expected, not a bug.
- **Do not run the test harness and the OTA test at once** — the harness owns the
  serial port and rewrites the NVS NTP slot; interleaving them corrupts the
  observation.

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| AP SSID / channel / clients | | |
| "Sign in to network" sheet auto-appeared (Y/N) | | |
| Portal reachable at 192.168.4.1 (Y/N) | | |
| STA IP / time to `Got IP` | | |
| Recovery path entered after (s) | | |
| Slow path entered after (min) | | |
| OTA result (ok / refused / rollback) | | |
| Notes (`/debug/ntp`, cooldown, escape hatch) | | |

---

## Stage 7 — persistence and factory reset

**Goal.** Configuration survives a power cycle through NVS, and a factory reset
returns the unit to defaults and reboots cleanly. Re-checks the `svc_config` row
and the factory-reset path of the `boot_manager` row. Reference:
[boot.md](boot.md) "Reset mechanisms".

### Procedure

1. **NVS round-trip.** Change several unrelated settings (city preset, a prayer
   method, `touch_rotation`, a lamp colour, the NTP server) through the portal,
   then read `GET /api/config` and keep a copy. Power-cycle (not a soft reboot —
   pull power). Read `GET /api/config` again: every value must match, including
   the touch rotation. A value that reverts is an NVS write failure; look for
   `svc_config` warnings at boot (the service is non-fatal and runs on defaults
   when it cannot load).
2. **NVS under a full/flaky namespace.** Optional but cheap: boot with
   `boot_manager` reporting a broken NVS (`NVS init returned ..., erasing and
   retrying`) and confirm the device comes up on defaults rather than hanging.
3. **Factory reset.** `POST /api/factory-reset` (needs the device token; exempt
   in AP mode) writes NVS `boot_req/flag` and reboots. On the next boot expect, in
   order: `Factory reset requested via NVS (svc_http)`,
   `Factory reset: erasing NVS and /storage partition`, `NVS erased`,
   `storage partition erased (%u bytes)`, `Factory reset complete, rebooting`.
4. **After the reset:** the unit boots with factory defaults — the Horsham, UK
   preset (so `location_valid` is true and the clock computes prayer times), no
   WiFi credentials (so the provisioning AP comes up), a regenerated
   `/storage/timetable.json`, and default lamp/touch settings. `GET /api/config`
   must show those defaults, and the device token must be a **new** one.
5. **What must survive:** `otadata` (the boot slot preference) and `phy_init` (RF
   calibration) are deliberately not erased, so the unit stays on the same app
   slot and does not recalibrate. Confirm the same slot boots and that no
   re-calibration noise appears.
6. **Re-provision** the unit (stage 6, steps 2–4) to prove the reset left it
   commissionable, not merely booting.

### Expected serial observations

```
I (...) boot_manager: NVS initialized
W (...) boot_manager: Factory reset requested via NVS (svc_http)
W (...) boot_manager: Factory reset: erasing NVS and /storage partition
W (...) boot_manager: NVS erased
W (...) boot_manager: storage partition erased (8257536 bytes)
W (...) boot_manager: Factory reset complete, rebooting
```

### Pass criteria

- Every setting survives a power cycle unchanged, including the three touch keys.
- A factory reset completes with all five log lines, reboots once, and comes up
  with defaults + provisioning AP + a regenerated timetable.
- `otadata`/`phy_init` untouched (same slot, no recalibration).
- The unit can be provisioned again afterwards with no manual intervention.

### Known risk points

- **Do not pull power during the erase.** The window is short (NVS is 32 KB, the
  `storage` partition is ~7.9 MB) but an interrupted erase leaves a partition that
  mounts only after a reformat.
- **The reset flag is one-shot** — it is written, then read and cleared on the
  next boot. Two resets in a row must not reset twice.
- **Factory reset does not touch `otadata`**, so it cannot be used to escape a
  bad OTA image; that is what rollback (stage 6, step 10) is for.
- **A full NVS partition is not the same failure as a corrupt one** —
  `nvs_flash_init()` returning "no free pages" triggers erase-and-retry, which
  also discards the saved configuration. Record which happened.
- **Losing WiFi on reset is expected** and is exactly why the provisioning AP must
  work (stage 6) before this stage can pass.

### Record

| Field | V4 | ES3C40P rig |
|---|---|---|
| Result (PASS / FAIL / N/A) | | |
| Date / operator | | |
| Settings that survived the power cycle | | |
| Factory reset log complete (Y/N) | | |
| Defaults restored (city / AP / timetable) | | |
| Same slot after reset (Y/N) | | |
| Re-provisioned successfully (Y/N) | | |
| Notes (erase duration, token rotated?) | | |

---

## Recording results

A stage is closed only when the measured value is written where the project
keeps authoritative facts. Result blocks in this file are the raw evidence; the
rows below are the record.

| Stage | Row to update in [STATUS.md](STATUS.md) "Ownership and verification matrix" | Value lives in |
|---|---|---|
| 0 | (none) — but check that `PDL: pdl_pins.h, pdl_board_esp32.c` and `boot_manager` still read *verified* on this board | this file only |
| 1 | `chronolink_hal — display router + ST7796S` (**panel not wired**, RDDID all-zero) and `chronolink_hal — backlight LEDC` (**pending**) | [hardware.md](hardware.md) §6 (and §5 for the frame) |
| 2 | `chronolink_hal — touch FT6336U`, `svc_touch`, and the "SET button + control page" part of `ui_producer` | [hardware.md](hardware.md) §5 (a)–(e) |
| 3 | `chronolink_hal — WS2812B (RMT)` and `svc_led` | [hardware.md](hardware.md) §4, [night-lamp-design.md](night-lamp-design.md) §10 items 1–14 |
| 4 | `chronolink_hal — audio MAX98357A`, `svc_audio` | [audio-adhan-design.md](audio-adhan-design.md) §7 |
| 5 | `chronolink_hal — SHT4x / BME280 / VEML7700` (probe + ~16x lux) and `RTC DS3231SN` | [hardware.md](hardware.md) §5, §7, `STATUS.md` "Known issues" 1 |
| 6 | `svc_network` (provisioning "hardware verification open"), `svc_http` (OTA) | [boot.md](boot.md) provisioning section; the design doc's checklist |
| 7 | `svc_config`, `boot_manager` (factory reset) | [boot.md](boot.md) "Reset mechanisms" |

Rules for the edit itself:

- Replace the *pending* wording with the measured fact and the date, e.g.
  `**pending** — 5 kHz whine, curve below 10 %` becomes
  `verified 2026-12-04 — no audible whine at 50 %; usable down to 4 %`.
- **Do not delete a caveat you did not test.** If only part of a row was
  exercised, say which part, and leave the rest as pending.
- If a stage FAILED, add the finding to `STATUS.md` "Known issues (code)" or to
  the relevant design doc — a failing checklist item that is not written down
  gets rediscovered the hard way.
- If hardware and a document disagree, the **schematic wins** and the document
  gets fixed ([hardware.md](hardware.md) preamble).
- A long bench session is worth a short note under `docs/sessions/` (board,
  firmware commit, what passed, what failed). One page is enough; link it from
  this file's result block.

---

## Cross-links

| Topic | Document |
|---|---|
| Layer model and dependency rules | [Architecture.md](Architecture.md) |
| Startup order, reset mechanisms, rollback | [boot.md](boot.md) |
| PDL/HAL reference: init order, APIs, status codes, pins | [hal.md](hal.md) |
| The API services may use (thin adapters) | [hil.md](hil.md) |
| Board facts: module variants, MAX98357A wiring, WS2812B, FT6336U, backlight | [hardware.md](hardware.md) |
| Flash layout and partition sizes | [partitions.md](partitions.md), `../partitions.csv` |
| Night lamp design + its own verification checklist | [night-lamp-design.md](night-lamp-design.md) |
| Adhan pipeline design (§7 numbers are filled in by stage 4) | [audio-adhan-design.md](audio-adhan-design.md) |
| Prayer-time domain model | [prayer-times-model.md](prayer-times-model.md) |
| WiFi lockout / provisioning AP design | [sessions/cr2-wifi-lockout-design.md](sessions/cr2-wifi-lockout-design.md) |
| What is implemented vs. planned (this file's status source) | [STATUS.md](STATUS.md) |
| Serial-driven regression harness (mock NTP, scenarios) | `../test_harness/README.md` |
| Mandatory project rules | [CHRONOLINK_CONSTITUTION.md](CHRONOLINK_CONSTITUTION.md), [rules.md](rules.md) |

---

## Not covered by this checklist

Deliberately out of scope, so nobody assumes a green checklist means a shippable
unit:

- **RF and antenna behaviour** — range, throughput, coexistence. The PCB antenna
  area and the case are the usual culprits; ESP-IDF's own RF test tooling applies.
- **EMC / pre-compliance**, including the WS2812B and I2S edges.
- **Thermal soak** — hours at 100 % backlight plus a lit lamp plus an adhan, in
  a closed case, measuring the regulator's temperature.
- **Mechanical fit** — panel, touch layer, diffuser, buttons, cable routing.
- **Long-term RTC drift** — the hourly correction exists; measuring it is a
  multi-week job, not a bench stage.
- **Production test fixture** — a factory jig needs a scripted subset of these
  stages plus a fixture, which does not exist yet.
- **SD card support** — the V4 pin map allocates a CS (GPIO9) but there is no
  driver; the rig's SDMMC card is not used by this firmware. Adding either is a
  feature, not bring-up.
- **Prayer-time accuracy** — that is settled by the host tests and the AlAdhan
  comparison in `STATUS.md`, not on the bench.
- **ES8311 codec / FM8002E amp audio, gamma-corrected dimming, per-LED effects, a palette longer than
  four entries** — planned work, see [ROADMAP.md](ROADMAP.md) and
  [STATUS.md](STATUS.md).

---

*Created 2026-12-01. No stage has been run against this document yet: every
result block above is empty on purpose, and the `STATUS.md` rows named in
"Recording results" are still pending until the bench fills them in.*

