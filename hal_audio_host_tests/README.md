# hal_audio host tests (backend selector + MAX98357A software volume + ES8311 hardware volume)

Run without ESP-IDF:  `make test`   (needs only `gcc` + `g++`; no hardware, no I2S, no NVS)

**Windows / MSYS2:** see `prayer_host_tests/README.md` -- a fresh MSYS2 install
ships `g++` but not `make`. One-time fix:

    D:\tools\msys64\usr\bin\pacman.exe -S --noconfirm make
    $env:PATH = "D:\tools\msys64\usr\bin;$env:PATH"      # per-session, or add to user PATH permanently

CI runs exactly `make -C hal_audio_host_tests test` (job `hal-audio-host-tests`
in `.github/workflows/host-tests.yml`).

## What is tested, and how

The Makefile compiles the **real**
`components/chronolink_hal/src/hal_audio_max98357a.c` (as C) and links it
against the doubles in `test_volume.cpp`. It compiles that driver three times
(all V4 -- 12 dB, 15 dB, and SD_MODE strapped to -1) and the ES3C40P rig's real
`hal_audio_es8311.c` once, so what each board's table does is measured on each
board it ships to:

| build | flags | ceiling / register it must produce |
| --- | --- | --- |
| shipped V4, 12 dB JP1 strap | `-DBOARD_V4` | `AUDIO_VOLUME_MAX_Q15` **19074** (-4.7 dBFS) |
| V4 with the 15 dB jumper | `-DBOARD_V4 -include stubs/gain15/gain_override_15db.h` (`driver_v4_gain15.c`) | **13503** (-7.7 dBFS) |
| V4 with SD_MODE strapped (not under firmware control) | `-DBOARD_V4 -include stubs/nosd/nosd_override.h` (`driver_v4_nosd.c`) | no ceiling: the volume block is compiled out, `set_volume` / `apply` are `HAL_ERR_DEV` and `play()` refuses a valid buffer |
| ES3C40P rig, ES8311 codec + FM8002E | `-DBOARD_ES3C40P_RIG` (`driver_rig.c`, which `#include`s `hal_audio_es8311.c`) | hardware volume: DAC register `0x32` = **0xB7** (-4.0 dB) at 100 %, mute (`0x31`) at 0 %, samples untouched; the init writes the derived clock manager `0x01-0x08`, `0x09` = `0x0C` and `0x34` DRC_EN = 0 |

Since 2026-12-23 the MAX98357A driver is V4-only hardware: its file sits behind
`#if defined(PDL_AUDIO_BACKEND_MAX98357A)` and compiles to one `typedef` on the
rig, so the old "MAX98357A on rig pins" build is gone. Since 2026-12-24
(branch `feat/audio-es8311-backend`) the rig selects `PDL_AUDIO_BACKEND_ES8311`
(`hal_audio_es8311.c`), and the honest-stub `hal_audio_none.c` /
`PDL_AUDIO_BACKEND_NONE` that carried it while neither chip had a driver is
**deleted** — no board selected it, so the selector, the component CMakeLists
and this suite all stopped carrying it. The `stop` verb is gone from the table
(no caller; `HAL_Audio_Stop()` itself stays public and uncalled —
`docs/DEFERRED_WORK.md` A7). The `apply_volume` verb was deleted on 2026-12-24,
so the table is **four** verbs plus the `name` field (`name`, `output_start`,
`output_stop`, `play`, `set_volume` are the five struct members, four of them
callable), and the software scale step now happens inside the MAX98357A's
`play()`, before the I2S write. `HAL_Audio_ApplyVolume()` is still public and
this suite still measures the multiply through it — it is simply no longer a
slot every backend has to answer: the ES8311 has a hardware volume register, so
its `play()` passes the samples through untouched and its `HAL_Audio_ApplyVolume()`
is the honest `HAL_ERR_DEV` "no software scaling step here".

**Invariant -- one selector object, built for V4.** There is exactly ONE
`hal_audio_selector.o` in this binary (`-DBOARD_V4`), so `hal_audio_get_ops()`
resolves to the MAX98357A table and the dispatch test has something real to
call. A second selector object for the rig would define `hal_audio_get_ops()`
twice and fail to link, so the rig's driver is compiled with its public symbols
renamed (`rig_HAL_Audio_*`) by `driver_rig.c` and driven **directly** in the
suite (`rig_init()`, `rig_set_volume()`, …; the table is
`rig_hal_audio_es8311_ops`). The selector is the only file that names a backend
table, and it `#error`s unless exactly one `PDL_AUDIO_BACKEND_*` is defined --
which is why the Makefile cannot build that object without a board flag.

The driver's I2S channel no longer lives in `hal_audio_max98357a.c`: since
2026-12-23 the chunking, the write timeout, the stop flag and the
disable-before-delete teardown are the board-agnostic
`components/chronolink_hal/src/hal_audio_i2s.c`, which the Makefile compiles
**once**, with **no** board flag (it includes no board header), and links next
to every driver copy that uses it — the same shape the firmware builds.

**Invariant — one shared helper object, therefore shared statics.** There is
exactly ONE `hal_audio_i2s.o` in this binary (and one `hal_audio_i2s.c` in the
firmware), so its `s_tx_chan` / `s_ready` / `s_stop_requested` are ONE set of
statics that every I2S-using driver copy (`hal_audio_v4`, `driver_v4_gain15`,
`driver_v4_nosd`, `driver_rig` — the renamed ES8311 driver) sees and mutates.
`driver_v4_nosd.o` is the one exception, by construction: the volume block is
compiled out of it, its `play()` refuses before `hal_audio_i2s_write()`, and the
suite never calls its `Init`/`Deinit` (they are not even exported through
`volume_probe.h`) -- so the channel it shares is never entered through it. A
driver copy is a set of *symbols*, not a set of *state*: `HAL_Audio_Init()`
through one copy and `HAL_Audio_Deinit()` through another act on the same
channel.
Consequences, which the suite obeys and any new check must too:

* **Copies never interleave.** Do not start playback through one copy while
  another copy's channel is up: the second `start()` would see `UP` and be an
  idempotent no-op, silently keeping the first copy's pins and rate.
* **Every test returns the channel to DOWN** through its own
  `HAL_Audio_Deinit()` (or `hal_audio_i2s_stop()` for a direct helper call)
  before the next driver runs, so each test starts from
  `HAL_AUDIO_I2S_DOWN`; `test_helper_takes_the_callers_mclk()` is the one test
  that calls `hal_audio_i2s_start()` itself, and it stops the channel again at
  the end. Every ES8311 test ends with `rig_deinit()` / `rig_output_stop()` for
  the same reason -- `driver_rig.o` is now a real I2S copy (the rig's ES8311
  backend), so it may never leave the shared channel up for the V4 copies.
* The MCLK check exists because the shared statics make "which copy configured
  I2S_NUM_0 last" a suite-wide fact, not a per-copy one: the ES8311 asks the
  helper for `mclk_pin = 4` and `mclk_multiple = 256` while the MAX98357A asks
  for `I2S_GPIO_UNUSED`, and the seam records both.

The 15 dB build has to be a separate translation unit with the override
force-included because `pdl_pins.h` pulls its board header with a quoted
same-directory include (`#include "pdl_pins_v4.h"`), so a shadow header on the
include path can never win; `stubs/gain15/gain_override_15db.h` redefines the
one schematic fact (`PDL_AUDIO_GAIN_DB`) and names no pin.
`stubs/nosd/nosd_override.h` is the same shape for the third copy: the real
board header (golden asserts included) first, then `PDL_PIN_AUDIO_SD_MODE = -1`.
`BOARD_V4` is
deliberately **not** a global flag either: `pdl_pins.h` rejects a translation
unit that names two boards and the rig object is built by the same Makefile.

Every check runs even after a failure; the process then exits non-zero and
prints `FAILED (224 checks, N failure(s))`. On success it prints
`PASSED (224 checks, 0 failure(s))` and exits 0.

| build | checked |
| --- | --- |
| 12 dB (V4) | the ceiling is `floor(0.5821 * 32768)` and not one count lower (`CEIL*10000 <= 5821*32768 < (CEIL+1)*10000`); `HAL_Audio_Init()` returns `HAL_OK` and the tON guard waited >= 10 ms; 100 % is **not** digital full scale; `HAL_Audio_SetVolume(0)` zeroes every sample including `INT16_MIN` |
| mapping | the multiplier never decreases as the percent rises; each percent 0..100 maps to `pct * ceiling / 100` exactly; 101 / 200 / 255 are accepted and clamped; `HAL_Audio_SetVolume()` works **before** `HAL_Audio_Init()` and `Init` re-arms the multiplier to the ceiling |
| multiply | no sample ever leaves the +/-ceiling band at any volume; every product equals the independent oracle `floor(x*g/32768 + 0.5)` computed in double; the largest magnitude seen is the ceiling itself; `apply(x) + apply(-x)` within one count; 3000 random samples match the oracle exactly |
| in place | a guarded batch `apply(buf + 4, N)` leaves both neighbours byte-identical and equals the same samples scaled one at a time |
| arguments | `(NULL, 16)` and `(NULL, 0)` are `HAL_ERR_DEV`; `(&sentinel, 0)` succeeds and changes nothing |
| play = volume (2026-12-24) | `HAL_Audio_Play()` on a mutable buffer scales every sample by the stored multiplier (oracle-checked), the caller's buffer is consumed rather than preserved, **what crossed the I2S seam is the scaled sample and not the input** (the seam double copies what it was given, so the scale-before-write order is observable), the byte count is unchanged by the scaling, and at 0 % both the buffer and the seam hold silence |
| play refuses (2026-12-24) | when the volume step fails, `HAL_Audio_Play()` returns **that** status (`HAL_ERR_DEV`) and the seam saw **zero bytes and zero samples** -- the HAL never falls back to unattenuated output (full-scale into the 12 dB strap sits 4.7 dB above the -4.7 dBFS ceiling: ~7.4 W demanded against the 2.5 W rail). A control `HAL_Audio_Play()` on the same open channel then succeeds and writes 8 bytes, proving the channel was up during the refusal. On the shipped builds the failing step is a NULL buffer (`HAL_Audio_ApplyVolume()`'s argument guard), so Play's refusal branch is reached that way |
| play refuses, valid buffer (2026-12-24) | the **SD_MODE-strapped** build (`driver_v4_nosd.c` + `stubs/nosd`, `PDL_PIN_AUDIO_SD_MODE = -1`): the volume block is compiled out, so `set_volume(60)` is `HAL_ERR_DEV` (the proof the override landed), and `play()` on a **valid** buffer is `HAL_ERR_DEV` with the buffer **byte-identical**, zero bytes at the seam and zero I2S/GPIO calls -- the shared channel is never initialised by this copy and never touched |
| 15 dB | the copy initialises, its ceiling is strictly below the 12 dB one, 50 % is half that ceiling (within one count), and it de-initialises |
| output order | `HAL_Audio_OutputStart()` drives SD_MODE high **before** `i2s_channel_enable()` (tON 7-7.5 ms) and drives the amp once, not twice; `HAL_Audio_OutputStop()` drives SD_MODE low **before** `i2s_del_channel()`, with `i2s_channel_disable()` before the delete — both read off the doubles' call-order log (`A`/`a` amp on/off, `N`/`I`/`E`/`D`/`X` channel calls) |
| ES8311 probe (rig) | a wrong chip id at `0xFD` (and, separately, at `0xFE`) makes `rig_init()` return `HAL_ERR_DEV` with **no register written** and the amp gate never driven, and the shared channel is released again; the first two transfers are reads of `0xFD` then `0xFE` at `0x18`, and `i2s_channel_enable()` happens **before** the probe read (a codec is only probed once it has its MCLK) |
| ES8311 init (rig) | the register table the codec receives: `0x01` = `0x3F`, `0x02` = `0x00`, `0x03`/`0x04` = `0x10`, `0x05` = `0x00`, `0x06` = `0x03`, `0x07` = `0x00`, `0x08` = `0xFF` (the clock manager derived for MCLK = 256 × 44.1 kHz = 11 289 600 Hz); **`0x09` = `0x0C`** (trap 1: 16-bit I2S, left, unmuted — the default 24-bit misreads every frame while I2C still ACKs); **`0x34` bit 7 = 0** (trap 2: DRC off, or `0x32` stops being a volume); `0x12` = `0x00` (DAC on), `0x0D` = `0x01` (analog up), `0x13` = `0x10`; `0x32` = `0xB7` (the provisional −4.0 dB ceiling), `0x31` = `0x00` (unmuted); every transfer to `0x18`; exactly two reads (the probe); the two id reads are the first two transfers; every write — the unmute last — precedes the amp enable; the FM8002E is enabled by driving **GPIO1 LOW** (ACTIVE LOW) once, after which **≥ 100 ms** of delay is measured (`T_D`); the helper was asked for `rate = 44100`, `mclk = 4`, `mclk_multiple = 256`, `bclk = 5`, `ws = 7`, `dout = 6`, `din` unused; **`HAL_I2C_Init()` is never called** (the HAL owns the bus, A8); the table is named `ES8311` with all four verbs; the deinit releases the channel |
| ES8311 volume (rig) | `0 %` sets the `0x31` mute bits (`0x60`) and does **not** write `0x32` (`0x00` is −95.5 dB, not silence); `100 %` writes `0xB7` (183) and decodes to −4.0 dB by `reg = (dB + 95.5) × 2`; every percent maps to `floor(pct × 183 / 100)`, never above `0xB7`, never decreasing as the volume rises; `50 %` → 91 = −50.0 dB (the floored dB midpoint); 101 / 150 / 200 / 255 clamp to `0xB7` with `HAL_OK`; a failed I2C transfer is `HAL_ERR_DEV`, not a silent `HAL_OK` |
| ES8311 play (rig) | play passes the samples through **untouched**: the caller's buffer is byte-identical after `rig_play()`, what crossed the I2S seam is the input, the byte count is unchanged, and the level lives in `0x32` (40 % → 73) — the opposite of the V4 software-scale row above; `HAL_Audio_ApplyVolume()` is `HAL_ERR_DEV` and leaves the buffer as passed |
| ES8311 output stop (rig) | `rig_output_start()` is the Init sequence (it enables the amp); `rig_output_stop()` writes the `0x31` mute **first**, drives the gate HIGH next, then disables and deletes the channel (`w` < `A` < `D` < `X` on the seam log) with exactly one register write; an idle stop touches nothing at all (no I2C write, no GPIO call, empty seam log) |
| selector (V4) | `hal_audio_get_ops()` is non-NULL and named `MAX98357A`; each of the **four** verbs is **pointer-identical** to the public `HAL_Audio_*` symbol (no thunks, so a table call cannot drift from a direct one); a call through the table brings the channel up, a multiplier stored through the table is the one a direct HAL call reads back, and the table's `play()` scales a sample exactly as `HAL_Audio_ApplyVolume()` does and writes that scaled sample to the seam; the test leaves the channel DOWN |
| helper boundary (rev 8) | V4: the seam saw `mclk = I2S_GPIO_UNUSED` (the MAX98357A needs none), `mclk_multiple = 256` (stated, not inherited) and `din = I2S_GPIO_UNUSED` (TX-only helper); direct call: `hal_audio_i2s_start()` with `mclk_pin = 4` (the ES8311's clock pin) reaches the seam as **4**, with the caller's other three pins, its rate and its **`mclk_multiple = 512`**, `din` still unused — the check that fails if `hal_audio_i2s.c` ever hardcodes MCLK or drops the ratio, then `hal_audio_i2s_stop()` leaves the shared channel DOWN |

How the ceiling is *measured* rather than read back out of a macro: feeding
`INT16_MIN` through a multiplier `g` yields exactly `-g`, because
`((-32768 * g) + 16384) >> 15 == floor(-g + 0.5) == -g` for every integer `g`
below 32768. So `HAL_Audio_ApplyVolume()` on a single `INT16_MIN` sample reads
the multiplier the driver actually compiled, without naming the constant in the
test.

## Stubs

`stubs/` supplies only what ESP-IDF would provide:

* `esp_err.h`     -- the error codes the driver returns
* `esp_log.h`     -- `ESP_LOG*` to stderr, so the `ok` / `FAIL` lines on stdout stay readable
* `sdkconfig.h`   -- defines **nothing**: this path reads no `CONFIG_*` symbol, and a
  fake one would let the suite pass with a configuration the firmware never builds
* `driver/gpio.h`, `driver/i2s_std.h` -- the two seams the drivers touch; the doubles
  record the pins, the sample rate, the MCLK ratio and the amplifier gate the driver
  asked for. The I2C seam (`hal_i2c.h`, the REAL header) is the doubles
  `HAL_I2C_Write` / `HAL_I2C_Read` in `test_volume.cpp`, which capture every
  register access to `0x18` and answer `0xFD` / `0xFE` with the chip ids; they
  also count `HAL_I2C_Init()`, which the codec driver must never call
* `freertos/`     -- `FreeRTOS.h`, `task.h` (`vTaskDelay` accumulated in ms)
* `gain15/gain_override_15db.h`, `nosd/nosd_override.h` -- not ESP-IDF, the two
  force-included board-fact overrides described above (one object each)

`hal_audio.h`, `pdl_pins.h` and the board headers are the **real** component
headers (`-I../components/chronolink_hal/include`), so the ceiling is derived
from the same `PDL_AUDIO_GAIN_DB` the firmware uses.

The volume arithmetic is pure C inside the driver: `HAL_Audio_ApplyVolume()`
never reaches the I2S or GPIO double, so nothing here can pass by disagreeing
with a stub. Since 2026-12-24 `HAL_Audio_Play()` calls it and then writes, so
the scale-before-write order is asserted against the seam double's copy of the
written samples rather than against a stub's return value; when that step fails
`HAL_Audio_Play()` returns its status and never reaches the seam at all, which
is what the "play refuses" row above measures (zero bytes written, not a
partially written buffer).

## Negative control

`make HAL=<temp>/chronolink_hal test` builds the suite out of a scratch copy of
the component (`driver_v4_gain15.c`, `driver_v4_nosd.c` and `driver_rig.c`
`#include` their source
-- `hal_audio_max98357a.c` and `hal_audio_es8311.c` -- which is why `$(HAL)/src`
is on the include path). Changing the ceiling, the rounding term,
the clamp, a register value in `s_regs_init[]` or the ceiling constant there
makes the matching row above fail without touching the firmware source.

The audible result (level at 100 / 50 / 0 %, no clipping at the 12 dB strap) is
**not** covered here -- it is a bench item in `docs/audio-adhan-design.md` §7
and the checklist in `docs/bringup.md`.
