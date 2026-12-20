# LVGL Migration Plan

**Status: canonical for the LVGL migration programme (started 2026-12-17).**

This is the **single source of truth** for the LVGL work: the phase list, the
branch of each phase, its bench gate, the rollback, the memory rules and the
abort criteria. If a branch name, a PR description, `STATUS.md` or a prompt
disagrees with this document, this document wins and the other place is fixed
in the same change. Phase status is recorded in
[STATUS.md](STATUS.md) under "LVGL Migration Program".

## 0. Scope and invariants

The programme replaces the **drawing stack only** (font engine, frame queue,
the faces in `ui_producer`). It does not move a layer boundary and does not
renegotiate any rule in `.clinerules`:

- Layers 0-5 (flash, PDL, HAL, HIL, kernel, services) keep their order and
  their one-way dependencies. LVGL is **app band (layer 6)**, in the same
  position `display_manager` occupies today: it draws through the same
  `HAL_Display_*` / `HAL_GFX` surface `display_manager` already executes
  frames on (the documented "app band calls the HAL directly" deviation,
  `Architecture.md` §5 row 2 — this programme neither fixes nor widens it),
  never through a service, and the kernel never calls it.
- `platformio.ini` never carries a `CONFIG_*` macro. PSRAM (Phase 0) is
  enabled **only** through `sdkconfig.defaults` / `sdkconfig.<env>`.
- Nothing touches flash mode/size, `partitions.csv`, any `PDL_PIN_*` value, the
  MADCTL / orientation table, or the filesystem (FATFS on `/storage` only).
- A fixed board fact stays in the board header; a build-time product choice
  stays in Kconfig ([CONFIGURATION_RULES.md](CONFIGURATION_RULES.md)).
- `framework = espidf`, so `board_build.arduino.*` keys are inert and are not
  added for any LVGL build option.
- **Any `pdMS_TO_TICKS(<10)` is a zero-tick trap at `CONFIG_FREERTOS_HZ=100`**
  (one tick = 10 ms; `freertos/projdefs.h:46` rounds down to **0** and
  `vTaskDelay(0)` does not block, so a higher-priority task starves IDLE and the
  task watchdog aborts) — clamp the conversion to >= 1 tick or assert it at
  compile time. Phase 1 boot loop, bench 2026-12-18; record in
  [STATUS.md](STATUS.md) "Phase 1 defect".
- **Gate numbers — clean builds only, and a clean that errors is invalid.** A
  byte gate is recorded from this, and only this:
  `pio run -e single_mcu -t clean`; then
  `if (Test-Path .pio\build\single_mcu) { throw "clean FAILED: dir still present" }`;
  then `pio run -e single_mcu`. A clean that prints
  `[WinError 32] The process cannot access the file ...` and "Please manually
  remove the file" reports SUCCESS while leaving the directory in place, and the
  link that follows carries **stale objects** — it is not a measurement.
  Close VS Code / CMake tools / whatever holds the handle, remove the directory
  by hand, confirm it is gone, then build. **Never record a gate number from a
  run whose clean printed an error**, and never compare an incremental number
  with a gate. (2026-12-18: two earlier `single_mcu` figures were withdrawn this
  way — [STATUS.md](STATUS.md) "V4 byte gate".) A recorded number is a
  measurement, not a pass/fail: the V4 gate reformed 2026-12-19 is a hard `nm`
  invariant plus a byte band — [STATUS.md](STATUS.md) "V4 gate — reformed
  2026-12-19".
- **Compiled is not linked.** The V4 exemption for LVGL is the **empty
  translation unit**, not a build exclusion: `lvgl__lvgl` is compiled and
  archived for `single_mcu` as well, and nothing is extracted from the archive.
  Settle a V4 size question with those checks — `nm firmware.elf | grep
  '\blv_'` empty, no `.text.lv_*` / `.rodata.lv_*` in the map, no
  `liblvgl__lvgl.a(` member, only `LOAD …liblvgl__lvgl.a` /
  `LOAD …libui_lvgl.a` — never with the byte count alone. The `nm` check is the
  V4 gate's hard invariant (zero tolerance); the byte figure is a band of
  +/-2 KB flash / +/-64 B RAM around 1,324,249 / 61,020, every move attributed
  — [STATUS.md](STATUS.md) "V4 gate — reformed 2026-12-19".

What LVGL buys, and why the phases exist: anti-aliased fonts at final sizes
(retiring the 8x8 integer glyphs and the `<=16` commands-per-frame budget of
the current stack), widget-level layouts, and a full-screen solar dashboard
that needs the RAM the fitted 8 MB octal PSRAM provides
([hardware.md](hardware.md) §1.1). The phase gates below exist so a failure
anywhere in that sequence is cheap to undo.

## 1. Phases

Six phases, one branch each, in this order. A phase starts only when the
previous phase's gate has passed on the bench. **Rollback for every phase is
the same: revert that phase's PRs** (and, for a programme-level stop, see §2).

| Phase | Branch | Goal | Bench gate (must pass before the next phase) | Rollback |
|---|---|---|---|---|
| **P0** | `feat/lvgl-phase-0-psram` (this branch) | Enable the fitted 8 MB octal PSRAM **via Kconfig only** (`CONFIG_SPIRAM`, `_MODE_OCT`, `_SPEED_80M`, `_BOOT_INIT`, `_USE_MALLOC`, `_IGNORE_NOTFOUND`) and log the PSRAM heap at boot (`hal_init.c`, `heap_caps_get_total_size/free_size(MALLOC_CAP_SPIRAM)`). No LVGL code, no allocation on the PSRAM heap. | `pio run -e single_mcu -e single_mcu_test -e single_mcu_rig -e single_mcu_rig_test`. Serial: `PSRAM: total=~8192 KB` on the **V4 and** the rig — `total=0` or the `not found` warning on the rig stops the programme before P1. Wi-Fi connect, AP fallback, touch and panel render unchanged on both boards. Record the new `single_mcu` flash size and the delta vs 1,312,265 in `STATUS.md`. | Revert the P0 PR: the six `sdkconfig` lines and the `hal_init.c` log. The image is then the `pre-lvgl-baseline` build again. |
| **P1** | `feat/lvgl-core-integration` | Add the LVGL core (managed component) and its app-band owner. The **LVGL task becomes the one drawing task on the rig**; the old display pump is retired rig-gated (§5). No product UI yet — one bench screen proves the flush path. | Rig on glass: the bench screen renders upright, unmirrored, 480x320 (`PDL_DISPLAY_ORIENTATION_LANDSCAPE`, row `0xE8`) with no tearing; `single_mcu_rig_test` shows **no** scratch-assert fire (§5); V4 (`single_mcu`) still boots and renders through the old path unchanged; host suites pass. | Revert the P1 PRs. |
| **P2** | `feat/lvgl-prayer-ui` | The prayer UI: clock face, next prayer + countdown, jamat, RTC-untrusted state — drawn by LVGL from the same `svc_*` data the current face reads. | On glass: readable from across the room; prayer-time rollover via `EVENT_PRAYER_TIME_REACHED`; midnight / DST rollover (deferral to 00:01) and the untrusted-RTC banner behave as today; `dirty-zone` frame rate above the abort floor (§3). | Revert the P2 PRs. |
| **P3** | `feat/lvgl-solar-dashboard` | The solar dashboard screen(s): sunrise / sunset / solar noon and the day arc, fed from `svc_prayer_engine_service` / the `/storage` timetable. | On glass: values match `/api/prayers` for the same day and location; a 24 h soak with no leak (PSRAM and internal SRAM free-size trend recorded); redraw cost inside the §3 frame-rate floor. | Revert the P3 PRs. |
| **P4** | `feat/lvgl-v4-cutover` | LVGL becomes the drawing path on **V4 too** (portrait 320x480, MADCTL `0x48` — unchanged): the LVGL task replaces the core-1 pump on the V4 board flag as well. | V4 bench: panel render, touch hit-test at the right page, backlight control, OTA update + rollback (PR 4.6) all unchanged; flash size recorded. | Revert the P4 PRs. |
| **P5** | `feat/lvgl-legacy-sunset` | **One PR, deletions only** (§7): the whole legacy stack goes — `font_engine`, the old `ui_producer` faces, the orphaned `hal_gfx` path. | Build clean for all four envs, host suites pass, on-glass confirmation that nothing regressed, flash size recorded. | Revert the P5 PR (the legacy files return from git). |

Ordering is a dependency list, not a calendar: P1 needs P0's PSRAM only for
assets, P2 needs P1's flush path, P3 needs P2's data plumbing, P4 needs P2/P3
to have proved the stack on the rig, and P5 needs P4 on both boards.

## 2. Rollback

There is **one** rollback point, not a chain of waypoints:

- **Tag `pre-lvgl-baseline`** — the commit the programme started from, before
  P0. No per-phase tags, no `lvgl-p1-ok` / `lvgl-p2-ok` bookkeeping: a phase
  that passes lives on `main`, and a phase that fails is reverted by its PR.
  A tag chain would multiply the states nobody tested.
- **Saved binaries at that tag** — the human builds `pre-lvgl-baseline` and
  stores `firmware.bin`, `bootloader.bin` and `partitions.bin` from that build
  in one zip **outside the repo**. A `git checkout` restores source, not a
  known-good flashable image; the zip is the image. Reflashing those three
  binaries returns a board to the pre-LVGL firmware whatever state the tree is
  in.
- **Plan B — Option 1: pre-baked static bitmaps on the existing engine.** If
  the programme is abandoned (§3) the answer is *not* a second attempt at
  LVGL: it is Option 1 — generate the final-size glyphs offline with the
  existing `scripts/generate_font_ui_sans.py` TTF pipeline and ship them as
  static bitmap fonts on the existing `font_engine` / `ui_producer` stack, on
  top of the `pre-lvgl-baseline` tree. (The Phase 0 brief calls these "the
  pre-baked Roboto bitmaps"; the tree's placeholder face and its docs name
  **Inter SemiBold, SIL OFL** as the project TTF — the typeface is a separate
  decision and does not change the plan.) Plan B starts **from that tag**,
  never from a half-migrated branch.

PSRAM (P0) is deliberately separable from the rest: if P0's gate fails, the
programme stops with **no LVGL code in the tree** and the revert is two files.

## 3. Abort criteria

**Any one** of these ends the programme and triggers §2 (revert to the tag,
then Plan B). They are not "investigate first" conditions; a single met
criterion is the stop signal.

| # | Criterion | How it is measured | Consequence |
|---|---|---|---|
| 1 | **PSRAM enablement destabilises Wi-Fi / AP or boot** | Boot loop, `PSRAM not found` on the rig, AP fallback (`ChronoLink-Setup`, 192.168.4.1) failing, or sustained Wi-Fi reconnect storms after P0 | Stop before P1. Revert P0. Both boards must be back on the P0-off image. |
| 2 | **LVGL dirty-zone frame rate below ~20 FPS** | Rig bench: frames per second for a dirty-zone redraw (a ticking second, a countdown update) | Stop. The flush path is too slow for the panel's SPI budget — no amount of UI work fixes that. |
| 3 | **Internal SRAM usage above ~260 KB with LVGL + assets** | `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` and the boot log, with LVGL and the assets loaded | Stop. Internal SRAM is what Wi-Fi, the DMA scratch and the stacks need; PSRAM cannot serve `MALLOC_CAP_DMA`. |
| 4 | **Two consecutive bench failures on one phase with no root cause** | Bench log | Stop. A phase that fails twice without a diagnosis is not a milestone to retry — it is a signal the design assumption is wrong. |

## 4. Memory rules

Non-negotiable for every phase. They follow from what the ST7796S driver and
the Wi-Fi stack actually need, not from LVGL defaults.

- **LVGL draw buffers: internal SRAM, DMA-capable.**
  `heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)`. The flush
  callback feeds the ST7796S over SPI DMA; `MALLOC_CAP_DMA` resolves to
  internal SRAM, so a PSRAM buffer would not be served even if it were asked
  for. Buffers are **strips, not a framebuffer**: a full 480x320 RGB565 frame
  is 307,200 B, which is the S3's whole internal SRAM
  ([hardware.md](hardware.md) §1.1). Strip height and count are P1 decisions;
  the rule here is internal, DMA-capable, and small enough to sit under the
  §3 SRAM ceiling.
- **Assets live in PSRAM or flash** — fonts, images, and anything else too
  large for internal SRAM. Nothing the DMA flush reads directly may live in
  PSRAM: copy a strip into the internal draw buffer first.
- **Core assignment: Core 1 = LVGL task, Core 0 = Wi-Fi / sensors / services.**
  This keeps the existing shape: the display pump is already `core1_task`
  (`components/core_os/src/core_os.c:413`) and `ui_producer_task` already runs
  on core 0 (`components/ui_producer/src/ui_producer.c:2013`). Wi-Fi/LWIP,
  the sensor tasks, `svc_touch`'s 50 Hz poll and `svc_led` stay on core 0.
- **Do not move an existing internal-RAM buffer into PSRAM.** `svc_audio`'s
  buffers and the libhelix decoder state stay internal until a phase owns a
  bench run for that move ([hardware.md](hardware.md) §1.1). Phase 0 allocates
  nothing from the PSRAM heap; it only proves the heap exists.

## 5. Single-drawing-task contract

Today the one drawing task is the display pump: `core1_task`
(`components/core_os/src/core_os.c:413`) dequeues a `dm_frame_t` from
`display_manager` and executes its commands through `HAL_GFX`. The driver's
shared fill DMA scratch (`st7796s_fill_dma_buf`) is single-consumer **by
contract** and that contract is asserted in test-hook builds.

- **In P1 the LVGL task becomes the ONE drawing task on the rig.** The old
  display pump is **retired rig-gated**: on `BOARD_ES3C40P_RIG` the
  `display_manager` pump does not draw (LVGL's flush callback is the only
  caller of the HAL display/GFX draw paths), while V4 keeps today's path
  untouched until the P4 cutover. Rig-gated means keyed off the existing board
  flag — never a Kconfig entry, never a new `PDL_HAS_*` flag
  ([boards.md](boards.md), [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md)).
- **The enforcement is the driver's scratch-ownership assert**, and nothing
  else. `s_scratch_owner` (`hal_display_st7796s.c:292`) is recorded on the
  first claim and every later claim compares against it
  (`st7796s_scratch_claim()`, `:296-303`, `assert(s_scratch_owner == current)`);
  `st7796s_scratch_release()` (`:306-309`) hands it back at `Init()` and
  `Deinit()`. The block is compiled under `CHRONOLINK_TEST_HOOKS`
  (`:270-291`), so the gate is `single_mcu_rig_test` / `single_mcu_test` and
  the host suites — the production image carries no owner store.
- **Two drawers = assert fire.** That is the whole point: if LVGL and the old
  pump (or a service, or a debug endpoint) both draw, the assert panics the
  test-hook image with the line number instead of tearing the face and
  costing a bench session. Do **not** weaken, blanket-disable or delete the
  assert to get a bench pass — a fire means a second drawer was added, and the
  second drawer is the bug.
- **P1 decision: the rig-gating is a start-site switch, and the probe's quiesce
  is deferred.** `display_manager` and `core_os` are not edited at all.
  `app_main()` (`main/main.c`) calls `lvgl_port_start()` instead of
  `ui_producer_start()` when the board header sets `PDL_UI_BACKEND_LVGL`, so on
  the rig `ui_producer` -- the only caller of `display_manager_submit_frame()`
  -- never runs: the frame queue stays empty, `core1_task` blocks on it, and
  `lvgl_task` is the single drawer. V4 keeps calling `ui_producer_start()`,
  untouched. The invariant this rests on is the one the assert checks: if a
  second producer is ever added on the rig it submits a frame, the pump claims
  the scratch, and `single_mcu_rig_test` panics with the line number.
- **Known second drawer on the rig test env: `POST /debug/panel`.** The probe
  fills from the HTTP server task, and its existing quiesce
  (`HAL_Display_TestHookPause()` + `dm_pump()`'s ack) parks the *pump*, which
  no longer draws anything while LVGL holds the scratch -- so the probe would
  race the LVGL flush and the assert would fire. P1 leaves the probe and its
  handshake untouched and records the work instead of solving it:
  [DEFERRED_WORK.md](DEFERRED_WORK.md) C4 (route the probe through the LVGL
  task, or scope it to a boot-only quiesce window). Deleting the probe is still
  a decision, not an accident, and production images carry neither the probe
  nor the owner store.

## 6. Constraints retired and kept

| Constraint today | Where | After LVGL |
|---|---|---|
| **8x8 integer glyphs** as the only unsized face | `font_engine` / the builtin 8x8 font | **Retired.** LVGL renders anti-aliased glyphs at any pixel size from a font asset. |
| **At most 16 commands per frame** (`DM_MAX_CMDS_PER_FRAME 16`) | `display_manager.h:48`, checked by the frame builders | **Retired.** The flat `dm_frame_t` command list (and its cap) goes away on the LVGL path. |
| **Render-on-change** (250 ms poll + draw key; nothing drawn when the key is unchanged) | `ui_producer` | **Kept**, re-expressed as LVGL invalidation: the widgets are only invalidated when their value changes, so LVGL's dirty zones redraw the same "only what changed" set. A clock face that does not change must not repaint. |
| **Single producer** (one `ui_producer` task; `display_manager` has no submit lock) | `ui_producer`, `display_manager.h:27-33` | **Kept**: one LVGL task is the single producer and the single drawer. No other task mutates LVGL objects, and the one drawing task (§5) stays the only flush caller. |
| **Single drawing task** (§5) | asserted in the driver | **Kept**: the LVGL task. |
| **`DM_MAX_TEXT_LEN` 32 truncation guard** | `display_manager.h:315` (`dm_copy_text`) | Retired with the frame queue on the LVGL path; it stays until P5 deletes the file it guards. |

## 7. Deletion rule

- **NO PR mixes feature work with deletion.** A phase PR adds or changes
  behaviour; it does not also remove the code it replaces. Every phase stays
  independently revertable — a mixed PR makes a revert restore a half-deleted
  stack.
- **The entire legacy sunset is ONE PR, in P5**: `font_engine`, the old
  `ui_producer` faces, and the orphaned `hal_gfx` path — one PR, deletions
  only, after P4 has been running on both boards. The exact file list is fixed
  at the P4 review; nothing is deleted "as we go" in P1-P4.
- Two deletions are explicitly **not** part of the programme: the test-hook
  build options (`CHRONOLINK_TEST_HOOKS` and its `/debug/*` endpoints) and the
  ST7796S scratch-ownership assert. Both are bench tools, not legacy UI.

## 8. Phase status

Current phase: **P1** (`feat/lvgl-core-integration`, the branch named in the §1
phase table) — `components/ui_lvgl` owns the rig's single drawing task
(`lvgl_port_start()` replaces `ui_producer_start()` at the `main/main.c`
producer slot), LVGL is configured from Kconfig only, and the whole port is
`PDL_UI_BACKEND_LVGL`-guarded (empty translation unit on V4: LVGL is **compiled**
for V4 and **not linked** — see §0 "Compiled is not linked"). Bench label only
-- no product face yet.

**P1 rig gate: PASSED 2026-12-18** (`single_mcu_rig`, hooks off, 5-minute watch,
no reset): `draw strips` with both 38,400 B buffers internal+DMA, `lvgl_task` on
core 1 at prio 2 with a 10 ms period (1 tick of 10 ms), `LVGL 8.3.11 started:
480x320, colour 16-bit, swap=0, full_refresh=0, strip 40 lines, tick 1 ms`,
stack high-water **5528 B free of 8192** (~2.6 KB used) with the `no timer
ready` wording, Wi-Fi / NTP / touch / audio / scheduler healthy on core 0, label
on glass. Rig clean image: **1,467,489 B flash / 94,572 B RAM**. The first
attempt the same day reset every ~7.4 s — the §0 zero-tick trap
(`pdMS_TO_TICKS(5) == 0`), fixed on the branch before the passing run
([STATUS.md](STATUS.md) "Phase 1 defect").

**Still to check before the P1 PR merges** — the rest of the §1 P1 row, none of it
covered by that bench run: `single_mcu_rig_test` shows no scratch-assert fire
(§5); V4 (`single_mcu`) boots and renders through the old path unchanged, which
rides on the same V4 bench run as the open P0 V4-unit PSRAM line; host suites
pass. The rig gate above is the rig bench evidence and the V4 gate (reformed
2026-12-19: `nm` invariant + byte band) is the size evidence; neither is a V4
boot.

**V4 byte gate re-baselined for Phase 2a: 1,324,249 B flash / 61,004 B RAM**
(`single_mcu`, clean build) — a historical measurement; under the 2026-12-19
reform this pair sits inside the band (centre 1,324,249 / 61,020).
**Size-identical to the P0 measurement** — V4 is back to its pre-LVGL footprint
— and it is +1,824 B flash / −16 B RAM against
the 2026-12-18 figure of 1,322,425 / 61,020, which is **superseded, not
withdrawn**: the only V4-reachable structural change in Phase 2a is `ui_lvgl`'s
`REQUIRES` gaining `svc_config`, `svc_prayer_engine_service`, `svc_time` and
`hil`, which reorders archives in the link line (the elimination is recorded in
[STATUS.md](STATUS.md) "Phase 2a change"). **Fonts are not why the image holds
still:** the font lines (`CONFIG_LV_FONT_MONTSERRAT_16/20/40=y` in
`sdkconfig.defaults`; 16 added 2026-12-19 for the 12-hour jamat row) are on in
the configuration and the image carries no LVGL — nothing references the
archive. Do not diverge V4's
config from `sdkconfig.defaults` to "protect" the gate. Zero-LVGL evidence, all
re-runnable: `nm firmware.elf | grep '\blv_'` empty; no `.text.lv_*` /
`.rodata.lv_*` in `chronolink_v4_os.map`; no `liblvgl__lvgl.a(` member
extraction; only `LOAD …liblvgl__lvgl.a` / `LOAD …libui_lvgl.a` present; and
`nm firmware.elf | grep 'dm_refuse'` empty (Phase 2a's display-manager guard
compiles out on V4).

**V4 gate reformed 2026-12-19 (Phase 2c-1)** — replaces the exact-byte rule
(and the "any later move is a defect" wording). a. HARD INVARIANT (zero
tolerance): `nm` on the `single_mcu` `firmware.elf` must be EMPTY for
`\blv_|dm_refuse|ui_prayer_face|ui_face_`; any hit = STOP. b. BYTE BAND (smoke
alarm, not a fail): centre 1,324,249 B flash / 61,020 B RAM, +/-2 KB flash /
+/-64 B RAM; outside -> investigate with a map diff, not an automatic
rejection. c. ATTRIBUTION: every move is explained (link order / config / new
code) and recorded; RAM moving is the stronger signal (new V4 statics). Five
clean measurements (1,324,249/61,004 P0 + 2a; 1,322,425/61,020 P1 clean;
1,322,593/61,036 2b; 1,323,153/61,020 2c-1 initial; 1,324,249/61,020 2c-1 fix
round) — spread 1,824 B flash / 32 B RAM — [STATUS.md](STATUS.md) "V4 gate —
reformed 2026-12-19". Rig band re-centred 2026-12-19 (Phase 2c-1 fit
addendum): 1,585,641 B flash / 95,260 B RAM (+/-8 KB flash / +/-64 B RAM; +408
B flash / +16 B RAM over the font-16 build 1,585,233 / 95,244 — superseded,
number kept: fit/heap log helpers, format strings, log-once flags; before that
1,570,361 / 95,228, +14,872 B flash / +16 B RAM). **Phase 2c-2 measurements
(2026-12-19/20):** rig clean `single_mcu_rig` **1,589,725 B flash / 95,644 B
RAM** is the rig centre of record (de-dup build): -272 B flash / 0 B RAM vs
**1,589,997 / 95,644 (superseded, number kept** — the pre-de-dup 2c-2 build:
`face_countdown_text()`, the last-30-min branch and its format string removed;
1,589,997 was itself +4,356 B flash / +384 B RAM over 1,585,641 / 95,260).
V4 clean `single_mcu` **1,322,473 B flash / 61,020 B RAM**: `nm` EMPTY for
`\blv_|dm_refuse|ui_prayer_face|ui_face_`, -1,776 B flash / 0 B RAM against the
1,324,249 centre — inside the +/-2 KB band, attributed to `svc_led` added to
`ui_lvgl` `REQUIRES` (link-order shift). Record in [STATUS.md](STATUS.md)
"Phase 2c-2 change".
**Measure clean builds only, and a clean that errors is invalid** (§0 "Gate
numbers").

**P0: merged, bench gate PASSED on the rig 2026-12-17**
(`serial-logs/boot-COM11-20261217-171009.log`: `esp_psram: Found 8MB PSRAM
device`, `Speed: 80MHz`, `SPI SRAM memory test OK`, `HAL_INIT: PSRAM: total=8192
KB free=8180 KB`, Wi-Fi associated, NTP synced, display 480x320 and touch probe
up, no panic). One P0 sub-item is still open **as its own item**: the same PSRAM
line on the **V4 unit's** own serial
([STATUS.md](STATUS.md) "Open item — V4-unit PSRAM confirmation"). It is not a
P1 blocker (the rig is P1's bench) and it does not make the P0 gate "pending".

Phase-by-phase status, the recorded flash numbers and the gate results live in
[STATUS.md](STATUS.md) under "LVGL Migration Program (started 2026-12-17)".
This document owns the plan; that section owns the record.

