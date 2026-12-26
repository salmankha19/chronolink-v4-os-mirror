# Roadmap

Forward-looking view of ChronoLink V4 OS: where the firmware stands today
and how the remaining work is sequenced. This document is deliberately
short -- it is a map, not a specification. `STATUS.md` remains the
authoritative record of what is implemented, stubbed or planned at the
current commit and wins wherever the two disagree; `ROADMAP.md` exists so a
reader (or a fresh session) can orient without reading the whole history or
inferring intent from `STATUS.md` fragments. Phases are ordered by
dependency, not by promise of a date.

This document is the forward plan. Work that was consciously **postponed** --
with the reason, the evidence and what would unblock it -- is registered in
[DEFERRED_WORK.md](DEFERRED_WORK.md); the roadmap plans, that register records
what was set aside and why.

---

## Current state (2026-12-01)

| Area | State |
|---|---|
| Boot | Firmware boots on the ESP32-S3 devkit; every soft-fail behaves as documented (audio, RTC absent, sensor probes). |
| Network | WiFi station connects and gets an IP; on the guest network NTP is reachable and a sync completes. |
| Event bus | `event_dispatch_task` drains the kernel queue; `event_bus_subscribe()` fans out per type (16 subscriber slots since 2026-11-29, up from 8 which was already one short of the tree's 9 rules; 10 are live today). |
| `svc_time` | First event-bus subscriber. NTP syncs, the DS3231SN write path soft-fails on a bare devkit, POSIX TZ (default UK `GMT0BST,M3.5.0/1,M10.5.0`), 1 Hz tick on the snapshot, publishes `EVENT_TIME_UPDATE`. |
| `ui_producer` | 250 ms poll task on core 0; builds a single-string `dm_frame_t` (one `draw_text_scaled` for the clock, one for the 16-column lamp badge, one outline + one label for the corner SET button, up to two date lines, plus an optional 3-command red banner when RTC is untrusted) only when the rendered string changes. Also the first `EVENT_TOUCH_INPUT` consumer: Slice 1's lamp badge plus Slice 2c's two pages — the face's SET button opens a five-row CONTROL page (lamp mode, lamp brightness −/+, lamp cycle, backlight AUTO, BACK), all six hit-tested in display space. First frame (and any page switch) adds a clear. |
| `display_manager` | Frame queue. Frames dispatch at 1 Hz on the devkit -- verified on hardware against the PR 6 boot log. (The `display_manager_frames_dispatched()` counter was removed in #137a: it had no observer.) |
| Panel | None wired. The ST7796S HAL initialises, RDDID returns all-zero (non-fatal by design), frames write into the void: no crash, no log spam. |
| Touch | `svc_touch` polls the FT6336U at 50 Hz and publishes `EVENT_TOUCH_INPUT` (id 7) with matched DOWN/UP pairs, in **display-space** coordinates: `touch_rotation` (0..3 quarter turns clockwise), then `touch_mirror_x` / `touch_mirror_y`, then a clamp, all from `svc_config` (`GET`/`POST /api/config`, re-read once a second, default identity). `ui_producer` is its first consumer: since Slice 2c (2026-12-02) every DOWN is hit-tested against the page on screen (the face's SET corner, or one of the CONTROL page's six buttons), one action per tap with the 300 ms debounce. The Device tab of the portal has a matching **Touch Panel card** (`#touch_rotation`, `#touch_mirror_x`, `#touch_mirror_y`, Slice 2b, 2026-12-01), so the combination is tuned in a browser and applies in ~1 s. Hardware verification pending (coordinate frame, which rotation the fitted module needs, real `UP`, `MOVE` rate). |
| LCD backlight | `svc_backlight` (layer 5, 2026-12-01) owns two values: `backlight_percent` (0–100, NVS-persisted by `svc_config`, default 100) and `auto_brightness` (room-light mode). `svc_backlight_start()` applies the persisted level before returning, which is what keeps the panel out of the LEDC duty-0 window; `POST /api/config` writes the same value through `svc_backlight_set_percent()` and dims inside the request. **AUTO** (2026-12-01): one low-priority task samples the VEML7700 every 5 s, EMA-smooths it, maps lux → percent through a clamped log curve (`10 + 90·(log10(lux) − log10(1))/(log10(300) − log10(1))`, so 10 % at 1 lx, 46 % at 10 lx, 83 % at 100 lx, 100 % at 300 lx) and slews at ≤ 5 %/s with a 3 % deadband; switching auto off seeds the manual level from the duty on the pad, so nothing jumps. Portal: **Screen Brightness** card on the Device tab (slider + Auto checkbox; titled **Display Backlight** until the 2026-12-02 copy pass). Above 100 is rejected, never clamped; 0 is legal (dark panel, clock still runs). Still not implemented: `brightness_mode` presets, fades, the LCD night schedule. Panel dimming — and therefore the AUTO curve — unverified on hardware (5 kHz whine, curve below 10 %, VEML7700 lux scale). |
| Night lamp | `svc_led` Phase 1 + Phase 2 automation over `hal_ws2812b.c` (RMT) + `hil_nightlamp_*`: OFF/MANUAL/AUTO, one colour, Maghrib->sunrise with an 18:00–06:00 fallback, lux hysteresis + 5 s dwell, 500 ms fade, a user-editable 4-colour palette cycle (`led_palette[4]`, 1024 steps per `led_cycle_period_s` loop — default 3600 s, one frame every 3516 ms) and a 0–100 % linear brightness scale. Factory default OFF, so a fresh board still transmits no frame. Strip hardware verification pending. |
| CPU | Pinned at 240 MHz / 80 MHz APB (`sdkconfig.defaults`, 2026-11-29); no DFS. |
| CI | Two workflows, minutes-budgeted (free tier: 2,000 min/month). `firmware-ci` is **PR-only** (plus `workflow_dispatch`) and builds **only** `single_mcu`, path-filtered to `components/**`, `main/**`, `sdkconfig.defaults`, `platformio.ini`, `partitions.csv` and `.github/workflows/*`, with `~/.platformio` plus `.pio`/`managed_components` caches, a pinned `platformio==6.2.0`, a 20 min timeout and a zero-cost `strings`/`grep` guard that the production image contains no `/debug/ntp`. `host-tests` runs the g++ prayer/scheduler/jamat suite (seconds) only when its source trees change. The old `esp-idf-build` job (duplicate `idf.py` build of the same sources) and the two-env matrix are gone, so a PR costs one cached build instead of three; nothing uploads artifacts (release images are cut locally, see `FLASH.md`). |

Components that exist today: `boot_manager`, `core_os`, `event_bus`,
`chronolink_hal`, `hil`, `chronolink_driver_sdk`, `state_manager`,
`svc_network`, `svc_time`, `svc_config`, `svc_prayer_engine`,
`svc_prayer_engine_service`, `svc_timetable`, `svc_scheduler`,
`svc_http`, `svc_audio`, `svc_touch`, `svc_led`, `svc_backlight`, `remote_bridge`,
`display_manager`, `ui_producer`, `font_engine`, `font`, `audio_test`.
Phase 2 (prayer engine + scheduler) and Phase 4 are complete; Phase 3
(adhan playback) is implemented as v1, and Phase 10 (night lamp) has its
Phase 1, Phase 2 and Phase 3 shipped (gamma and hardware verification remain;
panel Slices 2a, 2b and 2c are in the tree).
Phase 5 (OTA pull-based) and
Phase 8 (polish) remain, with Phase 6 (DS3231SN INT wake),
Phase 7 (per-prayer DST offset) and Phase 9 (dynamic frequency scaling,
power management) listed as follow-ups.

**CPU frequency (2026-11-29).** `sdkconfig.defaults` pins the CPU at
**240 MHz** (`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y`,
`CONFIG_ESP32S3_DEFAULT_CPU_FREQ_240=y`) for bring-up, with
`CONFIG_PM_ENABLE` off, so the clock is fixed at 240 MHz / 80 MHz APB. That is
a deliberate bring-up setting, not a power decision: Phase 9 keeps 240 MHz as
the *ceiling* of the DFS window.

---

## Phase 1 — Make it visible (in progress)

Goal: pixels on a real ST7796S panel.

- Wire the panel to the devkit, or wait for the assembled PCB.
- Verify the frame path renders. No code change expected: the queue, the
  command set and the GFX path are already exercised end to end.
- Clock face design: PR 8 landed the scalable RGB565 font pipeline
  (`HAL_GFX_BlitScaled`, `FONT_FORMAT_RGB565` in `font_engine`,
  `DM_CMD_DRAW_TEXT_SCALED`, `FONT_UI_SANS` placeholder). Digit size
  and layout are panel-derived. Full-panel visual verification waits
  on the ST7796S panel being wired to the devkit, and on the real
  Inter SemiBold TTF replacing the placeholder.
- Deliverable: the wall clock shows `H:MM AM/PM` in a font readable from
  across the room.
- **PR 5.5 (Timetable) & 5.5b (RTC Trust UX) are complete:** The firmware
  now generates a full-year JSON timetable to `/storage`, supports uploading
  a mosque's custom timetable, and features a 3-state display (`Starting...`,
  `--:--` for untrusted time, and the clock) with a 60s warning banner.

Prerequisite PRs: none. All plumbing exists.

---

## Phase 2 — Prayer engine + scheduler

Goal: the clock knows what Fajr/Dhuhr/Asr/Maghrib/Isha are, for a given
location and method, and does something at each.

- `svc_prayer_engine` (new component): calculation for lat/lon, method
  (MWL / ISNA / Egyptian / Karachi / Umm al-Qura), Asr madhab (Standard /
  Hanafi).
- `svc_scheduler` (new component): fires events at prayer times, sunrise
  and sunset, and day rollover. *(Partially superseded by `svc_timetable`,
  which now generates the full year schedule ahead of time.)*
  **Done in PR 5.6** for the prayer times: a 1 Hz epoch poll publishes
  `EVENT_PRAYER_TIME_REACHED` once per prayer per day (adhan tier only --
  `PRAYER_KIND_JAMAT` is reserved). Sunrise / sunset / day rollover stay
  with `svc_time` + `svc_prayer_engine_service`. The decision logic is
  pure C (`scheduler_logic.c`) and unit-tested on the host in
  `prayer_host_tests/test_scheduler.cpp`. `EVENT_PRAYER_TIME_REACHED`
  currently has no wired consumer -- wiring is deferred to Phase 3
  audio; the intentional-deferral note is in `STATUS.md`
  (`svc_scheduler`).
- `svc_config` (new component): NVS-backed settings -- location, method,
  madhab, iqamah offsets, adhan mode, display preferences. *(Landed as PR 12;
  the schema is in `components/svc_config/include/svc_config.h`.)*
- Wire to the display: next prayer name and countdown on the face.
- Phase 2 prayer-times refinement (seasonal jamat, presets, tomorrow
  notification) is specified in [prayer-times-model.md](prayer-times-model.md).
- **Ramadan +120 UAQ Isha override** — Umm al-Qura Isha is +120 min on
  Ramadan dates. Shipped in #146 (algorithmic Kuwaiti-tabular offset via
  `hijri_offset_days`) and #147 (Umm al-Qura KSA bitmask via
  `hijri_calc_method`, with confirmed 1447/1448 AH windows and tabular
  fallback beyond 2076 CE). Covered by `test_hijri_calendar.cpp`.

---

## Phase 3 — Audio

Goal: the adhan plays at prayer time. **Implemented (v1).**

- `svc_audio` (new component): subscribes to `EVENT_PRAYER_TIME_REACHED`
  (adhan tier only), decodes `/storage/adhan.mp3` and feeds
  `audio_play_pcm()` in chunks. `adhan_mode` (OFF / FULL / SHORT) and
  `adhan_volume` are read live from `svc_config` on every playback;
  volume is software PCM attenuation below a per-board ceiling derived from
  the fitted amplifier strap (`AUDIO_VOLUME_MAX_Q15` in the audio HAL since
  2026-12-22; 19074 at 12 dB, 13503 at 15 dB), because the MAX98357A has no
  digital gain.
- Decoder: `chmorgan/esp-libhelix-mp3` ^1.0.3, declared in
  `components/svc_audio/idf_component.yml` and fetched by the ESP component
  manager (fixed-point Helix; no float in the playback path). I2S is
  initialised lazily per playback, so `HAL_Init()` no longer touches
  audio. Design and failure classes: `docs/audio-adhan-design.md`.
- Audio stays non-fatal: a missing asset, a dead amplifier or a corrupt
  file is logged (and published as `EVENT_AUDIO_ERROR`) and never stops
  the clock.
- **I2S plumbing split out (2026-12-23, branch `feat/audio-i2s-split`):** the
  generic part of the I2S TX channel — `I2S_NUM_0` master, 16-bit Philips mono,
  `HAL_AUDIO_CHUNK_SAMPLES` 1024 chunking, the 1000 ms write
  timeout, the cooperative stop flag, the disable-before-delete teardown and
  the single-enable start — now lives in the board-agnostic
  `components/chronolink_hal/src/hal_audio_i2s.c` + `include/hal_audio_i2s.h`.
  The helper includes no board header, holds no chip logic and takes the three
  clock/data pins, **`mclk_pin`** and the sample rate from
  `hal_audio_i2s_cfg_t`; `hal_audio_max98357a.c` keeps
  the part (SD_MODE gate + tON guard, Q15 ceiling, the 44.1 kHz rate, the
  bring-up/teardown order). `mclk_pin` is in the cfg because "no MCLK" is the
  MAX98357A's fact, not a generic one: that driver passes `I2S_GPIO_UNUSED`
  explicitly, the ES8311 will pass GPIO4. Move: the nine public `HAL_Audio_*`
  symbols and the serial-log lines are unchanged (V4 behaviour identical; the
  only API change is the new cfg field). Reason: the next backend needs the
  same plumbing.
- **Audio ops vtable + backend selector (2026-12-23, branch
  `feat/audio-ops-vtable`):** `hal_audio.h` gains the coarse contract
  `hal_audio_ops_t` (`name`, `output_start`, `output_stop`, `play`,
  `set_volume`, `apply_volume` -- Init / Deinit / AmpSetEnabled stay public HAL
  functions, not verbs, and the `stop` slot was removed later on the branch
  because nothing called it; `apply_volume` was removed on 2026-12-24 with the
  volume folded into `play()`, so the table is four verbs -- see the
  `refactor/audio-volume-into-play` entry in [STATUS.md](STATUS.md)) plus
  `hal_audio_get_ops()`. New
  `hal_audio_selector.c` is the only file that names a backend table and
  `#error`s unless exactly one `PDL_AUDIO_BACKEND_*` is defined (a board-header
  fact: `PDL_AUDIO_BACKEND_MAX98357A` on V4, `PDL_AUDIO_BACKEND_NONE` on the
  rig -- no Kconfig entry, no build flag). `hal_audio_max98357a.c` is V4-only
  hardware: the whole file is behind `#if defined(PDL_AUDIO_BACKEND_MAX98357A)`
  and its ops table points straight at the public `HAL_Audio_*` symbols. New
  `hal_audio_none.c` (`.name = "NONE"`) returns `HAL_ERR_DEV` from every verb --
  one WARN on `output_start()` only -- and exports that table only (the three
  `HAL_Audio_*` stubs went with the dead HIL wrappers). `audio_api.c` calls
  `hal_audio_get_ops()->verb()` directly; `audio_test.c` goes through the HIL.
  The HIL wrappers `audio_init()` / `audio_deinit()` / `audio_amp_set_enabled()`
  had zero callers and were deleted. Host suite retargeted (120 checks, 0
  failures; 138 since the 2026-12-24 volume-into-play change, which also made
  `play()` refuse rather than emit unattenuated samples). V4 behaviour
  unchanged. The HAL abort path
  (`HAL_Audio_Stop()` -> `hal_audio_i2s_request_stop()`) is still uncalled:
  DEFERRED_WORK A7.

### Phase 3 follow-ups (in this order)

- **A. Backend selection — landed 2026-12-23 (`feat/audio-ops-vtable`).**
  `PDL_AUDIO_BACKEND_*` is a board-header fact (exactly one per board:
  `PDL_AUDIO_BACKEND_MAX98357A` on V4, `PDL_AUDIO_BACKEND_NONE` on the rig);
  `hal_audio_selector.c` returns the const `hal_audio_ops_t` table for it
  through `hal_audio_get_ops()`, and `hal_audio_max98357a.c` is gated on its
  backend macro. The slot for a real second backend therefore exists: one new
  term in the selector's count check, one extern, one `#elif` branch.
- **B. ES8311 backend — landed 2026-12-24 (`feat/audio-es8311-backend`);
  vendor codec stack adopted 2026-12-26
  (`feat/audio-es8311-rig-clean`).** The rig's chain is ES8311 (codec,
  I2C 0x18 on the shared bus) → analog → FM8002E amplifier.
  `hal_audio_es8311.c` implements the four-verb table (hardware volume in DAC
  register `0x32`, `play()` passes the samples through untouched), the chip-id
  probe (`0xFD`/`0xFE` before any write), the FM8002E gate
  (`PDL_PIN_AUDIO_AMP_EN`, ACTIVE LOW, `T_D` ≥ 100 ms) and its OWN I2S channel
  (MONO slots, 44.1 kHz, MCLK = 256 × fs). The codec's register sequence is no
  longer written in this tree: since 2026-12-26 it is the vendor
  `espressif/esp_codec_dev` stack (`components/chronolink_hal/idf_component.yml`,
  resolved 1.6.2 in `dependencies.lock`), reached through a local
  `audio_codec_ctrl_if_t` adapter over `HAL_I2C_Read()` / `HAL_I2C_Write()`. The
  hand-rolled register table (clock manager `0x01-0x08`, `0x09` = `0x0C`,
  `0x34` DRC_EN = 0, the `0xB7` ceiling) is gone with it, and the rig no longer
  calls `hal_audio_i2s.c` — the V4 MAX98357A backend still does, unchanged.
  `PDL_AUDIO_BACKEND_ES8311` replaced the rig's
  `PDL_AUDIO_BACKEND_NONE` in `pdl_pins_es3c40p.h`, `PDL_PIN_I2S_MCLK` (4) and
  `PDL_PIN_AUDIO_AMP_EN` (1) landed with the driver, and `hal_audio_none.c` was
  deleted (no board selected it). The host suite gained an I2C seam, an
  `esp_codec_dev` stand-in and the ES8311 check set (295 checks). The original
  scope note, kept for its facts: the codec's own table and register init over
  the existing I2C HAL, the MCLK pin already a cfg field (`mclk_pin`, the rig
  table's GPIO4 entry), and the rule that a codec needing a different slot
  format or a second data line gets a cfg field — never an `#if` inside the
  helper (the vendor stack's own `tx_handle` channel is that field taken to its
  conclusion).
  - **Prerequisites (bench, before any code).** Confirm the **U6 marking** —
    the schematic says **SC8002B**, the manual and the wiki say **FM8002E**
    (different parts, different power ratings; every amp number recorded is the
    FM8002E's); and read the **speaker impedance on JP3** (4 ohm -> 1.6 W,
    8 ohm -> 1.1 W **at 1 % THD** — the manual's 2 W / 1.5 W are the near-10 %
    figures). The **ES8311 full-scale output** is now sourced: **AVDD /
    3.3 Vrms -> 1.0 Vrms**, with the per-pin-vs-differential ambiguity still
    open and worth a scope check. A **PROVISIONAL** ceiling exists for planning
    only — since 2026-12-26 it is the vendor `hw_gain` term (`pa_voltage`
    5.0 V / `codec_dac_voltage` 3.3 V = +3.6 dB, `0x32` = `0xC6` at 100 %),
    which superseded the hand-derived -4.0 dB / `0xB7`; it is an assumption
    set, not a closure, and must be relaxed after measurement. Facts and
    sources: [hardware.md](hardware.md) §2.3.
  - **FM8002E timing, and pop control by sequencing.** `T_D` = **100 ms**
    wake-up from `/SHUTDOWN` low (over ten times the MAX98357A `tON`), so
    `output_start()` waits **>= 100 ms**, use 120-150 ms of margin, and the
    codec is **unmuted before** the amp is enabled — that order, not the caps,
    is the pop control. The former prerequisite "the rig's 1 uF input caps
    (C41/C48) are above the recommended Ci 0.1-0.39 uF, so a pop on enable is
    hardware" is **WITHDRAWN as unsupported**: the schematic puts `Ci` at
    **C44/C45 = 0.39 uF** (inside the recommendation), with C41 = the BYPASS
    cap `CB` and C48/C49 = VDD bulk. The manual's §3.2 item 4 prose says the
    opposite (C41/C48/C49 = coupling caps) — a **SOURCE CONFLICT**, recorded
    with the schematic URL and the recovery method in
    [hardware.md](hardware.md) §2.3. If the rig pops anyway, measure it before
    blaming the capacitors.
  - **ES8311 init must set, not assume:** `0x09 = 0x0C` (16-bit, left, unmuted —
    `SDP_IN_WL` resets to 24-bit and every frame is then misread while I2C still
    ACKs), `DRC_EN` (`0x34` bit 7) **kept 0** or `DAC_VOLUME` becomes the DRC max
    gain and the slider dies, and read the liveness probe (`0xFD` = `0x83`,
    `0xFE` = `0x11`) **before** configuring. [hardware.md](hardware.md) §2.3.
  - **I2C0 bus ownership -- OPEN design question, settle it before writing the
    driver.** The codec is at `0x18` and the FT6336U at `0x38` on the **same
    I2C0 bus**. The bus is the HAL's, not touch's: `hal_i2c_esp32.c` should own
    the init, idempotently, with touch and codec as equal clients -- audio must
    not depend on touch init (a disabled or failing touch panel must not cost
    the speaker). The HAL is already idempotent and lazily self-initialising
    from every `HAL_I2C_Read()` / `HAL_I2C_Write()`, with two eager callers
    (`hal_init.c:118` at boot, `hal_touch_ft6336u.c:170`), but "lazy on first
    transfer" vs "one explicit boot init" is undecided. The related failure
    question -- `i2c_disabled` latches permanently on a pin-validation error and
    both error classes return `HAL_ERR_INIT` -- is **DEFERRED_WORK A8**; the
    ES8311 PR inherits that decision, it does not re-open it. Facts:
    [hardware.md](hardware.md) §2.3 ("OPEN, design").
  - **Pins land with their consumer.** Add `PDL_PIN_I2S_MCLK` (**GPIO4**) and
    `PDL_PIN_AUDIO_AMP_EN` (**GPIO1, active-low**) to `pdl_pins_es3c40p.h`,
    each with its golden assert, in the same change as the driver that reads
    it — no macro ahead of its reader. Follow-up C is the rename half of that
    edit.
  - **Bring-up order:** I2S + MCLK up -> ES8311 liveness probe -> reg init (WL
    16-bit, DRC off) -> DAC unmute (reg `0x31`) -> amp enable **LOW** (GPIO1) ->
    **wait >= 100 ms** (FM8002E `T_D`), then the first sample. Teardown in
    reverse.
  - **The volume contract already fits.** `set_volume` writes DAC register
    `0x32` (`reg = (dB + 95.5) * 2`, -95.5..+32 dB in 0.5 dB steps) and `play()`
    leaves the caller's samples **untouched** — the hardware-volume shape
    `hal_audio_ops_t::play()` has had since the `refactor/audio-volume-into-play`
    change of 2026-12-24, so the open question below can be answered "the codec
    does the attenuation" without touching the vtable.
- **C. Rig pin naming cleanup.** `pdl_pins_es3c40p.h` currently answers "is
  there a firmware-owned amplifier gate?" with `PDL_PIN_AUDIO_SD_MODE = -1`, a
  sentinel whose name and polarity are the MAX98357A's (active-high SD_MODE).
  The rig's FM8002E `/SHUTDOWN` is active **low** on **GPIO1** with a pull-up
  (R26), so the honest shape is a `PDL_PIN_AUDIO_AMP_EN` (GPIO1) plus a
  per-board active level — a pin-table change with a golden-assert update and a
  bench check on both boards, not a rename. **It is not cosmetic either:** today
  GPIO1 reaches `PINDBG` as `-1` and its `s_assigned_pins[]` entry is skipped at
  runtime (`pdl_board_esp32.c:243`, `:263`, `:310-312`, skip at `:371`), so the
  pin-conflict audit never sees it; after the rename it becomes an assigned,
  active-low pin and the audit gains coverage — a functional change with its own
  check (audit output plus a bench check on both boards). The header comment that
  claimed the amp was "ENABLED whenever that line is high" was inverted and was
  corrected on 2026-12-24 (`fix/rig-audio-pin-facts`): the pull-up holds GPIO1
  high, and HIGH is shutdown, so the amplifier is disabled at boot.
- **Open question (blocks B's volume path):** the ES8311 has a real 24-bit
  digital volume register, so `HAL_Audio_SetVolume()` would stop meaning
  "attenuate the PCM below a fixed analog ceiling". Decide the interface before
  writing the codec driver: keep the PCM multiplier as the one cross-board
  contract (codec gain fixed in its init), or extend `hal_audio.h` with a
  per-board gain stage.

---

## Phase 4 — Configuration web UI

Goal: the user sets WiFi, location, method and TZ without reflashing.

- `svc_http` (new component): ESP-IDF `esp_http_server`.
- Serves a small settings page. V3's `index.html` (outside this repo) is
  a starting reference for fields and layout; V4 endpoints differ.
- Writes NVS: `wifi/ssid`, `wifi/pass`, `time/tz`, `ntp_server_0..2`,
  plus the future location / method keys.
- Factory reset: writes `BOOT_FLAG_FACTORY_RESET` and reboots. Landed as
  PR 4.5 (`POST /api/factory-reset` -> NVS `boot_req/flag` ->
  `boot_manager` on next boot). The BOOT-button path remains as a dev
  convenience and is scheduled for removal in a follow-up.

---

## Phase 5 — OTA

Goal: firmware updates over the network.

- **Landed (PR 4.7): local upload.** `POST /api/ota` in `svc_http`
  accepts a raw `.bin` (`application/octet-stream`), gated by the
  `X-OTA-Token` header, and streams it to the inactive OTA slot via
  `esp_ota_begin` / `esp_ota_write` / `esp_ota_end` /
  `esp_ota_set_boot_partition`. Reboots on success; `esp_ota_abort()`
  on any failure. Compile-time gate: `#error` if
  `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is not set.
- **Remaining: `svc_ota` component with `esp_https_ota`.** Pull-based
  OTA from an HTTPS URL, meant for fleet management. The upload path
  above is the "flash by hand from a browser" workflow that unblocks
  firmware updates today.
- App rollback prerequisite: **met** (PR 4.6). See `docs/boot.md` §2.
- Build gotcha (still applies): a change to `sdkconfig.defaults` has no
  effect until the persisted `sdkconfig.single_mcu` is deleted.

---

## Phase 6 — RTC alarm wake (follow-up)

Goal: stop waking the CPU every second just to compare a clock.

- Drive `svc_scheduler` from the DS3231SN INT / SQW output (alarm 1 + alarm 2)
  instead of the 1 Hz poll, waking the SoC only for the next prayer instant.
  No correctness change is needed for the switch-over: matching is by epoch
  and `last_fired_epoch[]` only moves forward, so a late or missed wake
  fires the prayer on the next tick instead of skipping it.
- Prerequisite: `hal_rtc.h` exposes no alarm API today. Adding one is a HAL
  (and then HIL) change before `svc_scheduler` can use it.

---

## Phase 7 — Per-prayer DST offset (follow-up)

Goal: remove the known one-hour error on DST-transition days.

- `svc_scheduler` converts (local date, local seconds,
  `tz_offset_minutes`) to UTC with one offset -- the offset at **noon** of
  the target date, as published by `svc_prayer_engine_service`. On a
  spring-forward / fall-back day a prayer that falls *before* the
  transition therefore fires up to 1 h late / early. It can never
  double-fire (epoch comparison, never `(hour, minute)`).
- The fix belongs in `svc_prayer_engine_times_t`: carry a per-prayer offset,
  or the UTC instant of each prayer, so consumers do not have to
  reconstruct the transition themselves. `docs/prayer-times-model.md` is the
  domain source of truth and must be updated before the change.

---

## Phase 8 — Polish

Not scheduled; listed for completeness.

- Theme engine (colours, fonts, layout presets).
- Health / diagnostics registry surfaced as events.
- Retry / recovery for sensor probes (`STATUS.md` known issues).
- Kernel boundary cleanup: `core_os` still calls
  `display_manager_init()` and `display_manager_process_frame_wait()`, which
  Constitution §7 records as a known violation (kernel calling into the
  layer above).
- HIL graphics adapter, so the application band stops calling `hal_gfx`
  directly (Constitution §11).
- Done -- `src/` legacy scaffold deleted (2026-11-18, CR S2). The folder
  held unused placeholders (`src/app/*`, `src/svc/*`) plus a stray
  `void app_main() {}`. `platformio.ini` explicitly sets `src_dir = main`
  and nothing registered `src/` as a component, so the build never
  evaluated it: there is no `src/` entry in
  `.pio/build/single_mcu/build.ninja` and `EXTRA_COMPONENT_DIRS` is
  empty, which is why `src/CMakeLists.txt` was never processed. It did
  not need a separate change from the earlier `src/svc/svc_scheduler.c`
  deletion (scheduler PR 5.6) -- both were the same dead tree.
- CI hardening: `actions/checkout` is still `@v4` (bump to `@v5`), pin
  `ubuntu-24.04`, and re-add a **tag-only** firmware artifact upload if CI
  release binaries are wanted again (the 2026-11-29 minutes consolidation
  dropped it together with the duplicate `idf.py` job).
- ✅ Test harness v1 (mock NTP + scenario runner + reference scenario, 2026-10-31)

---

## Phase 9 — Power Management - Dynamic Frequency Scaling (Planned)

Goal: stop spending power and heat when nothing in the system needs the CPU at
full speed.

**Today the CPU is pinned at 240 MHz.** `sdkconfig.defaults` sets
`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y` and
`CONFIG_ESP32S3_DEFAULT_CPU_FREQ_240=y` (since 2026-11-29, for bring-up) and
`CONFIG_PM_ENABLE` is not set, so the CPU never changes frequency: it runs at
240 MHz with APB at 80 MHz from reset to reset. Phase 9 does not lower that
ceiling; it puts a floor under it.

**Step 1 -- enable the governor.**

- `CONFIG_PM_ENABLE=y`, from a real Kconfig entry (`sdkconfig.defaults`), never
  a `-DCONFIG_PM_ENABLE` build flag (`.clinerules`). Build gotcha:
  `sdkconfig.defaults` has no effect until `sdkconfig.single_mcu` (and ideally
  `.pio/build/single_mcu`) is deleted.
- Configure the window once, after the scheduler is running:
  `esp_pm_configure()` with `.max_freq_mhz`, `.min_freq_mhz` and
  `.light_sleep_enable`. `rtc_clk_cpu_freq_mhz_to_config()`
  (`esp_hw_support/port/esp32s3/rtc_clk.c`) accepts 40 (CPU on XTAL), 80, 160
  and 240 (PLL), so the first cut is **80 .. 240**: the floor keeps the PLL up
  and APB at 80 MHz, and the ceiling matches today's fixed 240 MHz, so the
  first DFS image can only ever be slower than the current one, never faster
  than bring-up has proven.
- `light_sleep_enable = false` on purpose. DFS and light sleep are two separate
  decisions: tickless idle with `CONFIG_FREERTOS_HZ=100` and a 1 Hz scheduler
  poll changes tick and timer behaviour tree-wide and needs its own change.

**Step 2 -- `svc_power` owns the PM locks.** A new layer-5 service (it does not
exist yet; there is no `components/svc_power`) that decides when the CPU may be
slow:

- Hold `ESP_PM_CPU_FREQ_MAX` while a job needs full speed: adhan decode + I2S
  playback, full-panel UI redraws, OTA flash writes, timetable regeneration.
  (WS2812B updates need no lock from us -- the RMT driver already takes
  `ESP_PM_CPU_FREQ_MAX` for a non-DMA transfer, `rmt_common.c`.)
- Release it when idle so the governor falls back to `min_freq_mhz`.
- Locks are reference-counted handles, not a global flag: two concurrent
  consumers (audio and a redraw) must not release each other's lock.
- `svc_power` is the only place that calls `esp_pm_lock_*`. Services ask it by
  reason enum, so the policy can change without touching call sites.

**Crucial prerequisite -- re-clock the timing-sensitive peripherals.** A
peripheral clocked from APB changes frequency with the CPU, and a divider
programmed once at init then produces the wrong timing at run time. Before
`CONFIG_PM_ENABLE` ships in an image:

- **WS2812B (RMT).** `hal_ws2812b.c` uses `RMT_CLK_SRC_DEFAULT` (APB) with
  `HAL_WS2812B_RESOLUTION_HZ` = 20 MHz, i.e. a divider of exactly 4 at 80 MHz
  APB. Move it to `RMT_CLK_SRC_XTAL`: 40 MHz XTAL / 20 MHz = 2, still an exact
  divider, and XTAL is not scaled by DFS. (The S3 RMT has no PLL clock source,
  so XTAL is the only frequency-invariant choice.) This is needed even though
  the RMT driver takes `ESP_PM_CPU_FREQ_MAX` around a transfer: the divider is
  derived from the APB frequency *at init*, so an init at the floor followed by
  a transfer at the ceiling would stretch T0H/T1H by 2x.
- **I2S audio.** Already safe on this part: `I2S_STD_CLK_DEFAULT_CONFIG()` sets
  `I2S_CLK_SRC_DEFAULT`, which is `SOC_MOD_CLK_PLL_F160M` for the ESP32-S3
  (`soc/esp32s3/include/soc/clk_tree_defs.h`), and DFS does not touch the PLL.
  Pin `clk_cfg.clk_src` explicitly anyway so a future IDF macro change cannot
  move it onto APB. Cost to record: `i2s_channel_enable()` takes
  `ESP_PM_APB_FREQ_MAX` for as long as the channel is enabled, so APB is pinned
  during playback -- correct, but DFS saves nothing while audio runs.
- **LEDC backlight.** `HAL_Backlight_Init()` passes `LEDC_AUTO_CLK`, the S3 probe
  order is APB, then XTAL, then RC_FAST, so the backlight PWM is APB-derived
  today and `esp_driver_ledc` takes no PM lock. A scaled APB halves the PWM
  frequency (5 kHz to 2.5 kHz at 40 MHz APB). Harmless for a backlight; if it
  ever matters (whine, visible flicker), pin `LEDC_USE_XTAL_CLK` in
  `hal_backlight.c`.
- **I2C.** APB-sourced, but the driver takes `ESP_PM_APB_FREQ_MAX` per transfer,
  so SCL timing stays exact. No action.

**Exit criteria.**

- `esp_pm_configure()` returns `ESP_OK` at boot and `esp_pm_dump_locks(stdout)`
  lists the expected holders.
- Idle current at the floor versus 240 MHz measured and recorded in a new
  "Power" section of `docs/hardware.md` (that section does not exist yet; it is
  added with this phase, not before).
- WS2812B colours identical at every frequency step (no colour shift, no latch
  glitch); adhan playback without underruns; backlight steps still monotonic;
  timekeeping unaffected -- `svc_scheduler` matches on epoch, so a frequency
  change cannot double-fire or skip a prayer.
- The single `firmware-ci` job builds with `CONFIG_PM_ENABLE=y` (it reads
  `sdkconfig.defaults`; the persisted `sdkconfig.single_mcu` is regenerated in
  CI, so the defaults actually take effect there).

Prerequisites: none to start. The re-clocking edits above are ordinary HAL
changes and can land before `CONFIG_PM_ENABLE` is enabled.

---

## Phase 10 — Night lamp automation (Phase 1 + Phase 2 + Phase 3 shipped)

Goal: the WS2812B strip becomes a night lamp instead of an unlit extra.

**Phase 1 and Phase 2 are implemented** in `components/svc_led` and started from
`app_main()`: OFF/MANUAL/AUTO, one user colour, the MANUAL window
(20:00–07:00 default), the AUTO window (Maghrib -> sunrise, 18:00–06:00
fallback), 10 lux on / 20 lux off with 5 s dwell, the 500 ms fade, the slow
palette cycle and the 0–100 % brightness scale. The Phase 3 **web control**
(2026-11-29) and the **editable cycle palette + period** (2026-11-30) are also in
the tree (§ the follow-up bullets below), and so is the **on-device control page**
(Slice 2c, 2026-12-02, `ui_producer`). What remains below is gamma correction
and hardware verification.

- `svc_led` (layer 5). Modes **OFF / MANUAL / AUTO**; AUTO runs
  **Maghrib -> sunrise** (fallback **18:00–06:00**) and needs lux **< 10** for
  5 s to switch on, lux **> 20** for 5 s to switch off. One low-priority task,
  30 s window tick, 1 Hz lux sampling only inside the window.
- Phase 1 ships one user colour (**done**). Phase 2 adds the palette cycle
  (**done**, 2026-11-29): four night colours, 256 steps per segment = 1024 steps
  per loop, integer lerp, one frame per step, in the same task. Phase 3 makes the
  four colours and the loop period **user settings** (**done**, 2026-11-30):
  `led_palette[4]` + `led_cycle_period_s` (300–86400 s, default 3600 s), with the
  step interval recomputed as `period / 1024` (3516 ms at the default, 293 ms at
  the floor), the phase restarted at entry 1 on any palette/period change, and the
  palette **count fixed at four** because it is the geometry of the loop.
- Phase 2 also adds the user-set **brightness 0–100 %** (**done**), applied in
  `svc_led` as a linear per-channel RGB scale to the colour, to every palette
  entry and to both ends of every fade, persisted as `led_brightness`
  (design [night-lamp-design.md](night-lamp-design.md) §7.1 / §8).
- Follow-up (Phase 3): **web UI for mode/colour/brightness/cycle shipped
  2026-11-29, palette + period 2026-11-30** — the eight `led_*` keys ride the
  existing `GET`/`POST /api/config` payload and the Device tab has a "Night Lamp"
  card, with the writes going through `svc_led_set_mode/_color/_brightness/
  _cycle_enable/_palette_entry/_cycle_period_s` and
  `svc_config_set_led_manual_window()` (design
  [night-lamp-design.md](night-lamp-design.md) §8.1). Still open from Phase 3:
  gamma correction, per-LED effects and a palette longer than four entries
  (design §11); panel Slice **2c** landed on 2026-12-02 (next bullet).
- Follow-up (touch settings UX, 2026-12-01): **Slice 2a and 2b shipped** —
  `svc_touch` publishes display-space coordinates (`touch_rotation` 0..3 quarter
  turns clockwise, then `touch_mirror_x` / `touch_mirror_y`, then a clamp; all
  three in `svc_config`, re-read once a second, default identity) and the
  portal's **Touch Panel card** in the Device tab sets them, so the combination
  the fitted module needs is found by tapping corners in a browser instead of
  reflashing. Slice 2b is front-end only: no device-side behaviour changed with
  it.
- Follow-up (panel control page, 2026-12-02): **Slice 2c shipped** in
  `ui_producer` — the clock face gains a corner **SET** button and the
  **CONTROL** page behind it has six hit-tested buttons (lamp mode, lamp
  brightness −/+, lamp cycle, backlight AUTO, BACK), laid out from the live
  display size and labelled with the live values from `svc_led_get_state()` /
  `svc_backlight_get_*()`. Slice 1's whole-screen lamp tap is gone; taps outside
  the SET corner do nothing. Same task, same render-on-change path, no new
  service (design [night-lamp-design.md](night-lamp-design.md) §3.1). Hardware
  verification pending with the rest of the touch work.
- Does **not** reuse `EVENT_SENSOR_UPDATE`: nothing publishes it, so the task
  samples through the HIL itself. If a sensor service later publishes the event,
  `svc_led` subscribes and the decision code is unchanged (see the known issue in
  `STATUS.md`).
- Full design, load budget, config keys and verification checklist:
  [night-lamp-design.md](night-lamp-design.md).
- Prerequisite: none in the HAL. `hardware.md` §4 records the one hardware
  unknown (WS2812B `VIH` against 3.3 V logic) that the first strip test settles.

---

## How to use this document

- Before starting a PR, check which phase it belongs to and whether that
  phase's prerequisites are met.
- Before re-planning anything, check [DEFERRED_WORK.md](DEFERRED_WORK.md): the
  item may already be decided, measured-out of scope, or gated on hardware (its
  section F gives the order to take them in when unblocked).
- If a phase is blocked -- Phase 1 needs the panel -- pick an unblocked
  item from a later phase or from the `STATUS.md` known-issues list.
- Anything not listed here is either already implemented
  (`STATUS.md` "Implemented") or not yet decided. This document does not
  replace `STATUS.md`: `STATUS.md` remains authoritative for what is
  implemented versus planned today.
