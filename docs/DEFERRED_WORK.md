# Deferred work register

Companion to [ROADMAP.md](ROADMAP.md): the roadmap is the forward plan, this is
the register of work we consciously postponed — each entry says **why** it was
deferred and **what unblocks it**. [STATUS.md](STATUS.md) remains authoritative
for what is implemented, stubbed or planned at the current commit.

Nothing here is a known bug in shipped behaviour unless marked as such.

---

## A. Postponed by explicit decision

### A1. Prayer active windows (correctness) — BUILT 2026-12-08, preview parity open

**BUILT 2026-12-08** — minimal route: the face owns the rule; no
`current_prayer_idx` field, no new component, no new config key. Two pieces of
state: `display_face_data_t::midnight_min` (added, tick-time, never printed) and
`face0_current_idx()`, which maps the running interval and its end onto one
timeline anchored at that interval's start -- so a boundary below the start means
"the next calendar day" and one comparison (`now >= edge`) covers a window that
crosses midnight, including a midnight the engine places after 00:00. The
producer stores `midnight_sec / 60` **unclamped** (25:30 is legal) and turns
`UINT32_MAX` into `DF_TIME_NONE`, which cannot end an interval.

Agreed rule, half-open `[start, end)` in minutes so "end - 1 min" is exact by
construction:

| Prayer | Active window (minutes) |
|---|---|
| Fajr | `[fajr, sunrise)` |
| Dhuhr | `[dhuhr, asr)` |
| Asr | `[asr, maghrib)` |
| Maghrib | `[maghrib, isha)` |
| Isha | `[isha, Islamic midnight)` — **DECIDED: Option 1, NOT until Fajr** |

**DECISION:** Isha un-highlights at Islamic midnight. From midnight to Fajr no
card is lit.

**CONSEQUENCE, RESOLVED AS BUILT:** the dial keeps counting to Fajr across
midnight (`next_span_min` for Fajr is `24*60 - isha + fajr`) while no card is
lit, and that disagreement is now deliberate and pinned by a host check (05:00
prints `FAJR+1d IN 07:19` with nothing highlighted). Islamic midnight is
whatever `svc_prayer_engine_service` publishes (registered jamat offset or the
timetable), never re-derived here; tomorrow's Fajr is still `next_idx == 0`.

The sunrise->Dhuhr gap (Duha) highlights nothing; countdown points at Dhuhr.
Data already available: `display_face_data_t` carries `sunrise_min` and
`sunset_min`. No new config key.

**STILL OPEN:** `tools/face1.html` still fills `st().cur` from the previous
adhan alone, so the preview lights Fajr through the Duha gap and Isha until
Fajr. Parity is one expression per rule in the preview (no firmware change),
left for its own review.

### A2. Kconfig audit — keep / wire / delete (audited 2026-12-08)

Principle: a knob nothing reads is worse than no knob, because someone will turn
it and believe it worked. Method: enumerate every config symbol in every
Kconfig, then grep each `CONFIG_<name>` across SOURCES **and CMakeLists**
(missing the CMake half is what produced the false "dead Kconfig" finding).

**DONE 2026-12-08.** The per-symbol table with `file:line` evidence, the gate
proof and the compile proofs live in [STATUS.md](STATUS.md), "Kconfig audit —
every symbol classified, one duplicate route collapsed", under Implemented.
Outcome:

- **CONFIRMED REDUNDANT -> COLLAPSED (done).** The ST7796S
  `target_compile_definitions` block duplicated the source-level
  `#ifndef CONFIG_*` derivation; it was deleted from the HAL `CMakeLists.txt`.
  Equivalence was measured, not assumed: `-E -dM` with and without the five
  `-D`s, plus a clean compile of the driver without them (exit 0, 0
  diagnostics). The review's wording was off in one respect — the block set the
  *derived* macros (`ST7796S_*`), never `CONFIG_*` symbols.
- **REMOVED (done).** `#ifdef CONFIG_CHRONOLINK_V4_DISPLAY` in `hal_init.c`: no
  Kconfig defines that symbol, both branches were identical, and the
  preprocessed token stream is provably unchanged (same SHA-256 before/after).
- **MUTEX — suspicion refuted, KEEP.** The router does *not* create the mutex
  unconditionally (`hal_display.c:307-317` sits inside the `#if`), and with the
  knob off the `s_mutex` variable does not exist at all, so nothing is left
  silently unguarded. Default stays y.
- **I2C pins — suspicion refuted, KEEP.** `PDL_PIN_I2C_SCL` / `PDL_PIN_I2C_SDA`
  in `pdl_pins.h` are the reference values (17 / 18), and `hal_i2c_esp32.c:69-70`
  feeds them to `.sda_io_num` / `.scl_io_num`. `board_pins.h` prefers the same
  symbols and keeps its literals only as the last fallback — it does not
  hardcode.
- **`PDL_I2C_FREQ_HZ` — WIRE, STILL OPEN.** Derived in three headers, consumed
  by none: `hal_i2c_esp32.c:46-47` defines its own `HAL_I2C_FREQ_HZ 400000`.
  The one-line fix is written out in STATUS.md. It is blocked on a decision, not
  on analysis — wiring it drops the bus to the Kconfig value (100 kHz today) for
  the RTC, three sensors and the touch panel, which needs a bench run; deleting
  it instead contradicts the pin map.
- **STUB backends — gate confirmed, KEEP.** `ALLOW_STUB_BACKENDS=n` in
  `sdkconfig.single_mcu`, with the MAX7219/remote symbols absent from the file
  entirely, so a production build cannot select one; the choice default is
  `NONE` and a forced stub fails loudly. Deleting the stubs is a policy call,
  not a defect.
- **MOCK display — KEEP (live).** Read by CMake (`:38`) and by source:
  `hal_display.c:247-248` returns `HAL_DISPLAY_MOCK_OPS` first. It only looked
  unread because the gfx host suite uses its own double.
- **Orphan references** (code reads a name no Kconfig defines): fixed for
  `CONFIG_CHRONOLINK_V4_DISPLAY` and `CONFIG_CHRONOLINK_GFX_WIDTH/_HEIGHT`
  (removed with the block); left deliberately for
  `CONFIG_CHRONOLINK_HAL_SENSOR_BME280`/`_VEML7700` (comment text in
  `sensor_api.h`; real gate is `PDL_HAS_SENSOR_BME280`) and for the dead
  `defined(CONFIG_CHRONOLINK_TEST_HOOKS)` alias arm in `svc_http.c` (the plain
  `CHRONOLINK_TEST_HOOKS` macro is what `env:single_mcu_test` defines, which is
  what .clinerules requires).
- **Neighbouring Kconfigs:** `BOARD_I2C_SDA`/`_SCL` **removed 2026-12-12** —
  they were always shadowed by the PDL symbols, so they never fed a pin (see
  "Pin sources" in .clinerules and STATUS.md, "the two neighbouring Kconfigs").
  **All four `BOARD_LCD_*` and all four `BOARD_AUDIO_*` entries, and with them
  the whole `main/Kconfig.projbuild` file, were removed 2026-12-14** together
  with `PDL_PIN_I2C_SCL/_SDA` in the HAL Kconfig: once the ES3C40P rig became
  a second board, a Kconfig default could no longer follow the `-D BOARD_*`
  flag that selects the board (on the rig those defaults would have driven
  V4 pads — GPIO16 is the rig's I2C SDA). V4 effective values are unchanged
  (10 / 4 / 16 / 8 for the LCD control pins, 17 / 18 for I2C).
  `AUDIO_TEST_ENABLE` and `PDL_I2C_FREQ_HZ` are live/kept; see the STATUS.md
  entry "ES3C40P rig pin map + board capabilities folded into the board
  headers".
- Per-symbol register added to [hal.md](hal.md) section 8, as this item asked.

**The rule is now codified, the two decisions are not.**
[CONFIGURATION_RULES.md](CONFIGURATION_RULES.md) (2026-12-08) is the canonical
statement of where a setting may live and who may read it; A2's remaining
content is the pair of decisions below, each with the gate that unblocks it.
Neither is a defect in shipped behaviour.

| Open decision | What changing it would move | Gate that unblocks it |
|---|---|---|
| **`PDL_I2C_FREQ_HZ` ownership** (wire, or delete and record 400 kHz) | Wiring it moves the bus from the driver's own 400 kHz to the Kconfig value — 100 kHz today — for the RTC, three sensors and the touch panel. Deleting it contradicts the pin map, which is why neither was done inside an audit. | A bench run of `bringup.md` stage 6 (sensors + RTC) **and** the touch poll at 100 kHz, plus a decision that the driver should stop owning its own rate. Then wire it (one line, `hal_i2c_esp32.c:46-47`) or delete the symbol and keep 400 kHz explicit. |
| **Legacy pin-source consolidation** — **CLOSED 2026-12-14**: `BOARD_I2C_SDA`/`_SCL` removed 2026-12-12; `BOARD_LCD_*`, `BOARD_AUDIO_*` and the whole `main/Kconfig.projbuild` removed 2026-12-14 with `PDL_PIN_I2C_SCL/_SDA` | Removing or renaming a Kconfig symbol changes what a user's persisted `sdkconfig` holds. | Met without a deprecation release because the removed symbols either never reached a pin (always shadowed by a PDL macro) or carried a default equal to the board-header value they are now resolved from — so no persisted value could re-default a pin. The three persisted `sdkconfig.single_mcu*` files and the tracked `sdkconfig.single_mcu_rig` were deleted in the same change, and `board_pins.h`'s two `PDL_STATIC_ASSERT`s remain as a tripwire for a restored stale file. Any local menuconfig override of the old `BOARD_LCD_*` pins must be re-expressed as a board-header edit. |

**Follow-up registered — CI lint for this class of defect.** Not scheduled; add
to CI when the build pipelines next change:

1. Fail on a `-D` / `add_definitions` / `target_compile_definitions` whose macro
   name is also derived by a project header from `CONFIG_*` (the ST7796S shape).
2. Fail on a `CONFIG_<NAME>` used in C/CMake with no `config <NAME>` in any
   Kconfig (the `CONFIG_CHRONOLINK_V4_DISPLAY` shape).
3. Fail on a `config <NAME>` that is referenced by no source, no CMake condition
   and no other Kconfig `depends on`/`select`/`default` (the `PDL_I2C_FREQ_HZ`
   shape), with an allowlist for deliberate Kconfig-only gates such as
   `CHRONOLINK_HAL_ALLOW_STUB_BACKENDS`.

**Still open, in priority order:**

1. Decide `PDL_I2C_FREQ_HZ`: wire it and bench it at 100 kHz, or delete it and
   record 400 kHz as the fixed value. Until then the knob lies.
2. `BOARD_I2C_SDA`/`_SCL`: **done 2026-12-12** — removed from
   `main/Kconfig.projbuild` together with the `#elif` arms in `board_pins.h`;
   the PDL symbols and the 17/18 literals are unchanged. Do not introduce a
   third source.
3. `BOARD_AUDIO_*` (known issue 12): **done 2026-12-14** — deleted with
   `main/Kconfig.projbuild`; no driver ever read them.

**Reconfigure reminder:** both code changes touch a *component*
`CMakeLists.txt`, which PlatformIO's `is_cmake_reconfigure_required()` does not
watch. Bump the root `CMakeLists.txt` mtime before the next `pio run`.

### A3. SPI IOMUX pin move (hardware) — see section D

Paused. Do it only if the PCB is still un-ordered AND the layout stays clean.

### A4. No rollback candidate: halt forever vs bounded restart vs visible fault indication — **resolved 2026-12-09 (halt + solid red strip)**

**Rolling back is not in question and was never removed.** When
`boot_manager_init()` returns -1, `app_main()` calls
`esp_ota_mark_app_invalid_rollback_and_reboot()`. With a bootable previous slot
the bootloader reverts and the device comes back on the old image; the device
is never left running a half-initialised kernel. That call is retained from the
pre-`feat/core-os-init-status` behaviour and it ignores nothing: its return
value is checked.

The branch where that call **returns** is what this item was about: no rollback
happened — factory-fresh device that was never OTA'd (single `app0`, no otadata
candidate), or `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` off. One `E` line names
`esp_err_to_name()`, then a deliberate `vTaskDelay` halt. Nothing retries.

**Decision (2026-12-09, branch `feat/boot-fault-led-indication`): halt forever,
plus a visible fault indication.** Before halting, `app_main()` calls
`hil_nightlamp_init()` and `hil_nightlamp_set_color(255, 0, 0)`, so the strip
latches **solid red** and stays red: a unit in an enclosure can be told apart
from a dead power supply without a serial cable. Bounded restart was rejected —
with no candidate every attempt fails identically, so it would need a persisted
NVS attempt counter inside the boot path, i.e. new state on the failure path,
to ever stop. Implemented through the **HIL**, not the HAL: `led_api.h` is the
layer that owns "whole strip, one colour" and the RGB -> GRB conversion
(`hal_ws2812b.h` takes raw GRB bytes and has no pixel-count constant, so the
HAL route would duplicate `HIL_NIGHTLAMP_LED_COUNT` in the app). No `#ifdef`
gate either: there is no WS2812B Kconfig symbol and no `PDL_HAS_*` for the
lamp, and the HIL already answers "no lamp pin" at runtime (`HAL_ERR_DEV` ->
`false`), so `PDL_PIN_WS2812B_DIN` keeps its single source. Both returns are
checked and a failure is logged, not escalated — the boot is over either way.
Still true and unchanged: a failure *before* `HAL_Init()` leaves only the
console, and `svc_led` must not be started from this path.

**Verification.** Software: `main/main.c` compiles clean with the recorded
`[env:single_mcu]` flags (`-Werror` on) at `-Og` and `-O2`, and with
`-DCHRONOLINK_TEST_HOOKS=1`; the object gains exactly two undefined symbols —
`hil_nightlamp_init`, `hil_nightlamp_set_color` — and no `xTaskCreate`, queue or
`event_bus_*` symbol, so no task, subscription or service dependency was added.
Hardware (pending): on a device with no rollback candidate (single `app0`,
blank `otadata`), force `boot_manager_init()` to fail and confirm the strip
latches red and stays red through the halt.

| Option | Correct when | Wrong when |
|---|---|---|
| halt forever (current, plus the red strip since 2026-12-09) | always safe: no loop, and the console names the stage | without the strip a deployed clock in an enclosure just looks dead; the owner has no way to tell it apart from a dead PSU |
| bounded restart | the failure is transient (brown-out during HAL_Init) | with no candidate every attempt fails identically, so it needs a persisted NVS attempt counter — new state inside the boot path — to stop |
| visible fault indication (WS2812B; **implemented 2026-12-09** as `hil_nightlamp_init()` + `hil_nightlamp_set_color()` from `app_main()` — the HIL, not `HAL_WS2812B_SetPixels()`, see the decision above) | always, once `HAL_Init()` succeeded: the strip's RMT channel is below the failure point, so it can be driven with no service, no event bus and no display. `HAL_WS2812B_SetPixels()` is **not** lock-free — it takes the channel mutex with a bounded wait (`HAL_WS2812B_LOCK_TIMEOUT_MS`, 500 ms, hal_ws2812b.h:73-74) — but that is irrelevant on this path: no service has started, so nothing else can hold the mutex and the wait is never spent | a failure *before* `HAL_Init()` (NVS, FATFS) leaves nothing but the console; `svc_led` itself must not be started from here |

Also possible: a combination — bounded restart first, then a visible fault
indication once the counter trips.

**Decided, not blocked on code.** What a no-candidate device should look like to
the person standing in front of it is now fixed: solid red strip, no restart.
The rollback-candidate check (`esp_ota_get_running_partition()` vs
`esp_ota_get_boot_partition()` plus `esp_ota_get_state_partition()`) is only
needed if a variant *keeps running* or *restarts into the same slot*; the
current code does neither — it calls the rollback directly and libapp_update
itself decides whether a candidate exists, returning the reason via
`esp_err_to_name()` in the halt line.

### A5. PSRAM disabled — deliberate deferral (2026-12-12) — ENABLED 2026-12-17 by Phase 0 (merged; rig gate passed, V4-unit line open)

**Not a defect, and not correctness work.** The V4 PCB's single module is the
ESP32-S3-WROOM-1-N16R8 (LCSC C2913202), so 8 MB of **octal** PSRAM is fitted and
was deliberately not enabled. The evidence, the resolver/consumer chain and the
conditions for revisiting it are recorded in [hardware.md](hardware.md) §1.1 so
this register does not state them twice. Short form: `platformio.ini` resolves
the board manifest as "ESP32-S3-DevKitC-1-N8 (8 MB QD, No PSRAM)",
`sdkconfig.single_mcu` had `# CONFIG_SPIRAM is not set`, no production source
requested `MALLOC_CAP_SPIRAM`, and the display path's only heap allocations are
`MALLOC_CAP_DMA` -- internal SRAM, which PSRAM could not serve even with
`CONFIG_SPIRAM=y`. Enabling PSRAM buys a full framebuffer / double buffering /
larger assets (D3) -- a feature, not a fix. IO33-IO37 stay reserved to the
fitted PSRAM either way ([hardware.md](hardware.md) §1.2).

**What unblocked it:** a product decision to spend the RAM, then a bench run
(octal mode, `CONFIG_SPIRAM_MODE_OCT`; flash and PSRAM share the MSPI core
clock, `CONFIG_SOC_MEMSPI_CORE_CLK_SHARED_WITH_PSRAM=y`,
`sdkconfig.single_mcu:582`). There is no second module to re-check against.
**Do not enable it as part of an unrelated change.**

**2026-12-17 — the decision was taken by the LVGL migration.** Phase 0
(`feat/lvgl-phase-0-psram`) sets the six `CONFIG_SPIRAM*` lines in
`sdkconfig.defaults` and every persisted `sdkconfig.<env>` (octal, 80 MHz,
`BOOT_INIT`, `USE_MALLOC`, `IGNORE_NOTFOUND`) and logs the heap at boot in
`hal_init.c`; the plan is [LVGL_MIGRATION_PLAN.md](LVGL_MIGRATION_PLAN.md).
Nothing allocates from the PSRAM heap yet, so the item stays in this register
until the Phase 0 bench gate passes and a later phase actually spends the RAM.

**2026-12-18 — the Phase 0 bench gate passed on the ES3C40P rig** (2026-12-17
log, `serial-logs/boot-COM11-20261217-171009.log`: `esp_psram: Found 8MB PSRAM
device`, `Speed: 80MHz`, `SPI SRAM memory test OK`, `HAL_INIT: PSRAM: total=8192
KB free=8180 KB`) and P0 is merged. **One sub-item stays open on its own:** the
same PSRAM line on the V4 unit's serial
([STATUS.md](STATUS.md) "Open item — V4-unit PSRAM confirmation"). The item
itself stays here until a later phase actually spends the RAM.

### A6. Night-lamp LED count: 8 in firmware vs one LED in the TRM — CLOSED 2026-12-12

`HIL_NIGHTLAMP_LED_COUNT` defaulted to **8** while the board's TRM specifies a
single WS2812B (LED1) whose `DOUT` is NC — a chain is physically impossible on
the V4 PCB, so there is no far end there and a strip can only exist clipped onto
the ES3C40P rig. The drive was harmless (the seven extras shifted out of the
unconnected `DOUT` and were discarded), but the constant did not describe the
fitted hardware, and `app_main()`'s fault path called it "the whole WS2812B
strip".

**Closed on branch `fix/nightlamp-led-count` (2026-12-12):** the default is now
**1** (`components/hil/include/led_api.h:26`). The `#ifndef` guard is kept, so a
strip clipped onto the rig — or a future board that routes `DOUT` — still
overrides it with `-DHIL_NIGHTLAMP_LED_COUNT=n`. There is still no `-D` in
`platformio.ini` or `platformio.local.ini`, and the constant remains a plain
`#ifndef` default rather than a Kconfig entry, so there is no second source.

The one-line edit also moves the derived numbers, all restated in the same
change: frame buffer 24 -> 3 bytes, bit stream 240 -> 30 us, blocking time
0.54 -> 0.33 ms, and the §7.3 load table with its dependants 0.015 % -> 0.009 %
(as built) and 0.05 % -> 0.033 % (1 Hz worst case). The current budget in
`bringup.md` is unchanged in substance: the single fitted LED dominates it.

Dependent sites, all verified after the change:

| Site | Use |
|---|---|
| `components/hil/include/led_api.h:16-24` | comment: why 1, and the override route |
| `components/hil/include/led_api.h:25-27` | `#ifndef` guard and default definition, now 1 |
| `components/hil/src/led_api.c:22-25` | `_Static_assert` range checks (>0, <=300) |
| `components/hil/src/led_api.c:29` | `s_grb[]` static frame-buffer size (now 3 bytes) |
| `components/hil/src/led_api.c:41,45` | broadcast loop bound and its comment |
| `main/main.c:120-125` | fault-path comment: why the app must not duplicate the constant |
| `main/main.c:155-157` | fault log `"night lamp solid red (%d LED%s)"` — prints `1 LED` |
| `docs/hardware.md` §4 lead, §4.1 item 4 | "default 1", 3-byte frame |
| `docs/bringup.md:155,670-677,772-776` | module row, Stage 3 step 1, LED-count risk |
| `docs/hal.md:182-184`, `docs/hil.md:42` | "default 1" |
| `docs/night-lamp-design.md:46,393-394,511-521,640,673` | prose, frame timing, load table |
| `docs/STATUS.md:482-484` | HIL adapter summary |

`svc_led` does **not** reference the constant (it only calls
`hil_nightlamp_*`), so no service logic depended on it and `svc_led` was not
touched by this change. Hardware verification of the lamp output is unaffected
and still pending (`bringup.md` Stage 3).

### A7. Audio cooperative-stop abort path has no trigger (2026-12-23)

**What is there.** `hal_audio_i2s_request_stop()` (`hal_audio_i2s.c`) sets
`s_stop_requested`, which `hal_audio_i2s_write()` checks between 1024-sample
chunks and turns into an early `HAL_OK` from `HAL_Audio_Play()`. Its ONLY
caller is `HAL_Audio_Stop()` (`hal_audio_max98357a.c`), and that function is
called by nobody: it is not a `hal_audio_ops_t` verb (the `stop` slot was
removed 2026-12-23 -- it was a table entry no code reached), the HIL exposes no
stop, and no service calls it. The mechanism is armed and never triggered: a
playback can only end by finishing.

**Why deferred, not removed.** Deleting it removes the only interruption point
inside a blocking write loop, and whether an adhan may be interrupted is a
product decision (mute? a newer adhan? shutdown?), not a cleanup.

**What unblocks it -- pick one, in one change:**

1. **A real caller.** Interrupt the adhan on mute / on a newer adhan / on a
   shutdown request, wired as `audio_stop()` through the HIL (and back into the
   ops table if a backend needs its own answer). `HAL_Audio_Stop()` then has a
   caller and the flag has a trigger.
2. **Removal.** Delete `HAL_Audio_Stop()`, `hal_audio_i2s_request_stop()`,
   `s_stop_requested` and the write-loop check, and drop the paragraph from
   `docs/hal.md` / `hal_audio.h`.

Keep the two halves together: an abort path with no caller and a caller whose
driver has no abort path are both untestable, and the host suite can only check
what exists.

---

### A8. `HAL_I2C_Init()` cannot tell a permanent pin error from a retryable one (2026-12-24)

**What is there.** `hal_i2c_esp32.c` has two ways to fail and one return value:

1. **Pin validation** (`hal_i2c_resolve_pins()`, `:67-81`) rejects the
   `pdl_pins.h` pins -> `i2c_disabled = true` (`:96`) -- the ONLY assignment to
   the static declared at `:11` -- and every later `HAL_I2C_Read()` (`:141`),
   `Write()` (`:178`), `Transmit()` (`:228`), `Receive()` (`:253`) and
   `TransmitReceive()` (`:280`) returns `HAL_ERR_INIT`. Nothing clears it: not a
   retry, not a later `HAL_I2C_Init()`, no path inside a running process.
2. **`i2c_param_config()` / `i2c_driver_install()`** failing (`:118-131`) ->
   `HAL_ERR_INIT` with the latch **not** set and `i2c_ready` still false, so the
   next call tries again.

So the sticky disable today covers **only** class 1, and class 1 is a
compile-time configuration error (the pins come from `pdl_pins.h`; they cannot
change at runtime). **For a bad pin configuration failing fast is the honest
answer** -- retrying cannot help, and returning `HAL_OK` later would claim a bus
that does not exist (PR 4, `hal_i2c_esp32.c:26-28`). **A transient failure** --
a device holding SDA low, contention at boot -- already lands in class 2 and is
retried, because the latch is not set there.

**What is actually open: the caller cannot tell the two apart.** Both classes
return `HAL_ERR_INIT`, so `hal_init.c:118-122` logs "continuing without
RTC/sensors" and every later consumer sees the same value whether the pins are
wrong for good or the install merely lost a race. The risk to guard against is
someone "improving" class 2 by setting `i2c_disabled` on `i2c_driver_install()`
failure -- that would make a stuck bus a permanent disable, which is harsh for a
clock whose time source is the RTC on that bus. It affects touch, RTC and
sensors **today**, not only the future codec: `hal_touch_ft6336u.c:64`,
`hal_rtc_ds3231m.c` (every read/write), `hal_sensor_bme280.c:37,42`, and
`i2c_api.c:20`.

**Why deferred.** No evidence on the bench that either class has fired, and
changing it is a HAL error-taxonomy change, not a typo.

**What unblocks it -- pick one, in one change (with the bus-ownership question
in [hardware.md](hardware.md) §2.3, "OPEN, design", decided in the same PR):**

1. **Clear the latch on a successful retry.** Allow `HAL_I2C_Init()` to re-run
   its pin validation after `i2c_disabled`, and clear the latch on success (a
   bounded retry from the boot path or the first consumer). Simple, but only
   helps if the pins could ever become valid -- they cannot today.
2. **Separate the classes in the return value** -- config errors permanent
   (`HAL_ERR_INIT`, sticky), a failed `param_config()`/`driver_install()`
   recoverable (`HAL_ERR_BUS`, retried) -- so a consumer can log "misconfigured,
   permanently" differently from "bus not up yet, will retry". The latch already
   draws that line; the status codes do not. Transfer failures are separate again
   (`HAL_ERR_DEV` on a NACK, `HAL_ERR_BUS` on lock timeout, both non-sticky).
   The work is making the return values say what the latch already knows, plus
   host-test coverage for both branches.

---

## B. Remaining review items, in priority order

1. ~~`core_os_init` returns void and carries on after failure -> `esp_err_t`,
   `boot_manager` decides.~~ — **done, 2026-12-07** (branch
   `feat/core-os-init-status`). `core_os_init()` / `core_os_start()` return
   `esp_err_t` with the severity ladder written once at the top of `core_os.c`
   (queue failure fatal, heartbeat timer degraded, task create fatal and named);
   `boot_manager_init()` checks both and publishes no `OK` / `HANDOFF` /
   `READY` for a failed stage; `app_main()` starts no service when it gets -1 —
   it attempts an OTA rollback (`esp_ota_mark_app_invalid_rollback_and_reboot()`,
   retained from before this branch) and halts only when that returns, i.e. when
   there is no candidate. What is left is the no-candidate behaviour: **A4**.
2. ~~32-bit ms heartbeat wraps at ~49.7 days -> `esp_timer_get_time` (64-bit).
   This is a clock; it is meant to run for years.~~ — **done, 2026-12-07**
   (branch `feat/64bit-uptime`). `boot_health_t.uptime_ms` (`uint32_t`, from
   `xTaskGetTickCount() * portTICK_PERIOD_MS`) became `uint64_t uptime_us` fed
   by `esp_timer_get_time()`. Renamed, not widened in place: a reader that was
   missed now fails to compile instead of printing the low 32 bits through an
   `(unsigned long)` cast. Payload union stays 32 bytes (`raw[32]` dominates),
   so `event_t` and the event-queue item size are unchanged. Consumers updated:
   `core_os.c` (1 Hz heartbeat), `boot_manager.c::publish_ready()`,
   `boot_event_init_health()`, `examples/event_listener.c` (`%llu`). Detail in
   `docs/STATUS.md`, "64-bit uptime in the boot-health payload".
3. ~~Event bus: failed subscribe is unnoticed at boot -> make it fatal.~~ —
   **done, 2026-12-07** (branch `feat/subscribe-fatal`). The item was half
   wrong: all ten call sites check the return and log it, with the consequence
   spelled out. What was true is that none escalates -- and step 0 showed why
   that is right: `event_bus_subscribe()` fails only on a NULL queue or a full
   table, both unreachable at boot (static array, no allocation, every queue
   created and checked a few lines earlier, all ten registrations from
   `s_started`-guarded `start()` functions, 16 slots). So no runtime path was
   invented. What changed: `EVENT_BUS_MAX_SUBSCRIBERS` moved to `event_bus.h`
   beside a new `EVENT_BUS_BOOT_SUBSCRIPTIONS` (10 then; 11 since Phase 2b added
   `ui_lvgl`'s rule, 12 since the touch menu added `ui_lvgl`'s second one,
   capacity still 16) and a `_Static_assert`
   making capacity == budget + headroom, plus the documented failure semantics
   and the essential / non-essential service split. Detail in `docs/STATUS.md`,
   "Event-bus subscribe failure policy".
4. ~~Task WDT on the UI tasks — a frozen clock should reboot, not hang.~~ —
   **done, 2026-12-08** (branch `feat/task-wdt`). Step 0 found the item was
   half-wrong: the IDF task watchdog was already initialized on every boot
   (`CONFIG_ESP_TASK_WDT_INIT=y`, 5 s, both idle tasks watched) and already
   printed a backtrace when a task starved — what it never did was reboot, since
   `CONFIG_ESP_TASK_WDT_PANIC` defaults to `n`. So nothing had to be started;
   `trigger_panic` had to be turned on, and the tasks that matter had to be
   *subscribed*, because none of ours was. It also turned out not to be only the
   UI task: `core1_task` freezing is at least visible, `event_disp` freezing is
   silent and empties the 32-slot bus. All four kernel tasks now subscribe
   themselves (`esp_task_wdt_add(NULL)` means "the calling task", so this cannot
   be done from `core_os_start()`) and feed at their work-completion points;
   `core_os_start()` reconfigures the TWDT to panic, via
   `esp_task_wdt_reconfigure()` because a second `init()` returns
   `ESP_ERR_INVALID_STATE`. Neither dispatcher could have fed at all while it
   waited, so their `portMAX_DELAY` receives became `CORE0_WAIT_TICKS` (1 s).
   Detail in `docs/STATUS.md`, "Task watchdog on the kernel tasks".
5. Silent text truncation at `DM_MAX_TEXT_LEN` -> warn or bound-check. —
   **done, 2026-12-09** (branch `fix/text-truncation-warning`). Step 0 moved the
   fix: the copy is not in `display_manager.c` at all but in one header-only
   helper, `dm_copy_text()`, which all three text builders call, and by the time
   `display_manager.c` executes a command the dropped characters are gone — so
   the check can only live at the copy. The warn-versus-check choice was settled
   by an invariant rather than by taste: `display_manager.h` must stay free of
   ESP-IDF headers (five places say so, and `display_faces_host_tests` has no
   `stubs/` directory precisely because nothing it compiles includes one), which
   rules out `ESP_LOGW` there. So the guard is `assert()` under
   `CHRONOLINK_TEST_HOOKS`, the same lever B7 used, with `<assert.h>` and
   `<string.h>` as the only conditional includes. The length is taken with
   `strlen()`, which stops at the caller's NUL and therefore reads no further
   than the copy loop already does — deliberately not `text[DM_MAX_TEXT_LEN - 1]`,
   which is out of bounds for the `char[17]` / `char[24]` objects the producers
   really pass, i.e. exactly the defect fixed on 2026-12-07. The copy itself is
   untouched: 31 characters fit, the 32nd onwards is dropped, the tail is still
   zero-filled. Cost in `[env:single_mcu]` is zero, measured (`strlen` and the
   assert preprocess away). Scope limit, recorded rather than hidden: the guard
   sees what is *handed to* the builders, so a producer that truncates the line
   itself first (`face0_parchment.c`'s bounded `snprintf` into a
   `char[DF_CMD_TEXT_MAX + 1]`, `ui_producer.c`'s SSID line) is still silent —
   bounding a producer's own formatting is a different job.
6. ~~`FillCircle` overdraws when `x == y` (cost only; paint is idempotent).~~ —
   **done, 2026-12-08** (branch `fix/fillcircle-overdraw`). The diagonal
   iteration is not hypothetical: it is where the midpoint loop *ends* for many
   radii (`r = 3` stops at `x = y = 2`), and there the two y-spans are the two
   x-spans written again — `cx - y` is `cx - x`, `cy - x` is `cy - y`, `cy + x`
   is `cy + y`, `2y + 1` is `2x + 1` — so every pixel of both was routed twice.
   One `if (x != y)` skips the pair. Verified against a framebuffer double of
   the router: 375 cases (r 0–240 × 5 centres, two of them off-panel, 3 colours)
   paint **pixel-identically** to the pre-patch loop; the span count and the
   number of removed duplicate writes match the recurrence exactly (14 979
   removed, 0 mismatched cases, span counts 0 mismatched); and the pre-patch
   loop, run through the same write counter, reports the 374 847 duplicates that
   make the check able to fail. **Only** that case is fixed: two other sources
   of re-writing survive, 12 and 13 below.
7. Single-consumer scratch: add the debug assert on the calling task.
8. ~~`ui_producer`: enum + hash screen state instead of string keys, and split the
   file.~~ — **done, 2026-12-09** (branch `refactor/ui-producer-state-hash`).
   **Decision:** the state half done as asked, the split evaluated and skipped.
   The retained `char s_last_text[160]` and the `UI_KEY_AP` / `UI_KEY_FACE` /
   `UI_KEY_CONTROL` prefixes are gone, replaced by a `(ui_state_t, uint32_t)`
   pair: `s_panel_state` (`UI_STATE_UNKNOWN`, `_AP`, `_FACE`, `_FACE0`,
   `_CONTROL`) says which screen owns the glass, and `s_panel_hash` is FNV-1a
   (`ui_hash_begin()` / `ui_hash_field()` / `ui_hash_mix()`) over that screen's
   own inputs. A page switch is now a state comparison rather than a prefix test
   on a string, and no key is built, compared, copied or kept.
   **Two states the delta's three-state sketch would have lost.** `_FACE` and
   `_FACE0` are distinct because the classic face must still emit its
   `DM_CMD_CLEAR` when it takes the panel back from the parchment face — the old
   prefix test did that only incidentally (`F0T|...` does not start with
   `FACE_`), and a single `_FACE` state would leave parchment glyphs underneath
   the clock. `_UNKNOWN` is the initial value and what the three invalidation
   paths restore (panel re-init, AP exit, a finished bake), which is exactly the
   semantics the empty key string had: it matches no renderer, so the "already
   drawn" check cannot swallow a repaint a cleared panel needs.
   **What a hash costs, stated rather than hidden:** a 32-bit collision is a
   skipped repaint. The state is compared first, so a collision can only delay a
   redraw *within* one screen, never show a different one — and the old code
   already carried the same 32-bit risk on the AP passphrase. The bake key stays
   an exact `strcmp()` on purpose: both sides come from the same function into
   the same-sized buffer, so exactness is free there and a false match would
   leave a wrong picture on the panel without ever re-baking it.
   **Split: not done, and why.** The renderers share `s_page`, `s_cfg`,
   `s_lamp_label`, the face-0 bake state, the touch queue, the tap debounce and
   six static helpers (`set_field`, `draw_control_button`, `control_layout`,
   `face0_forget`, `face_style_from_config`, `face_fill_data`), so
   `ui_producer_ap.c` / `_face.c` / `_control.c` would need an internal header
   exporting ~20 symbols that are `static` today — an interface where the file
   has none, i.e. exactly the "complex shared state" the delta's own condition
   excludes. What it got instead is a function boundary that was already
   implicit: the AP branch, 80 lines inline in the task loop, is now
   `render_ap_screen()`, on the `/* --- */` banner sections the file already
   used. (`#pragma region` was measured as the alternative separator: the
   project's `-Wall -Werror` does **not** warn about it — verified, exit 0 — so
   it is available if the banners are ever not enough.)
   **Evidence.** `[env:single_mcu]` flags as recorded in `compile_commands.json`
   (`-Wall -Werror -Wextra`, `-std=gnu23`), at `-Og` and `-O2`, pristine vs
   edited: **exit 0, 0 diagnostics in all four**. `.text` 10 637 -> 10 600 B
   (`-Og`) and 12 481 -> 12 721 B (`-O2`); `.bss` 769 -> 617 B — the 160-byte
   buffer out, the two words in. `nm -u` diff is exactly one symbol removed
   (`strncmp`), none added: no `malloc`, no new queue, task or `event_bus_*`
   call. `grep` finds no `s_last_text`, `draw_key`, `UI_KEY_` or `PRIx32` left in
   the file; the only `strcmp`/`strncpy` remaining are the deliberate face-0 bake
   key. A host harness (`%TEMP%`, not committed) compiled the enum and the hash
   helpers **verbatim out of `ui_producer.c`** and drove all four hash shapes:
   **17 checks, 0 failures** — stable for identical inputs, every drawn field
   moves it, `AB|C != A|BC`, every screen seeds a different hash, 1000 one-minute
   steps with 0 collisions, and 5 colliding pairs in 100 000 distinct inputs
   against a birthday expectation of 1.16 (a field-blind hash would give ~99
   900). **Hardware verification pending:** the four screens on a unit (clock
   face, parchment face, control page, AP screen), plus the panel-recovery
   repaint that depends on `_UNKNOWN`.
   **Docs updated with the code:** `STATUS.md` (new 2026-12-09 entry, the Slice
   2c render-on-change paragraph, the Slice 1 badge sentence, the panel-recovery
   paragraph), `Architecture.md` §producer and §touch, `night-lamp-design.md`
   §badge and §control page.
9. `DrawPixel` is still 6 polling SPI transactions; mono 1bpp text is still
   per-pixel. Dense blits are fixed; these two paths are not.
10. Digit-glyph cache per (size, fg, bg) — the review's "better" suggestion
    beyond the LUT that shipped.
11. Fonts at final sizes / alpha atlas (TTF pipeline). Nearest-neighbour scaling
    is jagged by design today.
12. `FillCircle` at `x == 0`: the two y-spans are the same row (`cy - 0` is
    `cy + 0`) with the same length, so the first iteration of **every** radius
    re-writes a row `2r + 1` pixels long — in the B6 harness, 14 262 re-writes
    over 216 cases, from a single iteration per call. One `if (x != 0)` away,
    but it changes the first iteration's span count, so it wants its own delta
    and its own gate rather than riding along on B6.
13. `FillCircle` across iterations: while `y` holds and `x` advances, the span
    on row `cy - y` grows by one pixel on each side, re-covering the previous
    iteration's shorter span (at `r = 2`, 2 of that call's 7 re-writes are
    this). Removing it means drawing only the newly exposed pixels — a
    different loop, not a guard — so it is a redesign, not a fix.
14. `DrawCircle` has the same diagonal defect B6 fixed in `FillCircle`: at
    `x == y` its eight-point plot emits four points twice (`(cx+y, cy+x)` is
    `(cx+x, cy+y)`, and so on for the other three quadrants), so four of the
    eight `DrawPixel` transactions per diagonal iteration are repeats. Same
    one-line guard, four instead of two — but each point is a separate pixel
    transaction rather than one span, so it is a different measurement and was
    left out of B6's scope deliberately.

**DELIBERATELY NOT DOING:** the strip-buffer / framebuffer rework. `blit_rect`
removed most of its rationale and the bake-page design already suits a
framebuffer-less panel.

---

## C. Found during review, queued

1. ~~**Recovery guard:** only attempt panel re-init if at least one draw has EVER
   succeeded.~~ — **done, 2026-12-07** (branch `feat/recovery-requires-success`).
   `hal_gfx` keeps the bit (`HAL_GFX_EverDrawn()`), `display_manager` refuses to
   recover a panel that has never drawn, one rule instead of per-backend special
   cases -- and a re-init that succeeds is one shot per successful-draw epoch
   (a re-init's own clear is backend-internal and does not re-arm recovery; the
   repaint that follows does). What it does not do, and why a backend that never
   drew is a capability/build problem rather than a wedge, is recorded in
   [STATUS.md](STATUS.md), "Recovery requires a panel that has drawn". Kept
   struck through only so it is not re-proposed; there is nothing left to unblock.
2. **`HAL_GFX_BlitScaled` stays on the row path:** it streams rows from a const
   font page and cannot become one rect without a dense `dst_w*out_h` stage.
   Revisit only if measured.
3. **Make the `-O2` sweep a CI gate.** The 2026-12-07 audit
   ([STATUS.md](STATUS.md), "`-O2` diagnostics audit") left the tree with one
   real defect -- the fixed-length text copy in `display_manager.h`, now fixed --
   and ten diagnostics that are provably benign: five `strncpy(dst, src,
   sizeof(dst) - 1)` sites whose terminator is the next line
   (`svc_time.c:368,450`, `svc_network.c:304`,
   `svc_prayer_engine_service.c:455,458`), the two `cap`-agnostic face-0 key
   formatters (`face0_parchment.c:1102,1135`), and `mmdd_from_ymd()`
   (`svc_timetable.c:114`). A gate needs them silenced first, and the only
   honest way is to make each site self-evidently terminating
   (`snprintf(dst, sizeof dst, "%s", src)` instead of `strncpy` + manual NUL),
   which changes no behaviour and would let `-O2 -Wstringop-truncation
   -Wformat-truncation=2 -Wformat-overflow=2 -Wstringop-overflow=4` be added as
   a build to CI. Not done here: five idiom edits with zero functional value on
   the branch that fixed the one real bug.
4. **`POST /debug/panel` is a second drawer once LVGL owns the rig's panel**
   (LVGL migration Phase 1, `LVGL_MIGRATION_PLAN.md` §5). The probe fills from
   the HTTP server task, and its quiesce (`HAL_Display_TestHookPause()` plus
   `dm_pump()`'s `HAL_Display_TestHookAckPause()`) parks the **legacy pump** --
   which on the rig no longer draws anything, because `app_main()` starts
   `lvgl_port_start()` instead of `ui_producer_start()` and nothing submits a
   frame. So the ack still arrives and the probe still runs, but `lvgl_task`
   keeps its own cadence and the first LVGL flush has already claimed the
   ST7796S scratch (`st7796s_scratch_claim()`, `CHRONOLINK_TEST_HOOKS` only),
   so a probe on `single_mcu_rig_test` would race the LVGL flush and the
   ownership assert would fire. That fire is correct -- there are two drawers --
   and the assert must not be weakened to get a bench pass. Phase 1 therefore
   left the probe and its handshake alone and queued the work: route the probe
   through `lvgl_task` (an `lv_async_call` or a command queue drained by
   `lv_timer_handler()`), or scope the probe to a documented boot-only quiesce
   window before LVGL starts. Deleting the probe remains a decision, not an
   accident. Production images are unaffected: no `CHRONOLINK_TEST_HOOKS`, no
   owner store, no `/debug/panel` route.
5. **Face-selection transport deferred (LVGL Phase 2c-1).** The layout
   (adhan / iqamah) is stored in NVS `ui_lvgl`/`face` and read once at boot
   (`ui_face_mode_load()`, `components/ui_lvgl/src/ui_face_mode.c`); the pure
   command core `ui_face_cmd("adhan" | "iqamah" | "show", out, out_len)`
   (`components/ui_lvgl/include/ui_face_mode.h`) validates, writes and commits
   the key and formats the result, and **has no caller** -- the component
   installs no console, no USB driver and no HTTP route. Deferred by decision:
   the product path is the **web UI at Phase 4** (a `POST /api/face` route in
   `svc_http` calling `ui_face_cmd()` plus a field on the setup page -- the
   clock has no buttons, so this is the only product path); the debug path is
   an **UART0 REPL behind a compile gate** on the rig test image (a second
   console on the console UART, so rig test builds only). A USB-Serial/JTAG
   REPL is rejected: it would add `usb_serial_jtag_driver_install()` and a
   second console path for a debug-only need. Production images ship no serial
   console. Until the transport lands, the layout is changed by writing the
   NVS key directly, or for a photograph by the bench-only compile-time
   `UI_FACE_DEFAULT` in `ui_face_mode.c` (revert before committing). A reboot
   is required in every case: the widget tree is built once and nothing
   re-builds it at run time.

6. **IqamahView + face selection + Qaza-on-glass — IMPLEMENTED BUT DEFERRED
   (2026-12-19).** The **shipped and verified** Phase 2c-1 face is
   **AdhanView**: the named Hijri date, the per-mode status machine, the
   `jamat fit:` / `adhan fit:` and `lvgl heap:` init logs, the V4 `nm`-empty
   invariant and the measured sizes ([STATUS.md](STATUS.md), Phase 2c-1).
   **Deferred, NOT glass-verified:** IqamahView (the dual-density card --
   jamat at Montserrat 16 over the dim adhan at Montserrat 14), the NVS /
   console face selection (`ui_face_mode_load()` plus the pure
   `ui_face_cmd()` core; the transport itself is item 5 above) and the
   on-glass Qaza rejection (a Fajr jamat inside 10 min of sunrise falls back
   to the adhan with a `W`). All of it is in the tree and compiled into the
   same rig image as AdhanView (the switch is a boot-time NVS read); none of
   it has been seen on glass. `UI_FACE_DEFAULT` stays `"adhan"`
   (`ui_face_mode.c`), so a board with no stored `ui_lvgl`/`face` key boots
   AdhanView. **No document may describe IqamahView as glass-verified**
   until a rig run records the photograph or serial log. Deferred by owner
   decision 2026-12-19; revisit after AdhanView sign-off. Safety net already
   in the tree: the face-side fiqh guard `face_jamat_valid()` (STATUS.md,
   "Jamat validity (fiqh invariant)") and the degrade `face_layout_choose()`
   (`iqamah view degraded: no jamat configured`, once per boot) -- an iqamah
   boot with no usable jamat draws the adhan layout.

   **Bench-observed service behaviour (recorded, not changed):**
   `svc_prayer_engine_service` ACCEPTS a jamat at or after the window end.
   `merge_jamat()` (`components/svc_prayer_engine_service/src/svc_prayer_engine_service.c:161-163`)
   logs `timetable jamat[<name>]=<v> >= next=<n> -- accepting (mosque
   authority)` and keeps the file value; `merge_logic_jamat_resolve()` pins
   that rule (`prayer_host_tests/test_merge_logic.cpp`: file == next is
   ABOVE_NEXT, accepted with a warn). An after-sunrise Fajr jamat therefore
   reaches the face, and **the FACE is the fiqh guard today**. Revisit
   service-side reject/clamp **when IqamahView ships** -- not done in the
   docs-only 2c-1 record because it moves the published payload for every
   consumer of `svc_prayer_engine_times_t::jamat_sec[]` (e.g. the REST
   `jamat_sec` array, `svc_http.c:1577-1583`). The face guard stays as
   defence in depth either way.

   **Two `timetable jamat[fajr]=29400 >= next=...` warnings are NOT duplicates
   -- correct by design (corrected record).** A bench boot printed the pair
   `next=28860` and `next=28920`. They are two different dates, not a repeat:
   `next=28860` is TODAY's sunrise (08:01) and `next=28920` is TOMORROW's
   (08:02). One `svc_prayer_engine_service_recalculate()` validates the same
   invalid mosque-authority jamat twice -- `result.jamat_sec[p]` against its
   own day's window end (`svc_prayer_engine_service.c:526`) and
   `result.jamat_tomorrow_sec[p]` against tomorrow's
   (`svc_prayer_engine_service.c:575`) -- so the second line is a legitimate
   warning for the second day. Do **not** add a log-once gate here: a
   per-prayer-per-boot "warn once" would suppress that second-day warning.
   Nothing to clean up; the service accepting the value is still the
   mosque-authority rule above and the FACE stays the fiqh guard.

   Cross-reference: **the display-settings mapping is a separate decision**
   (item 7 below) -- its map-in-phase-4 controls apply to AdhanView too.

7. **Display settings -> LVGL face mapping — Phase 4 (logged as "D-x",
   deferred 2026-12-19).** On `PDL_UI_BACKEND_LVGL` boards the portal Display
   page (`components/svc_http/www/index.html`, the `face_*` keys of
   `svc_config`) is almost entirely inert: `ui_prayer_face` draws from fixed
   design tokens, not from those settings. Disposition, four buckets:

   | Bucket | Controls | Why |
   |---|---|---|
   | **inert-forever** | paper tone, paper brightness, countdown dial colour, dial readout, weather chip value, humidity value | No LVGL meaning: the control can never be honoured on these boards. The two chip values are simulation text (the legacy face prints them verbatim); the LVGL chips render a real reading or stay hidden -- hide, don't fake. |
   | **never-runtime** | clock size (`clock_px`), prayer card text size (`card_px`) | Design-time tokens. Runtime exposure would invalidate the measured fit margin (jamat 74 px vs 76 px highlighted content at Montserrat 16 — [STATUS.md](STATUS.md), Phase 2c-1 fit log). |
   | **map-in-phase-4** | clock format (12h/24h, `time_format`), masjid name footer (`masjid_label`), highlighted + next prayer colours | Real product settings the LVGL face should honour once the Phase 4 transport lands. |
   | **already-aligned** | the 12-hour default | Matches the LVGL face: both layouts print 12-hour `H:MM AM/PM`. |

   **Portal until then:** on LVGL boards grey out (or hide) the inert-forever
   and never-runtime controls with a note -- "LVGL face: fixed design" -- so
   the page cannot promise what the firmware will not honour. The portal file
   is unchanged in this docs-only record; the rule binds the next portal edit.

   Cross-reference: **item 6 (IqamahView deferral) is a different decision.**
   The map-in-phase-4 controls apply to **AdhanView too**, so this item does
   not wait on IqamahView; the transport both ride is item 5.

8. **Audio volume: no end-to-end host coverage (2026-12-22; restated
   2026-12-24).**
   `hal_audio_host_tests` links only `hal_audio_max98357a.c`; nothing compiles
   `svc_audio.c` or drives decode -> downmix -> `audio_play_pcm()`. A re-added
   service-side multiply (double attenuation, ~9 dB quiet) would pass every host
   suite. Since 2026-12-24 there is no separate apply step at all — the
   `apply_volume` verb left `hal_audio_ops_t` and `audio_apply_volume()` was
   deleted from the HIL, so the whole path is `audio_set_volume()` once per
   playback plus `audio_play_pcm()` per buffer, with the scale inside the
   backend's `play()` (host-tested there, against the seam double's copy of the
   written samples). What is still uncovered is the *service* side.
   Interim guards: the invariant comments at `svc_audio.c:163-173` and
   `:256-262`, plus the bench item
   ([STATUS.md](STATUS.md): audible level at 100 / 50 / 0 % pending bench).
   Proper fix: a seam test stubbing the decoder, asserting that the samples
   handed to `audio_play_pcm()` are the **unscaled** downmix (so a service-side
   multiply is caught) and that `audio_play_pcm()` is called once per decoded
   buffer.

9. **Audio: the volume guard keys on the SD_MODE pin, the ceiling on the gain
   strap (2026-12-24, found while reviewing the `play()` refusal).**
   `hal_audio_max98357a.c` derives the Q15 ceiling from `PDL_AUDIO_GAIN_DB`
   (the fitted JP1 strap: 12 dB -> 19074, 15 dB -> 13503), but the whole
   volume block -- `AUDIO_VOLUME_MAX_Q15`, `s_volume_q15`,
   `HAL_Audio_SetVolume()` and `HAL_Audio_ApplyVolume()` -- sits behind
   `#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0`, i.e.
   behind the *pin* being under firmware control. Those are two different
   board facts: a board that straps SD_MODE to VDD (amplifier permanently out
   of shutdown) has no pin to drive and still has a fitted gain, so it still
   needs attenuation to stay under the 2.5 W rail -- yet this build compiles
   the statics out and `HAL_Audio_SetVolume()` returns `HAL_ERR_DEV`.
   Since 2026-12-24 the symptom got louder, not quieter: `HAL_Audio_Play()`
   refuses when the volume step fails, so such a board now emits **no audio**
   instead of unattenuated audio. That refusal is what
   `hal_audio_host_tests/driver_v4_nosd.c` (a third compilation with
   `PDL_PIN_AUDIO_SD_MODE` overridden to -1) pins, so option (a) will have to
   change that object and its test. No board in the tree is in that state (V4
   has `SD_MODE = GPIO2`; the rig selects `PDL_AUDIO_BACKEND_ES8311` since
   2026-12-24 and has its own hardware volume), which is why this was not fixed
   in the `refactor/audio-volume-into-play` PR.
   **Pre-existing coupling** (introduced with the rev-6 volume work,
   2026-12-22), not created by folding the volume into `play()`.
   Decision needed, separately: (a) key the ceiling and the statics on
   `PDL_AUDIO_GAIN_DB` alone (every MAX98357A board then attenuates, and only
   the SD_MODE gate stays behind the pin guard), or (b) keep requiring
   firmware control of SD_MODE and say so in `pdl_pins_*.h` -- option (a)
   looks right, because the ceiling never depended on the pin.

---

## D. Hardware decisions (from `ChronoLink_esp32s3_wroom1_pinout.csv`, authoritative)

That CSV lives in the KiCad project (`Ver4.0/KiCad/docs/`), outside this repo,
and is the reference for every pin claim below.

### D1. SPI is on the IOMUX pads — CLOSED on the updated V4 PCB

**State: implemented.** The updated V4 schematic moved the bus onto the SPI2
direct-IOMUX set and the firmware followed in the same change: `pdl_pins.h`
now reads MOSI=11, MISO=13, SCLK=12, display CS=10, and the signals the move
displaced are on IO4 (LCD_RS/DC), IO5 (CTP_INT) and IO6 (RTC_INT; IO7 is free).
Pin-for-pin it is `PDL_PIN_SPI_MOSI/_MISO/_SCLK`, `PDL_PIN_SPI_CS_DISPLAY`,
`PDL_PIN_DISPLAY_DC`, `PDL_PIN_TOUCH_INT`, `PDL_PIN_RTC_INT`; the Kconfig
defaults `BOARD_LCD_CS`/`BOARD_LCD_DC` (what the display driver actually reads)
were moved in the same change, and no other file carried a hardcoded copy of
the old literals.

ESP32-S3 SPI2 IOMUX shortcuts: CS0=10, MOSI=11, SCLK=12, MISO=13 (WP=14, HD=9).
IOMUX is fixed in silicon; you cannot make an arbitrary pin IOMUX. Any GPIO works
via the matrix, only the exact ones bypass it. Swap SCLK and MISO — both are in
the set, so both "look right" — and the bus still runs, but through the matrix:
~40 MHz write-only / ~26 MHz full-duplex instead of 80 MHz. A 20 MHz panel hides
that completely, which is why the constraint is written into `pdl_pins.h` right
next to the numbers.

The 22R series resistors that sat on the old SCK/MOSI/MISO nets belong on the new
ones if they are kept; that is a KiCad fact, not a firmware one.

**HONEST BENEFIT:** none at 20 MHz. ST7796S specifies a ~66 ns write cycle
(~15 MHz), 40 MHz is a common working overclock and 80 MHz is beyond spec. The
value is optionality for a future faster panel, plus removal of the full-duplex
cap (a 40 MHz setting would no longer need the `SPI_DEVICE_HALFDUPLEX`
workaround). Nothing above 20 MHz should be attempted until a scope shows the
edges at the new pads.

### D2. The swap, as built

| Signal | Was | Now | Displaced |
|---|---|---|---|
| SCLK | IO4 | IO12 | — |
| MOSI | IO5 | IO11 | CTP_INT -> IO5 |
| MISO | IO6 | IO13 | RTC_INT -> IO6 (was not wired) |
| CS | IO7 | IO10 | LCD_RS/DS (display DC) -> IO4 |

IO7 is free; IO14/IO15/IO38 stay free. The pre-order layout gate that this
decision was checked against, kept because no test in this repo covers it:
GPIO4/5/6/7 are module pins 4/5/6/7 and GPIO10/11/12/13 are module pins
18/19/20/21, so the bundle relocates to a different stretch of the module edge
and the run to the LCD connector had to stay short and over solid ground.

Firmware cost was exactly what was predicted: seven numbers in `pdl_pins.h`, two
Kconfig defaults, and one comment-only stub for the host test — no logic moved.

### D3. Module choice matters more than SPI pins for a larger screen — module DONE, PSRAM enabled 2026-12-17 (Phase 0; rig gate passed, V4-unit line open)

A larger panel needs a framebuffer. 480x480 RGB565 = 460 KB > the S3's entire
320 KB internal SRAM, so the RAM has to come from PSRAM. **The hardware half is
closed (2026-12-12):** the V4 PCB carries exactly one module, ESP32-S3-WROOM-1
**N16R8** (LCSC C2913202), so the 8 MB octal PSRAM is already on the board -- no
module change, no re-order, nothing to decide at BOM level. **The firmware half
was decided on 2026-12-17:** LVGL migration Phase 0 enabled PSRAM in
`sdkconfig.defaults` (octal, 80 MHz; A5, [LVGL_MIGRATION_PLAN.md](LVGL_MIGRATION_PLAN.md)),
and that phase's bench gate passed on the rig on 2026-12-17 (V4-unit line open,
A5). No framebuffer exists yet -- the plan's
memory rules keep the LVGL draw buffers in internal SRAM (`MALLOC_CAP_DMA`) and
put assets in PSRAM or flash. IO33-IO37 stay reserved to the fitted PSRAM
(`hardware.md` §1.2).

### D4. SD_MODE has no pull resistor — add one

IO2 = SD_MODE (MAX98357A shutdown/mode). The pin is analogue-level sensitive;
floating it during reset can drift into an active region and pop or hiss before
firmware drives it. I2S_BCLK (IO47) and I2S_LRCK (IO48) already have 100K
pull-downs (R24/R25). Add a matching 100K pull-down on SD_MODE so the amp stays
hard off until enabled.

### D5. Superseded hand-mod — do NOT perform it on this revision

The earlier "remove R21 (0R to 3V3), jumper IO1 -> SD_MODE" workaround is for the
older prototype. This schematic already routes SD_MODE to IO2, and IO1 is
LEDRGB_DIN (R26 100R; `PDL_PIN_WS2812B_DIN` in firmware). Verify against the
physical board before any soldering.

---

## E. Bench-gated verification (cannot be closed without hardware)

1. **SPI clock raise:** set 40 MHz AND add `SPI_DEVICE_HALFDUPLEX` to
   `devcfg.flags` in `st7796s_spi_init()`; `spi_bus_add_device()` rejects an
   impossible combination immediately. Two traps: changing the Kconfig DEFAULT
   does nothing until `sdkconfig.single_mcu` is deleted (the persisted value
   wins); the clock is per-device, so other SPI devices are unaffected. Verify a
   full-screen fill with no speckle and a sane RDDID. Expected boot line:
   `SPI initialized host=1 clk=40000000` — host=1 because `SPI2_HOST == 1`, NOT 2.
2. **core1_task stack:** read the one-shot line
   `core1_task stack high-water mark: <n> B free of 4096 B after 64 frames`.
   Replaces the review's estimate with a measurement.
3. **Panel recovery + unaided repaint:** build `env:single_mcu_debug` (the flag
   lives in the git-ignored `platformio.local.ini`; `bringup.md` documents the
   block). AN ABSENT PANEL PRODUCES NO HAL ERRORS — ST7796S init returns
   `HAL_OK` with nothing connected and polled transmits succeed — so pulling the
   ribbon does NOT trigger recovery. Use the injection flag. Expect:

   ```
   W display_manager: DEBUG: injecting 8 panel failures (bench build)
   W display_manager: panel: 8 consecutive failures (last err -3, 8 total), re-initialising
   I display_manager: panel: re-initialised (320x480), generation 1
   ```

   then the clock repaints within one 250 ms poll, unaided, and no further
   `panel:` line. Do not leave a `single_mcu_debug` image on a device in use.

---

## F. Order when unblocked

A1 (correctness) -> ~~C1 (recovery guard)~~ (done 2026-12-07) ->
~~B1 (kernel error returns)~~ (done 2026-12-07) -> ~~B2 (64-bit uptime)~~ (done
2026-12-07) -> A4 (no-candidate behaviour: halt vs bounded restart vs visible
fault indication; rollback itself is already in place) ->
~~B3 (subscribe failure policy)~~ (done 2026-12-07) -> ~~B4 (kernel hardening:
Task WDT)~~ (done 2026-12-08) -> ~~A2 (Kconfig audit)~~ (done 2026-12-08; one
decision left, `PDL_I2C_FREQ_HZ`) -> B5..B8 -> A7 (audio abort path: give it a
caller or remove it) -> C9 (audio volume guard: SD_MODE pin vs gain strap — a
decision, no code yet) -> E (bench) -> D
(hardware, only if the board is un-ordered). Font pipeline (B10, B11) is its own
effort.
