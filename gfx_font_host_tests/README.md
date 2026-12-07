# `gfx_font_host_tests`

Host-side checks for the display hot paths fixed on `feat/gfx-hotpath-fixes`
and its follow-ups: the ST7796S fill scratch and its colour cache (including the
Deinit + Init invalidation pair), the rect blit and its one-address-window
contract, mono glyph geometry, the tint table, the hoisted column map, and the
live Kconfig route into the driver's DMA chunk. No ESP-IDF, no hardware, no
panel — `gcc` and `g++` are the only requirements.

```
make test     # build and run (CI job: gfx-font-host-tests)
make clean
```

## What is under test

The Makefile compiles the **real** sources, as C, and links them against the
doubles in `test_gfx.cpp`:

| Source | Why it is compiled here |
|---|---|
| `components/chronolink_hal/src/hal_display_st7796s.c` | the fill scratch, the fill cache, the rect blit (one window, native RGB565), and the driver's own init sequence |
| `components/chronolink_hal/src/hal_gfx.c` | clip-rect arithmetic, the draw primitives, and the blit routing (rect op vs per-row fallback) |
| `components/font_engine/src/font_engine.c` | registration rules, mono glyph indexing, the tint LUT |

Nothing in this directory re-implements the code under test. The one exception
is deliberate: `ref_tint_pixel()` is the per-pixel blend that Fix 3 replaced, and
it exists solely so the table can be proved equivalent to it.

## The fixes

1. **ST7796S fill scratch.** A fill used to repaint all 4096 words of the shared
   DMA scratch every time, so a 3-pixel `FillRect` (6 bytes on the wire) cost
   the same 8 KB of stores as a full-screen clear, and `BlitRow` left per-pixel
   data in the same buffer with nobody the wiser. Now the buffer is written only
   up to the count actually transmitted, a colour cache skips or *extends* a
   repeat (`filled` is a count, not a flag), and `BlitRow` plus any realloc
   invalidate it. The two remaining invalidation sites — `ensure_fill_dma_buf()`
   and `Deinit()` — are **individually redundant and jointly load-bearing**:
   delete either one and the suite stays green, delete both and
   `test_fill_cache_after_deinit()` turns red (see the controls below).
2. **Mono glyph geometry.** `font_engine_register()` refuses a `MONO_1BPP` font
   whose `glyph_w` is not a multiple of 8 (`draw_text` walks whole bytes per
   row, so rows would come back misaligned and the last row would read into the
   next glyph), and `bytes_per_glyph` is 32-bit — a 32x64 glyph is 256 bytes,
   which wraps to 0 in a `uint8_t` and makes every glyph read from offset 0.
3. **Tinted text.** The per-pixel fg/bg blend became one 256-entry table per
   draw call. The old expression did an unpack plus three `int32` divides per
   destination pixel; an 80x80 glyph is 6400 of them, per glyph, per frame. Two
   follow-ups sit on top of that fix: the source column `sx = (dx * g->w) /
   dst_w` depends only on `dx`, so it is hoisted into a per-glyph column map
   instead of being recomputed for every row, and the table itself is now static
   (512 B) instead of 512 B of `core1_task`'s stack — safe only because it is
   rebuilt at the top of every call, which the sequential-pair check pins.
4. **Dropped router status codes** (2026-12-06). `hal_gfx` discarded every
   `hal_status_t` the display router returned, so a wedged panel looked like a
   working one. It now keeps a consecutive-failure run, a lifetime count and the
   last error, and `display_manager` re-initialises the panel at
   `DM_RECOVERY_FAIL_THRESHOLD`. This suite checks the counters — the evidence
   the policy reads — against a router double that can be told to fail. The
   recovery policy itself needs FreeRTOS and is not covered here (see Limits),
   and an absent panel cannot drive it either: it produces no router errors at
   all. A build-only injector (`CHRONOLINK_DEBUG_FORCE_PANEL_FAULT`) is what makes
   the path reachable, on a bench and in the second build below.
5. **Rect blit** (2026-12-07). `HAL_GFX_Blit()` sent a whole bitmap as one
   `HAL_Display_BlitRow()` per row: `h` address windows (`CASET` + `RASET` each,
   twice the bus traffic for the instructions alone) and, per pixel, RGB565 ->
   RGB888 -> RGB565 followed by the byte split. The new, appended
   `display_backend_ops_t.blit_rect` takes **native RGB565** and sets **one**
   address window for the whole rectangle, so the cost is one shift and one mask
   per pixel and no second conversion. Behaviour (`HAL_GFX_BlitRect()`,
   `HAL_GFX_Blit()`, the tint path in `font_engine`, `DM_CMD_BLIT_ICON`) is
   unchanged. A backend answers the op in one of three ways: implement it
   (`st7796s`), export a stub that returns `HAL_ERR_DEV` without drawing
   (`max7219`, `remote`), or leave the member `NULL` (the frozen third-party
   driver table, which has no rect member). The last two are capability
   answers, not faults, and `hal_gfx` must not learn about them by calling:
   it resolves `HAL_Display_HasBlitRect()` **once** in `HAL_GFX_Init()` and,
   when the answer is false, draws the bitmap on its row path — identical
   pixels, one address window per row, and **zero** failure ticks, so a backend
   that merely lacks the op never marches the recovery run towards
   `DM_RECOVERY_FAIL_THRESHOLD` and re-initialises a healthy panel. A genuine
   `HAL_ERR_DEV` from an implemented op is still counted, once per bitmap.
   That distinction is what `test_gfx_blit_rect_absent` pins.

## How the doubles are split

Three seams, so both halves of the pipeline run for real:

- **`HAL_Display_*` → a RAM framebuffer** (`FB_W` x `FB_H`, RGB565). The router
  is exercised for its geometry and its clamp, and `hal_gfx`'s clipping can be
  compared *pixel by pixel* against the same scene drawn unclipped. Linking the
  real router would need a backend plus a mutex to say the same thing. The double
  can also be armed to fail every drawing call (`g_router_fail`,
  `g_router_fail_st`) — that is the only way to make the router report an error,
  and therefore the only way to drive `hal_gfx`'s failure counters.
- **SPI / GPIO → a capture.** The ST7796S driver runs its real init sequence
  and its real fill loop; this file only counts what crossed the
  "bus". `pixel_bytes` counts a transfer only while DC is high **and** the last
  command was `RAMWR` (0x2C), so CASET/RASET/RDDID traffic cannot inflate a
  "3 pixels = 6 bytes" assertion. `spi_bus_initialize()` returns `ESP_OK`
  (bus-already-up), which is the branch the firmware boots into.
- **heap → a registry, poisoned on allocation, with a one-shot failure.** The
  byte capture cannot see the defect Fix 1 removed: a 3-pixel fill transmits
  6 bytes whether the store loop wrote 3 scratch words or all 4096. So the
  driver's scratch is a block this file knows about — every allocation is
  recorded, every block is filled with `0xA5` first, and a fill that skips an
  entry therefore reads back `0xA5A5` instead of whatever `free()` left. That
  turns "how many stores did the loop do" into a number
  (`scratch_word_run()`), and `heap_fail_next_allocation()` reaches
  `ensure_fill_dma_buf()`'s free-and-replace branch, which is otherwise
  unreachable through the public API (a fill always asks for the whole chunk).

`chunk4k_driver.c` is not a fourth seam: it is the *same* driver source compiled
a second time with `CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB=4` and linked into
the same binary (its public symbols are renamed, everything else is `static`, so
each copy has its own scratch, cache and SPI handle). It exists so
`test_chunk_config_wiring()` can measure the Kconfig route through
`hal_display_st7796s.c` instead of trusting it — at the Kconfig defaults a driver
that ignored `CONFIG_*` would behave identically, so only a disagreeing pair of
builds can tell the two apart.

`stubs/` holds only what ESP-IDF would supply: `esp_err.h`, `esp_log.h`,
`esp_heap_caps.h`, `driver/gpio.h`, `driver/spi_master.h`,
`freertos/{FreeRTOS,task}.h`, and a `sdkconfig.h` that mirrors
`components/chronolink_hal/Kconfig` for the five `CHRONOLINK_HAL_ST7796S_*`
symbols the driver reads (so the host build takes the same path as the firmware)
and defines nothing else — which keeps `pdl_pins.h` resolving the real pin map
instead of this machine's ESP-IDF configuration, so no other `CONFIG_*` value can
be faked to make a test pass. Every one of the five is behind `#ifndef` so
`chunk4k_driver.c` can deliberately disagree with it.

## Coverage

- **97 checks** in the default build, **101** in the second build described below
  (`-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT`), `gcc`/`g++` `-Wall -Wextra` clean,
  well under a second. `make test` runs both and then checks both binaries with
  `nm`.
- Fill, bytes on the wire: payload bytes for 3 / 100 / full-panel fills, the
  cache hit, the count-extending prefix, big-endian byte order, `BlitRow`
  invalidation, the 8 KB chunking, the panel clamp, and deinit/re-init.
- Fill, stores into the scratch: the scratch is poisoned, a fill runs, and the
  entries that came back holding its colour *are* the store count — 3 for a
  3-pixel `FillRect` (not 4096), 4096 for a full panel (each word once, not once
  per chunk), and 4096 for a 9600-pixel rect whose last chunk is partial. Each
  of those also asserts the byte count, so "fewer stores" cannot be bought with
  "fewer pixels".
- Fill, the invalidation pair: fill the whole scratch black (so the cache
  describes all 4096 words), `Deinit()` (frees it), `Init()` (allocates a fresh
  block and clears it) and the clear must store all 4096 words of that fresh
  block and put black on the bus. This is the one sequence where the two
  invalidation sites are load-bearing together rather than individually
  redundant; see the controls table.
- Fill, scratch replacement: an allocation refused during `Init()` skips the
  clear instead of failing the init; a wide `BlitRow` with no scratch allocates
  a row (640 B), not a chunk; and the fill that follows reallocates 8 KB and
  paints every word of the fresh block, so neither poison nor the freed
  buffer's contents can reach the panel.
- Rect blit, the op's three claims (`test_st7796s_blit_rect`). `CASET`, `RASET`
  and `RAMWR` are counted on their own, so **one address window per rectangle**
  is a number and not a promise: 1 / 1 / 1 for a 4x3 rect, and 1 / 1 / 1 again
  for a 320x20 rect whose 6400 pixels need two 8 KB chunks (chunking continues
  the open `RAMWR`, it does not restart it), with the largest transfer still
  8 KB. The payload is compared byte for byte against `src[i] >> 8` then
  `src[i] & 0xFF`, in row-major order — a byte swap, a lost row stride or an
  RGB565 -> RGB888 -> RGB565 round trip all change it. And a rect clamped by the
  panel edge must drop **columns** without shearing: the source is still read
  with `w` as its stride, so row 1 starts at its own column 0 (the check
  asserts the second row's bytes are `0F 1E 2D 3C`, not `4B 5A`). Guards too: a
  zero-width rect is a successful no-op with nothing on the bus, a NULL source
  and a rect starting off-panel are refused. Finally the scratch invalidation:
  a fill after a blit transmits its own colour, not the rect's words.
- Rect blit, the routing (`test_gfx_blit_rect`), against a framebuffer double
  whose every neighbour differs, so a lost row offset, a kept stride across a
  horizontal clamp or a one-column shift cannot hide. An unclipped bitmap is
  **one** rect call and **zero** `BlitRow` calls; `HAL_GFX_Blit()` behaves
  identically (it *is* `HAL_GFX_BlitRect()` now, so existing callers were not
  touched); a vertically clipped blit stays on the fast path (one call, top
  rows dropped, the rest still aligned); a horizontally clipped blit and a
  `src_x != 0` sub-rectangle fall back to one `BlitRow` per row and neither
  shears; the clip rect is honoured in both axes, not only the panel edge; and
  one failed blit is **one** failure in the recovery counters, not one per row.
- Rect blit, the capability gate (`test_gfx_blit_rect_absent`), against the same
  double told to answer "no rect op" the way the reference router does for a
  NULL `blit_rect` (the capability query says false, the call itself refuses).
  `HAL_GFX_Init()` is re-run, because that is the one place `hal_gfx` asks: the
  same dense bitmap then produces `BLK_H` `BlitRow` calls, **zero** rect calls
  and the same pixels the fast path paints, byte for byte. The counters are the
  point — run, lifetime count and last error all stay **0**, so a backend
  without the op cannot approach `DM_RECOVERY_FAIL_THRESHOLD`. And the gate
  suppresses only absence: with the op restored, one failing dense blit counts
  exactly one again.
- Kconfig, chunk size: the whole suite runs at the Kconfig defaults, where a
  driver that ignored `CONFIG_*` would look identical — so a second copy of the
  driver is built with `CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB=4` and one
  check requires three things to move with it: the scratch it allocates is 4096
  B (not the 8 KB literal), a full-panel `Fill` stores 2048 words (not 4096),
  and a 9600-pixel `FillRect` stores the same 2048 — `FILL_CHUNK_PIXELS` and the
  `st7796s_fill_scratch()` clamp follow the symbol, and the byte counts stay
  `W*H*2` and 19200 respectively.
- Clip: a multi-primitive scene hashed against the same scene unclipped, 1x1
  clips, zero-size and off-screen clips, a negative-origin `FillRect`, and a
  guard that the router is never handed an out-of-range coordinate.
- Fonts: the `glyph_w % 8` refusal *and* the 8-wide control (the rule is not a
  blanket refusal), 8x8 per-glyph offset plus cursor advance, an unprintable
  character advancing without drawing, and a solid 32x64 glyph painting exactly
  2048 pixels in its own cell.
- Tint: **1 126 400 pixels** compared against the deleted per-pixel blend, over
  16 `(fg, bg)` pairs (10 hand-picked, 6 pseudo-random from a fixed seed) and
  all 65 536 RGB565 source values — bit-identical, zero mismatches. 255 of the
  256 coverage values are reachable by the Rec.601 luma formula (254 is not);
  all 255 reachable ones are exercised, endpoints 0 and 255 included.
- Tint, scaled size: **262 400 more pixels** at 40x40, where `dst_w` is 40 and
  the glyph's `g->w` is 80 — so the identity map is not the answer and the
  hoisted column map is the only thing choosing a source column. The expected
  pixel is what the *non-tinted* scaled path samples at the same size (its
  geometry is pinned separately, and it is what
  `DM_CMD_DRAW_TEXT_SCALED` ships) passed through the deleted per-pixel blend;
  no formula is re-derived here. 4 `(fg, bg)` pairs, a full 65 536-value cycle
  each, zero mismatches.
- Tint, storage: two calls with different `(fg, bg)` pairs back to back, then a
  repeat of the first — every pixel of every call matches its own pair, so the
  static 512 B table carries no state from one call to the next.
- The non-tinted scaled path is pinned too, since `DM_CMD_DRAW_TEXT_SCALED`
  still uses it.
- **Bench fault injection (6 checks, second build only).** An absent panel produces
  no router errors at all — the ST7796S init returns `HAL_OK` with nothing
  connected and polled SPI transmits "succeed" — so `display_manager`'s recovery
  path cannot be reached by unplugging anything, on a bench or here. Hence the
  opt-in `CHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build: `HAL_GFX_InjectFailures(n)`
  sets the counters as if the last n router calls had failed, and
  `display_manager` calls it once after the first command-carrying frame. This
  suite is built twice, and the second build (101 checks) proves the injected state
  is the state real failures leave: an injected run of N matches N real failures
  on run, lifetime count **and** last error; it crosses the same
  `DM_RECOVERY_FAIL_THRESHOLD`; a success resets it the same way; `n` **sets** the
  run instead of appending (3 over a run of 6 reads 3); and `n == 0` clears the
  run while keeping the lifetime count and the last error. The default build (97
  checks) checks the corollary — no failure state without a router call — and
  `make test` then runs `nm` on both binaries: `HAL_GFX_InjectFailures` must be
  **absent** from the default one and **present** in the injection one. That pair
  is the only proof the hook is compiled out of a shipped image: it is a
  link-time property, so no check inside the program can state it.
- **Failure counters (9 checks).** `hal_gfx` now captures every `hal_status_t`
  the router returns. Against the doubling router armed to fail: a cleared state
  reads 0 / 0 / 0; one failed call moves the run, the lifetime count and the last
  error together and keeps the status as a negative int (`HAL_ERR_BUS` -> -2, so
  the `int` return the header documents is really carrying the code); a success
  resets the run to 0 and leaves the lifetime count alone; **7** consecutive
  failures stop one short of `DM_RECOVERY_FAIL_THRESHOLD` and the **8th** reaches
  it; the last error tracks the most recent status (`-2`, `-3`, `-1` all
  observed) while the run keeps counting; `FillRect` and a 2x2 blit are captured
  too (the blit is **one** rect call now, so the run grows by one rather than one
  per row), so the counters are not a `DrawPixel`-only side-channel; and
  `ClearFailureState()` zeroes all three. The threshold comes
  from `display_manager.h` (`DM_RECOVERY_FAIL_THRESHOLD`), not from a literal
  here — so the test cannot drift from the policy — and including that header in
  a pure host translation unit is itself a check that it needs no ESP-IDF or
  FreeRTOS header, which is the property its `uint32_t` tick-count parameter
  exists to preserve.
- **`HAL_GFX_EverDrawn()` — the recovery precondition (6 checks).** The same
  capture point that feeds the counters also records whether this incarnation of
  the panel has ever answered: `s_ever_ok` sets on `HAL_OK`, and only
  `HAL_GFX_ClearFailureState()` clears it. Nothing else sets it — in particular a
  display init does **not**: the ST7796S init sequence clears the panel with its
  own RAMWR writes, below this layer, so the bit is re-armed by the repaint that
  follows a recovery, not by the recovery itself. `display_manager` reads it
  before it will re-initialise anything, because a backend that has never drawn is
  a capability/build problem (a refusing stub, no backend, a dead bus) that a
  re-init cannot fix — recovering it would loop for ever instead. Checked here: a
  cleared state reads false; one successful `DrawPixel` sets it; a **following
  failure leaves it set** (a run of failures is not evidence the panel never
  worked, and a wedged panel must keep its recovery); a successful `FillRect`
  sets it too, so the bit belongs to routed success and not to one drawing call;
  `ClearFailureState()` clears it again, which is exactly the state
  `display_manager` leaves behind after a re-init; and **N consecutive failures
  with no prior success leave it false** while the run crosses
  `DM_RECOVERY_FAIL_THRESHOLD` — the policy input says "do not recover". The
  guard that consumes it is in `display_manager.c` and is **not** covered here;
  see Limits.

## Negative controls (each was run)

Each fault was injected into a **scratch copy** of the source (`HAL=<dir>` /
`FE=<dir>` on the make line), compiled and linked in place of the real object,
and the suite re-run. No repository file was modified for these. The menuconfig
row is the one exception: it is a `-D` on the build command, which is exactly
what Kconfig turns into.

Counts are the suite size on the day the control was run: the rows recorded
before 2026-12-06 say **61 checks**, the failure-counter rows say **70**, and the
three injection rows after them say **72** (default build) and **76** (the
`-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build). Each run starts from an unmodified
scratch copy that passed 72 / 0 and 76 / 0 on those days — so every red below is
the injected edit and not the copy. The suite has since grown (the rect blit
delta added sixteen checks, the presence gate three more and `EverDrawn` six:
**97 / 0**
and **101 / 0** today), so an unmodified scratch copy now passes 97 / 0 and
101 / 0; the quoted reds are unchanged, only the green total around them is
larger. The rect delta's own controls are listed in the section after this one,
which is explicitly **not** a record of runs.

| Injected fault | Result |
|---|---|
| `st7796s_fill_scratch()` stores all `FILL_CHUNK_PIXELS` again (the pre-Fix-1 loop bound) | `FAIL a 3-pixel FillRect touches 3 scratch words (min(3, 4096)), not all 4096: 6 bytes on the wire cost 6 stores, not 8 KB of them` — 61 checks, 1 failed, exit 1. The byte counts in the same section stay green, which is why they could not catch this |
| `st7796s_fill_scratch()` writes every other entry (`i += 2`) | `FAIL a 3-pixel FillRect touches 3 scratch words …`, `FAIL a full-panel Fill touches each scratch word exactly once …`, `FAIL a 9600-pixel FillRect (two full chunks + a 1408-pixel last chunk) touches 4096 scratch words, not 4096 + 1408`, plus the colour checks, the scratch-replacement check and the new chunk check (a half-written scratch never holds a run of one colour) — 61 checks, 12 failed, exit 1 |
| `CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB` = 4 (a menuconfig change) | `FAIL init clear is chunked to 8 KB, not handed over as one buffer`, `FAIL full-panel Fill still hands the bus 8 KB chunks`, `FAIL the driver owns exactly one DMA block and it is one fill chunk (8 KB = 4096 words) …`, the two 4096-store checks and the scratch-replacement check — 61 checks, 8 failed, exit 1. The new chunk check *passes*: the 4 KB copy is 4 KB whichever route supplies the value |
| The chunk symbol unwired from the driver, so the macro falls back to the 8 KB literal | `FAIL CONFIG_..._DMA_CHUNK_KB=4 reaches the driver: the scratch is 4096 bytes (not the 8 KB fallback), a full-panel Fill stores 2048 words and a 9600-pixel FillRect stores the same 2048 -- FILL_CHUNK_PIXELS and the fill_scratch clamp follow Kconfig, they are not literals` — 61 checks, 1 failed, exit 1. The same run prints `4 KB copy: chunk 8192 B, Fill stored 4096 words (307200 bytes), 9600-px FillRect stored 4096 words (19200 bytes)`: every byte count is still correct, which is exactly why the chunk and the store count are the things asserted |
| `BlitRow()` allocates a whole chunk instead of its row | `FAIL a wide BlitRow allocates the missing scratch at row size (640 bytes), not a full chunk` — 61 checks, 1 failed, exit 1 |
| `st7796s_fill_cache_invalidate()` emptied (no invalidation anywhere) | `FAIL a fill after BlitRow transmits its own colour, not the blit's (BlitRow invalidates the fill cache)` and `FAIL the init clear after Deinit stores all 4096 words of the fresh block …` — 61 checks, 2 failed, exit 1 |
| `glyph_w % 8` check replaced by `if (0u)` | `FAIL a MONO_1BPP font with glyph_w=12 is refused at registration` — 61 checks, 1 failed, exit 1 |
| `bytes_per_glyph` reverted to `uint8_t` | `FAIL the solid 32x64 glyph 'B' paints exactly 2048 pixels inside its own 32x64 cell (a uint8_t bytes_per_glyph made this 0-byte stride)` — 61 checks, 1 failed, exit 1 |
| LUT blend divisor 255 -> 256 (two of the three channels) | `FAIL every pixel of a tinted draw is bit-identical to the deleted per-pixel blend, for all 65536 source values`, plus the two new tint checks (the half-height sweep and both sequential-pair checks) — 61 checks, 4 failed, exit 1 |
| **Both** cache invalidations removed (`ensure_fill_dma_buf()` and `Deinit()`) | `FAIL the init clear after Deinit stores all 4096 words of the fresh block and the panel reads black, not the 0xA5 poison of a cache that survived the free: ensure_fill_dma_buf()'s invalidation and Deinit()'s are jointly load-bearing` — 61 checks, 1 failed, exit 1. Nothing else moves: this is the only check that can see the pair |
| Only `ensure_fill_dma_buf()`'s invalidation removed | 61 checks, 0 failed. Individually redundant: `Deinit()`'s line still runs |
| Only `Deinit()`'s invalidation removed | 61 checks, 0 failed. The same the other way round |
| The column map samples `(dx * dst_w) / g->w` instead of `(dx * g->w) / dst_w` | `FAIL a tinted draw at half height (dst_w 40, g->w 80) is bit-identical to the non-tinted sampling passed through the deleted per-pixel blend: hoisting sx into a column map changes no pixel` — 61 checks, 1 failed, exit 1, and the run prints `262400 pixels compared at 40x40 …, 201382 mismatches`. The 1 126 400-pixel sweep at `dst_w == g->w` stays green, which is exactly why the scaled sweep had to be added |
| The static LUT built once and never rebuilt | `FAIL repeating the first pair after a different one reproduces it pixel for pixel`, with the unscaled and scaled blend sweeps — 61 checks, 3 failed, exit 1 |
| `gfx_note_status()` no longer resets the run on `HAL_OK` | `FAIL a successful router call resets the run to 0 and leaves the lifetime count at 1` — 70 checks, 1 failed, non-zero exit. Nothing else moves: the failures-only checks never relied on the reset |
| The run saturates at 7 instead of `UINT32_MAX` | `FAIL the Nth consecutive failure reaches it`, `FAIL FillRect and both BlitRow chunks are captured too` (the check's wording since the rect op: `FAIL FillRect and the blit are captured too: the 2x2 blit is one router call, so the run grows by one, not by one per row`), `FAIL a new status replaces the last error and the run keeps counting` — 70 checks, 3 failed. The N-1 check still passes, which is exactly why the pair is needed: a counter that never crosses the threshold would look correct one short of it |
| `s_last_err = (int)st;` removed (the status is dropped again) | `FAIL one failed router call moves the run, the lifetime count and the last error together (status kept as -2, not swallowed)`, `FAIL after the run the last error is the most recent status and the lifetime count is N`, `FAIL a new status replaces the last error and the run keeps counting` — 70 checks, 3 failed |
| `s_fail_total++` removed (no lifetime count) | The three above plus `FAIL a successful router call resets the run to 0 and leaves the lifetime count at 1` — 70 checks, 4 failed |
| `HAL_GFX_ClearFailureState()` no longer zeroes the run | `FAIL ClearFailureState zeroes the run, the lifetime count and the last error` — 70 checks, 1 failed, and that check only |
| `HAL_GFX_InjectFailures`'s definition compiled unconditionally (the `#if` around it deleted, header untouched) | `FAIL: the default build contains HAL_GFX_InjectFailures` from the `nm` check, and `make` exits 2. **Both suites stayed green** (72 / 0, 76 / 0): the extra code is unreachable, so only the binary can say whether it is in the image — which is why the symbol check exists |
| The injected run records no `s_last_err` (one line deleted) | `FAIL an injected run of N is identical to N real failures -- run, lifetime count and last error all match` — 76 checks, 1 failed. The other five injection checks stay green, so the equivalence check is the one carrying the last error |
| `s_fail_run += n` instead of `s_fail_run = n` | `FAIL injection SETS the run (3 over a run of 6 reads 3) -- the caller is simulating a state, not appending events` — 76 checks, 1 failed |
| `s_ever_ok = true` deleted from `gfx_note_status()`'s success branch (the "has this panel ever drawn" bit never sets) | `FAIL one successful routed draw sets EverDrawn: the panel has answered`, `FAIL a following failure leaves it set: losing the panel does not un-draw the frames that already reached it`, `FAIL a successful FillRect sets it too -- the bit is per routed success, not per DrawPixel` — 97 checks, 3 failed, suite exit 1 (`make` 2). The three checks that need the bit to be **clear** stay green, so only a real success can set it |
| `s_ever_ok = false` deleted from `HAL_GFX_ClearFailureState()` (the bit is never cleared) | `FAIL a cleared state reads EverDrawn false -- a fresh incarnation of the panel has not drawn yet`, `FAIL ClearFailureState clears it again: the next verdict is about the new panel, not the one that failed`, `FAIL N consecutive failures with no prior success leave it false: the threshold is crossed but the policy input says do not recover` — 97 checks, 3 failed, suite exit 1 (`make` 2). The three success-side checks stay green: a bit that is never cleared still answers every "has it drawn" question, which is why the reset needs its own checks |

Every fault produced exactly the intended failures and nothing else, which is
what makes the surrounding checks trustworthy rather than merely green.

The five rows above the failure-counter block are the ones the cache-invalidation
delta added, and they say what the pair of invalidations means. Delete either
site on its own and the suite stays green, because a fill always requests a whole
chunk and `BlitRow()` invalidates on its own — so the only way to reach a *fresh*
scratch with a *valid* cache is `Deinit()` (frees the block, invalidates)
followed by `Init()` (allocates an uninitialised block and clears it black).
Delete both sites and the cache survives the free, still claims "colour 0, filled
4096", the init clear's store loop is skipped and the panel receives the heap's
contents. The two lines are therefore **individually redundant and jointly
load-bearing**; `test_fill_cache_after_deinit()` is the check that pins it, and
the driver now says so at both sites instead of calling the one under
`ensure_fill_dma_buf()` defensive.

The five failure-counter rows are the 2026-12-06 delta's. They are
what makes the counters a signal rather than a decoration: each injected fault
removes *one* of the three things the policy needs (the reset, the run crossing
the threshold, the status itself, the lifetime count, the clear) and each one is
visible in a check. The policy that reads them — the `Deinit` / `Init` cycle, the
1 s -> 30 s ladder, the generation bump — is not in this suite at all; see
Limits.

The three injection rows are the same delta's bench addendum, and they sit where
they do because the hook's two properties are visible in different places: *does
it behave like a real failure* is a runtime property, so it is checked in the
injection build; *is it absent from a shipped image* is a link-time property, so
it is the `nm` pair at the end of `make test`. The first of the three rows is the
proof that the pair is load-bearing — with the `#if` deleted, every suite check
still passed (72 / 0 and 76 / 0) and only the symbol check went red.

## Rect-blit controls (each was run)

The table above records runs. The six below are the rect delta's controls: the
edit, the check that caught it and the count it produced. Each was executed on
this machine against a scratch copy of `components/chronolink_hal`
(`make HAL=<scratch>/chronolink_hal OUT=<scratch>/build test`), on a tree whose
unmodified copy passes **91 / 0**, and **95 / 0** with the injection build. The
counts below are the default suite's; `make` stops at the first non-zero suite.

| # | Injected fault | Measured |
|---|---|---|
| A | `HAL_Display_ST7796S_BlitRect()` re-opens the address window inside its chunk loop (one `CASET` + `RASET` + `RAMWR` per row instead of one for the rect) | 91 checks, 2 failed: `FAIL a 4x3 BlitRect opens ONE address window (1 CASET, 1 RASET, 1 RAMWR) -- the row path sets one per row, three here` and `FAIL a 320x20 BlitRect (6400 px, two 8 KB chunks) still uses ONE window -- chunking continues the open RAMWR write, it does not restart it`. The payload and clamp checks stay green: re-opening a window moves the window count, not the bytes |
| B | the two stores in `st7796s_scratch_from_rgb565()` swapped (low byte first) | 91 checks, 2 failed: `FAIL the payload is the source in row-major order, each pixel high byte then low (12 34 56 78 9A BC DE F0 ...), with no RGB888 round trip` and `FAIL a rect clamped to the last two columns sends 2x2 pixels read with stride 4: row 1 starts at its own column 0, so the rows are not sheared by the clamp`. The DIAG dump prints `expected_buf=24` with `[ 0] 12 34 <-- DIFFERS`, `[ 1] 34 12 <-- DIFFERS`, so the swap lands exactly on the bytes the check reads |
| C | `const bool rows_contiguous = (vis_w == w);` forced to `true` in the driver's rect loop | 91 checks, 1 failed: `FAIL a rect clamped to the last two columns sends 2x2 pixels read with stride 4: row 1 starts at its own column 0, so the rows are not sheared by the clamp`. The count check beside it still passes (8 payload bytes either way), so only the byte comparison can see a shear |
| D | `st7796s_fill_cache_invalidate()` deleted at the end of the rect blit | 91 checks, 1 failed: `FAIL a fill after BlitRect transmits its own colour, not the rect's (BlitRect invalidates the fill cache, as BlitRow does)` |
| E | the geometry guard loosened to `if (s_blit_rect_op && src_w_clip == src_w)` (both `out_w == src_w` and `src_x == 0` dropped) | 91 checks, 2 failed: `FAIL a horizontally clipped blit falls back to one BlitRow per row and is not sheared (every row still starts at source column 2)` and `FAIL the clip rect is honoured: a blit crossing it paints only the 3x2 intersection, from the right source pixels, and clips in both axes`. **Not** the `src_x != 0` sub-rectangle check: `src_w_clip == src_w` still blocks it, and `src_x == 0` is unreachable-redundant — `hal_gfx.c:475` clamps `src_w_clip` to `src_w - src_x`, so `src_w_clip == src_w` already implies `src_x == 0`. The term documents intent; no injected fault can make it load-bearing |
| F | **the presence gate removed** — `s_blit_rect_op &&` dropped from the fast-path condition in `HAL_GFX_BlitRect()` | 91 checks, 2 failed: `FAIL with no rect op the same dense blit takes the row path: zero rect calls, one BlitRow per row, and the same pixels the fast path paints (byte for byte -- the RGB565 round trip is lossless)` and `FAIL capability absence is not a bus fault: zero failure ticks, the consecutive run stays 0, so the panel re-init threshold is never approached`. The third check (`restoring the op restores the counting ...`) stays green, so the gate is doing the work rather than masking every counter |

Row F is the one that matters for the gate: delete it and the suite stops
distinguishing "this backend has no rect op" from "the bus just died", which is
the whole reason `HAL_Display_HasBlitRect()` exists.

These runs also found a bug in the harness, which is why B and the payload check
are worth quoting together. The expectation was declared
`uint8_t want[sizeof(g_rect_px) * 2]`; `sizeof` of a `uint16_t[12]` is already 24
*bytes*, so `* 2` declared 48 while the payload is 24. `stored (24) >=
sizeof(want) (48)` short-circuited, so the check compared no bytes at all and
could never pass, however correct the driver was — it failed on a green tree and
its `FAIL` text was indistinguishable from a real byte swap. The dump added for
the diagnosis printed `pixel_bytes=24 captured=24 expected_buf=48` with all 24
payload bytes matching. The buffer is now sized `RECT_PX * 2` once, guarded by a
`static_assert` on the 4x3 shape, and B is the run that proves the check bites.
`FAIL`s from this check now print that side-by-side dump (offset, wanted byte,
captured byte, and the two lengths), so a short payload and a wrong byte can be
told apart without a rebuild.

The class was then swept through every host suite for both directions. It was
the only instance: `test_face0.cpp` and the other suites compare with
`memset`/`memcmp` against `sizeof <same object>`, which cannot double-count, and
no other `sizeof(...) * 2` exists on an expectation buffer. The silent direction
was closed at the same time. Seven checks spelled the count twice --
`g_spi.stored >= n && bytes_all(g_spi.buf, n, ...)` -- so raising the guard or
lowering the comparison on a later edit would compare fewer bytes than the
check's name claims and still pass; they now call `payload_is(n, hi, lo)`, which
writes the count once, and `bytes_all` refuses an odd count instead of ignoring a
trailing byte. (The fill-after-`BlitRect` check had no capture guard at all: a
short payload there would have compared stale bytes left by the previous
capture.) Both rect expectations are pinned by `static_assert`:
`RECT_WANT == 4 * 3 * 2` and `sizeof(want_clip) == 2 * 2 * sizeof(uint16_t)`.
Control B was re-run after the refactor and still gives **91 checks, 2 failed**
on the same two checks, so collapsing the pairs did not blunt the comparison.

## Limits

- The recovery policy in `display_manager.c` is **not covered here**, and cannot
  be without stub queues and a fake task: `Deinit -> Init -> HAL_GFX_Init` at
  `DM_RECOVERY_FAIL_THRESHOLD`, the 1 s -> 30 s backoff ladder, the generation
  bump, and the producer's reaction to it. What is covered is the evidence that
  policy reads (the counters above), against a double that is told to fail. The
  policy itself is verified on the bench, not on the host — and the bench path is
  the `CHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build, where the boot hook fakes the
  *input* (a run of 8) so the real threshold, the real re-init, the real
  generation bump and the real producer repaint all run on a healthy panel.
  Unplugging the panel cannot do that: it produces no router errors at all (see
  `docs/STATUS.md`, "An absent panel is not a fault").
- The `HAL_GFX_EverDrawn()` **guard** is not covered here either, only the input
  it reads (the six checks above). `dm_recover_panel_if_needed()`'s early return,
  its once-only `W` line, the fact that it leaves the failure run alone and the
  one-shot-per-successful-draw-epoch consequence all live in `display_manager.c`,
  which this suite does not compile. Stated plainly so the six checks are not
  mistaken for proof that recovery is suppressed: the bit is tested, the policy is
  code reading plus a bench observation.
- Host-only. The ST7796S init sequence is *executed* but not compared against
  the datasheet, and nothing here can tell you whether the panel is wired
  correctly. Panel behaviour (flicker, tearing, colour depth) still needs
  hardware.
- Frame cost is not measured. The fill fixes are verified as byte counts and
  store counts, not as microseconds on the SPI bus.
- `test_gfx.cpp` supplies its own `HAL_SPI_GetMaxTransferSize()`, so the
  "shared bus is too small" branch is not exercised.
- **Queued, not covered here:** the heap double reports every block as DMA
  capable (`esp_ptr_dma_capable()` returns true — the branch the firmware takes
  for the fill scratch), so `st7796s_send_data_raw()`'s NON-DMA fallback never
  runs. The `heap_caps_malloc(len)` + `memcpy` + `free` copy it performs once
  per transfer for a caller whose buffer is not DMA capable is therefore
  unverified, including whether it transmits the same bytes and whether it frees
  the copy on the error path. Closing it needs a second allocation class in the
  double — a block that reports itself non-capable — plus a wide-transfer check
  driven from such a buffer.
- The HAL `CMakeLists.txt` route is not exercised here: the firmware also gets
  these five settings as private `-D` defines computed from the same Kconfig
  symbols, and this suite has no CMake. What is pinned is the driver's own
  `CONFIG_*` derivation — the route any build without that CMake takes — and
  both read the same symbols, so the numbers cannot diverge.
