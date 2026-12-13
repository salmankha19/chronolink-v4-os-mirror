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

## Architecture

Board selection is a **PlatformIO build-flag decision, not a Kconfig one**. Each
environment passes exactly one board flag through `build_flags`, and a dispatcher
in the PDL layer (layer 1) includes the matching board header.

### File structure

```
components/chronolink_hal/include/
  pdl_pins.h              <- dispatcher (includes the right board header)
  pdl_pins_v4.h           <- V4 production PCB pins + golden asserts
  pdl_pins_es3c40p.h      <- ES3C40P rig pins + asserts (currently #error)
```

### How selection works

1. A PlatformIO environment sets a board flag in `build_flags`:
   `-D BOARD_V4` or `-D BOARD_ES3C40P_RIG`.
2. `pdl_pins.h` sees the flag and includes the matching board header:
   `#if defined(BOARD_V4) ... #elif defined(BOARD_ES3C40P_RIG) ... #else #error`.
3. The board header defines every `PDL_PIN_*` macro for that target (and
   `PDL_BOARD_NAME`, which `app_main()` prints at boot).
4. Golden-reference `PDL_STATIC_ASSERT`s in the board header validate the pins
   against the board schematic -- a drifted pin fails the build rather than
   bricking silently on the bench.
5. Every HAL driver reads the `PDL_PIN_*` macros and stays board-agnostic;
   `board_pins.h` resolves the Kconfig-overridable LCD/I2C aliases from them.

Exactly one board flag must be defined. **Zero** flags give
`#error "No board selected..."`. **Both** flags would make the dispatcher choose
`BOARD_V4` (it tests that first), so a rig env must actively drop the V4 flag
(see "Per-board configuration" and the `single_mcu_rig*` env comments).

## Available boards

| Board | Flag | PlatformIO environments | Status |
|-------|------|-------------------------|--------|
| ChronoLink V4 | `BOARD_V4` | `single_mcu`, `single_mcu_test` (`platformio.ini`); `single_mcu_debug` (dev-only, `platformio.local.ini`) | Production |
| ES3C40P Rig | `BOARD_ES3C40P_RIG` | `single_mcu_rig`, `single_mcu_rig_test` (`platformio.ini`); `single_mcu_rig_debug` (dev-only, `platformio.local.ini`) | Awaiting hardware |

`single_mcu_debug` and `single_mcu_rig_debug` live in the **git-ignored**
`platformio.local.ini` because they print secrets (API token, AP passphrase)
and are developer-only. A committed environment must never `extends` a
local-only one, so the rig debug env is defined next to `single_mcu_debug`
rather than in `platformio.ini`.

## Building for a board

### Production V4 PCB

```powershell
pio run -e single_mcu
pio run -e single_mcu_test
```

`single_mcu_debug` (bench passphrase/token print + panel-fault injection) is
built from a machine that has `platformio.local.ini`.

### ES3C40P rig (when the pinout exists)

```powershell
pio run -e single_mcu_rig
pio run -e single_mcu_rig_test
pio run -e single_mcu_rig_debug   # dev machine with platformio.local.ini
```

These **fail to compile today on purpose**: `pdl_pins_es3c40p.h` is an
`#error` placeholder because the physical board and its pinout are not available
yet. The failure is the feature -- it proves the dispatcher and the guard work.
Populate the header (see "Adding a new board") to make them build.

## Adding a new board

### Step 1: Create the board header

Create `components/chronolink_hal/include/pdl_pins_<board>.h`. The initialiser
that the dispatcher defines (`PDL_STATIC_ASSERT`) is available because the board
header is always included through `pdl_pins.h`; do not re-define it here.

```c
#ifndef PDL_PINS_<BOARD>_H
#define PDL_PINS_<BOARD>_H

#include "sdkconfig.h"

#define PDL_BOARD_NAME "Human-Readable Board Name"

/* Pin definitions (from the board schematic) */
#define PDL_PIN_SPI_SCLK        <GPIO>
#define PDL_PIN_SPI_MOSI        <GPIO>
/* ... every PDL_PIN_* the HAL reads ... */

/* Golden-reference asserts (validate against the schematic) */
PDL_STATIC_ASSERT(PDL_PIN_SPI_SCLK == <GPIO>,
                  "<Board> SPI SCLK must match schematic");
/* ... */

#endif /* PDL_PINS_<BOARD>_H */
```

Do not invent pin numbers. If the pinout is not known, ship an `#error`
placeholder exactly like `pdl_pins_es3c40p.h` and fill it in when the hardware
arrives.

### Step 2: Add the dispatcher entry

In `pdl_pins.h`, add an `#elif` branch before the `#else #error`:

```c
#elif defined(BOARD_<NEWBOARD>)
  #include "pdl_pins_<newboard>.h"
```

### Step 3: Add PlatformIO environments

In `platformio.ini`, add an environment that extends an existing V4 one and
switches the board target with `build_unflags` (see "Per-board configuration").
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
  ; -D HIL_NIGHTLAMP_LED_COUNT=8
build_unflags = -D BOARD_V4
```

### Step 4: Document the board

Add a row to the "Available boards" table above with the board name, flag,
environments, and status.

### Step 5: Verify

```powershell
pio run -e single_mcu_<newboard>
```

The golden-reference asserts fail the build if any pin does not match the
schematic, and an empty/placeholder header fails with its own `#error`.

## Per-board configuration

Some settings are overridden per board through PlatformIO `build_flags`:

| Setting | Default | Override example | Purpose |
|---------|---------|------------------|---------|
| `HIL_NIGHTLAMP_LED_COUNT` | 1 | `-D HIL_NIGHTLAMP_LED_COUNT=8` | WS2812B pixel count (V4 has one fitted LED1; the rig may carry a strip) |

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

### "ES3C40P rig pins are not yet defined" error

**Cause:** `pdl_pins_es3c40p.h` is an `#error` placeholder because the physical
rig has not arrived.
**Fix:** populate the header with the real pinout (Step 1), then delete the
`#error` line.

### Golden-reference assert failure

**Cause:** a `PDL_PIN_*` macro no longer matches the expected schematic value.
**Fix:** check the board schematic and correct the pin definition in the board
header. Do **not** weaken or delete the assert to make the build pass.

### Host test fails with "No board selected"

The `gfx_font_host_tests` suite compiles `board_pins.h` (which includes
`pdl_pins.h`), so its `Makefile` must pass `-DBOARD_V4` (`BOARD_FLAGS`). Host
suites that never touch the pin map do not need it.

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

