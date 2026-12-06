# `gfx_font_host_tests`

Host-side checks for the display hot paths fixed on `feat/gfx-hotpath-fixes`
and its follow-up: the ST7796S fill scratch and its colour cache (including the
Deinit + Init invalidation pair), mono glyph geometry, the tint table, the
hoisted column map, and the live Kconfig route into the driver's DMA chunk. No
ESP-IDF, no hardware, no panel — `gcc` and `g++` are the only requirements.

```
make test     # build and run (CI job: gfx-font-host-tests)
make clean
```

## What is under test

The Makefile compiles the **real** sources, as C, and links them against the
doubles in `test_gfx.cpp`:

| Source | Why it is compiled here |
|---|---|
| `components/chronolink_hal/src/hal_display_st7796s.c` | the fill scratch, the fill cache, and the driver's own init sequence |
| `components/chronolink_hal/src/hal_gfx.c` | clip-rect arithmetic and the draw primitives |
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

## How the doubles are split

Three seams, so both halves of the pipeline run for real:

- **`HAL_Display_*` → a RAM framebuffer** (`FB_W` x `FB_H`, RGB565). The router
  is exercised for its geometry and its clamp, and `hal_gfx`'s clipping can be
  compared *pixel by pixel* against the same scene drawn unclipped. Linking the
  real router would need a backend plus a mutex to say the same thing.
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

- **61 checks**, `gcc`/`g++` `-Wall -Wextra` clean, well under a second.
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

## Negative controls (each was run)

Each fault was injected into a **scratch copy** of the source (`HAL=<dir>` /
`FE=<dir>` on the make line), compiled and linked in place of the real object,
and the suite re-run. No repository file was modified for these. The menuconfig
row is the one exception: it is a `-D` on the build command, which is exactly
what Kconfig turns into.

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

Every fault produced exactly the intended failures and nothing else, which is
what makes the surrounding checks trustworthy rather than merely green.

The last five rows are the ones this delta added, and they say what the pair of
cache invalidations means. Delete either site on its own and the suite stays
green, because a fill always requests a whole chunk and `BlitRow()` invalidates
on its own — so the only way to reach a *fresh* scratch with a *valid* cache is
`Deinit()` (frees the block, invalidates) followed by `Init()` (allocates an
uninitialised block and clears it black). Delete both sites and the cache
survives the free, still claims "colour 0, filled 4096", the init clear's store
loop is skipped and the panel receives the heap's contents. The two lines are
therefore **individually redundant and jointly load-bearing**;
`test_fill_cache_after_deinit()` is the check that pins it, and the driver now
says so at both sites instead of calling the one under
`ensure_fill_dma_buf()` defensive.

## Limits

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
