# Configuration ownership rules

**Status: canonical.** This document owns exactly one question: *where may a
setting live, and which code is allowed to read it?* It does not restate what
the settings are — that is `components/*/Kconfig` (the HAL one only, since
2026-12-14), `components/chronolink_hal/include/pdl_pins.h` and the pin table
in [hal.md](hal.md) section 4 — and it does not restate the evidence that the
current symbols work, which is in [STATUS.md](STATUS.md) under "Kconfig audit".

Every other document and rule file (`.clinerules`,
[CHRONOLINK_CONSTITUTION.md](CHRONOLINK_CONSTITUTION.md)) points *here* for the
rule instead of repeating it. If the rule changes, it changes here, once.

---

## 1. The invariant

> **ONE USER-INTENT SOURCE -> ONE RESOLUTION POINT -> ALL CONSUMERS USE THE
> RESOLVED VALUE.**

- **User-intent source** — the single place where a human expresses the choice:
  an NVS record or a JSON file the web UI writes, a menuconfig answer, or (for
  a fixed board fact) the schematic.
- **Resolution point** — the single function, header or macro that turns that
  intent into the value the machine actually uses.
- **Consumer** — any code that reads the value. Consumers read the *resolved*
  value; they never re-derive it from the source.

A producer -> resolver -> consumer **chain is not duplication**. It is the
required shape, and each link may be a different file:

```
menuconfig (intent)  -> sdkconfig.h -> hal_display_st7796s.h (resolver)  -> driver (consumer)
web UI (intent)      -> POST /api/config -> svc_config (resolver)        -> faces, scheduler (consumer)
schematic (intent)   -> pdl_pins.h -> pdl_pins_<board>.h (resolver)     -> hal_i2c_esp32.c (consumer)
```

**Duplication is exactly two things:**

1. **Two independent sources for one fact** — two knobs a person can set which
   can disagree. One of them is silently ignored, and the loser is found only
   by someone who turns it and watches nothing happen.
2. **Two derivation routes from one source** — a header deriving a macro from
   `CONFIG_X`, *and* a `-D` define carrying the same value. They agree until one
   is missed; and the second route is invisible to every build that does not use
   it (the ST7796S defect, section 8).

A fallback is **not** duplication when it is documented, ordered, and reachable
only while the source is absent — the `#ifndef` -> `#ifdef CONFIG_...` ->
literal pattern in `hal_display_st7796s.h`. A fallback that can still be reached
while the source is present *is* duplication.

### Board selection

Board selection is a **PlatformIO `build_flags` decision, not a Kconfig one**.
The environment sets exactly one `-D BOARD_*` flag (`BOARD_V4`,
`BOARD_ES3C40P_RIG`); `components/chronolink_hal/include/pdl_pins.h` is the
dispatcher that includes the matching `pdl_pins_<board>.h`. That board header
is the one resolution point for the board's pins, its identity
(`PDL_BOARD_NAME`, `PDL_BOARD_ID`) and its capabilities (`PDL_HAS_*`). Kconfig
cannot be the source: its defaults are per build tree, and a default cannot
follow a flag that changes per environment -- the deleted `CONFIG_BOARD_LCD_*`
defaults would have driven V4 pads on the ES3C40P rig, where GPIO16 is the I2C
SDA. Kconfig is for build-time preferences that apply to every board (console,
display backend choice, `PDL_I2C_FREQ_HZ`). Adding a board is a build-flag +
header change, never a Kconfig entry: see [boards.md](boards.md) "How to Add a
New Board (Step-by-Step)".

---

## 2. Where a setting belongs

| Layer | Source of truth | Changes when | Examples today | Rules |
|---|---|---|---|---|
| **Runtime / user settings** | NVS records through `svc_config`, and JSON on `/storage` through `svc_timetable` | any time, from the web UI; **no rebuild**; survives OTA | time zone and location name (`svc_config`, NVS); the mosque timetable (`/storage/timetable.json`, `.bak` beside it); WiFi credentials (`svc_network`); brightness and volume are runtime values owned by `svc_backlight` / `svc_audio` | If a user can be expected to change it, it is **not** a Kconfig entry. Persist through `svc_config`/`svc_timetable`, never through a build-time knob. Range-check on the way in (`svc_http` validates before any integer cast). |
| **Build-time product / hardware choices and feature gates** | Kconfig, consumed through `sdkconfig.h` | at build time, per firmware image | display backend choice; panel geometry, SPI host / clock / DMA chunk; `USE_MOCK_DISPLAY`; stub-backend and safe-mode policy (`ALLOW_STUB_BACKENDS`); `AUDIO_TEST_ENABLE` | One entry, one consumer chain. Give it a help text that says what turning it does. Never fake one with `-DCONFIG_X=1` in `build_flags`. |
| **Fixed board facts and derived mappings** | `board_pins.h`, `pdl_pins.h` (dispatcher) + per-board `pdl_pins_<board>.h`, driver headers | with a board revision, and then only after checking the schematic | the pin map; `PDL_DISPLAY_ORIENTATION_LANDSCAPE` (the panel's mounting); `ST7796S_WIDTH`/`_HEIGHT` (panel-native); `HAL_SPI_MAX_TRANSFER_SZ` | These may **resolve** Kconfig intent and provide documented fallbacks, and they are the only place a GPIO fact may be stated. They must never become a second competing user knob. |
| **CMake** | the component's `CMakeLists.txt` | when files, dependencies or include paths change | source selection per backend; `REQUIRES`; consuming the generated config | Build wiring only. It must not invent `CONFIG_*` values and must not duplicate a derived hardware macro that a header or Kconfig already produces. |
| **Test stubs** | `*_host_tests/stubs/` | when the firmware configuration they mirror changes | `gfx_font_host_tests/stubs/sdkconfig.h` (the five `CHRONOLINK_HAL_ST7796S_*` defaults) | May mirror config names so a host build takes the same path as the firmware. Never product authority: a value that exists only in a stub must be labelled as a double, and must not be read by production code. |

### Persisted `sdkconfig.<env>` beats `sdkconfig.defaults`

A build-time value has a user-intent source (`sdkconfig.defaults`) and an
effective value (the persisted `sdkconfig.<env>` -- `sdkconfig.single_mcu`,
`sdkconfig.single_mcu_rig`, ... -- that PlatformIO regenerates from it only
when no persisted file exists). Once the persisted file exists, a later edit
to `sdkconfig.defaults` is ignored until that file is deleted or the line is
mirrored into it. Both are git-ignored build artifacts, so a fresh clone
regenerates from the defaults while a working checkout carries the old answer.
Forgetting this is a silent wrong effective value, not a build error: delete
`sdkconfig.<env>` (and ideally `.pio/build/<env>`) or mirror the line, and
report the value from `sdkconfig.<env>`, never the default (section 7, step
e). `docs/bringup.md` carries the bench procedure.

---

## 3. Pins

A pin is simultaneously a board fact and, sometimes, a build-time choice. The
rule that keeps those from becoming two sources:

- A **fixed single-board GPIO fact** may live in a board header: the per-board
  maps `pdl_pins_v4.h`, `pdl_pins_es3c40p.h`, ... selected by the `pdl_pins.h`
  dispatcher, which itself holds no pin literal. The dispatcher includes the
  board header named by the PlatformIO `-D BOARD_*` build flag and defines the
  shared `PDL_STATIC_ASSERT` macro; `board_pins.h` is unchanged.
- A **supported board-variant or wiring override** may live in Kconfig — but the
  board/PDL header is the **sole resolver**, and every consumer reads the
  resolved macro from that header. No driver may read `CONFIG_*_PIN_*` itself.
  Today no pin does: the last two Kconfig pin entries (`PDL_PIN_I2C_SCL/_SDA`)
  and the `main/Kconfig.projbuild` board-pin menu were removed 2026-12-14
  because a Kconfig default cannot follow the `-D BOARD_*` build flag that
  selects the board.
- **Never add a third independent pin source**, and never add an alias whose
  default differs from the one it aliases.
- **A non-pin board fact lives in the same board header.** The worked example is
  `PDL_DISPLAY_ORIENTATION_LANDSCAPE` (2026-12-16, the ES3C40P rig's panel is
  mounted landscape): defined as `1` in that board's `pdl_pins_es3c40p.h` with a
  golden assert, read by `hal_display_st7796s.c` through
  `board_pins.h -> pdl_pins.h`, and gated with
  `#if defined(...) && (...)` so absence means the default (portrait). It is
  **not** a `PDL_HAS_*` capability (no `g_board_info` field), so the
  same-macro-set rule does not require a `0` twin in `pdl_pins_v4.h`, and it is
  never a Kconfig entry or a build flag: a Kconfig default cannot follow the
  `-D BOARD_*` flag that selects the board.
- The `PDL_*` / `BOARD_*` overlap that exists today is **legacy debt**, recorded
  in [DEFERRED_WORK.md](DEFERRED_WORK.md) A2. Do not present it as resolved, and
  do not delete a live entry without a migration.
- A pin change requires checking the **authoritative KiCad pinout / schematic**,
  the board variant, the electrical constraints and the peripheral routing. A
  Kconfig default agreeing with the header is **not evidence that the pin is
  correct** — both can be wrong together.

What the tree actually contains (audited 2026-12-08, updated 2026-12-14):

| File | Symbols | Role | Status |
|---|---|---|---|
| `components/chronolink_hal/include/pdl_pins.h` + `pdl_pins_<board>.h` | `PDL_PIN_*`, `PDL_I2C_FREQ_HZ`, `PDL_BOARD_NAME`, `PDL_BOARD_ID`, `PDL_HAS_*`, `PDL_DISPLAY_ORIENTATION_LANDSCAPE` (rig only), `PDL_UI_BACKEND_LVGL` (rig only) | **the reference pin map and the board's identity/capability/mounting facts**: `pdl_pins.h` is the dispatcher (board picked by the `-D BOARD_*` build flag, no literal of its own) and each `pdl_pins_<board>.h` holds one board's literals; every I2C pin is a plain literal since 2026-12-14; `PDL_I2C_FREQ_HZ` still derives from `CONFIG_PDL_I2C_FREQ_HZ` with 100000 as the fallback; `PDL_DISPLAY_ORIENTATION_LANDSCAPE` (rig = 1, V4 undefined) selects the 480x320 display frame and the landscape MADCTL row in `hal_display_st7796s.c`; `PDL_UI_BACKEND_LVGL` (rig = 1, V4 undefined) makes `app_main()` call `lvgl_port_start()` instead of `ui_producer_start()` and guards the body of `components/ui_lvgl/src/lvgl_port.c` | authoritative |
| `components/chronolink_hal/include/board_pins.h` | `BOARD_LCD_*`, `BOARD_I2C_*` | aliases over the resolved `PDL_*` macros; the `#ifndef CONFIG_BOARD_LCD_*` fallback stays so the two `PDL_STATIC_ASSERT`s at its end can catch a stale persisted `sdkconfig` | the `CONFIG_BOARD_I2C_*` arm was removed 2026-12-12 and the `CONFIG_PDL_PIN_I2C_*` arm 2026-12-14; both were dead or duplicated a board fact |
| ~~`main/Kconfig.projbuild`~~ | ~~`BOARD_LCD_*`, `BOARD_AUDIO_*`~~ | — | **file deleted 2026-12-14.** `BOARD_AUDIO_*` were dead (known issue 12); `BOARD_LCD_*` were live through `board_pins.h` but are V4 pin facts now owned by `pdl_pins_v4.h` — a Kconfig default cannot follow the `-D BOARD_*` flag (on the rig it would have driven CS 10 / DC 4 / RST 16 / BL 8, and GPIO16 is the rig's I2C SDA). V4 effective values unchanged: 10 / 4 / 16 / 8 |
| `components/chronolink_hal/Kconfig` | `PDL_I2C_FREQ_HZ` | the I2C frequency as a build-time choice | `PDL_PIN_I2C_SCL/_SDA` **removed 2026-12-14** (values unchanged: 17 / 18); `PDL_I2C_FREQ_HZ` is derived and read by nobody (issue 2) |
| `components/hil/include/pin_config.h` | mirror of the above for the HIL band | HIL-side consumer view | must not drift; `PIN_I2C_FREQ_HZ` now aliases `BOARD_I2C_FREQ_HZ` instead of restating `CONFIG_PDL_I2C_FREQ_HZ` and the literal |

Consumers read the header, not Kconfig: `hal_i2c_esp32.c` includes
`pdl_pins.h` (never `board_pins.h`) for I2C, and `hal_display_st7796s.c`
includes `board_pins.h` for `BOARD_LCD_*`. There is **no Kconfig pin menu any
more**: a pin is a board fact, and the board is chosen by a build flag the
Kconfig tree cannot see.

The board headers are now the single source for every pin: the Kconfig pin
entries are deleted (`main/Kconfig.projbuild` and `PDL_PIN_I2C_SCL/_SDA`),
`pdl_pins.h` is a dispatcher with no literal of its own, and a board's pins and
capabilities travel together in its `pdl_pins_<board>.h`. Adding a new board
(the only way a new fixed-board-fact source may appear) is a documented
procedure, not a new knob: follow [boards.md](boards.md) "How to Add a New
Board (Step-by-Step)", then run the section 7 checklist for every pin or
capability value it carries.

---

## 4. Kconfig-only symbols are live symbols

A symbol can be doing its job without appearing anywhere in C. It is **not**
dead if it is reached through:

- `depends on` — it controls whether other entries exist at all;
- `select` — it forces another symbol on;
- **choice visibility** — it decides which options a person can even see;
- **CMake source selection** — `if(CONFIG_X) list(APPEND ...) endif()`.

`CHRONOLINK_HAL_ALLOW_STUB_BACKENDS` is the worked example: no source file
mentions it, and it is the reason a production build cannot select the MAX7219
or remote backend (`components/chronolink_hal/Kconfig:10`, `:45`, `:54`).

Before calling any symbol dead, grep **all** of: Kconfig files, `CMakeLists.txt`,
headers, sources and host tests — and grep in **both** directions:

- *defined but never read* — a knob that does nothing (the `PDL_I2C_FREQ_HZ`
  shape), and
- *read but never defined* — an `#ifdef` on a name no Kconfig produces
  (`CONFIG_CHRONOLINK_V4_DISPLAY` was that shape).

---

## 5. CMake: build wiring only

`CMakeLists.txt` **may**: list sources, add `REQUIRES`/`PRIV_REQUIRES`, set
include directories, and *consume* the generated configuration
(`if(CONFIG_...)`).

`CMakeLists.txt` **must not**: define a `CONFIG_*` value, or re-derive a
hardware macro that a header or Kconfig already produces. A `-D` is expanded
*before* the source is preprocessed, so it silently makes the header's
`#ifdef CONFIG_*` derivation dead code and turns the build system into the only
place the value ever came from. That was the ST7796S block deleted on
2026-12-08.

Corollary, and the reason checklist step (h) exists: a component
`CMakeLists.txt` change does **not** trigger a PlatformIO reconfigure. Bump the
root `CMakeLists.txt` mtime before `pio run`, or the new file list is never
generated.

---

## 6. Test stubs

- A stub may **mirror** a configuration name so the host build takes the same
  path as the firmware — `gfx_font_host_tests/stubs/sdkconfig.h` does this for
  the five `CHRONOLINK_HAL_ST7796S_*` defaults, behind `#ifndef` so a
  deliberately different build (the 4 KB `chunk4k_driver.c`) can override it.
- A stub is **not** product authority. Production code may never read a value
  that exists only in a stub.
- A stub must **mirror, not invent**: every name in it must have a Kconfig entry
  with the same default, or the suite pins a configuration the firmware never
  builds. When the Kconfig default moves, the stub moves in the same change —
  and the suite asserts the number, so drift fails rather than passes.
- Under `.clinerules`, a faked `CONFIG_*` in `platformio.ini` `build_flags` is
  forbidden. That prohibition is about **product** builds; a test-only plain
  macro (`CHRONOLINK_TEST_HOOKS` in `[env:single_mcu_test]`,
  `platformio.ini:34`) is the compliant way to switch test hooks on.

---

## 7. Change checklist — mandatory for every pin or setting change

Run this **before** editing, and report its answers. A prompt that forgets to
mention it does not excuse it: step (a) is enough to identify which of the five
sections above applies.

| # | Step |
|---|---|
| **a** | **Classify** the value: runtime/user setting, build-time product choice or feature gate, or fixed board fact (section 2). |
| **b** | **Name the three links**: the user-intent source, the resolution point, and *every* consumer — by `file:line`, not by description. |
| **c** | **Grep both directions**: defined-but-unused, and read-but-undefined (section 4). Include `CMakeLists.txt`, headers and host tests. |
| **d** | **Check for duplication**: a second source, a second derivation route (including a CMake `-D`), or an alias with a different default (section 1). |
| **e** | **State the effective value, old and new** — not the default, the value the built image will actually use (`sdkconfig.single_mcu`, not `Kconfig`). |
| **f** | If the behaviour changes, **name the gate** that proves it (bench run, electrical measurement, host suite) and do not bury it inside a refactor. |
| **g** | **Update the paperwork in the same change**: Kconfig help text, `docs/STATUS.md`, the owning document (`hal.md`, `hil.md`, …), and `DEFERRED_WORK.md` when the item is postponed rather than done. |
| **h** | For a **component `CMakeLists.txt`** change, bump the root `CMakeLists.txt` mtime before `pio run` (section 5) — otherwise nothing you edited is picked up. |

If any of (b) or (c) yields a second source or a second route, the change is not
a value change: it is a consolidation, and it needs its own proof (section 8).

---

## 8. Worked example — the 2026-12-08 Kconfig audit (A2)

Five findings, one per shape in this document. The evidence is in
[STATUS.md](STATUS.md) under "Kconfig audit", the per-symbol register in
[hal.md](hal.md) section 8.

| Symbol | Verdict | Why it matters here |
|---|---|---|
| `CHRONOLINK_HAL_DISPLAY_MUTEX` | **live — suspicion refuted** | All five references sit inside the `#if`. With the knob off, `s_mutex` does not exist, so nothing is silently unguarded. "Guarded code" is not "dead code". |
| `PDL_PIN_I2C_SCL` / `_SDA` | **live then, removed 2026-12-14** | `pdl_pins.h` -> `board_pins.h` -> `hal_i2c_esp32.c`: chain, not duplication. The suspicion was refuted in 2026-12-08; the two Kconfig entries were still removed six days later for a different reason — once a second board existed, a Kconfig default could not follow the `-D BOARD_*` build flag, so the pin became a board-header literal (17 / 18 unchanged). |
| `CHRONOLINK_USE_MOCK_DISPLAY` | **live and deliberate** | Read by CMake (`:38`) and source; `hal_display.c:247-248` returns the mock ops **first** when enabled. It looked unread only because the host suite uses its own double instead. |
| `PDL_I2C_FREQ_HZ` | **dead — deferred, not silently fixed** | Derived in three headers, read by nobody; the I2C driver uses its own 400 kHz. Wiring it changes the effective value from 400 kHz to 100 kHz for the RTC, three sensors and the touch panel. That is a bench gate (checklist f), so it stays in DEFERRED_WORK with the gate named. |
| ST7796S `target_compile_definitions` | **second derivation route — removed after a value-equivalence proof** | The block set the *derived* `ST7796S_*` macros from the same Kconfig symbols the header/driver already read. Proof: `-E -dM` with and without the five `-D`s; then every one of the 18 TUs that had carried them compiled without them (exit 0, 0 diagnostics); then both host suites re-run. |

The same discipline applies when a **new fixed-board-fact source** is added by
adding a board: follow the step-by-step procedure in [boards.md](boards.md)
("How to Add a New Board (Step-by-Step)") -- a new `pdl_pins_<board>.h`, a
dispatcher `#elif` in `pdl_pins.h`, a `PDL_BOARD_<ENUM>` value in `pdl_board.h`,
and PlatformIO env(s) with `build_unflags = -D BOARD_V4` -- and run the section 7
checklist for every pin or capability value it carries. A new board is never a
new Kconfig entry.

The lesson to carry forward is the delta, not the symbols: a knob nobody reads
and a name nothing defines are the *same* defect seen from two sides, and
neither is visible from a grep in one direction.

---

## 9. Enforcement

- **`.clinerules`** has a mandatory section that points here and requires the
  checklist before any pin/setting edit. The rule lives here; `.clinerules`
  states only that it applies.
- **The Constitution** ([CHRONOLINK_CONSTITUTION.md](CHRONOLINK_CONSTITUTION.md)
  §4) carries the one-line ownership invariant, so a violation is a governance
  matter, not a style preference.
- **`docs/README.md`** lists this document in the reading order, and
  [Architecture.md](Architecture.md) §6 points here from "How to add things".
- **Planned CI lint** (registered in DEFERRED_WORK A2): fail the build on a
  `-D`/`add_definitions` whose name matches a macro a header derives, and on
  either orphan direction (a `CONFIG_*` in code with no Kconfig entry; a Kconfig
  symbol read by nothing and reached by nothing).
- **Review rule**: a change that adds a second route is rejected even when the
  two routes agree today — agreement is a measurement with a date on it, not a
  property.

---

## 10. Vocabulary

| Term | Meaning here |
|---|---|
| **Intent source** | where a human states the choice (NVS/JSON via the web UI, menuconfig, schematic) |
| **Resolution point** | the one place that turns intent into a usable value (`svc_config`, a Kconfig-consuming header, `pdl_pins.h`) |
| **Consumer** | code that reads the resolved value |
| **Effective value** | what the built image actually uses, after `sdkconfig.single_mcu`, `#ifndef` fallbacks and runtime overrides — never "the default in Kconfig" |
| **Second route** | a second way to obtain the same value from the same source (`-D` beside `#ifdef CONFIG_`) |
| **Second source** | a second knob that can disagree with the first |

