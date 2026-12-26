# Board Support

ChronoLink builds one firmware tree for more than one hardware target: the
production **ChronoLink V4 PCB** and the **ES3C40P** bring-up rig. This document
is the reference for how a board is selected, how pins are defined per board,
and how to add a new one.

Authoritative behaviour lives in the code: `components/chronolink_hal/include/
pdl_pins.h` (the dispatcher), the board pin headers `pdl_pins_v4.h` /
`pdl_pins_es3c40p.h`, and the `build_flags` of each environment in
`platformio.ini`. If this guide disagrees with them, the code wins -- fix this
guide in the same change.

## Architecture Overview

Board selection is a **PlatformIO build-flag decision, not a Kconfig one**. Each
environment passes exactly one board flag through `build_flags`, and a dispatcher
in the PDL layer (layer 1) includes the matching board header. Everything a
board is -- its pins, its identity, its capabilities -- lives in that one
header.

### One file per board

```
components/chronolink_hal/include/
  pdl_pins.h              <- dispatcher (includes the right board header)
  pdl_pins_v4.h           <- V4 production PCB: pins + capabilities + golden asserts
  pdl_pins_es3c40p.h      <- ES3C40P rig: pins + capabilities + golden asserts
```

- **Dispatcher** -- `pdl_pins.h` holds no pin literal. It picks the board header
  from the `-D BOARD_*` flag (`:24-32`) and defines the shared
  `PDL_STATIC_ASSERT` macro (`:11-17`). It fails the build with `#error` on zero
  board flags *and* on more than one.
- **Board header** -- `pdl_pins_<board>.h` is the single definition site for
  that target: `PDL_PIN_*` pin literals, `PDL_HAS_*` capability flags,
  `PDL_BOARD_NAME`, `PDL_BOARD_ID`, and the golden-reference asserts.
- **`g_board_info` is derived, never hardcoded** -- `pdl_board_esp32.c:151-158`
  fills `.id` / `.name` from `PDL_BOARD_ID` / `PDL_BOARD_NAME` and `.has_rtc` /
  `.has_sensors` from `PDL_HAS_*`. There is no table a new
  board can forget to update.
- **Consumers** -- HAL drivers read the `PDL_PIN_*` macros and stay
  board-agnostic; `board_pins.h` aliases `BOARD_LCD_*` / `BOARD_I2C_*` onto them
  and keeps two cross-layer asserts.

There is **no capability header** any more: `pdl_capabilities.h` was deleted on
2026-12-14 and its `PDL_HAS_*` flags moved into the board headers, next to the
pins -- a capability is a board fact. There is also **no Kconfig pin menu**:
`main/Kconfig.projbuild` ("ChronoLink HAL Board Pins") was deleted the same
day. A pin number is a board fact; a Kconfig default cannot follow the
`-D BOARD_*` build flag that selects the board.

### How selection works

1. A PlatformIO environment sets a board flag in `build_flags`:
   `-D BOARD_V4` or `-D BOARD_ES3C40P_RIG` (`platformio.ini:13-15`, `:68-82`).
2. `pdl_pins.h` sees the flag and includes the matching board header:
   `#if defined(BOARD_V4) && defined(BOARD_ES3C40P_RIG) ... #elif defined(BOARD_V4)
   #include "pdl_pins_v4.h" #elif defined(BOARD_ES3C40P_RIG)
   #include "pdl_pins_es3c40p.h" #else #error`.
3. The board header defines every `PDL_PIN_*` macro for that target, plus the
   board's identity and capability facts: `PDL_BOARD_NAME` (printed at boot by
   `app_main()`), `PDL_BOARD_ID` (the `pdl_board_id_t` value from `pdl_board.h`,
   returned by `pdl_board_get_info()`), and the `PDL_HAS_*` flags (`hal_init.c`
   registers a sensor driver only when its flag is 1; `g_board_info` in
   `pdl_board_esp32.c` derives every field from them). A macro of `-1` is a
   sentinel meaning "function not present on this board"; the `>= 0` guards in
   `pdl_board_esp32.c` and the drivers skip it, and a golden assert pins it.
   Both headers must define the **same macro set** -- a missing `PDL_HAS_*` in
   one board fails the build for that board, which is the intended signal.
4. Golden-reference `PDL_STATIC_ASSERT`s in the board header validate the pins
   against the board schematic -- a drifted pin fails the build rather than
   bricking silently on the bench.
5. Every HAL driver reads the `PDL_PIN_*` macros and stays board-agnostic;
   `board_pins.h` resolves the LCD/I2C aliases from them.

Exactly one board flag must be defined. **Zero** flags give
`#error "No board selected. Add -D BOARD_V4 or -D BOARD_ES3C40P_RIG to
platformio.ini build_flags."`. **Both** flags give
`#error "Multiple boards selected. Exactly one BOARD_* flag must be defined."`
(`pdl_pins.h:24-25`) -- which is why the rig environments drop the inherited V4
flag with `build_unflags = -D BOARD_V4` (see "Per-board configuration").

## Available Boards

| Board | Flag | PlatformIO envs | Status | Key differences |
|-------|------|-----------------|--------|-----------------|
| ChronoLink V4 | `BOARD_V4` | `single_mcu`, `single_mcu_test` (`platformio.ini`); `single_mcu_debug` (dev-only, `platformio.local.ini`) | Production | MAX98357A I2S amplifier, SD_MODE firmware-owned (GPIO2); DS3231SN RTC + SHT4x + VEML7700 fitted (`PDL_HAS_RTC_DS3231M` / `_SENSOR_SHT4X` / `_SENSOR_VEML7700` = 1); TFT RST GPIO16, BL GPIO8; SD CS GPIO9 (no driver); I2C 17/18; WS2812B GPIO1; touch RST/INT 3/5; RTC INT GPIO6 |
| ES3C40P Rig | `BOARD_ES3C40P_RIG` | `single_mcu_rig`, `single_mcu_rig_test` (`platformio.ini`); `single_mcu_rig_debug` (dev-only, `platformio.local.ini`) | Bring-up; pin map populated 2026-12-14 from ES3C40P spec §4.2 / IO-allocation worksheet / `board_connections`; builds, panel confirmed on the glass since 2026-12-16 and again 2026-12-18 (LVGL bench label, LVGL migration P1 rig gate); panel init fixed 2026-12-16 (CSCON unlock, `BOARD_ES3C40P_RIG` branch of `st7796s_run_init_sequence()`); display frame resolved to 480x320 landscape from the board header (`PDL_DISPLAY_ORIENTATION_LANDSCAPE`, 2026-12-16), second bench pass passed 2026-12-16 (full glass, UI reflowed, upright at the rig row `0xE8`) | ES8311 codec + FM8002E amplifier in series, driven by `hal_audio_es8311.c` since 2026-12-24 (`PDL_AUDIO_BACKEND_ES8311`; MCLK GPIO4, amp gate `PDL_PIN_AUDIO_AMP_EN` GPIO1 ACTIVE LOW); no RTC/sensors fitted (all four `PDL_HAS_*` = 0); TFT DC 46 / BL 45 (strapping pins), RST `-1` (tied to CHIP_PU -> SWRESET); SD CS `-1` (SDIO, stage 2); I2C 15/16; WS2812B GPIO42; touch RST/INT 18/17; RTC INT `-1`; **display mounted landscape** (`PDL_DISPLAY_ORIENTATION_LANDSCAPE 1`, display frame 480x320, landscape MADCTL row `0xE8`) |

Rig pin map (see `pdl_pins_es3c40p.h` for the WHY comments): SPI2 IOMUX
SCLK/MOSI/MISO/CS `12/11/13/10`, TFT DC `46`, backlight `45`, TFT RST `-1`
(panel RESET tied to CHIP_PU -- the driver uses SWRESET), SD CS `-1`, I2C
SCL/SDA `15/16` (the XTAL_32K_P/N pads, no 32 kHz crystal fitted), I2S
MCLK/BCLK/WS/DOUT `4/5/7/8` into the **ES8311** codec (I2C `0x18`, MIC ADC in;
`PDL_PIN_I2S_DIN` = GPIO6 is the codec's ASDOUT, unused -- the manual's
I2S_DO/I2S_DI are the codec's pin names, so DOUT is GPIO8 since 2026-12-26)
whose analog output feeds the **FM8002E** amplifier (two chips in series, both
fitted; driver `hal_audio_es8311.c`, `PDL_AUDIO_BACKEND_ES8311`), amplifier gate
`PDL_PIN_AUDIO_AMP_EN` on GPIO1 (**ACTIVE LOW** -- LOW enables, HIGH is
shutdown, R26 pull-up holds it off at boot; `PDL_PIN_AUDIO_SD_MODE` stays the
`-1` sentinel because that is the MAX98357A's active-HIGH pin), WS2812B DIN
`42`, touch RST/INT `18/17`, status LED `-1`, RTC INT `-1`, safe-mode button
`0` (BOOT key on GPIO0).
Rig `PDL_HAS_*` are all 0: the RTC/sensor breakout is not fitted.

Display mounting on the rig is **landscape**: the board header sets
`PDL_DISPLAY_ORIENTATION_LANDSCAPE 1`, which the ST7796S driver reads through
`board_pins.h -> pdl_pins.h` to resolve the display frame to 480x320
(`ST7796S_FRAME_W/H`, the panel-native pair transposed because MV is set) and to
select the landscape row of its MADCTL table (`0xE8`, `MY | MX | MV | BGR` —
measured on the rig 2026-12-16: the seeded `0x68` filled the glass but drew it
horizontally mirrored). `ST7796S_WIDTH`/`ST7796S_HEIGHT` stay the panel's own
320x480. V4 does not define the macro and stays panel-native 320x480 at `0x48`
(`MX | BGR`) — see `docs/bringup.md` "ES3C40P orientation: landscape display
frame".

**UI backend on the rig is LVGL.** The board header sets `PDL_UI_BACKEND_LVGL 1`
— the same class of fixed board fact as the landscape macro above (not a
`PDL_HAS_*` capability, no `0` twin in `pdl_pins_v4.h`), and the header
`PDL_STATIC_ASSERT`s it. `main/main.c` reads it: in the slot where V4 calls
`ui_producer_start()`, the rig calls `lvgl_port_start()`, so the LVGL task is the
one drawing task and the legacy `display_manager` pump has no producer to draw
for (`docs/LVGL_MIGRATION_PLAN.md` §5). The same macro guards the whole body of
`components/ui_lvgl/src/lvgl_port.c`; on V4 that file is an empty translation
unit, nothing references `lvgl_port_start()`, and no LVGL archive member links,
so the V4 image is unchanged. It is never a Kconfig entry and never a build
flag: a Kconfig default cannot follow the `-D BOARD_*` flag that selects the
board (`docs/CONFIGURATION_RULES.md` §1/§3), and neither can a build flag, since
that would be a second source for a fact the board header already owns.

**Module (both boards): ESP32-S3-WROOM-1-N16R8** (LCSC C2913202) — 16 MB quad
flash + **8 MB octal PSRAM**. Recorded for the V4 and the rig on 2026-12-17
(LVGL migration Phase 0, [LVGL_MIGRATION_PLAN.md](LVGL_MIGRATION_PLAN.md)). The
rig is a generic ESP32-S3 dev board, so its module marking is confirmed on the
bench rather than assumed from the V4 (`bringup.md` §1); the V4 module is the
single production part (`hardware.md` §1). PSRAM is enabled from Phase 0 on,
via `sdkconfig.defaults` only (`CONFIG_SPIRAM_MODE_OCT=y`, 80 MHz) — a
build-time product choice in Kconfig, never a `CONFIG_*` in `build_flags`.

**Reserved pads — never in a board header: GPIO 33-37.** On an N16R8 module
that span is the octal PSRAM bus (SPIIO4-SPIIO7 + SPIDQS); on the V4 module
GPIO 33/34 are not even broken out, and GPIO 39-42 go to the DNI JTAG header
J3 through R16-R19 (`hardware.md` §1.2 owns the evidence). The reservation is a
**module-bus fact, not a firmware switch**: `CONFIG_SPIRAM` off does not free
the pads. Both current maps already respect it — V4 uses 0-6, 8-13, 16-18, 21,
47, 48 and the rig 0, 5-7, 10-13, 15-18, 42, 45, 46 (the rig's GPIO42 lamp line
is a rig-module fact, not a V4 module pad). A new board header must keep all of
those out of its `PDL_PIN_*` map.

`single_mcu_debug` and `single_mcu_rig_debug` live in the **git-ignored**
`platformio.local.ini` because they print secrets (API token, AP passphrase)
and are developer-only. A committed environment must never `extends` a
local-only one, so the rig debug env is defined next to `single_mcu_debug`
rather than in `platformio.ini`.

## Building for a Board

Six environments exist: four committed in `platformio.ini` and two developer-only
ones in the git-ignored `platformio.local.ini`.

| Env | Board | Defined in | Purpose |
|-----|-------|------------|---------|
| `single_mcu` | V4 | `platformio.ini` (`:6-17`) | Production image (`default_envs`). This is what ships |
| `single_mcu_test` | V4 | `platformio.ini` (`:28-32`) | Adds `-DCHRONOLINK_TEST_HOOKS=1` (the `GET /debug/ntp` hook and the `POST /debug/panel` panel bring-up harness in `svc_http`); no secrets printed |
| `single_mcu_debug` | V4 | `platformio.local.ini` (git-ignored) | `-DCHRONOLINK_DEBUG_PRINT_TOKEN=1`, `-DCHRONOLINK_TEST_HOOKS=1`, `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT=1`. Prints the API token and AP passphrase; **never ship** |
| `single_mcu_rig` | Rig | `platformio.ini` (`:66-72`) | Rig bring-up image (`-D BOARD_ES3C40P_RIG`, `-D HIL_NIGHTLAMP_LED_COUNT=1`) |
| `single_mcu_rig_test` | Rig | `platformio.ini` (`:74-80`) | Rig + `CHRONOLINK_TEST_HOOKS=1`: the env the panel bring-up harness (`POST /debug/panel`) is run from |
| `single_mcu_rig_debug` | Rig | `platformio.local.ini` (git-ignored) | Rig debug build, extends `single_mcu_debug`; **never ship** |

```powershell
pio run -e single_mcu            # V4 production
pio run -e single_mcu_test       # V4 + test hooks
pio run -e single_mcu_debug      # V4 dev-only (needs platformio.local.ini)
pio run -e single_mcu_rig        # ES3C40P rig
pio run -e single_mcu_rig_test   # rig + test hooks
pio run -e single_mcu_rig_debug  # rig dev-only (needs platformio.local.ini)
```

These build again since 2026-12-14: `pdl_pins_es3c40p.h` is populated from the
ES3C40P specification §4.2, the manufacturer's IO-allocation worksheet and
`board_connections.json/md`, with golden-reference asserts on every value and
on every `-1` sentinel. The manufacturer's own example configurations are
**not** a source (they disagree with the net list).

Nothing here has been verified on a real rig yet. Before the first
`pio run -e single_mcu_rig`, note that Kconfig entries were removed on
2026-12-14 (`main/Kconfig.projbuild` is gone, `PDL_PIN_I2C_SCL/_SDA` are gone),
so the first build of each environment regenerates its own `sdkconfig.<env>`
from `sdkconfig.defaults`. A stale `sdkconfig.single_mcu*` carrying
`CONFIG_BOARD_LCD_*` values fails the two `PDL_STATIC_ASSERT`s in
`board_pins.h` instead of driving the wrong pad -- delete the stale file and
rebuild. These files are build artifacts and `.gitignore` lists
`sdkconfig.single_mcu*` / `sdkconfig.single_mcu_rig*`, but `.gitignore` has no
effect on a tracked file: `sdkconfig.single_mcu_rig` is still in the git index
(`git ls-files`), so untracking it needs `git rm --cached sdkconfig.single_mcu_rig`.

**Adding a source file needs a clean build.** A new `.c` added to a component's
`CMakeLists.txt` (`SRCS`) is **not** picked up by PlatformIO's incremental
build: the configure step does not re-run, the new translation unit is never
compiled, and the link fails with undefined references to the symbols it
defines -- while the host suite (`hal_audio_host_tests`, a separate Makefile)
still passes, so the error looks like a firmware-only regression. Run
`pio run -e <env> -t clean` once, then the normal `pio run -e <env>`. This is
the same non-reconfigure behaviour as editing `REQUIRES` (see the build
gotchas in `.clinerules`): the root `CMakeLists.txt` mtime is the only trigger
PlatformIO checks. Applies to the audio-backend work:
`feat/audio-ops-vtable` added **two** sources (`hal_audio_selector.c`,
`hal_audio_none.c`), `feat/audio-es8311-backend` added one
(`hal_audio_es8311.c`) and deleted `hal_audio_none.c` -- bump the root
`CMakeLists.txt` mtime (or delete `.pio/build/`) after a source-list change.

## How to Add a New Board (Step-by-Step)

### Step 1: Create the board header

Create `components/chronolink_hal/include/pdl_pins_<board>.h`. Copy
`pdl_pins_v4.h` as a template. The `PDL_STATIC_ASSERT` macro is defined by the
dispatcher (`pdl_pins.h:11-17`) because the board header is always included
through `pdl_pins.h`; do not re-define it here.

```c
#ifndef PDL_PINS_<BOARD>_H
#define PDL_PINS_<BOARD>_H

#include "sdkconfig.h"

#define PDL_BOARD_NAME "Human-Readable Board Name"
#define PDL_BOARD_ID   PDL_BOARD_<ENUM>   /* must exist in pdl_board_id_t */

/* Board capabilities: same macro names as pdl_pins_v4.h / pdl_pins_es3c40p.h */
#define PDL_HAS_RTC_DS3231M      0
#define PDL_HAS_SENSOR_SHT4X     0
#define PDL_HAS_SENSOR_BME280    0
#define PDL_HAS_SENSOR_VEML7700  0

/* Optional: the glass is mounted landscape on the case (omit = portrait) */
/* #define PDL_DISPLAY_ORIENTATION_LANDSCAPE 1 */

/* Audio backend: EXACTLY ONE of the PDL_AUDIO_BACKEND_* macros, the one the
   board's amplifier / codec has a driver for. hal_audio_selector.c #errors on
   zero or two, so never define the other as 0 (defined() would count it).
   PDL_AUDIO_BACKEND_MAX98357A (V4) or PDL_AUDIO_BACKEND_ES8311 (the rig). */
#define PDL_AUDIO_BACKEND_ES8311   1

/* Pin definitions (from the board schematic). -1 = function not present. */
#define PDL_PIN_SPI_SCLK        <GPIO>
#define PDL_PIN_SPI_MOSI        <GPIO>
/* ... every PDL_PIN_* the HAL reads, same names as the other board headers ... */

/* Golden-reference asserts (validate against the schematic, sentinels too) */
PDL_STATIC_ASSERT(PDL_PIN_SPI_SCLK == <GPIO>,
                  "<Board> SPI SCLK must match schematic");
/* ... */

#endif /* PDL_PINS_<BOARD>_H */
```

Do not invent pin numbers. Every value must come from an accepted document for
that board, and a function that is not fitted gets the `-1` sentinel with a
comment saying why (and a matching assert) -- never a guessed GPIO. Every
`PDL_PIN_*` name the HAL reads must exist in the header, and both boards must
define the same `PDL_HAS_*` set.

### Step 2: Add the dispatcher entry

In `pdl_pins.h`, add an `#elif` branch before the `#else #error`:

```c
#elif defined(BOARD_<NEWBOARD>)
  #include "pdl_pins_<newboard>.h"
```

Also update the "Multiple boards selected" guard at `pdl_pins.h:24`, otherwise a
pair it does not name (e.g. new board + rig) selects whichever `#elif` comes
first instead of failing:

```c
#if (defined(BOARD_V4) + defined(BOARD_ES3C40P_RIG) + defined(BOARD_<NEWBOARD>)) > 1
  #error "Multiple boards selected. Exactly one BOARD_* flag must be defined."
```

### Step 3: Add PlatformIO environments

In `platformio.ini`, add an environment that extends the V4 one and switches the
board target with `build_unflags` (see "Per-board configuration").
`build_unflags` is PlatformIO's purpose-built option for *removing* a flag the
parent drags in via `${env:...build_flags}`; a literal `-U BOARD_V4` line inside
`build_flags` is malformed (PlatformIO special-cases `-D` but not `-U`, and
splits on the space). If both board flags end up defined, the dispatcher's
`#error "Multiple boards selected..."` fails the build.

```ini
[env:single_mcu_<newboard>]
extends = env:single_mcu
build_flags =
  ${env:single_mcu.build_flags}
  -D BOARD_<NEWBOARD>
  ; Add board-specific overrides here, e.g.:
  ; -D HIL_NIGHTLAMP_LED_COUNT=30
build_unflags = -D BOARD_V4

[env:single_mcu_<newboard>_test]
extends = env:single_mcu_test
build_flags =
  ${env:single_mcu_test.build_flags}
  -D BOARD_<NEWBOARD>
build_unflags = -D BOARD_V4
```

Create the `_test` variant as above. The `_debug` variant belongs in the
git-ignored `platformio.local.ini`, extends `env:single_mcu_debug` (a committed
env must not `extends` a local-only one), and must repeat
`build_unflags = -D BOARD_V4` for the same reason -- see the existing
`[env:single_mcu_rig_debug]` block there.

### Step 4: Add the board ID to `pdl_board.h`

Add `PDL_BOARD_<NEWBOARD>` to the `pdl_board_id_t` enum
(`components/chronolink_hal/include/pdl_board.h:10-15`) and use it as
`PDL_BOARD_ID` in the new board header. The macro is only ever expanded in
`pdl_board_esp32.c`, which includes `pdl_board.h` before `pdl_pins.h`, so the
enum value must exist for that include order to compile.

### Step 5: Document the board

Add a row to the "Available Boards" table above with the board name, flag,
environments, status and key differences. Bring-up consequences go in
[bringup.md](bringup.md) §1.

### Step 6: Verify

```powershell
pio run -e single_mcu_<newboard>
pio run -e single_mcu             # V4 must be unaffected
make -C gfx_font_host_tests       # host suite; compiles board_pins.h with -DBOARD_V4
make -C hal_audio_host_tests test # host suite; compiles board_pins.h for V4 and the rig
```

The golden-reference asserts fail the build if any pin does not match the
schematic, and an empty/placeholder header fails with its own `#error`. The host
suite passes `-DBOARD_V4` (`gfx_font_host_tests/Makefile:92`) because it includes
`board_pins.h` -> `pdl_pins.h`; its default target is `all: test`
(`Makefile:128`). `hal_audio_host_tests` compiles that chain three times — the two V4
objects with `-DBOARD_V4` (shipped 12 dB, the 15 dB override) plus the one
selector object, then the rig object with `-DBOARD_ES3C40P_RIG`
(`hal_audio_host_tests/Makefile:89-102`) — and links one extra, board-agnostic
object, `hal_audio_i2s.o` (`Makefile:94`), built with neither flag because the
I2S plumbing includes no board header. The ceiling is derived from
`PDL_AUDIO_GAIN_DB` and the backend from `PDL_AUDIO_BACKEND_*`, so this is the
one host suite that exercises two board headers.

## Common Pitfalls

- **Do NOT use Kconfig for board selection.** Board choice is a PlatformIO
  `build_flags` decision (`-D BOARD_*`); a Kconfig default cannot follow a flag
  that changes per environment (see [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md)
  "Board Selection").
- **Do NOT define pins in Kconfig.** The board headers are the single source;
  `main/Kconfig.projbuild` and the `PDL_PIN_I2C_SCL/_SDA` entries were deleted
  on 2026-12-14 for exactly this reason.
- **Do NOT weaken asserts to make builds pass.** A failing golden assert is the
  build proving a pin drifted from the schematic or reference document.
- **Use `-1` sentinels for absent hardware, not guesses.** Comment *why* the
  function is absent (tied to CHIP_PU, not firmware-owned, unfitted breakout)
  and add a matching golden assert so the sentinel cannot drift into a number.
- **Guard shifts/bits with `#if`, not a runtime `if`.** A runtime
  `if (PIN >= 0)` does not stop GCC folding a constant shift such as
  `1ULL << PDL_PIN_X` with `X == -1`; `-Wshift-count-negative` is diagnosed
  before the check runs (fatal under `-Werror`). Every call site of
  `safe_pin_mask()` in `pdl_board_esp32.c` is wrapped in
  `#if defined(PDL_PIN_X) && (PDL_PIN_X >= 0)` (caller contract at
  `pdl_board_esp32.c:211-229`; display mask at `hal_display_st7796s.c:504-512`),
  and pin-derived module statics are compiled out the same way
  (`hal_audio_max98357a.c:75-78` for the amplifier state and `:110-125` for the
  volume ceiling, both absent on a board with `PDL_PIN_AUDIO_SD_MODE == -1`).
- **Driver owns chip behaviour (polarity, timing); board header owns what's
  fitted.** The audio HAL models the MAX98357A's active-high SD_MODE (1 =
  enabled). On the rig the FM8002E `/SHUTDOWN` is **active low** -- manual 3.2
  item 4 (p12): LOW enables, HIGH is shutdown, HIGH is its default state -- and
  not firmware-owned, so the header carries `-1` rather than a number. The
  R26 pull-up holds GPIO1 high, so the amplifier is **disabled at boot**; a `1`
  there would hold it in shutdown permanently, and the driver's active-high
  enable write would be the wrong level for this part either way.
- **Both board headers must define the same `PDL_HAS_*` macro set.** A missing
  flag fails the build for that board; never add a fallback `#define` in a
  shared header.
- **Use `build_unflags = -D BOARD_V4`, never `-U ...` inside `build_flags`.**
  The `-U` form is malformed to PlatformIO; see "Per-board configuration".

## Pin Validation

Three layers of checking, all of them compile-time or boot-fatal -- when they
disagree, the build (or the boot) fails loudly instead of driving the wrong pad:

1. **Golden-reference asserts** in each board header validate the pin literals
   against the schematic/reference document:
   `pdl_pins_v4.h:258-267`, `pdl_pins_es3c40p.h:177-196`. Sentinels are pinned
   too (e.g. `PDL_PIN_DISPLAY_RST == -1` on the rig). These fail the build if a
   `#define` moves.
2. **Cross-layer asserts** in `board_pins.h:93-96` require `BOARD_LCD_CS` / `_DC`
   (the resolved aliases) to equal the `PDL_PIN_*` values. On a clean build they
   are tautological; they exist for a stale persisted `sdkconfig` still carrying
   `CONFIG_BOARD_LCD_*`, where the sdkconfig value would otherwise be what the
   panel actually gets.
3. **`validate_pdl_pins()` at boot** (`pdl_board_esp32.c:393-478`, called from
   `pdl_board_init()` at `:679-691`) range-checks every `PDL_PIN_*` that is
   present at compile time: `validate_pin()` checks range and
   `GPIO_IS_VALID_GPIO()`, `validate_output_pin()` additionally checks
   `GPIO_IS_VALID_OUTPUT_GPIO()` for pins the board drives. A `-1` sentinel is
   skipped by the surrounding `#if (PIN >= 0)` -- it is not range-checked.
   `validate_pin_duplicates()` (`:466-470`) then checks that no two functions
   share a pad, including the touch lines and the lamp pin. A required invalid
   pin returns `ESP_ERR_INVALID_ARG`, which `HAL_Init()` treats as fatal;
   optional pins (`validate_pin_optional()`, `:201-209`) are only debug-logged.
   The same boot prints the `PINDBG` line (`log_pindbg_line()`).

A driver that needs a pin the board sentinels returns an error rather than
pretending: `HAL_Backlight_Init()` returns `HAL_ERR_DEV` when
`PDL_PIN_DISPLAY_BL < 0`, `HAL_Audio_AmpSetEnabled()` returns `HAL_ERR_DEV` when
`PDL_PIN_AUDIO_SD_MODE < 0` (under the MAX98357A backend, and so does
`HAL_Audio_OutputStart()`: firmware cannot know whether a strapped part is in
shutdown, so it fails `HAL_ERR_DEV` without touching I2S), and the display skips
the GPIO reset pulse and issues `SWRESET` when `PDL_PIN_DISPLAY_RST < 0`.

Which audio backend a board links is itself a board-header fact since
2026-12-23: exactly one `PDL_AUDIO_BACKEND_*` (`PDL_AUDIO_BACKEND_MAX98357A` on
V4, `PDL_AUDIO_BACKEND_ES8311` on the rig), checked by `hal_audio_selector.c`'s
`#error` and handed to the HIL through `hal_audio_get_ops()` -- see
[hal.md](hal.md) "Audio backend selection".

The board flag can also select a driver's bring-up table where the fitted
hardware requires it. `hal_display_st7796s.c` branches on `BOARD_ES3C40P_RIG`
inside `st7796s_run_init_sequence()`: the rig's ST7796S glass only latches its
extension registers after the CSCON unlock (`0xF0 0xC3` / `0xF0 0x96`), while
V4's glass renders correctly from the legacy table, which that build keeps
verbatim. Unifying the two tables is deferred until the V4 panel is on the
bench -- see [bringup.md](bringup.md) "Rig panel bring-up: root cause and
resolution".

## Capability System

`PDL_HAS_*` flags declare what hardware is **fitted** on the board (1 = fitted,
0 = not fitted). They are compile-time facts in the board header, same macro set
in every board header:

| Flag | V4 | Rig | Meaning |
|------|----|-----|---------|
| `PDL_HAS_RTC_DS3231M` | 1 | 0 | DS3231SN RTC fitted (symbol keeps the "M" name) |
| `PDL_HAS_SENSOR_SHT4X` | 1 | 0 | SHT4x sensor fitted |
| `PDL_HAS_SENSOR_BME280` | 0 | 0 | BME280 not populated on either board |
| `PDL_HAS_SENSOR_VEML7700` | 1 | 0 | VEML7700 ambient light fitted |

- `hal_init.c:145-151` registers a sensor driver only under
  `#if PDL_HAS_SENSOR_<x>`. The driver source files still compile
  unconditionally; the flag decides whether it is registered at boot.
- `g_board_info` (`pdl_board_esp32.c:151-158`) derives every field from the
  board header: `.id` / `.name` from `PDL_BOARD_ID` / `PDL_BOARD_NAME`,
  `.has_rtc` / `.has_sensors` from the flags above.
  `pdl_board_init()` logs the RTC capability (`:693-698`) informationally only.
- **Runtime probes complement the compile-time flags.** The RTC driver probes
  I2C `0x68` and soft-fails when nothing answers, so a rig breakout that is
  actually wired answers even with `PDL_HAS_RTC_DS3231M == 0`. The sensor
  drivers are *not registered at all* while their flags are 0, so fitting a
  breakout on the rig needs the flag flipped to 1 and a rebuild. The FT6336U
  touch probe (`0x38` ACK) is unconditional -- it has no capability flag.
- Zero-consumer flags were deleted on 2026-12-14, not carried:
  `PDL_HAS_DISPLAY_ST7796`, `PDL_HAS_DISPLAY_MAX7219` (the panel is the Kconfig
  display backend choice, never a capability flag), `PDL_HAS_WIFI`,
  `PDL_HAS_BLE` (SoC facts) and `PDL_HAS_AUDIO_MAX98357A` (the amp's power gate
  is the pin `PDL_PIN_AUDIO_SD_MODE`). `PDL_HAS_DFPLAYER` followed on
  2026-12-15: `g_board_info.has_dfplayer` had no reader and no board carries a
  DFPlayer (V4 uses the MAX98357A).
- **Not every board fact is a `PDL_HAS_*` flag.** `PDL_DISPLAY_ORIENTATION_LANDSCAPE`
  (the rig's glass is mounted landscape, 2026-12-16) is a board-header fact of
  the same class, but it is not a "fitted / not fitted" capability and has no
  `g_board_info` field, so it is deliberately **not** in the table above and V4
  carries no `0` twin: the driver tests
  `#if defined(PDL_DISPLAY_ORIENTATION_LANDSCAPE) && (PDL_DISPLAY_ORIENTATION_LANDSCAPE)`
  and absence means portrait. `PDL_UI_BACKEND_LVGL` (rig = 1, V4 undefined) is
  the second instance: it says which UI backend the board runs, and its consumer
  is `main/main.c` (the `lvgl_port_start()` / `ui_producer_start()` slot) plus
  the guard around `components/ui_lvgl/src/lvgl_port.c`. The same-macro-set rule
  binds the `PDL_HAS_*` flags, and neither of these is one of them.

## Stage-2 Deferrals

What the rig build intentionally does **not** support yet, and what unblocks
each item:

| Item | State today | What unblocks it |
|------|-------------|------------------|
| **ES8311 audio codec** (and the FM8002E amplifier behind it) | **Driver landed 2026-12-24; the codec is the VENDOR stack since 2026-12-26** (`hal_audio_es8311.c`, `PDL_AUDIO_BACKEND_ES8311`): espressif/esp_codec_dev 1.x drives the ES8311 (`components/chronolink_hal/idf_component.yml`), the hand-rolled register table is removed. I2S MCLK/BCLK/WS/DOUT `4/5/7/8` into the ES8311 (I2C `0x18`, MIC ADC in on `PDL_PIN_I2S_DIN` = GPIO6, **unused** -- playback only); the codec's analog output feeds the FM8002E (`PDL_PIN_AUDIO_AMP_EN` = GPIO1, ACTIVE LOW, driven by the driver with its `T_D` >= 100 ms wait). Volume is the codec's DAC register `0x32` via `esp_codec_dev_set_out_vol()` (0 % also sets the `0x31` mute bits; 100 % = the vendor's hw_gain 5.0 V / 3.3 V term -> `0xC6`, the PROVISIONAL ceiling in `docs/hardware.md` 2.3). `PDL_PIN_AUDIO_SD_MODE` stays `-1` (the MAX98357A's active-HIGH pin) and the V4 MAX98357A driver is V4-only | Bench confirmation of the first sound on the vendor stack, the ceiling at 100 % against a scope, and the open items it rests on (U6 marking SC8002B vs FM8002E, JP3 impedance); the ES8311 capture path (MIC ADC) is not implemented -- playback only |
| **SDIO support** | The rig's microSD slot is wired to SDMMC in 4-bit mode; `PDL_PIN_SD_CS = -1` and no SD driver exists. `/storage` is the internal FATFS partition on both boards; the V4 pin map owns SD CS GPIO9 only as an allocation with no driver | An SD/MMC driver and board-header pins for that slot (stage 2) |
| **RTC / sensor breakout** | Not fitted on the rig: all four `PDL_HAS_*` = 0, `PDL_PIN_RTC_INT = -1`. The RTC driver still probes `0x68` and soft-fails; the sensor drivers are not registered while their flags are 0 | Wire the breakout to I2C 15/16 and flip the relevant `PDL_HAS_*` flags to 1 in `pdl_pins_es3c40p.h` (a board-header edit, not Kconfig). If the RTC interrupt line is wired, give `PDL_PIN_RTC_INT` a real GPIO and update its golden assert |
| **Display backend unification** | The panel is still selected at build time by the Kconfig display-backend choice (`CHRONOLINK_HAL_DISPLAY_BACKEND_*`, `components/chronolink_hal/Kconfig`), not by a board header; `PDL_HAS_DISPLAY_ST7796` / `_MAX7219` were deleted as zero-consumer flags. Moving backend selection into the board headers is deferred | A later change that makes the panel a board fact without adding a second switch beside the Kconfig choice |

## Per-board configuration

Some settings are overridden per board through PlatformIO `build_flags`:

| Setting | Default | Override example | Purpose |
|---------|---------|------------------|---------|
| `HIL_NIGHTLAMP_LED_COUNT` | 1 | `-D HIL_NIGHTLAMP_LED_COUNT=30` | WS2812B pixel count. V4 fits one LED1 and the rig one pixel, so every committed environment is 1; a strip clipped onto a rig overrides it with `=n` |

### Why `build_unflags = -D BOARD_V4` in the rig envs

`${env:single_mcu.build_flags}` resolves to
`-I components/chronolink_hal/include -D BOARD_V4`. A rig env that simply
appends `-D BOARD_ES3C40P_RIG` would therefore define **both** board flags.
PlatformIO's `build_unflags = -D BOARD_V4` removes the inherited define, so only
`BOARD_ES3C40P_RIG` survives. Use `build_unflags` -- not a `-U ...` line inside
`build_flags`, which is malformed. If both flags ever remain defined, the
dispatcher's `#if defined(BOARD_V4) && defined(BOARD_ES3C40P_RIG)` branch fails
the build with `#error "Multiple boards selected..."` instead of silently
picking one. This is deliberate, not redundant.

## Troubleshooting

### "Multiple boards selected" error

**Cause:** both `-D BOARD_V4` and `-D BOARD_ES3C40P_RIG` reached the compiler --
the env extends a V4 env but did not remove the inherited `-D BOARD_V4`.
**Fix:** add `build_unflags = -D BOARD_V4` to that environment (do **not** put
`-U BOARD_V4` inside `build_flags`; that form is malformed).

### "No board selected" error

**Cause:** the environment's `build_flags` has no `-D BOARD_*` flag.
**Fix:** add `-D BOARD_V4` (or the appropriate board flag) to that environment's
`build_flags` in `platformio.ini`.

### A board header is missing a `PDL_HAS_*` macro

**Cause:** both board headers must define the same capability macro set,
because `hal_init.c:145-152` and the `g_board_info` initializer in
`pdl_board_esp32.c:151-158` use them unconditionally for whichever board is
selected. `PDL_HAS_DISPLAY_*`, `PDL_HAS_WIFI`, `PDL_HAS_BLE` and
`PDL_HAS_AUDIO_MAX98357A` were deleted on 2026-12-14, and `PDL_HAS_DFPLAYER`
was removed on 2026-12-15; none of them is part of the set.
**Fix:** add the missing macro (0 or 1) to the board header — never a
fallback `#define` in a shared header.

### Undefined reference to a symbol whose source file exists

**Cause:** the source file is new (or was just edited into `SRCS`) and
PlatformIO's incremental build did not reconfigure, so that translation unit
was never compiled -- `undefined reference to 'hal_audio_i2s_start'` (or any
new function) at link time, with the host suite still green because it uses
its own Makefile. See "Adding a source file needs a clean build" under
*Building for a Board*.
**Fix:** `pio run -e <env> -t clean` then `pio run -e <env>`. Touching the root
`CMakeLists.txt` is the lighter nudge for a `REQUIRES` edit only; a new source
wants the clean.

### Golden-reference assert failure

**Cause:** a `PDL_PIN_*` macro no longer matches the expected schematic value.
**Fix:** check the board schematic and correct the pin definition in the board
header. Do **not** weaken or delete the assert to make the build pass.

### Host test fails with "No board selected"

The `gfx_font_host_tests` suite compiles `board_pins.h` (which includes
`pdl_pins.h`), so its `Makefile` must pass `-DBOARD_V4` (`BOARD_FLAGS`). Host
suites that never touch the pin map do not need it. `hal_audio_host_tests` needs
it too, and names the board on each rule instead of in the base flags, because
one of its objects is built against a second board header (the ES3C40P rig) in
the same binary.

## Design rationale

### Why PlatformIO flags instead of Kconfig?

- Board selection is a build-target decision, not a user preference.
- PlatformIO environments already solve multi-target builds.
- There is one place to see every board: `platformio.ini`.
- The flag goes straight to the preprocessor; there is no second resolution
  route to drift from it.
- This is the standard PlatformIO multi-board pattern.

### Why separate headers instead of one file with `#if`/`#elif`?

- Each board's pins are isolated -- no accidental cross-board edits.
- Adding a board does not touch existing board code.
- Cleaner diffs and reviews.
- It scales indefinitely (this is the BSP pattern used by STM32Cube, the Nordic
  SDK, and Arduino board packages).

