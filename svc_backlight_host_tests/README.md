# svc_backlight host tests

Run without ESP-IDF:  `make test`   (needs only `gcc` + `g++`; no hardware, no NVS)

**Windows / MSYS2:** see `prayer_host_tests/README.md` -- a fresh MSYS2 install
ships `g++` but not `make`. One-time fix:

    D:\tools\msys64\usr\bin\pacman.exe -S --noconfirm make
    $env:PATH = "D:\tools\msys64\usr\bin;$env:PATH"      # per-session, or add to user PATH permanently

CI runs exactly `make -C svc_backlight_host_tests test` (job
`backlight-host-tests` in `.github/workflows/host-tests.yml`).

## What is tested, and how

The Makefile compiles the **real** `components/svc_backlight/src/svc_backlight.c`
(as C) and links it against the doubles in `test_backlight.cpp`. This harness
holds no copy of the policy: a change to the curve, the ramp, the deadband or
the mode handover is *tested*, not duplicated. Every check runs even after a
failure; the process then exits non-zero and prints
`FAILED (48 checks, N failure(s))`. On success it prints
`PASSED (48 checks, 0 failure(s))` and exits 0.

| phase | checked |
| --- | --- |
| boot | `svc_backlight_start()` applies the persisted level before returning (the "duty-0 trap"), mode starts as persisted |
| curve | 0 / negative / 1 lx -> 10 %, 10 lx -> ~46 %, 100 lx -> ~83 %, 300 / 5000 lx -> 100 %, monotonic non-decreasing over 0.1..2000 lx |
| manual | 101 % rejected with `ESP_ERR_INVALID_ARG` and no duty write; 40 % applied, read back and persisted |
| AUTO owns the pad | a slider write while AUTO is on persists the number but does not move the pad; `get_percent()` keeps reporting the AUTO level |
| dim | 40 % -> 10 % floor: every step <= 1 % per 200 ms tick (<= 5 %/s), and it was a ramp (>= 25 writes), not a jump |
| deadband | a target 1-2 % above the current level moves neither the pad nor the write count |
| auto -> manual | switching AUTO off seeds `backlight_percent` from the applied duty and does not move the panel |
| manual instant | a manual level is applied inside the call and is not flipped back by the task |
| brighten | 60 % -> 100 % obeys the same <= 1 % per tick slew limit |
| dead sensor | a failed `sensor_get_light()` holds the level and produces no duty writes |
| stale ramp on entry | after a 10 min MANUAL idle the first AUTO tick moves 1 %, not the 1000 ms catch-up cap (the jump this guard exists to prevent) |

The last row is the reason this harness is in the repo rather than a scratch
pad: with the `s_last_ramp_ms = mono;` line removed from `reload_config()`'s
AUTO-entry branch, the same test reports `duty 94, max step 5 %` and fails two
checks. That negative control was run against a scratch copy of the `.c` file;
the firmware source is untouched by this directory.

## Stubs

`stubs/` supplies only what ESP-IDF would provide:

* `esp_err.h`     -- the error codes the service handles, `esp_err_to_name()`
* `esp_log.h`     -- `ESP_LOG*` to stderr, so the `ok` / `FAIL` lines on stdout stay readable
* `freertos/`     -- `FreeRTOS.h`, `semphr.h`, `task.h`: ticks, the one task, one mutex, task notifications

`backlight_api.h`, `sensor_api.h` and `svc_config.h` are the **real** component
headers (`-I../components/hil/include`, `-I../components/svc_config/include`),
so the struct fields and constants the service uses (`backlight_percent`,
`auto_brightness`, `SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT`) are checked against
the schema rather than restated here.

## Driving the task

`backlight_task()` is a `for (;;)` that blocks in `ulTaskNotifyTake()`. The stub
advances a virtual millisecond clock by one ramp tick (200 ms) per call and
`longjmp`s out of the task after the requested number of loop bodies, so
`run_task(N)` means "run the real loop for N ticks". The stub also records the
largest `|duty step|` seen inside a run, which is how the 5 %/s slew limit is
measured without a timer.

Hardware behaviour (the 5 kHz whine, the perceived curve, the ramp on the real
panel) is **not** covered here -- see `docs/bringup.md` Stage 1 item 7.
