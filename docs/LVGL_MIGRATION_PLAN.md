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
- Consequence to settle in P1: `POST /debug/panel` executes its fill in the
  HTTP server task, so while LVGL is drawing on the rig test env the probe is
  a second drawer and the assert firing is *correct*. P1 decides how the
  probe and the LVGL task coexist (route the probe through the LVGL task, or
  scope it to the boot-only quiesce path) — deleting the probe is a P1
  decision, not an accident.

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

Current phase: **P0** (`feat/lvgl-phase-0-psram`, 2026-12-17) — PSRAM enabled
in `sdkconfig.defaults` plus the boot log; waits on the human gate (build the
four envs, read `PSRAM: total=~8192 KB` on both boards, record the new
`single_mcu` flash size in [STATUS.md](STATUS.md)).

Phase-by-phase status, the recorded flash numbers and the gate results live in
[STATUS.md](STATUS.md) under "LVGL Migration Program (started 2026-12-17)".
This document owns the plan; that section owns the record.

