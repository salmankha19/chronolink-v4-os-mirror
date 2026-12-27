# ChronoLink V4 OS - Architecture

This is the single canonical architecture document. It supersedes the
earlier "4-layer", "6-layer" and "HDL/HIL" descriptions, which
disagreed with each other and with the code.

---

## 1. Layer model

Layers are numbered bottom-up. A layer may only call layers **below**
it, through their public headers.

| # | Layer | Components (this repo) | Role |
|---|---|---|---|
| 0 | Flash layout | `partitions.csv` (root) | Partition table, OTA slots, `/storage` FATFS |
| 1 | PDL - Platform/Board Definition | `pdl_*.h`, `board_pins.h`, `pdl_board_esp32.c` (inside `chronolink_hal`) | Pin map, board identity, capability flags, pin validation, initial pin configuration |
| 2 | HAL - Hardware Abstraction | `chronolink_hal`, `chronolink_driver_sdk` | Drivers: GPIO, I2C, SPI, RTC (DS3231SN), display (router + ST7796S / MAX7219 / remote / mock / custom backends), sensors (SHT4x, BME280, VEML7700), audio (per-board backend chosen by `PDL_AUDIO_BACKEND_*`: MAX98357A on V4 over the generic `hal_audio_i2s` TX plumbing; ES8311 codec + FM8002E gate on the ES3C40P rig, driven by the vendor stack espressif/esp_codec_dev on the driver's own I2S channel) |
| 3 | HIL - Hardware Independent Layer | `hil` | Thin `bool`-returning adapters over the HAL, for services (`display_api`, `rtc_api`, `sensor_api`, `audio_api`, `gpio_api`, `i2c_api`, `spi_api`) |
| 4 | Kernel | `core_os`, `event_bus` | FreeRTOS tasks, queues, event bus, safe-mode handling |
| 5 | Services | `state_manager`, `svc_network`, `svc_time`, `svc_config`, `svc_prayer_engine`, `svc_prayer_engine_service`, `svc_timetable`, `svc_scheduler`, `svc_http`, `svc_touch`, `svc_audio`, `svc_led`, `svc_backlight`, `remote_bridge` | Logic and engines. New services use the `svc_` prefix. |
| 6 | Application | `ui_producer`, `ui_lvgl`, `display_faces`, `display_manager`, `font_engine`, `font`, `main/` | UI and display logic. The app band consumes services and never calls the HAL directly (see section 5). `display_faces` is the display-face component: geometry, bake pages and tick frame for a clock face, plus its generated assets. It fills `dm_frame_t` descriptors and links no HAL and no `display_manager`, which is what keeps it host-testable. `ui_lvgl` is the LVGL v8 port: the LVGL task, the draw strips, the display-driver registration and the 1 ms tick, drawing through `HAL_Display_BlitRect()`. It compiles only when the board header sets `PDL_UI_BACKEND_LVGL` (the ES3C40P rig today); on V4 it is an empty translation unit. Its four rig-only sources are the port (`lvgl_port.c`, which also owns the OOBE setup screen and the touch feed), the prayer face (`ui_prayer_face.c`), the face-mode NVS store (`ui_face_mode.c`) and the touch menu overlay with its Device Info page (`ui_menu.c`, an object on LVGL's top layer, opened by a long-press or a tap in the top-right corner). |
| — | Managed library | `chmorgan/esp-libhelix-mp3`, `lvgl/lvgl` | Fixed-point Helix MP3 decoder, fetched by the ESP component manager (declared in `components/svc_audio/idf_component.yml`) and used only by `svc_audio`; LVGL 8.3.x (declared in `components/ui_lvgl/idf_component.yml`, MIT), used only by `ui_lvgl`. Neither is a layer and neither is a `components/` directory: they touch no hardware. Licence for the decoder: RPSL 1.0 / RCSL 1.0 on the decoder sources, Apache-2.0 on the packaging. |

`boot_manager` is **not a layer**. It is the startup orchestrator that
runs once, before the kernel's tasks exist. See [boot.md](boot.md).

PDL is not a separate component today: its headers and one `.c` file
live in `chronolink_hal` and are logically the bottom of that
component.

`hal_audio_i2s` (`components/chronolink_hal/{include/hal_audio_i2s.h,src/hal_audio_i2s.c}`)
is likewise **not a layer**: it is a HAL-internal helper, the generic I2S TX
channel that a HAL amplifier driver (`hal_audio_max98357a.c`) calls. It sits
inside layer 2, below every driver in that layer, includes no board header and
takes its pins and sample rate from its caller. Nothing above layer 2 includes
it -- the public audio contract remains `hal_audio.h` and the HIL adapter
`audio_api.h`.

`hal_audio_selector.c` is the same shape and the same place: not a layer, a
HAL-internal dispatch file that returns the const `hal_audio_ops_t` table of the
backend the board header selected (`PDL_AUDIO_BACKEND_MAX98357A` or
`PDL_AUDIO_BACKEND_ES8311`, exactly one, `#error` otherwise). It is the only file
that names a backend table; `hal_audio_get_ops()` is a link-time constant, so
the HIL adapter (`audio_api.c`) calls `hal_audio_get_ops()->verb()` directly
with no cached copy and no NULL check. The ES3C40P rig links
`hal_audio_es8311.c` (ES8311 codec over I2C + FM8002E gate, hardware volume);
no service carries a board `#if` for audio. The MAX98357A driver is V4-only
hardware and its file is gated on `PDL_AUDIO_BACKEND_MAX98357A`. (The rig's
honest-stub `hal_audio_none.c` / `PDL_AUDIO_BACKEND_NONE` was deleted on
2026-12-24 when the ES8311 backend replaced it.)

The legacy `src/app/*` and `src/svc/*` placeholder tree was **removed**
(CR S2, 2026-11-18). It was never compiled: `platformio.ini` sets
`src_dir = main` and nothing registered `src/` as a component, so its
removal changes no binary. Application code lives in `main/` and in the
app-band components listed above.

Service components use the `svc_` prefix. The current
component-to-layer mapping is listed in `components/README.md`.
Components predating the prefix convention (`state_manager`,
`remote_bridge`) are listed there and may be renamed in a future
cleanup PR.

**`svc_led`** (layer 5, night-lamp automation) landed 2026-11-29: OFF / MANUAL /
AUTO, one user colour, the MANUAL window, the Maghrib->sunrise window with the
18:00-06:00 fallback, lux hysteresis plus dwell, and a 500 ms fade. Phase 2
followed the same day: the slow palette cycle (four compile-time colours, 1024
steps per 3600 s loop, one frame every 3516 ms, only while the lamp is lit) and
the 0-100 % brightness scale, applied as a linear RGB multiplier inside the
target colour so it reaches every palette entry and both ends of every fade. It
takes the layer-5 slot above `hil`, `event_bus`, `svc_config`, `svc_time` and
`svc_prayer_engine_service` only -- it never calls the HAL, it samples lux
through `sensor_api.h`, and it publishes no events. See
[night-lamp-design.md](night-lamp-design.md).

**`svc_backlight`** (layer 5, LCD backlight) is the smallest service in the
tree on purpose: one level (`backlight_percent`, 0-100, persisted by
`svc_config` in NVS), one HIL call (`hil_backlight_set()`), one low-priority
task, no event subscription, no fade. `svc_backlight_start()` initialises the
HIL, applies the persisted level **before it returns** -- that ordering is the
whole design, because `pdl_board_init()` no longer drives GPIO8 and
`HAL_Backlight_Init()` leaves LEDC at duty 0, so a service that initialised
without applying would leave the panel dark for the rest of the uptime -- and
then creates the `backlight` task. `svc_backlight_set_percent()` applies the
duty first and persists second, so a dead NVS still dims the panel.

Two modes sit on that one level. **MANUAL** is the synchronous path above:
`main` (boot) and `svc_http` (`POST /api/config`) both call it, which is why a
web save dims the screen inside the request. **AUTO** (`auto_brightness`) is
the task: a 5 s lux sample through `sensor_api.h`, an EMA, a clamped log curve
lux -> percent, and a <= 5 %/s slew with a 3 % deadband. It reads the sensor
through the HIL and never touches LEDC or I2C directly, and it publishes no
events -- a mode switch is a config write, and the task polls that at 1 Hz (the
service setters also wake it, so the switch is immediate). Requires `hil` +
`svc_config` + `freertos` only.

### 1.1 Multi-board architecture (dispatcher pattern)

One firmware tree builds for more than one hardware target -- today the
production **ChronoLink V4 PCB** and the **ES3C40P bring-up rig**. The board is
chosen at build time by a PlatformIO `build_flags` flag (`-D BOARD_V4` or
`-D BOARD_ES3C40P_RIG`); **no Kconfig entry selects a board**, because a Kconfig
default cannot follow a per-environment flag. The PDL layer uses one header per
board plus a dispatcher:

```
components/chronolink_hal/include/
  pdl_pins.h (dispatcher)
    ├─ pdl_pins_v4.h       (V4 pins + capabilities)
    └─ pdl_pins_es3c40p.h  (rig pins + capabilities)
```

- `pdl_pins.h` holds no pin literal. It includes the board header named by the
  `-D BOARD_*` flag, defines the shared `PDL_STATIC_ASSERT` macro, and `#error`s
  on zero or multiple board flags.
- Each `pdl_pins_<board>.h` is the single definition site for that target:
  `PDL_PIN_*` pin literals (with `-1` sentinels for absent functions),
  `PDL_HAS_*` capability flags, `PDL_BOARD_ID` / `PDL_BOARD_NAME`, and
  golden-reference `PDL_STATIC_ASSERT`s against the schematic.
- HAL drivers stay board-agnostic: they read the `PDL_PIN_*` macros through
  `pdl_pins.h` (or `board_pins.h` for the `BOARD_LCD_*` / `BOARD_I2C_*` aliases)
  and the board header supplies the values. `validate_pdl_pins()` checks the
  ones that exist at boot.
- `g_board_info` (`pdl_board_esp32.c:151-158`) is derived from the same macros,
  never hardcoded; `main/main.c` prints `PDL_BOARD_NAME` at boot.
- Adding a board is a new header + dispatcher `#elif` + `pdl_board.h` enum value
  + PlatformIO env(s). Step-by-step procedure: [boards.md](boards.md). The
  ownership rule for a fixed board fact: [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md)
  section 1 "Board selection".

The rig build has its own audio backend by board fact (`PDL_AUDIO_BACKEND_ES8311 = 1`,
`PDL_PIN_I2S_MCLK = 4`, `PDL_PIN_AUDIO_AMP_EN = 1`), omits SD and RTC
(`PDL_PIN_AUDIO_SD_MODE = -1`, `PDL_PIN_SD_CS = -1`, all `PDL_HAS_*` = 0); the
deferred work is listed in [boards.md](boards.md) "Stage-2 Deferrals".

---

## 2. Rules (short form)

1. Lower layers never call higher layers. No circular dependencies.
2. Services and the application use the HIL where an adapter exists.
3. Only the HAL touches hardware registers or ESP-IDF peripheral
   drivers (`driver/i2c.h`, `driver/spi_master.h`, I2S, GPIO).
4. Filesystem is FATFS on `/storage` only. No SPIFFS, no LittleFS.
5. The full rule set, including documented exceptions, is in
   [CHRONOLINK_CONSTITUTION.md](CHRONOLINK_CONSTITUTION.md).

---

## 3. Dependency diagram (as built)

```mermaid
flowchart TB
    subgraph APP["Application (6)"]
        DM[display_manager]
        UIP[ui_producer]
        UL[ui_lvgl]
        DF[display_faces]
        FE[font_engine / font]
    end
    subgraph SVC["Services (5)"]
        NET[svc_network]
        TIME[svc_time]
        CFG[svc_config]
        SM[state_manager]
        TT[svc_timetable]
        PES[svc_prayer_engine_service]
        SCH[svc_scheduler]
        TCH[svc_touch]
        HTTP[svc_http]
        AUD[svc_audio]
        LED[svc_led]
        BL[svc_backlight]
        RB[remote_bridge]
    end
    subgraph KERN["Kernel (4)"]
        CORE[core_os]
        EB[event_bus]
    end
    subgraph HIL["HIL (3)"]
        HILC[hil adapters]
    end
    subgraph HAL["HAL (2) + PDL (1)"]
        HALC[chronolink_hal]
        SDK[chronolink_driver_sdk]
        PDL[pdl_* / board_pins]
    end
    BOOT[boot_manager<br/>startup orchestrator]

    BOOT --> HALC
    BOOT --> CORE
    BOOT --> EB
    CORE --> EB
    CORE --> DM
    DM --> HALC
    TIME --> HILC
    TT --> CFG
    TT --> TIME
    PES --> CFG
    PES --> TIME
    PES --> EB
    SCH --> PES
    SCH --> TIME
    SCH --> EB
    TCH --> HILC
    TCH --> EB
    AUD --> HILC
    AUD --> CFG
    AUD --> EB
    LED --> HILC
    LED --> CFG
    LED --> EB
    BL --> HILC
    BL --> CFG
    UIP --> EB
    UIP --> LED
    UIP --> DF
    UIP --> DM
    UL --> HALC
    UL --> EB
    UL --> CFG
    UL --> LED
    UL --> NET
    UL --> BL
    UL --> AUD
    UL --> HTTP
    TIME --> EB
    HILC --> HALC
    HILC --> FE
    HALC --> SDK
    HALC --> PDL
```

---

## 4. Runtime model

- `app_main()` (`main/main.c`) runs in this order: `boot_manager_init(0)`,
  the built-in 8x8 font registration, `svc_config_start()` (data-only; the
  boot continues on factory defaults if it fails), `svc_backlight_start()`
  (applies the persisted panel level before the first frame is produced),
  `ui_producer_start()` — on a board that sets `PDL_UI_BACKEND_LVGL` (the
  ES3C40P rig) that slot runs `lvgl_port_start()` instead, so LVGL is that
  board's one drawing task and `ui_producer` never starts — `svc_time_start()`
  (RTC + NTP; it must be up before
  anything can publish `EVENT_NETWORK_CONNECTED`), `svc_timetable_init()`,
  `svc_prayer_engine_service_start()`, `svc_led_start()`,
  `svc_network_start()` (non-fatal if Wi-Fi fails; the clock keeps running
  from the RTC), `svc_http_start()`, `svc_audio_start()` (only on the
  `svc_http` success path), `svc_scheduler_init()` / `svc_scheduler_start()`,
  and finally `svc_touch_init()` / `svc_touch_start()` (~310 ms reset; it must
  not sit between the event bus coming up and the services that need it).
  A non-zero `boot_manager_init()` ends `app_main()` there: nothing after it
  runs, the image is never marked valid, and `app_main()` calls
  `esp_ota_mark_app_invalid_rollback_and_reboot()` (reverting to the previous
  OTA slot when there is one, without returning). When that returns there is
  no candidate, so `app_main()` latches the WS2812B strip solid red through the
  HIL (`led_api.h`; the RMT channel sits below `HAL_Init()`, so no service is
  needed) and halts — DEFERRED_WORK.md A4.
- `core_os_init()` creates the event bus and calls
  `display_manager_init()`. It returns `esp_err_t`: `ESP_ERR_NO_MEM` when a
  queue could not be created (fatal, before the bus exists), `ESP_OK` when
  only the 1 Hz heartbeat timer failed (degraded, warned).
- `core_os_start()` starts with a kernel-owned `event_dispatch_task`
  that drains the event bus and logs each received event at DEBUG level;
  it is created before `state_q` / `core0_task` / `core1_task` so the
  boot-stage events published around this call are not evicted from the
  32-slot queue. Its receive is bounded (`CORE0_WAIT_TICKS`, 1 s) rather than
  `portMAX_DELAY`, for the task-watchdog reason given below -- and because the
  1 Hz heartbeat that publishes into it is allowed to be absent (degraded boot).
  It returns `ESP_FAIL` naming the task whose create failed;
  the caller (`boot_manager`) then reports the stage as failed instead of
  claiming `READY`. Subscriber fan-out (queue-forward) exists as of PR 5b-1:
  `event_bus_dispatch()` forwards matching events to registered
  subscriber queues (16 slots since 2026-11-29; 12 rules are live since the
  touch menu added `ui_lvgl`'s `EVENT_TOUCH_INPUT` on the rig, 2026-12-26 --
  `EVENT_PRAYER_TIMES_UPDATED` was the 11th, Phase 2b). `svc_time`
  registers the first subscriber (`EVENT_NETWORK_CONNECTED`, PR 5b-2).
  `event_bus_subscribe()` has exactly two failure modes -- a NULL queue and a
  full table -- and `event_bus.h` makes both boot-time impossibilities: the
  twelve boot registrations are budgeted there
  (`EVENT_BUS_BOOT_SUBSCRIPTIONS`, plus four spare slots) and a `_Static_assert`
  keeps the capacity at exactly budget
  plus headroom, so a trimmed table fails the build instead of silently
  deafening one service at boot. Nothing escalates a `false`: each service has
  a documented fallback (poll tick, backoff retry) and `svc_audio` is
  non-essential by decision -- the split is listed in `event_bus.h` (STATUS,
  "Event-bus subscribe failure policy"). `event_bus_dispatch()` itself cannot
  fail: a full subscriber queue drops that copy and counts it.
- `svc_time_start()` subscribes to `EVENT_NETWORK_CONNECTED` and runs NTP
  on its own worker task; a failed sync is retried by an `esp_timer`
  backoff (1 min -> 5 min -> 15 min -> 1 h). Only UTC is ever written to
  the RTC; local time is derived at read time from the POSIX TZ rule.
- `svc_timetable_init()` runs before the prayer service. It parses the
  year timetable from `/storage/timetable.json` into a 128 KB buffer,
  extracts today and tomorrow into RAM, and frees the buffer.
- `svc_prayer_engine_service_start()` calculates the initial times. If
  the timetable is stale or missing, it spawns a background `regen_task`
  (8 KB stack) to regenerate the 365-day file.
- `svc_scheduler_init()` / `svc_scheduler_start()` run after
  `svc_http_start()` and `svc_audio_start()`. `init()` pre-marks the prayers that already passed
  today, so a mid-day boot does not replay them; `start()` creates the
  1 Hz poll task on core 0 and subscribes it to
  `EVENT_TIME_DATE_CHANGED` and `EVENT_PRAYER_TIMES_UPDATED`. Each second
  it compares `svc_time_get_epoch()` with today's adhan epochs and
  publishes `EVENT_PRAYER_TIME_REACHED` once per prayer per day. Matching
  is by epoch only, never by `(hour, minute)`, so DST fall-back and NTP
  steps cannot double-fire. Details in `STATUS.md` (`svc_scheduler`).
- `svc_touch_init()` / `svc_touch_start()` run last, after the scheduler and
  before the image is marked valid. `init()` calls `hil_touch_init()`, which
  blocks ~310 ms for the FT6336U reset (10 ms low + 300 ms settle + probes);
  `start()` creates one task (`touch`, 4 KB stack, `tskIDLE_PRIORITY + 2`,
  core 0) that polls `hil_touch_read()` every 20 ms (50 Hz) and publishes
  `EVENT_TOUCH_INPUT` (7) carrying a `touch_event_payload_t`. The FT6336U
  reports a release as `HIL_TOUCH_EVENT_NONE`, not `_UP`, so the service keeps
  the previous sample and synthesises the UP on the DOWN/MOVE -> NONE
  transition; it also never emits a second DOWN while the finger stays down,
  and a failed I2C read (the HIL returns `false`) leaves the state untouched
  instead of manufacturing a release. Coordinates are published in
  **display-space**: the service applies `svc_config`'s `touch_rotation` (0..3
  quarter turns clockwise), then `touch_mirror_x` / `touch_mirror_y`, then a
  clamp, so a consumer hit-tests the frame the display shows. Non-fatal: a
  controller that does not ACK means no touch input and the clock is unaffected.
  Details in `STATUS.md` (`svc_touch`).
- `svc_audio_start()` runs on `svc_http_start()`'s success path and
  **before** the scheduler, so the first prayer event already has a
  subscriber. One task (`svc_audio`, 6 KB stack,
  `tskIDLE_PRIORITY + 3`, core 0) owns the queue it created and
  subscribes to `EVENT_PRAYER_TIME_REACHED` through
  `event_bus_subscribe()`; it never drains the kernel queue. For an
  adhan-tier event it re-reads `adhan_mode`/`adhan_volume` from
  `svc_config`, decodes `/storage/adhan.mp3` with libhelix-mp3 (fixed
  point; heap-resident state), downmixes stereo to mono, sets the HAL's
  software volume once per playback (`audio_set_volume()`), then feeds each
  buffer to `audio_play_pcm()` — which carries the volume itself: since
  2026-12-24 the backend's `play()` scales the buffer in place before the I2S
  write, and there is no separate apply call (`audio_apply_volume()` and the
  `apply_volume` vtable slot are gone). If that scale step fails, `play()`
  returns its status and writes **nothing** — a backend that cannot attenuate
  must not emit samples at an unknown level (full-scale into the strapped
  12 dB gain sits 4.7 dB above the -4.7 dBFS ceiling, ~7.4 W demanded against
  the 2.5 W rail) — so `audio_play_pcm()` returning
  false covers "no volume path" as well as a failed write, and the adhan ends
  with `EVENT_AUDIO_ERROR`. The
  multiplier itself is the HAL's: a Q15 ceiling derived from the fitted
  amplifier strap (`docs/audio-adhan-design.md` §3.1). I2S is initialised
  on that task when playback starts and deinitialised before it returns to
  idle, so there is no idle I2S channel between adhans (the boot path no
  longer calls `HAL_Audio_Init()`). Every HIL audio verb above is the selected
  backend's `hal_audio_ops_t` entry (`PDL_AUDIO_BACKEND_*` in the board
  header), so on the rig the same calls return false and the adhan is skipped
  with `EVENT_AUDIO_ERROR` -- no board `#if` in the service. The MAX98357A
  amplifier is handled the same way:
  `pdl_board_init()` leaves SD_MODE (GPIO2) low and the driver's
  `audio_output_start()` / `audio_output_stop()` (HAL `HAL_Audio_OutputStart()`
  / `HAL_Audio_OutputStop()`) own the per-playback order — amplifier out of
  shutdown and tON (7-7.5 ms) waited out before the first sample, amplifier off
  before the clocks stop — so the amp is in 0.6 uA shutdown between adhans. Publishes `EVENT_AUDIO_STARTED` (98),
  `EVENT_AUDIO_COMPLETED` (99) and `EVENT_AUDIO_ERROR` (100); a missing
  asset is logged and skipped with no event. Details in `STATUS.md`
  (`svc_audio`) and `docs/audio-adhan-design.md`.
- `core_os_start()` then starts a state-queue task, a `core0_task`
  (system / network) and a `core1_task` (UI / clock, `CORE1_TASK_STACK_BYTES`
  = 4096 B); a failed create of any of the four returns `ESP_FAIL` with the
  task named. `core1_task` is **event-driven**, not a 60 Hz poll: it calls
  `display_manager_process_frame_wait(pdMS_TO_TICKS(1000))`, which parks in
  `xQueueReceive()` and is unblocked **by the send itself** — the producer's
  core-0 `xQueueSend()` dispatches the core-1 consumer, so a submitted frame is
  drawn on that wake-up, not one tick later. The old loop slept a fixed 16 ms
  between polls, so a frame could wait that long; the new one waits for no timer
  at all while frames keep arriving, and an idle pump wakes about once a second
  (the bounded timeout is the safety net that keeps a lost frame from freezing
  the pump for ever) instead of 62 times a second. One frame per wake. After the
  first 64 frames the task logs its own `uxTaskGetStackHighWaterMark()` once.
  `display_manager_process_frame()`, the non-blocking variant, is retained but
  has no caller.
- **Task watchdog (2026-12-08).** `core_os_start()` ends by arming the IDF task
  watchdog: 5 s (`CONFIG_ESP_TASK_WDT_TIMEOUT_S`), both idle tasks still watched,
  `trigger_panic = true`. IDF has already initialized the TWDT before
  `app_main()` (`CONFIG_ESP_TASK_WDT_INIT=y`), so the call is
  `esp_task_wdt_init()` falling back to `esp_task_wdt_reconfigure()` on
  `ESP_ERR_INVALID_STATE`; a failure is one `E` line and a degraded boot, not a
  refused one. All four tasks subscribe **themselves**
  (`esp_task_wdt_add(NULL)` means "the current task", so a call from
  `core_os_start()` cannot subscribe a task it did not create), and each feeds at
  the one point where it can prove progress: `event_disp` and `state_q` after
  their (now bounded, 1 s) receive returns, `core0_task` after its 1 s sleep,
  `core1_task` after `display_manager_process_frame_wait()` returns. A task with
  nothing to do still feeds -- but only because its bounded wait expired, which is
  the difference between "idle" and "wedged". Safe mode returns before any of
  this, so nothing is armed there. Detail in `STATUS.md`, "Task watchdog on the
  kernel tasks".
- **Panel failure detection and recovery (2026-12-06).** Every status the display
  router returns used to be discarded by `hal_gfx`, so a wedged panel looked
  exactly like a working one. `hal_gfx.c` now folds each `HAL_Display_*` return
  into three counters (`HAL_GFX_GetConsecutiveFailures()`,
  `HAL_GFX_GetLastError()`, `HAL_GFX_GetFailureCount()`); the hot-path cost is
  one compare against `HAL_OK` and, on a failure, two stores, and there is no
  logging there by design. `display_manager` reads the **run length** once per
  executed frame, after its last command: at `DM_RECOVERY_FAIL_THRESHOLD` (8) it
  runs `HAL_Display_Deinit()` -> `HAL_Display_Init()` -> `HAL_GFX_Init()`
  (re-query the panel size, reset the clip rect) -> `HAL_GFX_ClearFailureState()`.
  8 is one frame's worth of failure: a frame is at most 16 commands and a dead
  panel fails every one of them, so a genuinely wedged panel crosses the
  threshold inside a single frame, while a single transient error cannot reach it
  and any successful call resets the run. A successful cycle bumps
  `display_manager_get_panel_generation()`. (A headless build -- no backend
  selected -- is skipped before the attempt: there the router fails every call by
  design, so a re-init could neither fail nor help.) It is also skipped when
  `HAL_GFX_EverDrawn()` is false -- this incarnation of the panel has never
  returned `HAL_OK` from a drawing call, so its re-init would "succeed" and change
  nothing while the ladder retried for ever at its 30 s cap (~300 ms of delays
  plus a full-screen clear per cycle). One precondition instead of one special
  case per backend: it subsumes the headless rule above and every refusing stub,
  including ones added later. It is logged once at `W` -- nothing is being
  retried, so there is nothing to escalate.
  Two consequences worth stating, because they are policy, not accidents. First,
  the re-arm path is the repaint: the init sequence's own full-screen clear is a
  backend-internal RAMWR (not a routed `hal_gfx` call), so it does not set the
  bit; `ClearFailureState()` after the re-init clears it, the generation bump makes
  `ui_producer` repaint within one 250 ms poll, and the first routed success sets
  it. A real wedge therefore keeps its whole ladder. Second, a re-init that
  succeeds is one shot per successful-draw epoch: if no draw succeeds afterwards,
  the next 8-failure run is declined, so the ladder is no longer unbounded in
  every case -- it still retries for ever only while the re-init itself keeps
  failing (that path never reaches `ClearFailureState()`). The trade, accepted:
  a panel that would have needed two consecutive re-inits to come back gets one.
  A failed re-init backs off
  1 s -> 2 s -> 4 s -> ... capped at 30 s, with one `W` log per attempt, an `E`
  on failure and an `I` on success (the tick comparison is a signed difference,
  so a wrap cannot turn the wait into 49 days). Cost of one cycle, on core 1, on
  this rare path: ~300 ms of `vTaskDelay` inside the ST7796S init sequence plus
  its full-screen clear (~300 KB, ~123 ms at the default 20 MHz polled SPI).
  **The generation contract with the producer:** that init sequence ends with a
  clear, so recovery leaves the panel blank. `ui_producer` polls
  `display_manager_get_panel_generation()` once per 250 ms poll and, when it
  changes, clears the recorded panel state (`s_panel_state` / `s_panel_hash` since
  B8; `s_last_text` before that), calls `face0_forget()` and sets `first_frame`.
  Without that, every render path would see "already drawn", submit nothing, and
  the clock would stay blank for ever -- the invalidation is load-bearing, not
  tidiness.
  Scope: the `HAL_GFX_*` drawing signatures are deliberately still `void`; the
  counters are new API beside them, not a return-code conversion of the drawing
  path. **An absent panel is not a fault:** with nothing connected the ST7796S
  init returns `HAL_OK` (its writes need no acknowledgement and a failed RDDID
  read is non-fatal) and polled SPI transmits "succeed", so no router call ever
  fails and recovery cannot be triggered by unplugging the rib. The path is
  therefore driven by a build-only injector, opt-in exactly like
  `CHRONOLINK_DEBUG_PRINT_TOKEN`: `HAL_GFX_InjectFailures(n)` (declared and
  compiled only under `CHRONOLINK_DEBUG_FORCE_PANEL_FAULT`, so a shipped image
  has no such symbol) sets the counters as if the last n calls had failed, and
  `display_manager` calls it once after the first frame that carried a command --
  the real policy then runs, only its input is faked. **Expected bench log**
  (build `env:single_mcu_debug` with the flag, then monitor):
  `DEBUG: injecting 8 panel failures (bench build)`, then
  `panel: 8 consecutive failures (last err -3, 8 total), re-initialising`, then
  `panel: re-initialised (320x480), generation 1`, and the clock repaints within
  one 250 ms poll with no further `panel:` line. Only the counters and the
  injection have host coverage (`gfx_font_host_tests`); the policy needs FreeRTOS
  queues and a task, so the **hardware run is PENDING BENCH**.
- `ui_producer` runs **one** task on core 0 (`ui_prod`, `tskIDLE_PRIORITY + 2`,
  7168 B stack) that wakes every 250 ms, reads `svc_time_get_snapshot()`,
  and submits a clock frame through `display_manager_submit_frame()` only
  when the formatted local string changes. It is the project's only frame
  producer, which is why the submit path needs no lock: the frame is copied by
  value into a 3-slot FreeRTOS queue and the only way a submit fails is a full
  queue (5 ms wait, then a warning and `false`, and the producer retries the same
  content on its next poll). Each frame carries one
  `DM_CMD_DRAW_TEXT_SCALED` command for the clock string, one for the lamp
  badge, one rect + one scaled-text pair for the face's SET button, one or two
  for the date lines, plus (when the RTC is untrusted) a fill_rect and two
  scaled-text commands for the red warning banner. The first frame adds a
  full-screen clear, and so does every page entry; later frames need no
  per-frame erase because each scaled glyph blit paints its full rect including
  background. Rendering on change keeps the 3-slot frame queue from filling.
- **`ui_producer` is also the first consumer of touch (Slice 1 + Slice 2c,
  2026-12-02).** `ui_producer_start()` creates an 8-deep queue, registers it with
  `event_bus_subscribe(q, EVENT_TOUCH_INPUT)` before the task exists, and the
  loop drains it non-blocking after the provisioning-AP branch: only
  `HIL_TOUCH_EVENT_DOWN` counts as a tap, taps closer than 300 ms are dropped,
  and the tap is then hit-tested against the page on screen, in display space.
  On the clock face the only target is the corner SET button
  (`UI_SET_X/Y/W/H`), which opens the CONTROL page; taps elsewhere do nothing.
  CONTROL lays its five rows out from the live display size
  (`control_layout(W, H, ...)`) and takes the first button whose half-open rect
  contains the point, so one tap is one action: `svc_led_set_mode((mode + 1) %
  SVC_LED_MODE_COUNT)` (OFF -> MANUAL -> AUTO), `svc_led_set_brightness(±10 %)`,
  `svc_led_set_cycle_enable(!cycle)`, `svc_backlight_set_auto(!auto)`, or BACK.
  Every label on the page is filled from `svc_led_get_state()` /
  `svc_backlight_get_auto()` / `svc_backlight_get_percent()`, so the page is a
  view of the services rather than a second copy of the state, and the
  render-on-change state (the AP/FACE/FACE0/CONTROL `ui_state_t` plus a 32-bit
  hash of that screen's labels or clock/date/banner/badge fields, since B8; a
  page-prefixed draw key before that) keeps the rule intact for taps, service
  decisions and the backlight ramp alike. Still one task, one producer, no HAL
  call: application -> service only.
- **Night lamp (implemented):** `svc_led` (layer 5) owns the OFF / MANUAL /
  AUTO state machine, the Maghrib -> sunrise active window, the lux hysteresis
  (on below 10 lux, off above 20 lux, 5 s dwell), the colour fade, the palette
  cycle and the 0-100 % brightness scale, in one low-priority task. The WS2812B
  hardware path is `hal_ws2812b.c` over RMT behind `hil_nightlamp_*`; nothing
  drives it at boot, and `svc_led` is its only caller. The agreed design is
  [night-lamp-design.md](night-lamp-design.md).
- **Night lamp, web control (implemented 2026-11-29, Phase 3):** there is no
  lamp-specific endpoint. `GET /api/config` returns the six lamp keys
  (`led_mode`, `led_color`, `led_brightness`, `led_cycle_enable`,
  `led_manual_on_min`, `led_manual_off_min`) and `POST /api/config` applies
  them -- mode/colour/brightness/cycle through `svc_led_set_mode()`,
  `_set_color()`, `_set_brightness()` and `_set_cycle_enable()`, the manual
  window through `svc_config_set_led_manual_window()`. A browser save and a
  panel tap therefore take the same path and there is one source of truth.
  This is the one service-to-service edge added for the lamp
  (`svc_http` -> `svc_led`), the same shape as the existing
  `svc_http` -> `svc_time` and `svc_http` -> `svc_prayer_engine_service`
  edges: `svc_http` is the HTTP facade over the services, and `svc_led` does
  not require `svc_http`, so there is no cycle.

Two font formats, two panel families: `FONT_FORMAT_MONO_1BPP`
(per-pixel draw; `FONT_BUILTIN_8X8`, id 0) is the correct
representation for 1-bit panels such as MAX7219 and dot-matrix, and
`FONT_FORMAT_RGB565` (row blit via `HAL_GFX_BlitScaled`, scaled to a
panel-derived target height; `FONT_UI_SANS`, id 1, a placeholder
pending the project TTF -- Inter SemiBold, SIL OFL) serves colour
panels. The mono path is unchanged. The ST7796S backend correctly
declines text; the font layer is the sanctioned text path for both
panel families.

- **Dense-bitmap draw path (rect blit):** `HAL_GFX_BlitRect()` ->
  `HAL_Display_BlitRect()` -> the backend's appended `blit_rect` op. It
  opens **one address window for the whole rectangle** and streams a
  native RGB565 source, so a 320x20 icon is two 8 KB DMA chunks inside one
  open `RAMWR` with one shift-and-mask per pixel, where the row path costs
  20 windows and an RGB565 -> RGB888 -> RGB565 round trip per pixel. The
  op carries no source stride, so the fast path is taken only when the
  full source row width reaches the panel (`src_x == 0`,
  `src_w_clip == src_w`, `out_w == src_w`); a horizontally clipped blit or
  a sub-rectangle falls back to `HAL_GFX_MAX_ROW_BUF` row chunks with
  identical pixels. `HAL_GFX_Blit()` is now the same implementation, so the
  tint glyph (`font_engine`) and the icons (`display_manager`) moved
  without a pixel changing, and a 2x2 blit is one router call in the
  failure counters instead of two. Backends answer the op in one of three
  ways, all three pinned by the host suite: implement it (ST7796S), export
  the `HAL_ERR_DEV` stub (MAX7219 and remote -- there is no colour panel to
  paint), or accept and discard (the headless mock, which is what lets the
  drawing layers run with no panel attached). A table that leaves the member
  `NULL` (the custom SDK table, whose frozen driver struct has no rect
  member) is a supported fourth case, not a hole: `hal_gfx` resolves
  `HAL_Display_HasBlitRect()` **once** in `HAL_GFX_Init()` and takes its row
  path instead, so the pixels are identical and nothing counts as a failure
  -- capability absence is never a bus fault, while a genuine `HAL_ERR_DEV`
  from an implemented op still counts. Panel recovery re-runs `HAL_GFX_Init()`
  and re-resolves. Costs and checks: [hal.md](hal.md) section 6, "Rect blit".

- **Safe mode (`BOOT_FLAG_SAFE_MODE`) is currently unreachable dead
  code** (CR S3, documented 2026-11-18). No firmware path sets the flag:
  `main.c` calls `boot_manager_init(0)`, `read_pending_boot_request()`
  can only return `BOOT_FLAG_FACTORY_RESET`, and `app_main()` never
  gates service startup on it. If the mode is ever wired up,
  `event_dispatch_task` must be started **before** the safe-mode early
  return in `core_os_start()`: `core_os_init()` already started the 1 Hz
  heartbeat timer before that check, and every service in `app_main()`
  still starts and publishes. With no dispatcher, the 32-slot event bus
  fills and the evict-oldest path silently drops events -- exactly the
  CR #1 class of bug -- while `core1_task` never runs, so submitted
  frames never render. As of 2026-12-07 the safe-mode early return reports
  `ESP_OK` (a deliberate skip, not a failure), so `boot_manager` still
  publishes its stage events; the ordering problem above is unchanged.

### 4.1 Time, Sync, and Prayer State Machine

The firmware operates on a resilient, always-on state machine that prioritizes keeping the correct time even if the network is offline. Implemented on branch `feat/time-state-machine`; see `STATUS.md` ("Phase 3 Additions") for the item-by-item status.

**Boot Sequence:**
1. `svc_time` reads the hardware RTC immediately. If valid, internal ESP32 time is set.
2. `svc_prayer_engine_service` calculates today's prayer times immediately based on the RTC time.
3. `svc_network` starts attempting to connect to Wi-Fi in the background (infinite retry).
4. If Wi-Fi connects, NTP syncs, updates the hardware RTC, and recalculates prayer times if the date shifted.

**Hourly Fallback (ESP32 Internal Clock Correction - No Wi-Fi Needed):**
- Once per clock hour — on the first `svc_time` tick of each clock hour, guarded by `s_last_hourly_correction_key = yyyymmddhh` — `svc_time` reads the hardware RTC.
- If the ESP32's internal clock has drifted from the RTC by more than **1 second**, the internal clock snaps to the RTC time via `settimeofday()`. (The DS3231SN RTC is rated ±2 ppm -- about 63 s per year worst case; the DS3231M grade is ±5 ppm, about 158 s/year -- while the ESP32's internal oscillator drifts by seconds per day. `hardware.md` §7 keeps the BOM distinction.)
- The trigger is edge-detection on the clock hour, not an exact-`XX:00:00` match, so a tick that lands a second or two late still fires exactly once. If the RTC read fails or returns an invalid timestamp, the check is skipped (logged at DEBUG) and the system clock is left unchanged.

**23:00 Daily Sync (RTC Drift Correction - Wi-Fi Needed):**
- At the first `svc_time` tick of 23:00 local time (guarded by `s_last_daily_sync_date = yyyymmdd`), `svc_time` triggers a one-shot NTP sync **if** Wi-Fi is connected, to correct the hardware RTC. Wi-Fi state is tracked from `EVENT_NETWORK_CONNECTED` / `EVENT_NETWORK_DISCONNECTED` — `svc_time` does not call `svc_network` directly (Constitution §10).
- The sync runs in a dedicated `daily_sync_task` so the 1 Hz `svc_time` worker tick keeps running during the up-to-10 s NTP block.
- If Wi-Fi is offline, the sync is skipped (no retry). If the sync fails, no backoff is scheduled — the next attempt is tomorrow at 23:00. The clock continues relying on the RTC, and the RTC relies on its own extreme accuracy until the next successful sync.

**Sync Telemetry (Last Known Good State):**
- Every time an NTP sync succeeds and the hardware RTC is updated, `svc_time` records the exact Unix Epoch timestamp (`time_t`) of that success in NVS (key `last_sync_utc`). 
- **This timestamp is strictly stored in UTC**, not local time. This ensures it remains accurate across DST shifts or timezone changes.
- If the 23:00 sync fails (no Wi-Fi, no internet, or NTP server unreachable), the system does **not** overwrite this timestamp.
- The web UI / config portal can read this timestamp via `svc_time_get_last_sync_time()`. The UI is responsible for converting this UTC timestamp to the user's local time. If the last sync was more than 24 hours ago, the UI should display a warning (e.g., "Warning: Clock has not synced in X days. Check Wi-Fi connection.").

**RTC Trust Policy (PR 5.5b):**

- `svc_time` reads the RTC even when the oscillator-stop flag (OSF) is set, so the UI has a value to display (`--:--` if untrusted).
- `svc_time_snapshot_t.rtc_untrusted` is true if OSF is set OR the RTC year is strictly less than the firmware build year (parsed from the `__DATE__` compile-time macro).
- `svc_prayer_engine_service` refuses to publish prayer times while `rtc_untrusted` is true.
- The UI shows a "Starting..." splash on boot, `--:--` for an untrusted RTC, and a two-line "Time invalid / Check internet" banner after 60 seconds (so normal WiFi+NTP boots don't flash it).
- Once NTP syncs, `rtc_untrusted` is cleared and the display switches to the clock.

**00:00 to 00:01 Midnight Rollover:**
- When the local date changes, `svc_time` publishes `EVENT_TIME_DATE_CHANGED`. The same event is also published on a DST / UTC-offset change (see `check_and_publish_date_change()` in `svc_time.c`).
- `svc_prayer_engine_service` distinguishes the two cases by comparing the cache's `tz_offset_minutes` field:
  - **Pure date rollover** — the service sets `s_date_changed_pending` on the first tick of 00:00 and recalculates on the first tick where the local clock is past 00:00. This is the intended one-minute settling window before the new day's prayer times are computed.
  - **DST / UTC-offset change** — the service recalculates immediately; no delay.
  - **Successful NTP sync** (`EVENT_TIME_UPDATE`) — recalculates immediately and clears any pending date-change deferral.

> **Living Document Note:** 
> This state machine is a continuous evolution process. As we discover more efficient, robust, or fool-proof sequences (e.g., handling extreme edge cases, optimizing power consumption, or improving network fallback), this section will be updated. 
> 
> **Workflow Rule:** Any modification to this sequence requires a dedicated Git branch (e.g., `feat/time-logic-update`), a code review, and an update to this exact document in the *same* PR. Never commit changes to this logic directly to `main`.

### 4.2 Prayer times: three-tier model

The prayer-times pipeline has three layers of user-visible time
(astronomical / adhan / jamat) plus auxiliary and Ramadan endpoints.
The full model — concepts, jamat anchors, seasonal offsets, rounding,
presets, tomorrow's jamat, and the pre-5.1a migration path — is in
[prayer-times-model.md](prayer-times-model.md). This section is only
the pointer; the domain model lives there.

**City presets (2026-11-22).** A preset is data, not an algorithm: the
nine-city `k_city_presets[]` table in `svc_config.c` maps a preset id to
latitude, longitude, POSIX timezone, method, high-latitude rule, madhab and
Hijri options. `svc_config_apply_preset()` copies those fields into the
config (seeding `location_name` only when it is empty), persists them to NVS
and never stores the preset id itself, so a preset is a one-shot seed rather
than a mode the device stays in. It deliberately does not touch `jamat[]`,
`season`, adhan offsets or display preferences, which keeps congregational
times mosque-specific. `set_defaults()` applies preset 0 (Horsham, UK), so an
NVS-erased board is location-valid at first boot. `POST /api/config/preset`
applies a preset and its timezone at runtime; `www/index.html` mirrors the
same table so the "Quick Setup: Select Your City" dropdown can fill the form
without a round trip, and the dropdown's value is an index only — nothing
about the selection is persisted. Domain detail:
[prayer-times-model.md](prayer-times-model.md) §5.

### 4.3 WiFi provisioning mode (CR #2 recovery path, unified by CR #4)

A clock whose saved Wi-Fi credentials stop working used to retry forever, with
no way back in short of a USB reflash. `svc_network` now detects a credential
lockout and raises an **in-place** provisioning AP (no reboot) that an installer
can join to correct the credentials. CR #4 unified that AP with the
first-boot/unconfigured AP: one SSID (`ChronoLink-<MAC4>`), the same WPA2-PSK
settings and the same freshly generated passphrase in both cases, so nothing
over the air reveals which scenario is running. The full design -- rejected
alternatives, review history, verification checklist -- is in
[sessions/cr2-wifi-lockout-design.md](sessions/cr2-wifi-lockout-design.md).
This section records the shape and the invariants that must survive
refactoring.

```mermaid
flowchart TB
    START[NOT_STARTED] -->|"svc_network_start: no or empty credentials"| SETUP["AP_UP (WPA2-PSK, ChronoLink-MAC4)"]
    START -->|"svc_network_start: has credentials"| STA[STA_CONNECT]
    STA -->|GOT_IP| CONNECTED[CONNECTED]
    STA -->|"auth-class reason: 202/15/204/2/205"| RETRYA["RETRY, auth++ total++"]
    STA -->|"any other reason"| RETRYO["RETRY, auth = 0 total++"]
    RETRYA -->|"auth < 5 and total < 24: backoff 1 s to 30 s"| STA
    RETRYO -->|"total < 24: backoff 1 s to 30 s"| STA
    RETRYA -->|"auth >= 5: 250 ms trigger"| RECOVERY["AP_UP (WPA2-PSK, ChronoLink-MAC4)"]
    RETRYO -->|"total >= 24: 250 ms trigger"| RECOVERY
    SETUP -->|"idle 15 min OR absolute 30 min, no credentials"| REBOOT["esp_restart()"]
    REBOOT -->|"clean boot: first-boot SETUP path, new passphrase"| SETUP
    SETUP -->|"idle 15 min OR absolute 30 min, credentials stored"| HOLDDOWN["link down 10 min (counters frozen)"]
    HOLDDOWN -->|"re-entry worker: stop then start (STA branch)"| STA
    RECOVERY -->|"idle 15 min OR absolute 30 min"| EXIT["stop then start; arm 10 min cooldown"]
    EXIT -->|STA_CONNECT| STA
```

Because CR #4 gives both entry paths one identity, `SETUP` and `RECOVERY` are
the same AP on the air and in the UI. They differ in how the exit resolves, not
in whether one exists: since Setup-AP timeout parity both nodes arm the same
`arm_ap_timeout()` bounds (15 min idle / 30 min absolute), and `RECOVERY` exits
to `STA_CONNECT` with the possibly corrected credentials plus the 10 min
cooldown, while `SETUP` — which has no credentials to return to — holds the link
down for the same `SVC_NETWORK_COOLDOWN_US` (10 min, both failure counters
frozen) when credentials were stored during the session (the portal's
`/api/wifi`), and is then handed to STA by the `s_setup_reentry_timer` worker
through `svc_network_stop()` + `svc_network_start()`. Calling
`svc_network_start()` directly on that exit would re-raise the AP on the spot
(the empty-SSID branch), i.e. an entry/exit loop, so re-entry is deferred to the
timer; a stray `start()` during the cooldown defers the same way.
A `SETUP` exit with **still no credentials stored** does not cycle the link in
place at all: `recovery_exit_worker()` calls `esp_restart()` instead (2026-12-26).
The in-place `stop()` + `start()` cycle runs the full `esp_wifi_stop()` /
`esp_wifi_deinit()` / `esp_wifi_init()` teardown each time, and after a few
cycles the driver's event-buffer allocation fails (`alloc eb len=752 type=4
fail`) and the WiFi task dereferences the NULL it was handed: `LoadProhibited`.
A clean boot rebuilds the driver from an unfragmented heap and lands on the
first-boot `SETUP` path -- which is untouched -- with a rotated passphrase.
Power-cycling clears all of the rest, because no recovery state is persisted.

`AP_UP` covers both "no credentials at boot" and "an empty SSID stored" -- an
empty SSID can never associate, so `svc_network_start()` treats it as
unconfigured instead of burning the STA ladder on a guaranteed failure. Both
lockout triggers share one entry helper, `arm_recovery_entry()`: the AP sits
after `RETRY` and before `CONNECTED`, is entered from `RETRY` when either
streak reaches its threshold (5 auth-class, or 24 of any reason), and returns
through `svc_network_stop()` then `svc_network_start()` to `STA_CONNECT`,
never straight to `CONNECTED`.

**Thresholds and windows.** Plain `#define`s in `svc_network.c` (the same
precedent as `SVC_NETWORK_BACKOFF_MAX_MS`), not Kconfig entries:

| Constant | Value | Meaning |
|---|---|---|
| `SVC_NETWORK_AUTH_FAIL_THRESHOLD` | 5 | consecutive auth-class failures that trigger recovery |
| `SVC_NETWORK_UNREACHABLE_FAIL_THRESHOLD` | 24 | consecutive failures of **any** reason that trigger recovery (slow path) |
| `SVC_NETWORK_RECOVERY_IDLE_WINDOW_US` | 15 min | exit after 15 min with no exempted HTTP request |
| `SVC_NETWORK_RECOVERY_ABSOLUTE_CAP_US` | 30 min | hard exit regardless of activity |
| `SVC_NETWORK_COOLDOWN_US` | 10 min | after exit, window in which auth failures are not counted; for a Setup AP exit it is also the deterministic link-down delay before re-entry |
| entry-trigger one-shot | 250 ms | delay before the entry worker is spawned |

**Reason whitelist.** Only these `WIFI_EVENT_STA_DISCONNECTED` reasons count
toward the streak:

| Reason | Name |
|---|---|
| 202 | `WIFI_REASON_AUTH_FAIL` |
| 15 | `WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT` |
| 205 | `WIFI_REASON_CONNECTION_FAIL` |
| 204 | `WIFI_REASON_HANDSHAKE_TIMEOUT` |
| 2 | `WIFI_REASON_AUTH_EXPIRE` |

Every other reason resets the auth streak to 0 and reconnects as before (PR
#157: it also advances the any-reason counter described below).
`205 CONNECTION_FAIL` is in the whitelist: it is emitted when the AP was seen
but the association or handshake was rejected, which is how some routers
answer a wrong password. While it was excluded it reset the streak, so a run
that mixed `15`/`202` with `205` never reached the threshold and a pure-`205`
wrong password only ever hit the slow path.
**#131 R1 is preserved for the credentials question:** the deliberate
exclusions are `200 BEACON_TIMEOUT`, `201 NO_AP_FOUND` and
`212 NO_AP_FOUND_IN_RSSI_THRESHOLD` -- the "router is down or out of range"
signatures -- so that case is never *classified* as wrong credentials and STA
keeps being retried first, with the any-reason slow path as its bounded
backstop. `210`/`211` (WPA3-only security mismatch) are deliberately
deferred to a follow-up.

**Slow path (PR #157).** The auth streak alone left a configured clock
stranded whenever the failure was not a credential rejection: a driver that
keeps failing to come up, an AP that answers `NO_AP_FOUND` forever, or one
that is simply out of range all produced infinite STA retries with no way back
in. A second counter, `s_consecutive_fail`, now counts consecutive
`STA_DISCONNECTED` events of **any** reason under the same guard; at
`SVC_NETWORK_UNREACHABLE_FAIL_THRESHOLD` (24, roughly 10 min at the capped 30 s
backoff) it enters recovery through the same `arm_recovery_entry()`. Both
triggers therefore obey the same rules: nothing is counted while
`recovery_guards_active()` (cooldown or recovery up), the 250 ms one-shot is
the only spawn path, and `IP_EVENT_STA_GOT_IP` clears both counters.

**Cold-boot bring-up failure (PR #157).** `svc_network_start()` returning
`ESP_FAIL` from a cold boot (setup AP, or the STA `esp_wifi_set_mode` /
`_set_config` / `_start` sequence) now arms the bring-up retry ladder instead
of leaving the clock with no link and no AP. The failure path leaves the
service stoppable (`s_started = true`, the same partial-failure contract the
setup AP already used) so the retry worker's `stop()` can deinitialise the
driver before `start()` runs again; without that the retry would die on
`esp_wifi_init()`'s `ESP_ERR_WIFI_INIT_STATE` forever.

**Where the pieces live:**

- `svc_network.c` -- reason classification, the two streak counters, the
  single guarded entry helper `arm_recovery_entry()` (both triggers use it),
  the entry, exit, bring-up-retry and setup-re-entry workers, the five timers
  (entry trigger, idle/absolute timeout, bring-up retry, cooldown, setup
  re-entry), `arm_ap_timeout()` (arms the shared 15 min idle / 30 min absolute
  one-shot, called by the lockout entry worker and by `start_ap_mode()` for
  `AP_MODE_SETUP`, so both APs carry the same bounds), the bring-up retry
  ladder (1 s -> 30 s, never gives up; also armed from a cold-boot bring-up
  failure), the unified identity (`generate_ap_identity()`, `s_ap_ssid` /
  `s_ap_pass` under `s_ap_identity_lock`, called by `start_ap_mode()` for both
  `AP_MODE_SETUP` and `AP_MODE_RECOVERY`), and the accessors
  `svc_network_is_ap_mode()`, `svc_network_get_ap_ssid()`,
  `svc_network_get_ap_passphrase()`,
  `svc_network_touch_provisioning_idle_timeout()`.
- `svc_http.c` -- the static `provisioning_exempt()`, called first from
  `require_auth()`. While the provisioning AP is up it accepts
  `/api/wifi`, `/api/config`, `/api/timetable` and `/api/reboot` without the
  `X-Chronolink-Auth` token. On those paths a non-GET request (`POST`,
  `DELETE`) must also carry `Content-Type: application/json` (strict; an HTML
  `<form>` cannot produce it, so form-based CSRF stays blocked), and it then
  touches the idle timer; GET is exempt from that requirement because a GET
  must be side-effect free and browsers never attach a content-type to one.
  Every write outside that list keeps the token -- in particular `/api/ota`,
  `/api/factory-reset`, `/api/config/preset` and `/api/timetable/regenerate`
  (the last two because `uri_path_equals()` matches a full path, not a
  sub-path).
- OOBE captive portal (2026-12-26) -- **AP mode only**, two halves that must
  stay together. `svc_network`'s `captive_dns.c` (private header beside it,
  not in the public API) owns a UDP/53 task that answers every A-record query
  with the AP's own IPv4 address (read from the AP netif at entry), so the OS
  probe hostnames resolve to the device; it is started in `start_ap_mode()`
  for both entry paths and stopped in `svc_network_stop()`, the only teardown
  path, so it can never outlive the AP. `svc_http.c` registers one handler for
  the probe URIs (`/generate_204`, `/gen_204`, `/hotspot-detect.html`,
  `/library/test/success.html`, `/connecttest.txt`, `/ncsi.txt`, `/redirect`)
  that answers `302 Found` + `Location: http://192.168.4.1/` with a small HTML
  body (iOS only treats a probe answer as a portal if it carries content),
  plus the httpd **404 error handler** as the catch-all for any other
  unmatched GET. Both halves gate on `svc_network_is_ap_mode()`; in STA mode
  each probe URI returns the stock 404 and closes the socket exactly as an
  unregistered path would, and the error handler falls through to the stock
  404 page. The catch-all costs no `max_uri_handlers` slot and
  `uri_match_fn` stays `NULL`, so matching for the existing routes is
  unchanged.
- Setup page delivery and link latency (2026-12-26,
  `fix/web-throughput-gzip`) -- `GET /` serves `www/index.html` in two forms:
  the committed raw array (`src/index_html.c`, 94 763 B) and a gzip array
  (24 681 B, 26.0 %) that `tools/gzip_index.py` writes into the component
  build directory at CMake configure time (never committed, so it cannot go
  stale; a `file(GLOB ... CONFIGURE_DEPENDS)` on the page and the script
  re-runs the configure when either changes). `get_html_handler()` chooses
  gzip on an `Accept-Encoding: gzip` substring, sends `Vary: Accept-Encoding`
  and an `ETag` per form, and answers a matching `If-None-Match` (exact or
  `*`) with `304 Not Modified`. Separately, modem sleep is off device-wide:
  `disable_wifi_power_save()` in `svc_network.c` calls
  `esp_wifi_set_ps(WIFI_PS_NONE)` after every successful `esp_wifi_start()`
  (AP and STA paths) -- this is a mains-powered wall clock, so link latency
  beats DTIM sleep. The STA config also sets `scan_method =
  WIFI_ALL_CHANNEL_SCAN` with `sort_method = WIFI_CONNECT_AP_BY_SIGNAL`: one
  SSID is broadcast by several mesh nodes, and the default fast scan ends at
  the first matching beacon, so the station used to associate to whichever node
  answered first instead of the strongest (no `threshold.rssi` floor -- a weak
  link is better than no link). The GOT_IP handler logs the node it landed on:
  `AP BSSID <mac> rssi <n> dBm channel <c>`.
- Auth model to keep in mind while reading the two service bullets above:
  **reads are open, writes require auth.** No GET handler calls
  `require_auth()`, so `/`,
  `/api/config`, `/api/timetable`, `/api/prayers` and `/debug/ntp` answer
  without the token in every mode, not just in AP mode. The method guard in
  `provisioning_exempt()` is defensive only -- it stops a future GET handler on
  one of the four exempt paths from inheriting a content-type requirement and
  locking browsers out of reading.
  **The one unauthenticated write** is `POST /debug/panel` (the panel bring-up
  harness, `CHRONOLINK_TEST_HOOKS` builds only -- `single_mcu_test` and
  `single_mcu_rig_test`): it calls no `require_auth()`, because the rig test
  image prints no token and the harness has to be usable straight after a flash
  on a closed LAN. That is the same reason `/debug/ntp` is open, and it carries
  the same condition: the route, the handler and the string are absent from
  every production image (`[env:single_mcu]` and `[env:single_mcu_rig]` do not
  define the macro; `firmware-ci.yml` greps the production ELF for both
  strings). See [bringup.md](bringup.md), "Panel bring-up diagnostics".
- API tokens are 16 hex characters (64-bit). This is typeable in debug mode
  while providing adequate security for local admin operations: the threat
  here is a drive-by CSRF or someone on the mosque WiFi, and that network is
  already gated by its WPA2 password. The token is a check on who is asking,
  not a defence against an attacker holding the passphrase or physical
  access. A device that holds a token of any other length (the 64-char token
  an older image wrote) discards it and generates a fresh one at boot, which
  is why the length can be changed without a migration step.
- `ui_producer.c` -- one provisioning screen (SSID + passphrase), keyed on
  `svc_network_is_ap_mode()` alone. There is no second predicate any more,
  because both entry paths share one identity. The same file owns the panel's two
  pages (Slice 1 + Slice 2c): the clock face with its lamp badge and corner SET
  button, and a CONTROL page with six hit-tested buttons (lamp mode, lamp
  brightness −/+, lamp cycle, backlight AUTO, BACK)
  (`Architecture.md` §4 above, `night-lamp-design.md` §3.1).

**Security invariants (must survive refactoring).** Copied verbatim from
[sessions/cr2-wifi-lockout-design.md](sessions/cr2-wifi-lockout-design.md)
section 5.

**Invariant 1 (rewritten by CR #4) — the auth exemption keys on AP mode, and
only because every provisioning AP is WPA2-PSK.**
`provisioning_exempt()` (in `svc_http.c`) branches on
`svc_network_is_ap_mode()`. That is sound *only* while both entry paths raise
the same SSID (`ChronoLink-<MAC4>`) with `WIFI_AUTH_WPA2_PSK` and a per-entry
random passphrase shown only on the device panel, so joining it proves physical
possession. Never revert an AP to `WIFI_AUTH_OPEN`, and never give the setup
path a separate (open) identity: either change makes the exemption
unauthenticated. The pre-CR #4 form of this invariant ("never key on
`is_ap_mode()`; the setup AP is open") is obsolete, and the corresponding code
comment was rewritten in the same change.

**Invariant 2 — `s_recovery_mode` cleared first, set last.**
`s_recovery_mode` is cleared inside `svc_network_stop()`, **under the AP
identity mutex (`s_ap_identity_lock`), before any teardown begins**, together
with `s_ap_ssid` / `s_ap_pass`. It is set inside `start_ap_mode()`, **under the
same mutex, only after the AP is confirmed up** (i.e. after
`esp_wifi_start()` returned `ESP_OK` and `s_ap_mode` is about to be set true).
This keeps the recovery idle timeout and the exit worker consistent at both
edges. The httpd predicate no longer depends on it: since CR #4 it keys on
`s_ap_mode`, which `stop()` clears later on purpose (the AP is still
WPA2-protected while it is being torn down).

**Invariant 3 — `s_recovery_active` must never be held across a
`svc_network_start()` call.**
`s_recovery_active` exists only to suppress the auth-failure counter during
teardown. It is set true immediately before `svc_network_stop()` and cleared
immediately after `svc_network_stop()` returns, before `svc_network_start()` is
called. If it were held across `svc_network_start()`, the first
`STA_DISCONNECTED` after start would be swallowed (E4), the reconnect timer
would never arm, and the device would sit idle forever.

**CR #4 note — why the widened exemption is safe, and what it does not cover.**
During AP mode, all commissioning endpoints are exempt from API token auth.
This is secure because the AP is WPA2-protected (proving physical presence)
and isolated from the internet. Two limits belong with that statement. First,
"writes" is load-bearing: the exemption only ever decides write traffic today,
because no GET handler calls `require_auth()` at all -- reads are open in every
mode, so `/api/config`, `/api/timetable`, `/api/prayers`, `/` and `/debug/ntp`
need neither the AP nor the token. Second, the content-type gate covers non-GET
methods only, since a GET must be side-effect free and carries no CSRF surface.
The method guard exists so those two facts cannot change by accident.

---

## 5. Known deviations from the rules

These exist in the code today. They are documented here so nobody
mistakes them for intended design. Each has an entry in
[STATUS.md](STATUS.md).

**Type** column: `Dev` = genuine deviation to be fixed. `Exc` =
accepted exception, written into the Constitution and expected to
stay.

| Type | Deviation | Where | Intended fix / rationale |
|---|---|---|---|
| Dev | Kernel calls a service (`display_manager`) | `core_os.c` | Have `display_manager` register itself with the kernel, or start it from `app_main` |
| Dev | The app band calls the HAL directly, bypassing HIL | `display_manager` calls `HAL_GFX_*` / `HAL_Display_*`; `ui_lvgl` calls `HAL_Display_BlitRect()` and `HAL_Display_GetWidth/Height/HasBlitRect()` | Route through a HIL graphics adapter, or formally allow the app band to use the display HAL. `components/hil/include/display_api.h` has no rect-blit adapter, so the LVGL port inherits the same deviation the legacy pump has; it is one row, not a second problem |
| Dev | `hal_gfx` (drawing primitives) lives in the HAL | `chronolink_hal/src/hal_gfx.c` | Move to its own graphics component above the HAL |
| Exc | `boot_manager` calls `HAL_Init()` | `boot_manager.c` | Accepted exception; provisioning step only. The BOOT-pin read that used to be here was removed in `refactor/remove-boot-button` |
| Dev | HAL read pin settings from `main/Kconfig.projbuild` | `board_pins.h` used `CONFIG_BOARD_*` | **Closed 2026-12-14**: the Kconfig pin menu and `PDL_PIN_I2C_SCL/_SDA` were deleted and the pins resolved from the board headers selected by `-D BOARD_*`. Ownership rule: [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md) section 3 |
| Dev | `chronolink_driver_sdk` includes HAL headers privately | its `CMakeLists.txt` | Extract shared types into a small common component |

---

## 6. How to add things

- **A new display panel** - implement a `display_backend_ops_t`, export
  `HAL_DISPLAY_<NAME>_OPS`, add a Kconfig choice and one line in
  `hal_display_select_ops()`. Details in [hal.md](hal.md) section 6.
  The table's appended members are optional in the ABI sense (a designated
  initializer may omit them) and omitting `blit_rect` is not a fault: set it
  to a real implementation if the panel can stream a dense rectangle,
  otherwise to a stub that returns `HAL_ERR_DEV` -- or, if the backend is a
  headless sink, to one that returns `HAL_OK` and draws nothing. Omitting it
  entirely is allowed too: `HAL_Display_HasBlitRect()` then reports false and
  `hal_gfx` takes its row path from `HAL_GFX_Init()` on, so dense blits cost
  h address windows instead of one -- but never a failure tick.
- **A new board** - add `pdl_pins_<board>.h` (pins + `PDL_HAS_*` + identity +
  golden asserts), a dispatcher `#elif` in `pdl_pins.h`, a `PDL_BOARD_<ENUM>`
  value in `pdl_board.h`, and the PlatformIO env(s) extending the V4 ones with
  `build_unflags = -D BOARD_V4`. Never a Kconfig entry. Full steps, pitfalls and
  verification: [boards.md](boards.md).
- **A new sensor** - implement a `hal_sensor_driver_t`, add a `PDL_HAS_SENSOR_*`
  capability flag to each board header (`pdl_pins_v4.h`, `pdl_pins_es3c40p.h`,
  ...), register it in `hal_init.c` under that flag.
- **A new service** - new component; depend on `hil` (not
  `chronolink_hal`); talk to other services through the event bus.
      Prefix the component name with `svc_` (e.g. `svc_config`,
      `svc_prayer_engine`). See `components/README.md` for the full
      component-to-layer mapping.
- **A new HIL adapter** - a thin `bool`-returning wrapper over the HAL.
  Add hardware logic to the HAL first, then wrap it here.
- **A new pin, a new setting, or a new feature switch** - read
  [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md) before writing the code and
  follow its checklist: classify the value (runtime setting / build-time choice
  / fixed board fact), name the intent source, the resolution point and every
  consumer, and state the effective value before and after. A pin also needs the
  KiCad pinout checked -- a Kconfig default that agrees with the header is not
  evidence that either is right.
