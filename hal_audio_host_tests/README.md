# hal_audio host tests (MAX98357A software volume)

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
against the doubles in `test_volume.cpp`. It compiles that one driver three
times so the ceiling is measured on each board it ships to:

| build | flags | ceiling it must produce |
| --- | --- | --- |
| shipped V4, 12 dB JP1 strap | `-DBOARD_V4` | `AUDIO_VOLUME_MAX_Q15` **19074** (-4.7 dBFS) |
| V4 with the 15 dB jumper | `-DBOARD_V4 -include stubs/gain15/gain_override_15db.h` (`driver_v4_gain15.c`) | **13503** (-7.7 dBFS) |
| ES3C40P rig, no amplifier | `-DBOARD_ES3C40P_RIG` (`driver_rig.c`) | no ceiling: both entry points are `HAL_ERR_DEV` |

The 15 dB build has to be a separate translation unit with the override
force-included because `pdl_pins.h` pulls its board header with a quoted
same-directory include (`#include "pdl_pins_v4.h"`), so a shadow header on the
include path can never win; `stubs/gain15/gain_override_15db.h` redefines the
one schematic fact (`PDL_AUDIO_GAIN_DB`) and names no pin. `BOARD_V4` is
deliberately **not** a global flag either: `pdl_pins.h` rejects a translation
unit that names two boards and the rig object is built by the same Makefile.

Every check runs even after a failure; the process then exits non-zero and
prints `FAILED (96 checks, N failure(s))`. On success it prints
`PASSED (96 checks, 0 failure(s))` and exits 0.

| build | checked |
| --- | --- |
| 12 dB (V4) | the ceiling is `floor(0.5821 * 32768)` and not one count lower (`CEIL*10000 <= 5821*32768 < (CEIL+1)*10000`); `HAL_Audio_Init()` returns `HAL_OK` and the tON guard waited >= 10 ms; 100 % is **not** digital full scale; `HAL_Audio_SetVolume(0)` zeroes every sample including `INT16_MIN` |
| mapping | the multiplier never decreases as the percent rises; each percent 0..100 maps to `pct * ceiling / 100` exactly; 101 / 200 / 255 are accepted and clamped; `HAL_Audio_SetVolume()` works **before** `HAL_Audio_Init()` and `Init` re-arms the multiplier to the ceiling |
| multiply | no sample ever leaves the +/-ceiling band at any volume; every product equals the independent oracle `floor(x*g/32768 + 0.5)` computed in double; the largest magnitude seen is the ceiling itself; `apply(x) + apply(-x)` within one count; 3000 random samples match the oracle exactly |
| in place | a guarded batch `apply(buf + 4, N)` leaves both neighbours byte-identical and equals the same samples scaled one at a time |
| arguments | `(NULL, 16)` and `(NULL, 0)` are `HAL_ERR_DEV`; `(&sentinel, 0)` succeeds and changes nothing |
| 15 dB | the copy initialises, its ceiling is strictly below the 12 dB one, 50 % is half that ceiling (within one count), and it de-initialises |
| output order | `HAL_Audio_OutputStart()` drives SD_MODE high **before** `i2s_channel_enable()` (tON 7-7.5 ms) and drives the amp once, not twice; `HAL_Audio_OutputStop()` drives SD_MODE low **before** `i2s_del_channel()`, with `i2s_channel_disable()` before the delete — both read off the doubles' call-order log (`A`/`a` amp on/off, `N`/`I`/`E`/`D`/`X` channel calls) |
| rig | the copy still brings up I2S, `amp_set_enabled(true)` / `set_volume(50)` / `set_volume(100)` / `apply_volume()` are all `HAL_ERR_DEV`, the PCM buffer is **byte-identical** afterwards, and no SD_MODE pin was configured or driven |
| rig output | `rig_output_start()` is **`HAL_ERR_DEV`** (no audio output path: SD_MODE sentinel, ES8311 driver absent, no MCLK) and starts **nothing** — no pin configured or driven, no channel created, no clock enabled, the I2S/GPIO seam saw zero calls — and `rig_output_stop()` after the refused start is a `HAL_OK` no-op |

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
* `driver/gpio.h`, `driver/i2s_std.h` -- the two seams the driver touches; the doubles
  record the pins, the sample rate and the amplifier gate the driver asked for
* `freertos/`     -- `FreeRTOS.h`, `task.h` (`vTaskDelay` accumulated in ms)

`hal_audio.h`, `pdl_pins.h` and the board headers are the **real** component
headers (`-I../components/chronolink_hal/include`), so the ceiling is derived
from the same `PDL_AUDIO_GAIN_DB` the firmware uses.

The volume path is pure C arithmetic inside the driver: `HAL_Audio_ApplyVolume()`
never reaches the I2S or GPIO double, so nothing here can pass by disagreeing
with a stub.

## Negative control

`make HAL=<temp>/chronolink_hal test` builds the suite out of a scratch copy of
the component (the two extra driver copies `#include` the source, which is why
`$(HAL)/src` is on the include path). Changing the ceiling, the rounding term
or the clamp there makes the matching row above fail without touching the
firmware source.

The audible result (level at 100 / 50 / 0 %, no clipping at the 12 dB strap) is
**not** covered here -- it is a bench item in `docs/audio-adhan-design.md` §7
and the checklist in `docs/bringup.md`.
