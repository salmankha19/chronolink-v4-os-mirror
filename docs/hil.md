
---

### `docs/hil.md`

```markdown
# HIL — Hardware Independent Layer

Component: `components/hil`. Provides stable, simple C functions for
services, so services do not depend on HAL types or ESP-IDF headers.

---

## What it is (and is not)

HIL here is a set of **thin adapters** over `chronolink_hal`. Each
function converts `hal_status_t` into `bool` and, where needed,
converts types. Which physical driver runs is decided by HAL Kconfig
and the `PDL_HAS_*` capability flags in the selected board header
(`pdl_pins.h`), not by HIL.

It is **not**:

- a runtime driver manager or registry (no `hal_register_driver`,
  `hal_get_driver_for_role`, role names like `"temperature"`),
- a config loader (no YAML / JSON device files, no SPIFFS),
- a probe / auto-detect, capability monitor, or health monitor.

An earlier design document proposed those. They were never built. If
you want them, they are future work — see [STATUS.md](STATUS.md), not
current behaviour.

---

## API summary

| Header | Functions | Notes |
|---|---|---|
| `display_api.h` | `display_init`, `display_deinit`, `display_clear`, `display_draw_pixel`, `display_fill`, `display_draw_text`, `display_get_width`, `display_get_height`, `display_set_brightness` | Colors are 24-bit `0xRRGGBB`. Text uses `font_engine` with the built-in 8×8 font, fixed white. **`display_set_brightness` always returns `false`**: the display router has no brightness path -- dimming goes through `backlight_api.h` |
| `rtc_api.h` | `hil_rtc_init`, `hil_rtc_get_time`, `hil_rtc_set_time`, `hil_rtc_has_lost_power`, `hil_rtc_clear_lost_power_flag` | Check `hil_rtc_has_lost_power` once at boot; if set, treat the time as untrusted until an NTP sync runs |
| `sensor_api.h` | `sensor_get_temperature`, `sensor_get_humidity`, `sensor_get_pressure`, `sensor_get_light` | Returns `false` when no sensor provides the quantity or the read fails; `*out` is set to 0 on failure. Each call triggers a full sensor read, so it is not a cheap accessor: two low-priority services poll it on their own tasks -- `svc_led` at 1 Hz while its AUTO window is open, and `svc_backlight` at 0.2 Hz while `auto_brightness` is on. `sensor_get_light` is the VEML7700 (lux scale still unverified, see `STATUS.md` known issue 1); a `false` return must be treated as "no information", never as darkness |
| `audio_api.h` | `audio_play_pcm`, `audio_set_volume`, `audio_is_playing`, `audio_output_start`, `audio_output_stop`, `audio_play_mp3` | **`audio_play_mp3` always returns `false`** (the HIL has no decoder; `svc_audio` decodes with `chmorgan/esp-libhelix-mp3` and calls `audio_play_pcm` per chunk). `audio_play_pcm(int16_t *pcm, size_t samples)` takes a **mutable, consumed** buffer: the backend's `play()` carries the volume, so a software-scaling backend (MAX98357A) scales those samples **in place** before the I2S write and a hardware-volume backend (ES8311) leaves them untouched — either way a caller must not rely on the buffer afterwards. `audio_set_volume(0..100)` is software volume, not a gain control: the ceiling is the board's (`PDL_AUDIO_GAIN_DB` -> `AUDIO_VOLUME_MAX_Q15`, 19074 at the 12 dB strap, 13503 at 15 dB) and the setter is state only, sampled once per playback (design H3); on a board with no amplifier strap (the ES3C40P rig) it returns `false` and `audio_play_pcm()` returns `false` with the buffer untouched. That refusal is general, not rig-specific: since 2026-12-24 `play()` returns the volume step's status and writes **zero** bytes when it fails, because a backend that cannot attenuate must not emit samples at an unknown level (full-scale into the strapped 12 dB gain sits 4.7 dB above the -4.7 dBFS ceiling, ~7.4 W demanded against the 2.5 W rail) -- "no volume path" therefore means no audio, never unattenuated audio. **`audio_apply_volume()` was removed on 2026-12-24**: the MAX98357A's per-frame scale step is inside its `play()`, an ES8311 will use a hardware volume register, so the HIL verb had no honest board-independent meaning left — and keeping it exported would invite a second, silent attenuation (double scaling, ~9 dB quiet). `audio_init`/`audio_deinit`/`audio_amp_set_enabled` were **removed on 2026-12-23 (zero callers in the tree)** — the Init/Deinit and amplifier-gate sequences they wrapped live inside the output pair below. `audio_output_start()` / `audio_output_stop()` are the per-playback pair `svc_audio` calls: the MAX98357A bring-up/teardown order (amplifier enable plus the >= 10 ms tON guard first, so it is fully out of shutdown before the first sample; amplifier off before the clocks stop) is the driver's. Every verb is the selected backend's `hal_audio_ops_t` entry (`hal_audio_get_ops()->verb()`, `PDL_AUDIO_BACKEND_*` in the board header), so no caller needs a board `#if`: the ES3C40P rig selects `PDL_AUDIO_BACKEND_NONE`, whose `audio_output_start()` returns `false` (one WARN, nothing started, I2S untouched) and `svc_audio` skips the adhan with `EVENT_AUDIO_ERROR`. There is no `audio_stop()` either (DEFERRED_WORK A7) |
| `led_api.h` | `hil_nightlamp_init`, `hil_nightlamp_deinit`, `hil_nightlamp_set_color`, `hil_nightlamp_off` | WS2812B night lamp on GPIO1 (`PDL_PIN_WS2812B_DIN`). Takes `0xRRGGBB` components and converts to the WS2812B wire order **G,R,B**; sets the whole strip (`HIL_NIGHTLAMP_LED_COUNT`, default 1 -- the V4 board fits one LED1 whose `DOUT` is NC, `hardware.md` §4) to one colour from a static internal-RAM frame buffer. `hil_nightlamp_init` claims the RMT channel on first use -- nothing drives the strip at boot, and the only steady-state caller is **`svc_led`** (night-lamp automation, layer 5) — the one other caller is `app_main()`'s fatal no-rollback-candidate path, which latches solid red and halts (DEFERRED_WORK.md A4; no service is running there, so it cannot collide): modes OFF/MANUAL/AUTO, the Maghrib->sunrise window with an 18:00-06:00 fallback, lux hysteresis, a 500 ms fade, the palette cycle and the 0-100 % brightness scale. `svc_led` always hands over an already-scaled colour, so the HIL is unchanged by brightness. Design and verification checklist: [night-lamp-design.md](night-lamp-design.md). Blocking for the frame duration (well under 1 ms for a short strip), so task context only |
| `touch_api.h` | `hil_touch_init`, `hil_touch_deinit`, `hil_touch_read`, `hil_touch_pressed` | FT6336U on I2C0 at 0x38, RST GPIO3 / INT GPIO5. `hil_touch_read` returns one sample: `*event` is 0..3 (NONE, DOWN, MOVE, UP) and `*x`/`*y` are clamped to `HIL_TOUCH_MAX_X/Y` (479/319); on an I2C failure it returns `false` and zeroes all three outputs. A **release normally arrives as event 0 (NONE)**, not 3 -- track DOWN -> NONE for a release edge. `hil_touch_pressed` is a cached flag, not an I2C read. `hil_touch_init` blocks ~310 ms (10 ms reset + 300 ms settle + probe). Rotation/mirroring and event-bus publication are service-layer, out of scope here — **both now live in `svc_touch`**: it publishes `EVENT_TOUCH_INPUT` and applies `svc_config`'s `touch_rotation` (0..3 quarter turns **clockwise**), `touch_mirror_x` and `touch_mirror_y` (applied **after** the rotation, in the rotated frame) to every coordinate, then clamps, so nothing above the HIL ever sees a raw panel coordinate. The transform derives its output frame from `HIL_TOUCH_MAX_X/Y` alone (480x320 at 0/180 deg, 320x480 at 90/270 deg) — it does not include `HAL_GFX` or `display_manager`. The three settings are re-read once a second, so a `POST /api/config` write takes effect without a reboot. Defaults are the identity mapping (rotation 0, no mirror) and the frame itself is still unverified on hardware. See `docs/STATUS.md`. A busy shared bus surfaces as a failed read, never as a retry loop |
| `backlight_api.h` | `hil_backlight_init`, `hil_backlight_set`, `hil_backlight_off` | LCD backlight PWM on GPIO8 (`PDL_PIN_DISPLAY_BL`) through `hal_backlight.h` (LEDC ch0/timer0, **5 kHz, 10-bit**, low-speed mode). `hil_backlight_set(percent)` takes 0..100 and clamps anything above 100; 0 is off, 100 is duty 1023/1024. `hil_backlight_init` is idempotent, costs no delay, and leaves the panel **dark** (duty 0) because it takes the pad over from the plain GPIO that `pdl_board_init()` used to leave high -- set a level straight afterwards. `svc_backlight_start()` is the only caller of init and it applies a level before returning, which is what keeps the boot out of that dark window; `pdl_board_init()` no longer touches GPIO8 at all. No level is cached and no level is persisted in this layer: the persisted level lives in `svc_config` (`backlight_percent`) and the mode in `auto_brightness`, and `svc_backlight` is the only writer of both. In AUTO mode `svc_backlight` drives this API from its own task (5 s lux sample, <= 5 %/s ramp), so `hil_backlight_set` can be called several times a second during a transition -- it stays a plain duty write with no state of its own. Returns `false`, never a faked success, on a board without the pin |
| `hil_display_diag.h` | `hil_display_diag_pause`, `hil_display_diag_paused`, `hil_display_diag_pause_acked`, `hil_display_diag_raw_fill`, `hil_display_diag_gfx_fill`, `hil_display_diag_wake`, `hil_display_diag_reinit`, `hil_display_diag_madctl`, `hil_display_diag_colmod`, `hil_display_diag_dc`, `hil_display_diag_read_id` | **Test hooks only**: every declaration and the whole of `src/hil_display_diag.c` are inside `#ifdef CHRONOLINK_TEST_HOOKS`, so the file compiles to an empty translation unit in production and nothing can call these by accident. They exist for `POST /debug/panel` and are thin forwarders -- one HAL call each, no logic: the pause request and its acknowledgement are the router's (`HAL_Display_TestHookPause/Paused` and `HAL_Display_TestHookAckPause/PauseAcked`; `hil_display_diag_pause_acked()` = paused AND acked), the register and fill probes are `HAL_Display_ST7796S_TestHook_*`, and `hil_display_diag_gfx_fill` is `display_fill()` (the production chain), bracketed by `HAL_Display_ST7796S_TestHook_ReleaseScratch()` -- the production fill path claims the driver's scratch for its caller and keeps it, so the gfx probe has to hand it over before and give it back after, or the driver's ownership assert fires on the HTTP task and again on the pump at resume. `st7796s_probe_report_t` (from `hal_display_st7796s.h`) is the one place the HIL names a backend -- a bring-up report that hid which panel it was talking to would not be worth having, and it never reaches a shipped image. Contract: the caller pauses the pump and waits, with a bound, for `hil_display_diag_pause_acked()` -- the pump's acknowledgement from a stop point (top of `dm_pump()`, or between two commands) -- before any probe; elapsed time is not a substitute, and `POST /debug/panel` refuses (503) when the ack does not arrive within 500 ms. See [bringup.md](bringup.md) "Panel bring-up diagnostics" |
| `gpio_api.h` | `gpio_init`, `gpio_write`, `gpio_read` | Raw digital pins |
| `i2c_api.h` | `i2c_init`, `i2c_write`, `i2c_read` | **Single bus only**; `bus_id` and `freq_hz` are ignored (non-zero `bus_id` logs a warning). Raw transfers without register addressing |
| `spi_api.h` | `spi_init`, `spi_transfer` | Known limitation: `bus_id` is used as the chip-select pin and speed is the HAL default. Fine for one device; not a real multi-device API |
| `pin_config.h` | `PIN_DISPLAY_*`, `PIN_I2C_*` | Aliases for the board pins: `PIN_DISPLAY_CS/DC/RST/BL` from `BOARD_LCD_*`, `PIN_I2C_SDA/SCL` from `BOARD_I2C_*`, `PIN_I2C_FREQ_HZ` from `BOARD_I2C_FREQ_HZ` (one chain back to `pdl_pins_<board>.h`; 2026-12-14). The audio pins are **not** aliased here -- they are `PDL_PIN_I2S_*` / `PDL_PIN_AUDIO_SD_MODE` in the board header, and the old 26/25/27 fallbacks are gone with the `CONFIG_BOARD_AUDIO_*` entries they belonged to |

---

## Usage rules

1. Services depend on `hil`, not on `chronolink_hal`.
   **Exception:** `display_manager` currently calls HAL display and
   graphics functions directly. See [Architecture.md](Architecture.md)
   §5.
2. Always check the `bool` result. "No reading" is not the same as
   zero.
3. Do not add hardware logic to HIL. If a feature needs register
   access, add it to the HAL first and wrap it here.