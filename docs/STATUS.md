# Project Status

Snapshot reviewed 2026-11-22 at commit `HEAD` (recent PRs: #157 bounded retry slow path; #158 slow-path threshold 24; #159 unified WPA2-PSK provisioning AP plus a 16-char API token and reason `205` in the auth-class set; #160 RTC write-verify compares UTC epoch seconds; #161 test harness restores the board's pre-run location/method. Merged on 2026-11-22 after those: `feat/setup-ap-timeout-parity` and `feat/city-presets-quick-setup` — see "Completed 2026-11-22 (follow-up review closed)" below. Earlier: `hijri_offset_days` algorithmic Kuwaiti-tabular offset #146; `hijri_calc_method` Umm al-Qura KSA bitmask with confirmed 1447/1448 AH windows #147). Update this file in the same change that alters any item below.

**Docs sweep 2026-11-29 (no feature code).** (a) The CPU is pinned at **240 MHz**
in `sdkconfig.defaults` for bring-up (`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y`,
`CONFIG_ESP32S3_DEFAULT_CPU_FREQ_240=y`; the 160/80 choices are explicitly
disabled), with `CONFIG_PM_ENABLE` still off — see "Planned power management".
The persisted `sdkconfig.single_mcu` still says 160 until it is deleted and the
tree rebuilt, which is the documented gotcha, not a contradiction. (b) The touch
panel is documented end to end (hardware, HAL, HIL, `svc_touch` edge table,
boot order). (c) The night-lamp automation design is agreed and recorded in
[night-lamp-design.md](night-lamp-design.md) — **no code at the time of the
sweep**; Phase 1 landed the same day, see the `svc_led` paragraph below. (d) The ownership and
verification matrix below is new, and `svc_http` was missing from the layer
tables in `Architecture.md` §1 / `components/README.md`; both fixed.

**`svc_led` Phase 1 + Phase 2 (2026-11-29).** The WS2812B night lamp is now
automated: `components/svc_led` implements OFF / MANUAL / AUTO, one user colour,
the MANUAL window (default 20:00–07:00), the AUTO window (Maghrib -> sunrise,
18:00–06:00 fallback), lux hysteresis plus 5 s dwell, and a 500 ms fade — one task
at `tskIDLE_PRIORITY + 1`, 3 KB, core 0. Started from `app_main()` after
`svc_prayer_engine_service_start()`. Phase 2 adds the slow palette cycle
(four night colours, 1024 steps per loop, one frame every **3516 ms** at the
then-fixed 3600 s loop, only while the lamp is lit) and a 0–100 % brightness scale applied as
a linear RGB multiplier to the colour, to every palette entry and therefore to
both ends of every fade. `svc_config` grew `led_mode`, `led_color`,
`led_brightness`, `led_manual_on_min`, `led_manual_off_min` and
`led_cycle_enable`. Build: `pio run -e single_mcu` SUCCESS, no warnings. **Strip
hardware verification is still pending** — see the night-lamp section below.
Still missing: the rest of the layer-6 UI, a palette longer than four entries,
gamma, per-LED effects.

**Night-lamp cycle is user-editable (2026-11-30).** `svc_config` grew
`led_palette[4]` (`uint32_t`, NVS `led_pal0`..`led_pal3`, factory values = the
Phase 2 built-in colours `0x2A1200`/`0x2A0800`/`0x22050A`/`0x0E0A22`) and
`led_cycle_period_s` (`uint32_t`, NVS `led_cyc_len`, default **3600 s**, range
**300..86400**), both appended at the end of `svc_config_t`, both validated on
write *and* on load (index < `SVC_CONFIG_LED_PALETTE_COUNT`, entry
1..0xFFFFFF — 0 rejected, period in range). The palette **count stays fixed at
four**: `svc_led` interpolates 4 segments × 256 steps and derives the step
interval from that product, so the count is the geometry of the loop, not a
setting. `svc_led` now sources the palette and the period from the config
(`s_palette[]`, `s_cycle_period_s`) instead of the old `s_palette` const and
`LED_CYCLE_PERIOD_MS`; the step interval is **recomputed** as
`period / 1024` (`cycle_step_ms()`, 3516 ms at the default, 293 ms at the 300 s
floor, 84 375 ms at a day) and a palette or period change **restarts the phase
at entry 1** on the next tick. New setters `svc_led_set_palette_entry(idx,r,g,b)`
and `svc_led_set_cycle_period_s()` persist through `svc_config` and wake the
task, like every other lamp setter. `svc_led_state_t` gained `cycle_period_s`
and `cycle_step_ms`. Web control: `GET`/`POST /api/config` now carry
`led_palette` (array of four 0xRRGGBB integers, loop order) and
`led_cycle_period_s`; the portal's Night Lamp card reveals four colour pickers
and a period box under the cycle checkbox (`toggleLedCycle()`), hidden but still
posted like the MANUAL window. `index_html.c` regenerated (page was
73 010 B at that point).

**Layer-6 touch control, Slice 1 (2026-11-29).** `ui_producer` is now the first
consumer of `EVENT_TOUCH_INPUT`: `ui_producer_start()` creates an 8-deep queue
and registers it with `event_bus_subscribe()` (before the task exists, and long
before `svc_touch_start()`), the loop drains it non-blocking once per 250 ms poll
**after** the provisioning-AP branch, and only `HIL_TOUCH_EVENT_DOWN` counts as a
tap. An accepted tap (>= 300 ms apart) reads `svc_led_get_state()` and calls
`svc_led_set_mode((mode + 1) % SVC_LED_MODE_COUNT)` — **OFF -> MANUAL -> AUTO ->
OFF**, the enum's own order. Every poll also re-reads `svc_led_get_state()` and
folds a **fixed-width, 16-column** `"LAMP <MODE> <ON|OFF>"` badge into the clock's
render-on-change state (the draw key as built; the panel-state hash since B8),
drawn as one `DM_CMD_DRAW_TEXT_SCALED` (font 1, h=18) at the top of the
face, clear of the bottom red banner. Still one producer, one task (stack raised
3072 -> 4096 B for the frame + drain locals), no HAL call. The queue is flushed
with `xQueueReset()` when the clock face returns from the AP screen, so
provisioning taps are never replayed. Slice 1's whole-screen tap has since been
**replaced** by the positioned pages of Slice 2c (2026-12-02, see the top of this
file): the face now carries a small corner SET button and the CONTROL page holds
the lamp and backlight buttons. Slice 2's two prerequisites both landed before
it — the rotation of `svc_touch`'s coordinates onto the display frame (Slice 2a)
and the portal's Touch Panel card (Slice 2b), see the next entry.

**Touch orientation is configurable (2026-12-01).** `svc_touch` now publishes
**display-space** coordinates instead of raw panel coordinates. `svc_config`
grew three fields, appended at the end of `svc_config_t` so no existing offset
moved: `touch_rotation` (`uint8_t`, NVS `touch_rot`, **0..3 quarter turns
clockwise**, default **0**), `touch_mirror_x` and `touch_mirror_y` (`bool`, NVS
`touch_mir_x` / `touch_mir_y`, default **false**). All three are validated on
write *and* on load: a stored rotation above 3 keeps the identity mapping and
logs a warning, and a rotation above 3 sent to the setter is rejected with
`ESP_ERR_INVALID_ARG` rather than masked (masking would turn "270 deg" into "no
rotation"). The poll task applies them to every sample before publishing —
rotate in the panel frame, mirror in the **rotated** frame, clamp last — and
derives the output frame from `HIL_TOUCH_MAX_X/Y` alone, so `svc_touch` still
includes no `HAL_GFX` and no `display_manager` header. Transform, integer only:

| Output frame | Size | `x'` | `y'` |
|---|---|---|---|
| rotation 0 | 320x480 | `x` | `y` |
| rotation 1 (90 CW) | 480x320 | `479 - y` | `x` |
| rotation 2 (180) | 320x480 | `319 - x` | `479 - y` |
| rotation 3 (270 CW) | 480x320 | `y` | `319 - x` |

(the panel frame is 320x480 since 2026-12-26 -- `HIL_TOUCH_MAX_X/Y` = 319/479,
measured; the rig's installed setting is **rotation 1, no mirror**)

then `x' = W' - 1 - x'` if `touch_mirror_x`, `y' = H' - 1 - y'` if
`touch_mirror_y` (where `W' x H'` is the output frame above), then clamp to
`W'-1` / `H'-1`. `s_last_x` / `s_last_y` hold published coordinates, so the
synthetic `UP` and the `MOVE`-changed test both work in the published frame
rather than mixing raw and display values. The orientation is re-read once a
second (`TOUCH_ORIENT_REFRESH_FRAMES`, i.e. 50 polls, so the config mutex is taken
1x/s not 50x/s), which means a web write applies within ~1 s **without a
reboot**, and every `DOWN` logs `raw (x,y) -> display (x,y)` at **info** level
(one line per press, never per sample; it was `ESP_LOGD` until 2026-12-26, when
the persisted `sdkconfig.single_mcu`'s `CONFIG_LOG_MAXIMUM_LEVEL=3` (INFO) was
found to compile the line out of the shipped image -- reading four numbers on
glass needed a sdkconfig edit and a full rebuild). Web: `GET /api/config` returns
`touch_rotation`, `touch_mirror_x`, `touch_mirror_y`; `POST /api/config` accepts
them through `svc_config_set_touch_rotation/_mirror_x/_mirror_y` (the rotation
through the existing `APPLY_NUM` range check, the mirrors as JSON bools). No
auth change, no new endpoint. The portal's **Touch Panel card (2026-12-01,
Device tab)** exposes the same three keys for on-glass tuning — front-end only
(`www/index.html`; `index_html.c` regenerated with `scripts/embed_html.py`, page
76 441 B at the time): a four-option rotation select plus the two mirror checkboxes,
filled by `loadConfig()` and posted by the one `saveConfig()` payload. Build:
`svc_touch` now
`REQUIRES svc_config` (same layer, downward only — `svc_config` requires neither
`svc_touch` nor the event bus, so there is no cycle). **Hardware verification
(2026-12-26):** the fitted module needs **rotation 1, no mirror** on the
ES3C40P rig — the panel's own frame is 320x480 portrait and the display is
driven 480x320 (`docs/hardware.md` 5.1); the post-swap tap check and the edge
table are still open on glass.

**LCD backlight AUTO mode (2026-12-01).** `auto_brightness` stopped being a
stored-only key: it now switches `svc_backlight` into room-light mode, and the
manual path above is unchanged. One low-priority task (`"backlight"`, prio
idle+1, core 0) samples the VEML7700 through `sensor_get_light()` every **5 s**,
smooths the reading with an EMA (`0.3`, ~15 s), maps lux -> percent through a
clamped **log** curve and slews the duty toward that target at **<= 5 %/s**
(1 % per 200 ms tick) with a **3 % deadband** on target moves. The curve:
`pct = 10 + 90 * (log10(lux) - log10(1)) / (log10(300) - log10(1))`, clamped to
`10..100 %` — i.e. ~10 % at 1 lx, ~27 % at 3 lx, ~46 % at 10 lx, ~64 % at
30 lx, ~83 % at 100 lx, 100 % at 300 lx. The 10 % floor exists because 0 % at
night is unreadable; 0 % is still reachable by switching AUTO off. Handover is
step-free in both directions: entering AUTO starts the ramp at the level on the
pad, and leaving it **seeds `backlight_percent` from the applied duty** (one NVS
write, only when it differs), so the manual level the UI inherits is the
brightness already on the screen. A failed lux read is "no information", never
"dark" — the target is held and the failure is logged once per 60 samples
(`svc_led`'s cadence). Mode and level are read from `svc_config` at 1 Hz, and
`svc_backlight_set_auto()` also notifies the task, so a switch applies in
milliseconds **without a reboot**. Cost is ~0.05 % CPU (one I2C read per 5 s,
one wake per second, a duty write only while moving). Web: `GET /api/config`
already returned `auto_brightness`; `POST /api/config` now routes it through
`svc_backlight_set_auto()`, **applied before `backlight_percent`** so a save that
turns auto off and picks a level lets the level win over the seed. While AUTO is
on, `svc_backlight_set_percent()` stores the number but does not move the pad —
AUTO owns the brightness. Portal: an **Auto** checkbox on the existing
backlight card (titled **Screen Brightness** since the 2026-12-02 copy pass);
the slider is disabled (not hidden) while it is ticked, so
`saveConfig()` still posts the stored level. `index_html.c` regenerated (page was
**82 532 B** at that point). New: `freertos` in
`svc_backlight`'s `REQUIRES`; `sensor_api.h` is the only new dependency and it is
HIL, so the layer rule holds. **Known limitation:** the curve anchors are tied to
the VEML7700 lux scale (known issue 1: possibly ~16x low), so they are the one
calibration knob — `bringup.md` Stage 1 item 7 now covers cover/uncover, the
deadband, the seed-on-auto-off and the persist-across-reboot cases.
**Host-tested (2026-12-02):** `svc_backlight_host_tests/` (`make test`, CI job
`backlight-host-tests`) compiles the **real** `svc_backlight.c` against stub
HIL / svc_config / FreeRTOS and drives the actual task loop on a virtual 200 ms
clock — 48 checks covering the curve table and its monotonicity, the 101 %
rejection, the boot level, dim/brighten at <= 1 % per tick, the 3 % deadband
hold, the auto -> manual seed, the instant manual apply, the dead-sensor hold
and the stale-ramp-on-entry guard (removing `s_last_ramp_ms = mono;` from the
AUTO-entry branch makes that last one fail with a 5 % step, verified against a
scratch copy of the source). **Hardware verification pending**, like the manual
path.

**Panel control page, Slice 2c (2026-12-02).** `ui_producer` now owns two pages
and is still one producer with one task. The clock face keeps its 16-column lamp
badge and gains a small outlined **SET** button in the top-left corner
(`x = 4..54`, `y = 4..34` at 320x480); a tap inside it opens the **CONTROL**
page, and a tap anywhere else on the face does nothing. The provisional Slice-1
whole-screen lamp-cycle tap is gone. CONTROL is a five-row page laid out from
the live display size (`control_layout()`), so 320x480 (rows at
y = 48/134/220/306/392, h = 78) and 480x320 (y = 34/91/148/205/262, h = 49)
come out of one table, and each row shows the value it acts on:

| Row | Button | Rect at 320x480 | Action |
|---|---|---|---|
| 0 | `MODE <MODE> <ON\|OFF>` | x 8..312, y 48..126 | `svc_led_set_mode((mode + 1) % 3)` — OFF -> MANUAL -> AUTO |
| 1 | `BRI- <n>%` | x 8..156, y 134..212 | `svc_led_set_brightness(n - 10)`, floored at 0 |
| 1 | `BRI+ <n>%` | x 164..312, y 134..212 | `svc_led_set_brightness(n + 10)`, capped at 100 |
| 2 | `CYCLE LAMP <ON\|OFF>` | x 8..312, y 220..298 | `svc_led_set_cycle_enable(!cycle_enable)` |
| 3 | `BL <AUTO\|MAN> <n>%` | x 8..312, y 306..384 | `svc_backlight_set_auto(!auto)` |
| 4 | `BACK` | x 8..312, y 392..470 | back to the clock face |

Hit-testing is display-space and shared with the renderer: `rect_hit()` is
half-open on every edge (`x >= r.x && x < r.x + r.w`, same for y) so two buttons
that share an edge can never both claim a point, the face tests the single
`face_set_rect()` rect, and CONTROL rebuilds the same `control_layout()` rects
and takes the **first** hit, so one tap is one action. Only
`HIL_TOUCH_EVENT_DOWN` counts, the 300 ms debounce is unchanged, and a lamp
button whose `svc_led_get_state()` snapshot is unavailable is dropped rather
than guessed (a mode outside the enum is still treated as OFF before the
modulo). The AP branch is untouched: taps are still drained after it and the
queue is still `xQueueReset()` on the way out of provisioning.

Render-on-change is kept and extended: the panel records which screen owns it
(`ui_state_t` since B8, 2026-12-09; a `FACE_...` / `CTL_...` draw-key prefix
before that), so a page switch always forces a `DM_CMD_CLEAR` plus a
full repaint, and the CONTROL key is the six padded labels — mode + lamp on/off,
lamp brightness, cycle, backlight AUTO + live percent — so a tap, an `svc_led`
decision (AUTO lighting the lamp at Maghrib) and an `svc_backlight` AUTO ramp
all reach the panel through the same path. Every label is padded to a fixed
column count (15 / 9 / 9 / 14 / 12 / 4) because a scaled glyph blit paints its
own background: a shorter value can never leave the previous value's tail on
screen, and the space glyph is 8 px wide in the placeholder font, so the pad
really does erase. Frame budget: the face is 1 clear + 3 + 2 + 3 = 9 commands,
the control page 1 clear + 1 title + 6 rects + 6 labels = 14, both under
`DM_MAX_CMDS_PER_FRAME` 16. `ui_producer` gained `REQUIRES svc_backlight`
(same-layer, downward only) and its task stack went **4096 -> 5120 B**, because
the control page builds its own `dm_frame_t` inside the render call while the
clock face's frame slot is still live. **Hardware verification pending** with the
rest of the touch work (`bringup.md`, `night-lamp-design.md` §10).

**`ui_producer` panel state: enum + hash, no retained key (2026-12-09, B8).** The
`char s_last_text[160]` buffer and the `UI_KEY_AP` / `UI_KEY_FACE` /
`UI_KEY_CONTROL` prefixes are gone. What the panel shows is now a
`(ui_state_t, uint32_t)` pair in `ui_producer.c`: `s_panel_state`
(`UI_STATE_UNKNOWN` / `_AP` / `_FACE` / `_FACE0` / `_CONTROL`) names the screen
that owns the glass, and `s_panel_hash` is FNV-1a over that screen's own inputs
(the SSID and passphrase for AP, the seven padded control labels, the clock line
+ both dates + the banner flag + the lamp badge, or `display_face0_key()`'s tick
key for the parchment face). A screen repaints when either differs. Two
properties are worth stating because they are what the string key got for free
and a hash does not: the **state is compared first**, so a 32-bit collision can
only delay a redraw *within* one screen and can never show a different one; and
`UI_STATE_UNKNOWN` is the initial value and the value all three invalidation
paths restore (panel re-init, AP exit, a finished bake), so the "already drawn"
check cannot swallow a repaint a cleared panel needs. `_FACE` and `_FACE0` are
separate states on purpose — the classic face must still emit its `DM_CMD_CLEAR`
when it takes the panel back from the parchment face, which the old prefix test
did only incidentally (`F0T|...` does not start with `FACE_`). Nothing about the
provisioning credential is retained any more: the passphrase and the SSID are
hashed as they are read and stored nowhere (the old key kept the SSID in clear
for the whole run). Cost and structure: `.text` 10 637 -> 10 600 B at `-Og`
(12 481 -> 12 721 B at `-O2`), `.bss` 769 -> 617 B against the same
`[env:single_mcu]` flags; the three key buffers (48 + 160 + 160 B) are off the
producer task's stack, which stays at 7168 B as margin. The AP branch, 80 lines
inline in the task, became `render_ap_screen()`; the file was **not** split into
three renderers — they share `s_page`, `s_cfg`, the lamp badge, the face-0 bake
state, the touch queue and six static helpers, so a split would publish an
internal header instead of removing coupling. **Hardware verification pending**
(all four screens). Full record: `DEFERRED_WORK.md` item B8.

**Portal copy pass (2026-12-02).** The three Device-tab cards were rewritten in
layperson language — **Display Backlight is now Screen Brightness** — with the
engineering detail left in `docs/hardware.md` §4–§6 rather than on the page. No
id, JS function, endpoint or client-side guard changed; `index_html.c`
regenerated (**81 844 B**, byte-identical to `www/index.html`). Full mapping in
the "Layperson copy pass" paragraph under "Web / config work (in progress)".

**LCD backlight service (2026-12-01).** The LEDC backlight is no longer dormant:
new layer-5 component `components/svc_backlight` (`svc_backlight_start()`,
`svc_backlight_set_percent()`, `svc_backlight_get_percent()`) owns the panel
level, and `main` + `svc_http` are its only callers. `svc_config` grew
`backlight_percent` (`uint8_t`, NVS `backlight_pc`, default **100**, range
**0..100**), appended at the end of `svc_config_t`, validated on write *and* on
load (a stored value above 100 warns and keeps the default; a setter call above
100 returns `ESP_ERR_INVALID_ARG` and is **not** clamped). **0 is legal** — a
dark panel at night — and is never confused with an error. Boot order:
`svc_config_start()` -> **`svc_backlight_start()`** -> `ui_producer_start()`;
`svc_backlight_start()` initialises the HIL, reads the persisted level and
writes it to the PWM **before returning**, and writes hardware first / NVS second
so a dead NVS still dims the panel. This closes a trap: `pdl_board_init()` no
longer drives GPIO8 at all (the plain-GPIO-high block is gone; LEDC is now the
sole owner of the pad), and `HAL_Backlight_Init()` starts at duty 0, so a
service that initialised without applying a level would leave the panel dark for
the rest of the uptime. The visible cost is the honest one: the panel is dark
from reset until that first `hil_backlight_set()`. Web: `GET /api/config`
returns `backlight_percent`, `POST /api/config` routes it through
`svc_backlight_set_percent()` (through the existing `APPLY_NUM` 0..100 check, so
101 is a `400 partial_apply`, not a clamp), and the portal has a **Screen
Brightness** card on the Device tab (titled *Display Backlight* until the
2026-12-02 copy pass) — one 0–100 slider with a live readout in the
single `saveConfig()` payload, no new endpoint, no reboot. `index_html.c`
regenerated with `scripts/embed_html.py` (page was 79 527 B at that point). `main` and
`svc_http` both gained `REQUIRES svc_backlight` (same-layer, downward only;
`svc_backlight` requires `hil` + `svc_config` + `freertos` and nothing else, so
no cycle). **Deliberately not implemented, and documented as such in
`svc_backlight.h`:** the `brightness_mode` presets, fades, and the LCD
`night_lamp_enable` schedule — all three are still stored-only keys. (The fourth,
`auto_brightness`, was wired on the same day: see the AUTO entry above.)
Build: see the build note at the top of this file. **Hardware
verification pending:** 5 kHz whine and the dimming curve below ~10 %
(`bringup.md` Stage 1, item 7).

**Night-lamp web control (2026-11-29).** The lamp is now configurable from the
existing portal; **no new endpoint was added**. `GET /api/config` returns six new
keys — `led_mode`, `led_color` (one 0xRRGGBB integer), `led_brightness` (0–100),
`led_cycle_enable` (JSON bool), `led_manual_on_min` and `led_manual_off_min`
(minutes since local midnight) — and `POST /api/config` accepts the same six and
applies mode/colour/brightness/cycle through `svc_led_set_mode()`,
`svc_led_set_color()`, `svc_led_set_brightness()` and
`svc_led_set_cycle_enable()`, i.e. **the same call the panel tap makes**, so a
browser write and a panel write share one path and one source of truth. The
manual window has no `svc_led` setter (the service only reads it), so it goes
through `svc_config_set_led_manual_window()` and is applied **before** the
setters above: those wake the automation task, and the wake re-reads the whole
config, so the window is live immediately instead of on the next 30 s tick.
Validation is integral-and-range before any cast (mode 0..2, colour
1..0xFFFFFF — 0 is rejected because black is mode OFF, brightness 0..100,
minutes 0..1439 and mutually different); a rejected field returns the existing
`400 partial_apply`. Auth is unchanged: the GET is open, the POST needs the token
like every other field of that payload. `www/index.html` gained a **Night Lamp**
card in the Device tab (mode select, colour picker, 0–100 slider with live
readout, cycle checkbox, and on/off time inputs shown only in MANUAL) wired into
the one save flow; `components/svc_http/src/index_html.c` was regenerated with
`scripts/embed_html.py`. `svc_http` now `REQUIRES svc_led`. Build:
`pio run -e single_mcu` SUCCESS — RAM 14.0 % (45 916 B), Flash 29.2 %
(1 225 617 B, +11 969 B: the page grew by 10 207 B), no warnings.

**This is the authoritative list of what is implemented vs. what is
not.** Where another doc mentions a gap, this file has the detail.

---

## Design intent

- No user-facing buttons. BOOT/EN on the PCB are development aids.
- All user configuration — WiFi, time, prayer settings, display,
  firmware updates, factory reset — goes through a web UI.
  The web UI is **in progress**; see "Web / config work (in progress)".
- Prayer times, adhan, and jamat follow the three-tier model in
  [prayer-times-model.md](prayer-times-model.md).

---

## Implemented (working code)

**SPI moved to the native SPI2 IOMUX pads (2026-12-12, firmware follow-up to the
PCB change).** The updated V4 schematic puts the shared SPI bus on the pads the
ESP32-S3 routes natively for SPI2 -- SCLK **IO12**, MOSI **IO11**, MISO **IO13**,
display CS **IO10** (`components/esp_hal_gpspi/esp32s3/include/soc/spi_pins.h` in
the installed framework) -- and the signals it displaced took the pads the move
released: display DC IO10 -> **IO4**, touch INT IO11 -> **IO5**, and the RTC INT
line, unwired until now, is on **IO6**. IO7 is free. `pdl_pins.h` carries the
seven numbers; `main/Kconfig.projbuild` moved `BOARD_LCD_CS` 7 -> 10 and
`BOARD_LCD_DC` 10 -> 4 in the same change because the display driver reads
*those* and would otherwise keep driving the old pads -- `pdl_pins.h` alone moves
only the three SPI signals. No logic changed anywhere.

Two traps this change leaves in place. (a) **The effective CS/DC values come
from `sdkconfig.single_mcu`, not from the Kconfig defaults** -- the persisted
file still says 7/10 until it is deleted and regenerated, so a build made
without that step keeps the panel on the old pads while `pdl_pins.h` claims
otherwise. (b) `PDL_PIN_RTC_INT` went from `-1` to 6, which activates the three
RTC branches in `pdl_board_init()` that were compiled out -- the `PINDBG` line,
`validate_pdl_pins()`, and input + internal pull-up + `GPIO_INTR_NEGEDGE`. No
GPIO ISR service exists anywhere in the tree, so the edge is latched at the
peripheral and never dispatched: dormant, not broken, and nothing may read time
off the square wave.

**Bench gate (not yet run):** panel up at 20 MHz, a panel ID read that comes
back over MISO (`RDDID`), and a touch tap accepted -- all in one boot. A
transposed SCLK/MISO still "works" at 20 MHz, so the pass condition has to prove
the bus is on the IOMUX route rather than the matrix; see
[DEFERRED_WORK.md](DEFERRED_WORK.md) D1-D2 for what a swap costs.

**Completed 2026-11-22 (follow-up review closed).** The Claude follow-up review
of 21 Nov 2026 is fully addressed: every finding is merged and documented, and
`docs/sessions/RESUME_6.8_1511.md` records each item as DONE. What remains open
is hardware verification only — see "Open verification" in that ledger.

| Item | Scope | Status |
|---|---|---|
| **Setup AP timeout parity** | One `arm_ap_timeout()` gives the Setup **and** Recovery AP the same bounds — 15 min idle (any exempted HTTP request restarts the window) or 30 min absolute, whichever first. A Setup exit holds the link down for a deterministic 10 min (`SVC_NETWORK_COOLDOWN_US`, both failure counters frozen) and then re-enters through `svc_network_stop()` + `svc_network_start()` with a rotated passphrase, instead of looping or staying up forever. A Setup exit with still no credentials stored reboots (`esp_restart()`) instead of re-entering in place — 2026-12-26 crash fix. Details: §`svc_network` below, `docs/Architecture.md` §4.3, `docs/boot.md` | ✅ DONE 2026-11-22 |
| **Quick Setup city presets** | Nine-city `k_city_presets[]` in `svc_config.c` (Horsham, Crawley, London, Lahore, Bahawalpur, Penang, Jeddah, Toronto, New Jersey); Horsham, UK is the factory default, so an erased board boots with `location_valid == true` and `location_name == "Horsham, UK"`. The "Quick Setup: Select Your City" dropdown in `www/index.html` fills the form client-side (nine mirrored entries) and then calls `POST /api/config/preset`. Details: the bullet below and `docs/prayer-times-model.md` §5 | ✅ DONE 2026-11-22 |
| Power-cut slow path (PR #158) | `SVC_NETWORK_UNREACHABLE_FAIL_THRESHOLD` 8 -> 24, so an ordinary outage no longer strands the clock on the provisioning AP while the router is still booting | ✅ DONE 2026-11-21 |
| CR #4 unified provisioning AP (PR #159) | WPA2-PSK for both entry paths, 16-char API token, reason `205` in the auth-class set | ✅ DONE 2026-11-22 |
| RTC write-verify fix (PR #160) | `rtc_roughly_equal()` compares UTC epoch seconds with a 1 s tolerance, so a readback that straddles `:59 -> :00` is not a false mismatch | ✅ DONE 2026-11-22 |
| Harness config restore (PR #161) | The scenario runner snapshots the board's own latitude/longitude/method through the open `GET /api/config` before seeding, and restores it via `/debug/ntp` in the same request | ✅ DONE 2026-11-22 |

- **Boot:** logging, factory reset (parameter flag or
  `POST /api/factory-reset` persistent request), NVS, FATFS `/storage`,
  OTA partition logging, hand-off to kernel.
- **App rollback (PR 4.6, extended 2026-11-15):** `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`;
  `app_main()` calls `esp_ota_mark_app_valid_cancel_rollback()` at the
  end, after every service (`svc_config`, `svc_time`, `svc_timetable`,
  `svc_prayer_engine`, `svc_network`, `svc_http`, `svc_audio`,
  `svc_scheduler`, `svc_touch`, plus the Kconfig-gated `audio_test`) has
  started. (#129 R2 moved this call from `boot_manager_init()`, where it
  ran before any service was up.) An image that crashes or resets before
  that point is reverted to the previous slot on the next reset.
  **(CR #3, 2026-11-15)** Further gate: if `svc_http_start()` fails,
  `app_main()` calls `esp_ota_mark_app_invalid_rollback_and_reboot()`
  instead of mark-valid, because a firmware with no HTTP server has no
  recovery path (no config UI, no OTA endpoint, no reboot endpoint). The
  other services stay non-fatal: svc_time/svc_network/svc_scheduler
  failures leave the clock running and the device recoverable on the
  next flash. A "stability delay" (mark valid after N seconds of clean
  run) is deliberately not added — it would delay every healthy boot
  for no failure mode it would actually catch.
- **OTA over HTTP (PR 4.7):** `POST /api/ota` in `svc_http` streams a
  raw firmware image (`application/octet-stream`) to the inactive OTA
  slot via `esp_ota_begin` / `esp_ota_write` / `esp_ota_end` /
  `esp_ota_set_boot_partition`, then reboots. Guarded by a compile-time
  `X-OTA-Token` shared secret (`OTA_SHARED_TOKEN`) and a build-time
  `#error` if `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is not set. On any
  failure calls `esp_ota_abort()` and leaves the running image
  untouched.
- **svc_http security batch (PR 3):** every numeric config field is
  validated (integral + range) before any int cast, closing the
  `{"high_lat_rule": 257}` → 1 truncation bypass on `uint8_t` and
  `uint16_t` fields. All state-changing endpoints (`POST /api/config`,
  `/api/config/preset`, `/api/wifi`, `/api/reboot`, `/api/factory-reset`,
  `/api/timetable`, `/api/timetable/regenerate`, `DELETE /api/timetable`,
  and `POST /api/ota`) require `X-Chronolink-Auth: Bearer <16-hex>` where
  the token is generated on first boot, stored in NVS namespace
  `svc_http` key `api_token`, and printed once to serial. OTA refuses to
  run while `OTA_SHARED_TOKEN` is still the shipped default.
- **API token length: 16 hex chars (64-bit), reduced from 64 (256-bit).**
  Short enough to type on a phone, which is what an on-site debug session
  actually needs. 64-bit security is adequate for local network admin
  operations on a mosque prayer clock: the main threat is someone already
  on the mosque WiFi, and that is mitigated by the WiFi password; the
  token's job is to block CSRF and stray writes, not to resist an attacker
  who holds that password or physical access. The change is self-healing on
  upgrade -- a stored token whose length no longer matches is discarded and
  a fresh one is generated and persisted at boot -- but the installer must
  re-paste the new value once. `www/index.html` validates 16 lowercase hex
  chars and drops a stale token from `localStorage`; `src/index_html.c` is
  regenerated with `scripts/embed_html.py`.
  Upload/OTA streaming now fails after a bounded number of consecutive
  socket timeouts (upload ~10 s, OTA ~30 s) instead of looping forever;
  upload also checks `fwrite` and rejects short writes.
- **PDL:** pin map, capability flags, pin validation and
  pre-configuration. The map matches the updated V4 PCB: the shared SPI bus on
  its native SPI2 IOMUX pads (MOSI IO11, MISO IO13, SCLK IO12, display CS
  IO10), display DC on IO4, MAX98357A SD_MODE on IO2, WS2812B night-lamp DIN on
  IO1 (via R26, 100 R), FT6336U touch RST/INT on IO3/IO5 and the DS3231SN RTC
  INT on IO6 -- `PDL_PIN_SPI_MOSI` / `_MISO` / `_SCLK`,
  `PDL_PIN_SPI_CS_DISPLAY`, `PDL_PIN_DISPLAY_DC`, `PDL_PIN_WS2812B_DIN`,
  `PDL_PIN_TOUCH_RST`, `PDL_PIN_TOUCH_INT`, all defined in `pdl_pins.h`. The
  `BOARD_LCD_CS` / `BOARD_LCD_DC` Kconfig defaults carry the same two CS/DC
  numbers because the display driver reads *those*. IO7 is free. The lamp pin now has a
  driver (next bullet): it is owned by the RMT peripheral rather than
  `pdl_board_init()` because `rmt_new_tx_channel()` routes the signal, so it
  stays out of the `PINDBG` dump and `validate_pdl_pins()` by design -- an
  invalid pin surfaces as that call failing. The two touch pins are owned the
  same way by the touch driver (`hal_touch_ft6336u.c`), which configures
  GPIO3 as the reset output and GPIO5 as the polled INT input itself, so they
  are absent from `PINDBG` / `validate_pdl_pins()` for the same reason: an
  unusable pad surfaces as `HAL_TOUCH_Init()` failing, not as a boot warning.
  The backlight pin (GPIO8) is no longer configured by `pdl_board_init()` at all:
  the old plain-output-high block is removed, because `HAL_Backlight_Init()`
  hands the pad to LEDC channel 0 and a plain GPIO write afterwards would make a
  second owner for one pad. Validation is not ownership, so
  `validate_pdl_pins()` still checks it and `PINDBG` still prints it. GPIO8 is
  therefore undriven from reset until `svc_backlight_start()` applies a level --
  a window of a few milliseconds, not a fault.
- **HAL:** GPIO, I2C (mutex-guarded), shared SPI (mutex-guarded),
  DS3231SN RTC with oscillator-stop detection and ISO-8601 weekday
  computation on write, RTC-absent short-circuit, and hour/date/year
  validation on set, display router, ST7796S
  backend, `hal_gfx`, sensor registry with SHT4x/BME280/VEML7700
  drivers, MAX98357A audio, WS2812B night lamp over RMT (`hal_ws2812b.c`,
  ESP-IDF v5+/v6 RMT API: `rmt_new_tx_channel`, bytes encoder for the GRB bit
  stream, copy encoder for the 300 us latch, 20 MHz resolution, channel
  mutex; initialised on first use, not by `HAL_Init()`), FT6336U capacitive
  touch (`hal_touch_ft6336u.c`: I2C0 at 0x38, RST GPIO3 with a 10 ms low /
  300 ms settle reset, INT GPIO5, one 5-byte burst from `TD_STATUS` 0x02 per
  sample, event from `TOUCH1_XH`[7:6], coordinates clamped to 319x479 -- the
  panel's own 320x480 portrait frame, **measured on the rig 2026-12-26** -- with
  one `W` log per clipped press (the clamp used to destroy the evidence of a
  wrong frame silently),
  ACK-based presence probe on 0xA8/0xA3 with 3 attempts, every transfer
  through `HAL_I2C_Read`, polled -- no GPIO ISR because the bus mutex cannot
  be taken from an ISR; initialised on first use, not by `HAL_Init()`, whose
  boot path must not absorb the ~310 ms reset; **hardware verification
  pending:** whether the module fits its own pull-up on INT), LCD backlight PWM
  (`hal_backlight.c`: LEDC channel 0 / timer 0 in `LEDC_LOW_SPEED_MODE` -- the
  only mode the ESP32-S3 has -- 5 kHz, `LEDC_TIMER_10_BIT`, `LEDC_AUTO_CLK`, no
  output inversion, interrupt left at `LEDC_INTR_DISABLE` because IDF 6
  deprecates the `intr_type` field; percent 0..100 clamped and mapped to duty
  0..1023 via `ledc_set_duty()` + `ledc_update_duty()`; init is idempotent and
  leaves the panel dark until a level is set; no Deinit, the channel is held for
  the uptime; **hardware verification pending:** audible whine at 5 kHz and the
  dimming curve below ~10 %), driver SDK for one
  custom display driver.
- **HIL adapters** for display, RTC, sensors, audio, night lamp (`led_api.h`:
  RGB -> GRB conversion, whole-strip colour, `HIL_NIGHTLAMP_LED_COUNT`
  default 1, the single fitted LED1), touch (`touch_api.h`: FT6336U one-sample
  read with the event flattened to 0..3, outputs zeroed on failure, cached
  `hil_touch_pressed` flag), backlight (`backlight_api.h`: LCD backlight PWM on
  GPIO8, percent
  0..100 with the clamp left in the HAL, no cached or persisted level, no fade --
  `svc_backlight` is its only caller, and the level itself lives in
  `svc_config` as `backlight_percent`), GPIO, I2C, SPI.
- **Touch input service (`svc_touch`, layer 5):** one task (`touch`, 4 KB
  stack, `tskIDLE_PRIORITY + 2`, core 0) polls `hil_touch_read()` every 20 ms
  (50 Hz) and publishes `EVENT_TOUCH_INPUT` (7) with a
  `touch_event_payload_t { x, y, event }` per edge. Because the FT6336U
  reports a release as `HIL_TOUCH_EVENT_NONE` rather than `_UP`, the service
  tracks the previous sample and synthesises the UP itself -- see the
  `svc_touch` section below for the full edge table. Its **first consumer is
  `ui_producer`** (layer 6): the clock face carries a lamp badge and a corner
  SET button, and the CONTROL page behind it has six hit-tested buttons (lamp
  mode, lamp brightness -/+, lamp cycle, backlight AUTO, back) — Slice 1 plus
  Slice 2c of the night-lamp UI. See the Slice-2c paragraph at the top of this
  file and `night-lamp-design.md` section 3.1.
- **Kernel:** event bus, tasks, safe-mode skip, and a kernel-owned
  `event_dispatch_task` created first in `core_os_start()`. Since 2026-12-07
  both entry points return `esp_err_t`: `core_os_init()` returns
  `ESP_ERR_NO_MEM` when the event or state queue cannot be created (fatal —
  it happens before `event_bus_init()`) and `ESP_OK` when only the 1 Hz
  heartbeat timer failed (warned, degraded); `core_os_start()` returns
  `ESP_FAIL` naming whichever of the four task creates failed.
  `boot_manager_init()` checks both and `app_main()` aborts before any
  service. See "Boot failure is now reported" below.
- **Event bus consumer:** `event_dispatch_task` (`core_os`) drains the
  kernel event queue, so publishes no longer fill the queue and evict
  older entries. It logs each event at DEBUG and then calls
  `event_bus_dispatch()`. `event_bus_subscribe(q, type)` registers a
  queue to receive copies of selected events; `event_bus_dispatch()`
  forwards matching events non-blocking, up to
  `EVENT_BUS_MAX_SUBSCRIBERS` (**16** since 2026-11-29; it was 8, and the
  tree already registered 9 rules, so one was being rejected with "table
  full" at boot). The twelve rules registered today: `ui_producer`
  (`EVENT_TOUCH_INPUT`), `svc_time` 2, `svc_prayer_engine_service` 2,
  `svc_led` 2, `svc_audio` 1, `svc_scheduler` 2, `ui_lvgl` 2
  (`EVENT_PRAYER_TIMES_UPDATED`, rig only, Phase 2b; `EVENT_TOUCH_INPUT`, rig
  only, the touch menu, 2026-12-26). `svc_time` was the first
  subscriber (PR 5b-2): it registers for `EVENT_NETWORK_CONNECTED`.
  **Failure policy (2026-12-07, B3):** `false` has exactly two causes — NULL
  queue, or table full — and neither is reachable at boot: every call site
  passes a queue it created a few statements earlier (and returned an error if
  that create failed), and all twelve rules are registered once from a
  `s_started`-guarded `start()` into a table that never grows. `event_bus.h`
  now holds the rule list as `EVENT_BUS_BOOT_SUBSCRIPTIONS` (**12**, raised
  from 10 by Phase 2b with `EVENT_BUS_BOOT_HEADROOM` 6 -> 5, then to 12 with
  headroom 4 for the touch menu, capacity unchanged
  at 16) with a `_Static_assert` tying `EVENT_BUS_MAX_SUBSCRIBERS` to budget +
  headroom, so a trimmed capacity — or a budget raised without raising capacity
  — breaks the build instead of deafening one service at boot. No caller
  escalates a `false`
  — each service has a documented fallback and `svc_audio` stays non-essential
  by decision; the split is recorded in the same header. See "Event-bus
  subscribe failure policy" below.
- **Services:** `svc_network` (WiFi station), `state_manager`, `svc_config` (NVS-backed installation config: location, method, madhab, iqamah offsets, adhan mode, display preferences, high-latitude rule, adhan offsets, zawal buffer — storage + accessors only, no calculation or hardware). **PR 5.1a additions:** seasonal jamat config (`jamat[5]` with per-prayer winter/summer anchor+offset and shared rounding, plus a `season` struct with fixed summer/winter transition dates) and named presets (originally `SVC_CONFIG_PRESET_UK` / `_PAKISTAN`, replaced on 2026-11-22 by nine city presets — see the Quick Setup bullet below). Legacy `iqamah_offset_min[]` retained as deprecated mirror of `jamat[i].winter.offset_min` for backward compatibility (removal in 5.1c; `refactor(config): drop iqamah mirror`). **PR #146/#147 additions:** `hijri_offset_days` (`int8_t`, -3 to +3) and `hijri_calc_method` (`uint8_t`, 0=Kuwaiti, 1=Umm al-Qura) replace the old `ramadan_windows[]` table. Uses an algorithmic Gregorian-to-Hijri conversion (with a 158-year KSA bitmask) to compute `is_ramadan`.
- **Quick Setup city presets (2026-11-22):** `SVC_CONFIG_PRESET_*` is now a
  nine-city table (`k_city_presets[]` in `svc_config.c`): Horsham, Crawley,
  London, Lahore, Bahawalpur, Penang, Jeddah, Toronto, New Jersey. A preset
  seeds latitude, longitude, `location_valid`, method, `high_lat_rule`,
  madhab, `hijri_calc_method` and `hijri_offset_days`, and seeds
  `location_name` only when it is empty. It deliberately does NOT touch
  `jamat[]`, `season`, `adhan_offset_min[]` or the display preferences, so
  congregational times survive a city change (see
  `docs/prayer-times-model.md` section 5). `set_defaults()` now applies the
  **Horsham, UK** preset (Moonsighting, high-lat AUTO, Standard madhab,
  Kuwaiti Hijri), so an NVS-erased board has `location_valid == true` and
  produces prayer times as soon as the RTC is trusted; jamat anchors stay
  DISABLED and adhan margins 0 until the installer sets them. The default
  timezone is `svc_time`'s UK POSIX string, which matches the default
  location. `svc_config_apply_preset()` persists the new fields (including
  the microdegree lat/lon) to NVS; the preset index itself is never stored.
  The web control (`#quick-setup-city`) is therefore a **UI-only index**: it
  returns to its placeholder after a reload, and `GET /api/config` remains the
  authoritative source. Picking a city writes its name into `loc_name` when the
  box is empty or still holds another preset's name, so switching cities
  updates it while a name the installer typed (e.g. "Masjid") is preserved.
  The dropdown also returns to its placeholder as soon as the installer edits
  any field a preset seeds (`#loc_name`, latitude, longitude, method, madhab,
  high-lat rule, Hijri method, Hijri offset) or saves the configuration
  successfully, so a preset name never stays visible over manual overrides.
- **Hijri date display (2026-11-15, numeric format):** `svc_config_get_hijri_date()`
  exposes the Islamic calendar to other layers; `svc_prayer_engine_service`
  populates `svc_prayer_engine_times_t.hijri_{year,month,day}` plus full
  and short month-name strings; `GET /api/prayers` gains a `hijri` object;
  the web UI shows `18 Jumada al-Ula 1447 AH`; the clock face draws
  `Sun 15 Nov 2026` and `18/05/1447` below `H:MM AM/PM` (numeric form —
  uniform width, language-agnostic, Latin digits; no non-English month
  bitmaps needed). Both date
  lines are hidden when the RTC is untrusted. During Ramadan, the Hijri
  line naturally reads `7 Ramadan 1447` — no separate day counter. Fixed
  `jdn_to_hijri_uaq()` pre-1924 fallback (was `jd-1`, now `jd`) and
  post-table fallback (was `jd-1`, now `jd+1`); both latent because the
  firmware guards year `[2020, 2100]`, reachable only via the
  host-compilable `hijri_calendar.c`. New tests in
  `prayer_host_tests/test_hijri_calendar.cpp`: UAQ vs tabular parity at
  1447 AH, pre-1924 and post-2076 fallback regressions, offset interaction
  with the UAQ path, month-name bounds.

- **`svc_prayer_engine` (PR 13):** pure C++ prayer time calculation. Standalone library in `components/svc_prayer_engine/include/prayertimes/` (no ESP-IDF dependency; usable outside this project). Computes Fajr, Sunrise, Dhuhr, Zawal Start, Asr, Asr Yellowing (preferred end), Maghrib, Sunset (true astronomical), Isha, Islamic Midnight for a given date, coordinates, timezone offset, and method (MWL, ISNA, Egyptian, Karachi, Umm al-Qura, Jafaria, Moonsighting Committee, Custom Angles). High-latitude fallback supports AUTO (seventh-of-night above 48° latitude, middle-of-night at or below 48°), plus explicit NONE, MIDDLE_NIGHT, SEVENTH_OF_THE_NIGHT, and ANGLE_BASED rules selectable via the wrapper. Default is AUTO. **Verified against AlAdhan API** across four global cities (Horsham, Karachi, Makkah, New York) — Fajr/Sunrise/Dhuhr/Maghrib/Isha within ±30 s after PR 19 (sub-minute precision). As of PR #133 the engine rounds start-of-window fields **up** and end-of-window fields **down** to the whole minute before publication (see [prayer-times-model.md](prayer-times-model.md) §2.1); every published field remains minute-aligned, and displayed times may differ from the sub-minute AlAdhan comparison by up to one minute in the safe direction (never earlier than the astronomical instant for start-of-window; never later for end-of-window). The underlying astronomical calculation is unchanged. Asr is intentionally *not* compared to AlAdhan: AlAdhan samples solar declination at noon, while this engine samples at the Asr instant, so the post-PR-19 Asr differs from AlAdhan by up to ~100 s in favour of the more accurate iterated declination. Wrapper API: `svc_prayer_engine_calculate()`. The high-latitude fallback uses clamping (PrayTimes.org style) rather than NaN-only. AUTO selects one-seventh-of-night whenever |lat| > 48° or any twilight angle the method uses is unreachable at the summer solstice (|lat| > 66.5 − angle). The unreachable-angle branch covers Egyptian from ~47.0°N — the exact-48° boundary is no longer special-cased. Middle-of-night is used otherwise (Middle East, South Asia). Both branches depend only on latitude + method, so the rule cannot flip mid-year.

  Islamic midnight is max(sunset→clamped-Fajr midpoint, Isha) — never earlier than Isha, and continuous day-to-day (the old "fall back to a sunrise-based definition when midnight < isha" jumped by up to 1.4 h near the clamp boundary). Isha and midnight are computed as offsets from the wrapped maghrib/sunset values, so the maghrib→isha and sunset→midnight intervals stay correct even when civil time is far from solar time (western Alaska, Jafaria at ~60°N). (PR 18) Jafaria method reachable: `svc_config_method_t` extended to `JAFARIA = 5, COUNT = 6`, matching `svc_prayer_method_t` 1:1. Date validation rejects non-existent days (e.g. 31 Feb, 29 Feb in non-leap years). `asr_yellow_sec == UINT32_MAX` when the sun never reaches 5° above the horizon (high-latitude winter); distinct from `valid == false`. On error, the API returns without writing `*out` — callers must check the return code before reading fields. (PR 19) Sun-position sampling is now iterated per event rather than fixed at 0h UT: `mid` is converged once, then each angle event and Asr is iterated 2-3× at `jd − lon/360 + t/24` until the declination sample stabilises (<1 s residual). This closes the equinox accuracy gap Claude's PyEphem review measured at ±125 s, verified on hardware 2026-10-17: Fajr/Sunrise/Dhuhr/Asr/Maghrib/Isha deltas vs the 0h-UT baseline exactly match the Python `mode2` prediction (+15 / +25 / −6 / −59 / −88 / −92 s).
- **`svc_timetable` (PR 5.5):** year-calculated prayer timetable at
  `/storage/timetable.json`. Firmware regenerates on boot / on any
  prayer config change; user can upload a mosque's own timetable. Both
  file types store final local-time seconds. Per-field fallback on
  **read** (never on upload): missing fields are computed from config
  each recalculate. Tripwire compares file values against a fresh
  engine call (>60 s mismatch serves fresh) — **firmware files only**
  (PR #125); user uploads are served verbatim per
  [prayer-times-model.md](prayer-times-model.md) §5.5. Year guard
  `[2020, 2100]`. Jamat bracket validation rejects jamat < adhan, warns
  if jamat ≥
  next prayer. Atomic write via `.tmp` + rename. Config-change warning:
  server returns 409 for partial user file unless client confirms.

- **`svc_timetable` schema v3 → v5 (feat/hijri-offset-days →
  feat/hijri-umalqura-option):**
  `SVC_TIMETABLE_SCHEMA_VER` bumped from 3 to 4, then from 4 to 5. A v3 file
  carries `"rw":[...]` (the removed `ramadan_windows[]` overrides) in the
  `calculation` block; v4 carries `"hijri_offset":N`; v5 carries
  `"hijri_offset":N` plus `"hijri_method":N` (the selected Hijri calendar, so
  a method change now also trips regen). Firmware files regenerate on the
  `cJSON_Compare` mismatch; a v<5 user upload loads silently but emits a
  one-shot `ESP_LOGW` so the operator can re-export.
  User files are still **never** auto-regenerated (mosque authority).
  Version history is documented in `prayer-times-model.md` §5.5.

- **`svc_timetable` hardening (PR 4):** internal state mutex (all public
  accessors task-safe), writer mutex shared by upload / regenerate / background
  regen, split temp files (`timetable_upload.tmp` / `timetable_regen.tmp`),
  and upload validation via `svc_timetable_validate()` before the atomic
  rename. Rejected uploads leave the live timetable untouched and return 400;
  a busy writer returns 503.
- **`svc_prayer_engine_service` (PR 15, extended PR 5.1a):** runtime service that reads `svc_config` (location, method, madhab, high-latitude rule, adhan offsets, zawal buffer) and `svc_time` (local date), calls `svc_prayer_engine_calculate()`, applies per-prayer adhan offsets (`adhan_offset_min[]`), computes zawal start (`dhuhr - zawal_buffer_min`), and publishes `EVENT_PRAYER_TIMES_UPDATED`. **PR 5.1a additions:** publishes a three-tier snapshot — `astronomical_*` (astronomical calculation + timezone, no user offsets), `*_sec` (adhan = astronomical + `adhan_offset_min[]`), `jamat_sec[]` (seasonal jamat, with per-prayer rounding) — plus auxiliary times (`sunrise_sec`, `sunset_sec`, `midnight_sec`, `zawal_start_sec`, `asr_yellow_sec`), Ramadan endpoints (`sehri_end_sec`, `iftar_sec`), and `jamat_tomorrow_sec[]` for the "tomorrow changes" notification. Consumers read finished values; no offset math in the UI. Public API: `svc_prayer_engine_service_start()`, `_recalculate()`, `_get_times()`. The event is a signal only (payload truncated to 32 bytes); consumers must call `_get_times()` for the full snapshot. Recalculation is triggered by `EVENT_TIME_UPDATE` (successful NTP sync) and by `EVENT_TIME_DATE_CHANGED` (local date or UTC offset change). (PR 17) Rolls over at midnight and at DST transitions: `svc_time` publishes `EVENT_TIME_DATE_CHANGED` when the local calendar date or the effective UTC offset changes; the service subscribes, recalculates, and self-heals within 60 s if the event is dropped. Timezone offset is taken at **noon of the target date** (not at call time), so a DST-transition day's prayer times all use the same offset. **(PR 5.8)** `recalculate()` split into three files with no behavior change: `src/adhan_calculator.{c,h}` (engine call + `adhan_offset_min[]`; returns pre-merge `raw` plus offset-applied `adhan_sec[5]`) and `src/jamat_calculator.{c,h}` (pure seasonal jamat arithmetic — season, anchor, offset, rounding). `merge_adhan()`, `merge_jamat()` and `TT_TRIPWIRE` stay in the service because they consume parsed timetable input and log. Jamat anchors are fed the **effective** (post-merge, post-tripwire) adhan tier via `adhan_result_t`; passing raw engine output would have changed Fajr/Isha jamat for uploaded mosque timetables that override sunrise/midnight. Verified byte-identical on hardware (`j_fajr=21900 j_dhuhr=46800 j_asr=51900 j_maghrib=60240 j_isha=66000`, `jamat change tomorrow` lines unchanged) and by a 305,489-case host differential test against the pre-split inline algorithm. Commits `e0d0571` (adhan) and `98c5fc0` (jamat). Design intent for the whole prayer-times model is in [prayer-times-model.md](prayer-times-model.md) §8.1.

- **`svc_scheduler` (PR 5.6):** prayer time scheduler. A 1 Hz task on core 0
  (`scheduler`, `tskIDLE_PRIORITY + 2`, 4 KB stack) reads
  `svc_time_get_epoch()` + `svc_prayer_engine_service_get_times()` and
  publishes `EVENT_PRAYER_TIME_REACHED` (id 97; payload `prayer_time_event_t`
  in `components/event_bus/include/time_events.h`) exactly once per prayer
  per day, adhan tier only (`PRAYER_KIND_JAMAT` reserved). Subscribes to
  `EVENT_TIME_DATE_CHANGED` (6) and `EVENT_PRAYER_TIMES_UPDATED` (96); both
  re-fetch the times, and -- only if the epoch read and `_get_times()` both
  succeed -- clear `last_fired_epoch[]` and pre-mark the prayers that already
  passed without publishing. A failed fetch/epoch read leaves
  `last_fired_epoch[]` and `pending_isha_epoch` intact (as of #136), so one
  NTP-step hiccup cannot make today's already-fired prayers fire twice.
  `svc_scheduler_init()` does the
  same pre-marking at boot, so a 13:00 boot does not replay the 10:00 and
  12:00 adhans. **Event subscriber state:** since `svc_audio` v1 (2026-11-25)
  `EVENT_PRAYER_TIME_REACHED` has exactly one subscriber, `svc_audio`, which
  handles the adhan tier (`kind == PRAYER_KIND_ADHAN`) and logs + drops every
  other kind. `ui_producer` still subscribes to nothing here: display state
  comes from `svc_time` and the prayer snapshot, not from this event (its one
  subscription is `EVENT_TOUCH_INPUT`, for the panel control pages). The payload
  already carries everything a consumer needs (`prayer_id`, `kind`,
  `scheduled_epoch`).
  Decision logic is pure C (`scheduler_logic.c`: no ESP-IDF, no
  FreeRTOS, no heap) and host-tested in
  `prayer_host_tests/test_scheduler.cpp` -- part of `make test`: happy path,
  DST fall-back / repeated local hour, mid-day startup, config reset,
  premark grace, lateness cap, the exact-midnight prayer (`sec[p] == 0`), and
  the `UINT32_MAX` / `valid == false` sentinels. **Invariant: epoch comparison
  only -- no `(hour, minute)` equality anywhere**, so a repeated local hour or
  an NTP step can neither double-fire nor skip a prayer. **Lateness cap:**
  a prayer more than `SCHEDULER_MAX_LATENESS_S` (120 s) in the past is
  treated as missed -- marked fired without being published -- so a stalled
  or stopped task cannot produce a burst of five catch-up adhans. Within
  the cap the old catch-up semantics are unchanged. Out of scope in v1:
  jamat firing, DS3231SN INT wake (ROADMAP Phase 6), audio (Phase 3).
  **Known limitation:** `tz_offset_minutes` is the offset at noon of the
  target date, so on a spring-forward / fall-back day a prayer before the
  transition can fire up to 1 h early / late (ROADMAP Phase 7). Fixing it
  needs a per-prayer offset in `svc_prayer_engine_times_t`; it is not a
  `svc_scheduler` bug and must not be worked around there.
  **Isha past local midnight (PR #124):** preserved across the day
  rollover via `scheduler_state_t.pending_isha_epoch`; fires once at its
  real epoch (or is marked missed if stale by >120 s). Covered by
  `test_scheduler::test_isha_rollover`. No change to
  `svc_prayer_engine_times_t` — the adapter recovers the deferred epoch
  from the previous `scheduler_day_t`.
  **Publish reliability (CR #1, 2026-11-17):** `scheduler_tick()` publishes
  via `event_bus_publish_checked()`. It snapshots `pending_isha_epoch` and
  `last_fired_epoch[]` before `scheduler_evaluate()` (which commits both
  before returning). On a failed publish -- bus full after the evict-oldest
  retry, or no queue -- it rolls the affected `last_fired_epoch[id]` back to
  its pre-evaluate value so the next 1 Hz tick re-fires, bounded by
  `SCHEDULER_MAX_LATENESS_S` (120 s; beyond that the prayer is missed, same
  as any other stall). For a failed pending Isha (id 4) it also restores
  `pending_isha_epoch`: resetting `last_fired_epoch[4]` alone would not
  retry, because `scheduler_evaluate()` had already consumed the pending
  epoch and today's Isha may still be in the future. Every other
  `event_bus_publish()` caller keeps the void wrapper (boot, network, time,
  prayer-engine snapshot) -- those signals self-heal on the next cycle.
  `scheduler_logic.c` and its host tests are unchanged. The retry path fires
  only on a full bus, so it is CI build-verified only, not host-tested.
- **`svc_audio` (v1, 2026-11-25):** adhan playback. One task
  (`svc_audio`, 6 KB stack, `tskIDLE_PRIORITY + 3`, core 0) owns a
  4-slot queue and subscribes to `EVENT_PRAYER_TIME_REACHED` (97) via
  `event_bus_subscribe()`; it never drains the kernel queue. On an
  adhan-tier event it reads `adhan_mode` and `adhan_volume` live from
  `svc_config` (one snapshot per playback; volume is sampled once and
  never re-read mid-playback), decodes `/storage/adhan.mp3`
  (44.1 kHz) with libhelix-mp3 (fixed-point, heap-resident state),
  downmixes stereo to mono, calls `audio_set_volume()` once per playback and
  then feeds each buffer to `audio_play_pcm()` -- the volume is applied inside
  the HAL's `play()` since 2026-12-24, so there is no separate apply call any
  more (`audio_apply_volume()` was deleted; since 2026-12-22 the Q15
  attenuation lives in the HAL: 0 = muted, 100 = the board's ceiling derived
  from the amplifier strap, **not** digital full scale -- see the audio-HAL
  entry below). Modes: OFF (nothing touched), FULL (whole file),
  SHORT (`SVC_AUDIO_SHORT_DURATION_S` = 10 s of the same asset, counted
  in decoded samples; reaching the cap is a normal completion).
  **I2S lifecycle:** `audio_output_start()` runs on that task at playback time
  and `audio_output_stop()` runs after the last buffer (`audio_init()` /
  `audio_deinit()` when this was written -- those HIL wrappers had zero callers
  and were removed 2026-12-23), so there is no idle
  I2S channel and no Play-vs-Deinit race. `HAL_Init()` no longer calls
  `HAL_Audio_Init()`; `MAX98357A I2S ready` now appears at the first
  adhan (PR changed `chronolink_hal/src/hal_init.c`, `docs/boot.md`).
  **Amplifier lifecycle:** SD_MODE is GPIO2 (`PDL_PIN_AUDIO_SD_MODE`), driven
  through R27 (56K 1%) into R15 (10 kR) to GND on the amp side of R27, R21
  DNP; GPIO2 high = 0.46V typ = (L/2 + R/2) summed mono, low = shutdown.
  `pdl_board_init()` drives the
  pin low, so the amplifier is in shutdown (0.6 uA) from the first
  instruction and a boot cannot click. Since 2026-12-22 the per-playback
  pair is `HAL_Audio_OutputStart()` / `HAL_Audio_OutputStop()` (HIL
  `audio_output_start()` / `audio_output_stop()`): the amp is enabled and the
  HAL waits the >= 10 ms tON guard so it is fully out of shutdown before the
  first sample, and THEN I2S comes up; on teardown the amp goes back to
  shutdown after the silence flush and BEFORE the channel is deleted. `HAL_Audio_AmpSetEnabled()` is still the only
  writer of SD_MODE; `HAL_Audio_Init()` enables the amplifier implicitly and
  `HAL_Audio_Deinit()` releases it iff this driver enabled it. `svc_audio`
  therefore owns two resources -- decoder and output -- each released iff it
  was acquired.

  **Failure classes:** 1 (asset absent) logs and emits nothing; 1b
  (`MP3InitDecoder()` returned NULL) and 2a' (decode-buffer allocation
  failed) emit `EVENT_AUDIO_ERROR` (stage=DECODE, partial=0) with **no
  deinit**, because both happen before the output start (`audio_init()` when
  this was written); 2a (no frame) and
  2a'' (decoded rate != 44100) emit the same event and do deinit; 2b
  (read error) stage=READ; 2c (mid-stream decode failure) stage=DECODE;
  3a'/3a are one path since 2026-12-22 (`audio_output_start()` false: amplifier
  enable failed, or I2S init failed, or — on the ES3C40P rig — no audio output
  path at all), stage=HAL_INIT and **no deinit**; 3b
  (`audio_play_pcm()` false) stage=HAL_WRITE. Deinit runs iff init
  succeeded; the amplifier is disabled iff this playback enabled it; the
  per-playback decoder is freed iff `MP3InitDecoder()` succeeded. Before
  deinit, >= 2 HAL DMA chunks of digital zeros are
  written so the amplifier does not click (AMEND-2), and decode recovery
  is bounded (8 non-productive decodes or 64 KB without a frame) so a
  damaged file cannot hang the task. Duplicate requests are logged and dropped after playback
  (the queue is drained non-blocking), never played late. Publishes
  `EVENT_AUDIO_STARTED` (98) just before the first PCM write,
  `EVENT_AUDIO_COMPLETED` (99) after deinit, `EVENT_AUDIO_ERROR` (100)
  on the classes above; the two payload structs live in `event_bus.h`.
  Inserted in `main.c` on `svc_http_start()`'s success path, before
  `svc_scheduler_init()`; non-fatal, with **no** rollback gate. Design:
  `docs/audio-adhan-design.md`. **Not yet hardware-verified:** §7 of that
  document (sizes, stack high-water, free heap) is marked *pending build*.
- **Application (layer 6):** `display_manager`, `ui_producer`,
  `font_engine`, `font` -- UI and display logic, not services
  (Constitution section 11).
- **`svc_time`:** RTC + NTP + POSIX TZ; the first event-bus subscriber
  (`EVENT_NETWORK_CONNECTED`); publishes `EVENT_TIME_UPDATE`; ticks the
  snapshot once a second (PR 5c). Details in the `svc_time` section below.
- **Phase 3 time & prayer state machine (`feat/time-state-machine`):**
  hourly RTC correction (system clock snaps to RTC once per clock hour
  if drift > 1 s), 23:00 daily NTP sync (fresh RTC time once per local
  date; skipped if offline; no retry on failure), and
  `svc_time_get_last_sync_time()` telemetry (UTC epoch of last successful
  sync, persisted to NVS `time/last_sync_utc`). `svc_prayer_engine_service`
  delays a pure date rollover recalculation until 00:01 (DST still
  recalculates immediately). Details in the `svc_time` section below.
- **Live clock face (PR 6):** `ui_producer` polls `svc_time` at 250 ms and
  submits a frame only when the formatted local string changes. (Superseded
  by PR 8's scaled RGB565 text and PR 5.5b's single-string + optional
  banner architecture; this bullet records the historical PR 6 design.)
  The old placeholder (which only called `display_manager_init()`) is gone.
- **Scalable time face (PR 8):** `ui_producer` renders `H:MM AM/PM`
  via `font_engine`'s new `FONT_FORMAT_RGB565` path. `HAL_GFX_BlitScaled`
  is a new HAL primitive; `FONT_UI_SANS` (id 1) is a placeholder RGB565
  font pending a project TTF (Inter SemiBold, SIL OFL). Layout is
  panel-derived (fits width and height). The mono `FONT_FORMAT_MONO_1BPP`
  path is unchanged and remains the correct representation for 1-bit
  panels (MAX7219, dot-matrix).
  A generator script `scripts/generate_font_ui_sans.py` supports both
  TTF and built-in placeholder modes; the placeholder can be
  regenerated with `--builtin`.

### Display faces — face 0 parchment (2026-12-05, contract completed 2026-12-06)

- New layer-6 app-support component `display_faces`: a pure-C face registry
  that only fills `dm_frame_t` descriptors (no HAL driver, no FreeRTOS, no
  services, no NVS), which is what keeps the layout host-testable. Face 0 is the
  parchment layout specified in `tools/face1.html`. Two-tier render:
  per-day/per-config/per-orientation bake pages (five; page 0 clears and blits
  the lattice bands) versus a per-second tick frame, keeping per-second submits
  <= 16 `display_manager` commands (measured 14). The bake needed five pages
  rather than three once the contract's captions and pills landed:
  `DM_MAX_CMDS_PER_FRAME` is 16, and the ten card values alone nearly fill one
  page. Assets are generated by `scripts/gen_face_assets.py` (committed RGB565
  arrays, `--check` gate in CI).
- **Renamed 2026-12-08 (mechanical, no logic change):** face 0 is now just
  "Parchment". The vendor-specific adjective was dropped from the enum
  (`DISPLAY_FACE_PARCHMENT`), the source file (`face0_parchment.c`), the string
  `display_faces_name()` returns (`"parchment"`) and the portal label
  ("Parchment"); see the git log for the exact former spellings. The FACE
  button label was already `"PARCHMENT"` and is unchanged. What is persisted is
  untouched: `face_id` is a `uint8` and is still `0` (`DISPLAY_FACE_PARCHMENT =
  0`, `SVC_CONFIG_FACE_DEFAULT 0`), so an already-flashed board keeps its face.
  No layout, key, timing or command budget changed.
  `components/svc_http/src/index_html.c` is generated from `www/index.html` --
  regenerate it with `python scripts/embed_html.py`, otherwise the served portal
  still prints the old label even though the source says Parchment.

- `ui_producer` render tiers bake / tick / set. SET is `ui_producer` chrome, not
  face content: a 3-command overlay frame (black plate + outline + scaled label)
  built via `draw_control_button()` and the same `face_set_rect()` used by
  `poll_touch_taps()`, so picture and tap target cannot disagree; the plate is
  required because a white outline on cream parchment is invisible and the
  lattice band occupies rows 0-10. The overlay is re-requested when a bake
  completes, retried until the submit succeeds, and costs one frame per poll
  (queue depth 3). A full re-bake is five polls (~1.2 s at 250 ms).
- Fixes: CONTROL entry calls `face0_forget()` so BACK re-bakes instead of
  painting a tick frame over CONTROL; AP-mode exit calls `face0_forget()` after
  the touch-queue reset for the same reason.
- **The face-0 config contract is implemented end to end** (2026-12-06).
  `svc_config` stores and validates, `/api/config` GET/POST round-trips, and the
  face consumes every key:
  - `svc_config` keys: `face_id`, `paper_tone` (= `face_paper`, one storage),
    `brightness_pct` (= `face_brightness`, one storage with a 50 % floor; the
    legacy 0..100 write path stays so an already-dimmed board keeps its level),
    `hl_rgb565`, `dial_rgb565`, `clock_px` (28..64), `card_px` (10..22 and
    strictly below `clock_px`), `time_format` ("12"/"24"), `dial_mode`
    ("min"/"mmss"), `micro_labels`, `iqamah_enable`, `pills_enable`,
    `jumuah_enable`, `weather_enable`, `lattice_enable`, `watermark_enable`,
    `masjid_label` (<= 26 printable chars), `temp_c` (-10..45),
    `humidity_pct` (0..100). Defaults are the preview's own: 62 / 15 / "12" /
    "min" / all gates on / 17 C / 93 % / "DEMO MASJID" / 0x2E36 / 0xD943.
    `face_weather` (the free-text chip override) and the four read-only counts
    stay.
  - Legacy migration: the older `face_paper`, `face_highlight`, `face_dial`,
    `face_brightness` and `face_weather` entries are read first and then
    overridden by the new keys where they exist, so an upgrading board keeps its
    paper, brightness and preset colours. A legacy `face_highlight` /
    `face_dial` write also writes the matching RGB565 word (write-through), and
    the new colour keys fall back to the preset when absent. Nothing is written
    during a load.
  - What the face does with them: typography caps on the clock and card glyphs,
    24-hour clock (no AM/PM command), the dial readout in whole minutes or
    hh:mm, the ATHAN/IQAMAH captions and the jamat column, a pill row
    (sunrise / sunset / Jumu'ah = the Dhuhr jamat) and a
    "PRAYER TIMINGS FOR <masjid>" footer, the lattice and watermark gates, and
    the accent pair on the bars, the countdown and the dial.
  - **Portal:** the Display card in `components/svc_http/www/index.html` is
    implemented (face select, paper tone, brightness, both colour pickers, dial
    mode, clock format, masjid label, clock/card size, temperature/humidity and
    the seven gates); `src/index_html.c` is regenerated from it.
  - **Weather chip is still config text.** There is no weather source in this
    build: the chip shows `temp_c`/`humidity_pct` from `svc_config` (or the
    legacy `face_weather` string when that is non-empty) and nothing samples a
    sensor. A runtime source is deferred -- adding one means a new service, not
    a new face key.
  - Deliberate simplifications, stated so they are not mistaken for bugs: the
    watermark is a faint gold rule inset in the cartouche rather than the
    preview's arabesque field (that asset would cost ~288 KB of flash, one
    command versus one bitmap); the micro captions are dropped when a card is
    too short to hold three rows, and the footer is dropped when the hero has no
    room (480x320 shows both, 320x480 shows the pills only); the dial readout
    lives on the hero's countdown line because a 40 px dial cannot hold five
    glyphs (see the adaptive rule below).
- **Current-interval highlight and the `+1d` tomorrow marker.** The
  highlighted accent bar is the interval the panel is *in* -- the previous adhan
  in the cycle, `face0_current_idx()` -- and **not** `next_idx`. After Isha the
  next adhan is tomorrow's Fajr, but the running interval is still Isha's, so
  highlighting Fajr would claim a prayer that has not started; before Fajr the
  same arithmetic gives yesterday's Isha. `next_idx` keeps its old meaning (the
  next adhan, which is what the countdown line counts to), so no caller changes.
  Tomorrow-ness is **derived**, not a second flag
  (`face0_next_is_tomorrow()`: `next_idx == 0`, Isha known, clock at or past
  Isha), so a stale published Isha cannot make the face claim "tomorrow" for a
  Fajr that is hours away. The marker rides inside the existing 7-column name
  field (`FAJR+1d`): the line stays exactly 16 columns, the 17-byte buffer and
  its `_Static_assert` are untouched, and the tick is still **14 commands**
  (**13** when the time is unknown).
- **Prayer active windows (deferred-work A1).** The accent bar follows the
  *interval*, not the next adhan: Fajr ends at **sunrise** (the Duha gap lights
  nothing) and Isha ends at **Islamic midnight** (the last third of the night is
  not Isha's); Dhuhr, Asr and Maghrib still end at the next adhan. The face
  derives both from data it already had (`sunrise_min`) plus one added tick-time
  value, `display_face_data_t::midnight_min`, which `ui_producer` stores from
  `midnight_sec / 60` **without** the 24:00 clamp -- the engine may place Islamic
  midnight after local midnight (25:30 at 51 N in December) -- and
  `face0_current_idx()` anchors the clock and the boundary on one timeline, so a
  boundary below the interval's start means "the next calendar day" and one
  `now >= edge` comparison covers a window that crosses midnight. `UINT32_MAX`
  (no midnight published) becomes `DF_TIME_NONE`, which cannot end an interval,
  so an unknown boundary leaves the bar where it was instead of inventing one.
  The dial is unchanged: after midnight it still counts to Fajr while no card is
  lit, and that is now the pinned behaviour rather than an accident.
  `midnight_min` joins the tick key (nine numerics, worst case 185 bytes) so a
  moved midnight repaints at once; it is never printed, so the bake key and its
  `+1d` marker are untouched.
- **Adaptive countdown readout.** `dial_mode=min` prints the whole minute count
  below an hour and `hh:mm` from an hour up (`DHUHR   IN 42` -> `DHUHR   IN
  01:15`, `FAJR+1d IN 07:19`); `dial_mode=mmss` is unchanged (`hh:mm` of the
  remaining minutes, `DHUHR   IN 00:42`). Both branches are five columns, so an
  overnight count can no longer read `IN 439` and the opaque repaint still
  covers the readout it replaces. The host suite pins the 42 / 59 / 60-minute
  boundaries.
- `tools/face1.html` mirrors all of it except the two A1 windows -- it still picks
  the filled card (`st().cur`) from the previous adhan alone, so it lights Fajr
  through the Duha gap and Isha until Fajr (DEFERRED_WORK A1, preview parity
  open) -- and the hero string comes from `nextLine()` (byte-for-byte the
  firmware line), and the
  `· TOMORROW` gloss beside it is **preview-only chrome**, emitted iff the
  firmware `+1d` marker is present. `render()` verifies that structure
  (`structureOk()`) and paints the error banner on a mismatch, so the gloss
  cannot drift from the line. The preview also boots **live**: `live` / `off` /
  `day` are session state and are no longer persisted, and a
  "SIMULATED TIME — press Now" badge appears whenever `live=false`.
- `display_faces_host_tests`: **185 checks, 0 failures**, `gcc`/`g++`
  `-Wall -Wextra` clean (`-O0` and `-O2`), plus four **negative controls that were
  actually run**. (1) The tick was mutated to emit one bake layer (the five card
  labels) per second: the suite failed on four budget checks (`== 14` for a full
  data set, `== 13` for the invalid-time and 24-hour frames, `== 13` for the
  chip-off frame). (2) `face0_current_idx()` was mutated to return `next_idx`:
  five highlight/wrap checks failed and the suite exited non-zero. (3) The Fajr
  window was disabled (`if (current == 0 &&` -> `if (0 && ...)`): exactly the two
  sunrise checks failed (06:30 and the 06:00 boundary case). (4) The Isha window
  was disabled the same way: five checks failed -- the 05:00 case, 23:30, 00:30,
  01:00 and the 23:00 boundary. All mutations were reverted and the suite re-run
  green (185 / 0). A saturated frame is silent (the
  16-slot array and `df_push_text`'s bound stop it at 16), which is exactly why
  the composition assertions -- and the always-on "14 + 5 > 16" arithmetic
  check -- are what carry the budget rather than the `<= 16` bound alone.
- Panel verification pending (bringup stage 1): parchment legibility at
  brightness extremes, dial arc smoothness, SET overlay contrast on cream,
  CONTROL/AP return re-bake on glass, and the new pill row / footer / micro
  captions at both orientations.

### GFX / font hot paths — fill scratch, glyph geometry, tint LUT (2026-12-06)

Three contained defects, no API changes, plus a new host suite
`gfx_font_host_tests/` (61 checks then, 72 now — the failure-detection delta below
added nine and the panel-fault injector two; CI job `gfx-font-host-tests`). A
fourth item
closes known issue 19 — the ST7796S Kconfig menu turned out not to be dead at
all, see the last bullet in this section.

- **ST7796S fill scratch (Fix 1).** Every fill repainted all 4096 words
  (`FILL_CHUNK_PIXELS`, 8 KB) of the single shared DMA scratch, so a 3-pixel
  `FillRect` — 6 bytes on the wire — paid the same 8 KB of stores as a
  full-screen clear; and `BlitRow()` wrote per-pixel RGB565 into that same
  buffer, leaving the scratch holding something other than one repeated colour
  word while the retry path assumed otherwise. Now `st7796s_fill_scratch()`
  writes only `min(pixels, chunk)` entries, a small cache
  (`{colour, filled, valid}`) skips a repeat and **extends** a longer run from
  the cached prefix — `filled` is a count, not a flag — and `BlitRow()` plus
  every realloc in `ensure_fill_dma_buf()` invalidate it. Wire output is
  unchanged: the same bytes, in the same order, as before.
- **Mono glyph geometry (Fix 2).** `font_engine_register()` now rejects a
  `FONT_FORMAT_MONO_1BPP` descriptor whose `glyph_w % 8 != 0`: `draw_text()`
  walks `glyph_w / 8` whole bytes per row, so a 12-px glyph steps its rows out
  of alignment and, past the last row, reads into the next glyph. Separately,
  `bytes_per_glyph` is `uint32_t` — a 32x64 glyph is 4 x 64 = **256** bytes,
  which wraps to 0 in a `uint8_t`, so every glyph of a string rendered from
  offset 0 (i.e. as the first glyph of the bitmap).
- **Tinted text (Fix 3).** `font_engine_draw_text_scaled_tinted()` evaluated the
  fg/bg blend per destination pixel: an unpack plus three `int32` divides for
  each of the 6400 pixels of an 80x80 glyph, per glyph, per frame. It now builds
  a 256-entry table once per call and indexes it with `fe_luminance()`.
  Bit-identical by construction — entry 0 is `bg` and entry 255 is `fg`
  themselves, not blends that happen to round to them, and the other 254 are the
  same expression evaluated once — and bit-identical *by test*, see below. Two
  follow-ups ride on the same function: the source column `sx = (dx * g->w) /
  dst_w` depends only on `dx`, so it is built once per glyph into a
  `uint16_t col_map[FE_TINT_MAX_W]` (160 B of stack) instead of being recomputed
  for every row; and the 512 B table is **static** (`s_tint_lut`) rather than
  512 B of `core1_task`'s 4096 B stack, which is only safe because it is rebuilt
  at the top of every call — the sequential-pair check pins that. The
  non-tinted scaled path (`DM_CMD_DRAW_TEXT_SCALED`) is untouched.
- **Host suite.** `gfx_font_host_tests/` compiles the real
  `hal_display_st7796s.c`, `hal_gfx.c` and `font_engine.c` (as C) against three
  doubles at three seams: `HAL_Display_*` becomes a RAM framebuffer (so `hal_gfx`
  clipping is compared pixel by pixel with the same scene unclipped), SPI/GPIO
  become a capture (so the driver's own init sequence and fill loop run, and
  only the bytes that cross the "bus" are counted — `pixel_bytes` counts a
  transfer only while DC is high *and* the last command was `RAMWR`), and the
  heap becomes a registry that poisons every block on allocation (so the fill
  scratch can be read back and its **store count** asserted — the byte capture
  cannot see that a 3-pixel fill paid 4096 stores — and a one-shot allocation
  failure can drive `ensure_fill_dma_buf()`'s free-and-replace branch).
  It pins fill payload bytes for 3 / 100 / full-panel fills, stores for 3 px /
  full panel / 9600 px (two full chunks plus a partial), the cache hit, the
  extending prefix, big-endian order, the `BlitRow` invalidation, 8 KB chunking,
  the skip-clear branch when the init clear cannot allocate, a `BlitRow`
  allocating a row-sized scratch (640 B) rather than a chunk, the fill that
  reallocates it to 8 KB painting every word of the fresh block, the panel
  clamp, deinit/re-init, and — from a second, 4 KB-configured compilation of the
  same driver linked into the binary — the chunk it allocates, the store count
  and the `fill_scratch()` clamp following that non-default setting; clip-rect
  edges (1x1, zero-size,
  off-screen, negative origin, and a guard that the router is never handed an
  out-of-range coordinate); the 256-byte glyph offset and the `% 8` refusal
  *with* its 8-wide control; the tint table against the deleted per-pixel blend
  over **1 388 800 pixels** — 1 126 400 at `dst_w == g->w` (16 `(fg, bg)` pairs x
  all 65 536 RGB565 source values) plus 262 400 at half height, where `dst_w` is
  40 against `g->w` 80 and the hoisted column map is the only thing deciding each
  source column, 0 mismatches in both; the map and the static table are also
  exercised across two calls with different `(fg, bg)` pairs; and the fill cache
  through Deinit + Init. Fourteen **negative controls were run**, each on a
  scratch copy of the source rather than the repository file: restoring the
  pre-Fix-1 store loop bound, a store loop that skips alternate entries,
  `BlitRow` allocating a whole chunk, emptying
  `st7796s_fill_cache_invalidate()`, setting
  `CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB` to 4 (a menuconfig change),
  unwiring that symbol from the driver so the chunk falls back to the 8 KB
  literal, replacing the `% 8` test with `if (0u)`, reverting `bytes_per_glyph`
  to `uint8_t`, changing the LUT's blend divisor from 255 to 256, sampling the
  column map as `(dx * dst_w) / g->w`, building the static table once and never
  rebuilding it, and the invalidation pair three ways (both removed / only
  `ensure_fill_dma_buf()`'s / only `Deinit()`'s). Each produced exactly the
  intended failure(s) and nothing else — the unwired-symbol control fails the
  chunk check *and nothing else*, with the byte counts on the same run still
  green (8192 B, 4096 words stored, `W*H*2` bytes sent), which is the point of
  measuring the scratch instead of the wire. At 61 checks (the count then): emptying
  `st7796s_fill_cache_invalidate()` fails 2 (the `BlitRow` check and the new
  Deinit+Init one); deleting either invalidation site alone changes no result
  (0 failed); deleting **both** fails exactly the Deinit+Init check (1 failed),
  which is what makes the pair individually redundant and jointly load-bearing.
  The driver now says that at both sites.
- **QUEUED (coverage gap, not closed here):** the host suite's heap double
  reports every block as DMA capable, so `st7796s_send_data_raw()`'s NON-DMA
  fallback -- the `heap_caps_malloc(len)` + `memcpy` + `free` copy it performs
  once per transfer when the caller's buffer is not DMA capable -- never runs.
  Everything the suite transmits today takes the `esp_ptr_dma_capable()` fast
  path, which is the branch the firmware uses for the fill scratch, but the copy
  fallback is unverified. Closing it needs a non-DMA allocation class in the
  double plus a wide-transfer check driven from such a buffer.
- **Known issue 19 (ST7796S Kconfig) — misdiagnosed, wired and closed here.**
  The menu is *not* dead in a firmware build:
  `components/chronolink_hal/CMakeLists.txt` has passed all five settings as
  private `-D` defines since 2026-11-29, so a menuconfig change does reach the
  driver (after a reconfigure). What was missing was (a) any route from the
  symbol to the driver in a build without that CMake — the host suite compiles
  `hal_display_st7796s.c` directly and could only ever see the literals — and
  (b) any check that a value arrived. The driver and
  `hal_display_st7796s.h` now also derive each macro from its `CONFIG_*` symbol
  (a `-D` still wins; the literal is the last fallback), the driver
  `_Static_assert`s its DMA
  chunk against `HAL_SPI_MAX_TRANSFER_SZ`, and the host suite compiles a second,
  4 KB-configured copy of the driver to prove the derivation moves
  `FILL_CHUNK_PIXELS`, the store count and the `fill_scratch()` clamp together.
  Defaults are unchanged (SPI2, 20 MHz, 8 KB, 320x480) and a default build is
  byte-identical; 40 MHz is a bring-up step, not a code change
  (`docs/bringup.md` Stage 1).
  *Superseded in part on 2026-12-08:* the `-D` route described above was
  removed, so the derivation is now the only route — see "Kconfig audit" under
  Implemented above.

### Producer -> consumer path — event-driven core1 pump, no submit lock (2026-12-06)

Branch `feat/dm-event-driven-pump`. Two changes to the `ui_producer` ->
`display_manager` -> `core1_task` chain, plus one measurement.

- **`s_submit_mutex` is gone.** It wrapped only `xQueueSend()`, which FreeRTOS
  already serialises on its own, and the frame is copied into the queue by
  value, so it protected nothing. Removing it deletes one allocation-failure
  path at init and one drop reason at submit: `display_manager_submit_frame()`
  now has exactly one way to fail short of an uninitialised manager, a full
  queue (5 ms wait, `ESP_LOGW`, `false`). Worst-case blocking on the producer
  drops from 10 ms (5 ms mutex + 5 ms queue) to 5 ms. **The backend's display
  mutex is untouched** -- it serialises the shared DMA scratch buffer and is
  load-bearing. Honest scope note: with one producer the lock was uncontended,
  so this is a simplification, not a latency fix; the latency gain came from the
  next item.
- **The pump is event-driven.** New
  `display_manager_process_frame_wait(uint32_t ticks)` does an `xQueueReceive()`
  with the caller's timeout and executes one frame if one arrives;
  `display_manager_process_frame()` stays as the retained non-blocking variant
  (no caller in the tree today) and is now a one-line wrapper around the same
  internal `dm_pump()`. `core1_task` calls the
  wait variant with `CORE1_WAIT_TICKS` = `pdMS_TO_TICKS(1000)` -- bounded on
  purpose, never `portMAX_DELAY` -- and the `vTaskDelay(16)` is gone.
  - Wake behaviour now: a blocked `xQueueReceive()` is unblocked **by the send
    itself** -- the producer's core-0 send dispatches `core1_task` on core 1 --
    so a submitted frame is drawn on that cross-core wake-up. It is not drawn
    "on the next tick", and no timer is involved while frames keep arriving; what
    remains is the dispatch latency, not a tick period. Previously the frame
    waited for the next poll, so up to 16 ms. An idle pump drops from ~62 wakes a
    second to ~1. One frame per wake, unchanged; a burst is still drained one
    frame at a time in FIFO order.
  - Failure paths: an empty queue blocks up to 1 s and returns `false`; a lost
    frame therefore costs one wake, not a hung pump. If the queue does not exist
    (manager not initialised) the wait returns `false` after honouring the delay
    so a caller with a timeout cannot spin.
- **Stack high-water mark is now measured, not estimated.** `core1_task` logs
  `uxTaskGetStackHighWaterMark(NULL)` once, after the first 64 frames, against
  `CORE1_TASK_STACK_BYTES` (4096 B -- the same macro the task is created with).
  The review's figure for this task was an estimate; the log line is the
  measurement. **The value itself is PENDING BENCH** -- nothing here has run on
  hardware.
- **Not covered by any host suite.** These paths need FreeRTOS (queues, task
  scheduling), and `core_os.c`/`display_manager.c` are not compiled by
  `gfx_font_host_tests`; that suite was unchanged at 61 checks / 0 failed when
  this delta landed (72 since the failure-detection delta added nine and the
  panel-fault injector two) and
  says nothing about this delta. What *was* checked before handover is a real
  `xtensa-esp32s3-elf-gcc -c` of both files with the exact defines, include set
  and flags `build.ninja` records for their objects (`-Wall -Werror -Wextra -Og
  -std=gnu23`), plus a second pass at `-O2` with `-Wformat-truncation=2
  -Wformat-overflow=2 -Wstringop-overflow=4` so the new `ESP_LOGI`'s format
  arguments face middle-end analysis too: 0 diagnostics, real objects produced.
  That is a per-object compile of two files, not a build -- `pio run` (every
  other translation unit, same `-Werror` set, and the link step) plus a bench
  log read by the human remain the authority. `-fsyntax-only` was not used for
  this claim: it skips the middle end and cannot see `-Wformat-truncation` or
  `-Wstringop-overflow`.
- Ordering argument, stated because there is no lock: one producer task on one
  core, a copy-by-value queue, and FIFO dequeue mean the drawn order is the
  submission order; the only shared state between producer and consumer is the
  queue itself.

### Panel failure detection + recovery — dropped HAL status codes (2026-12-06)

Branch `feat/gfx-failure-detection-recovery`, review finding #9. The router has
always returned `hal_status_t` from every drawing call; `hal_gfx.c` threw all of
them away, so a wedged panel was indistinguishable from a working one. Nothing
in the `HAL_GFX_*` drawing signatures changed -- the counters are new API beside
them.

- **`hal_gfx` captures every router return.** Three static counters (`s_fail_run`,
  `s_fail_total`, `s_last_err`) plus one capture point per router entry point
  (`gfx_route_pixel`, `gfx_route_fill_rect`, `gfx_route_blit_row`), so no drawing
  site can forget. A success zeroes the run, a failure increments the run and the
  lifetime count and stores the status. Hot-path cost: one compare against
  `HAL_OK`, and two stores when a call fails. **No logging in the hot path** --
  the header's contract says so, and a dead panel fails every command of every
  frame, so a log there would be a flood. New cold-path API in `hal_gfx.h`:
  `HAL_GFX_GetConsecutiveFailures()`, `HAL_GFX_GetLastError()`,
  `HAL_GFX_GetFailureCount()`, `HAL_GFX_ClearFailureState()`, all with **plain
  integer types**. `hal_gfx.h` deliberately does not include `hal.h`: it is
  reached from `display_faces.h` through `display_manager.h`, and
  `display_faces_host_tests` compiles that chain with no ESP-IDF header at all,
  so the last error comes back as an `int` (`HAL_OK` 0, `HAL_ERR_INIT` -1,
  `HAL_ERR_BUS` -2, `HAL_ERR_DEV` -3). The reason is written at the declarations
  so nobody "fixes" the type later.
- **`display_manager` recovers the panel.** After a frame has been executed (once
  per frame, never per command) the consumer checks the run length. At
  `DM_RECOVERY_FAIL_THRESHOLD` (8, in `display_manager.h`) it runs
  `HAL_Display_Deinit()` -> `HAL_Display_Init()` -> `HAL_GFX_Init()` (re-query the
  panel size, reset the clip rect) -> `HAL_GFX_ClearFailureState()`, then bumps
  `display_manager_get_panel_generation()`. A headless build (no backend
  selected) returns before the attempt: `HAL_Display_GetBackend()` reports
  `HAL_DISPLAY_BACKEND_NONE`, the router then fails every call by design, and a
  re-init would bump the generation once per frame for ever. (A backend that has
  never drawn at all is refused too, since 2026-12-07 -- see the section below;
  the rule there subsumes this special case.) **Why 8:** a frame
  is at most `DM_MAX_CMDS_PER_FRAME` (16) commands and a wedged panel fails every one, so a
  genuinely dead panel reaches 8 inside a single frame; a single transient error
  cannot reach it, and any success resets the run, so the trigger is "eight
  failures in a row with no success between them". **Ladder on failure:** one
  attempt, then wait **1 s**, retry, **2 s**, then **4, 8, 16 s, capped at 30 s**,
  retried for ever *while the re-init itself keeps failing* -- a failed init never
  reaches `ClearFailureState()`, so both the bit and the run stand. Any success
  resets it to 1 s. A re-init that returns `HAL_OK` is **one shot per
  successful-draw epoch** (2026-12-07 section below). One `W` line per attempt, an
  `E` when the attempt fails (with the next wait), an `I` when it succeeds. The
  wait is compared with a signed tick difference, so a tick-counter wrap cannot
  turn it into 49 days. **Cost of one cycle**, on core 1, on this rare path:
  ~300 ms of `vTaskDelay` inside the ST7796S init sequence (10 + 120 + 10 + 20 ms
  in the sequence, 20 + 120 ms in the hardware reset) plus its full-screen clear
  (153 600 pixels, ~300 KB, ~123 ms at the default 20 MHz polled SPI). That clear
  is written by `st7796s_run_init_sequence()` itself -- a backend-internal RAMWR,
  not a routed `hal_gfx` call -- so it does **not** count as the panel having
  drawn.
- **The producer must react, and does.** That init sequence ends with a clear, so
  a recovered panel is **blank**. `ui_producer` polls
  `display_manager_get_panel_generation()` once per 250 ms poll; when it changes it
  clears the recorded panel state (`s_panel_state` / `s_panel_hash` since B8;
  `s_last_text` before that), calls `face0_forget()` and sets `first_frame`. This
  is required, not tidiness: without it the clock's render-on-change state still
  matches, no frame is submitted, and the clock stays blank for ever. The comment in
  `ui_producer_task()` says exactly that.
- **Host coverage: the counters, not the policy.** `gfx_font_host_tests` now
  drives the router double through an injected-failure flag (`g_router_fail` +
  `g_router_fail_st`) and checks that a success resets the run, that N-1 = 7
  consecutive failures stop one short of the threshold, that the 8th reaches it,
  that the last error is the most recent status (`-2`, `-3`, `-1` each observed),
  that the lifetime count is exact, that `FillRect` and a blit are captured too
  (the blit is **one** rect call now, so the run grows by one rather than one per
  row), and that `ClearFailureState()` zeroes all three. The suite reads
  `DM_RECOVERY_FAIL_THRESHOLD` from `display_manager.h`, so 8 is not hard-coded
  twice -- and including that header in a pure host TU is itself a standing check
  that it needs no ESP-IDF or FreeRTOS header. **Suite: 97 checks, 0 failed** in the
  default build (was 61; the counters added nine, the injector's absence check two,
  the rect op sixteen, the rect-op presence gate three, the has-drawn bit six) and
  **101 / 0** in the `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT`
  build -- both builds are run by the same `make test`, and both are described in
  the two injection bullets below. `display_faces_host_tests` unchanged at **174 checks, 0
  failures**. **Five negative controls**, each on a scratch copy of
  `chronolink_hal` (`make HAL=<scratch>/chronolink_hal`), all run and reverted:
  no-reset-on-success fails 1 (the reset check); a run that saturates at 7 fails 3
  (the Nth, the fill/blit capture, the new-status check); a last error that is not
  recorded fails 3; a lifetime count that is not incremented fails 4; a
  `ClearFailureState()` that leaves the run set fails 1 -- that check and nothing
  else. The unmodified scratch copy passed 70/0 (70 was the suite size then;
  72/76 now), so the reds are the edits.
- **Not covered:** the recovery policy itself. `display_manager.c` is not compiled
  by any host suite -- it needs FreeRTOS queues, a task to run on and a real
  router. What the host suites do cover is the input the policy reads, and the
  bench hook that drives it (the next two bullets).
- **An absent panel is not a fault** -- bench recipe, 2026-12-06. The earlier
  bench step said "unplug / wedge the panel", which cannot work: with nothing
  connected the ST7796S init sequence still returns `HAL_OK` (panel writes need no
  acknowledgement and a failed RDDID read is non-fatal) and polled SPI transmits
  "succeed" whether or not anything is listening, so the run never leaves 0. The
  path is reachable on demand instead, with a build-only injector, opt-in exactly
  like `CHRONOLINK_DEBUG_PRINT_TOKEN`:
  - `HAL_GFX_InjectFailures(n)` (`hal_gfx.c`) sets the counters as if the last n
    router calls had failed with `HAL_ERR_DEV` -- run **set** to n (not appended),
    lifetime `+= n`, last error `HAL_ERR_DEV`; `n == 0` clears the run only, so the
    policy can be re-armed without losing the evidence.
  - `display_manager` injects `DM_RECOVERY_FAIL_THRESHOLD` once, after the first
    frame that carried a command, under the same macro. Nothing in the policy is
    bypassed -- only its input is faked -- so the bench exercises the real
    `Deinit -> Init -> HAL_GFX_Init -> ClearFailureState` cycle, the real
    generation bump and the real producer repaint.
  - Both sit inside `#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)`. With the
    macro undefined there is no declaration, no definition and no call, so a
    shipped image has no such symbol (proved by `nm` -- next bullet).
  - Recipe: `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT=1` in `build_flags` of
    `env:single_mcu_debug` in the git-ignored `platformio.local.ini` (the flag is
    already there on this machine), build and monitor that env. Expected serial
    lines, in order:
    1. `W (…) display_manager: DEBUG: injecting 8 panel failures (bench build)`
    2. `W (…) display_manager: panel: 8 consecutive failures (last err -3, 8 total), re-initialising`
    3. `I (…) display_manager: panel: re-initialised (320x480), generation 1`
    4. the clock repaints within one 250 ms poll, unaided -- and no further
       `panel:` line follows, because the counters were cleared and the panel is
       fine.
  - **PENDING BENCH:** none of that has run on hardware here. The genuinely
    physical case -- a panel that really wedges (SPI error, brown-out, ESD) --
    stays a secondary, harder-to-produce scenario: brown out the panel supply,
    do not pull its ribbon, which is invisible to the router.
- **Host coverage of the injection.** `make -C gfx_font_host_tests test` builds
  the suite twice -- default (**97 checks**) and with
  `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT` (**101 checks**) -- then asserts with `nm`
  that `HAL_GFX_InjectFailures` is absent from the default binary and present in
  the injection one. The injection build checks that an injected run of N leaves
  exactly the state N real router failures leave (run, lifetime count, last
  error), that it crosses the same threshold, and that a success resets it the
  same way; the default build checks the corollary, that no failure state can
  appear without a router call. **Three negative controls**, run on a scratch copy
  of `chronolink_hal` and all reverted: an unconditionally compiled definition
  fails the `nm` check (`FAIL: the default build contains
  HAL_GFX_InjectFailures`, exit 2); a dropped `s_last_err` fails 1 check;
  `s_fail_run += n` instead of `= n` fails 1 (the set-vs-append check).
- **Compile evidence (three files, project flags).** A real
  `xtensa-esp32s3-elf-gcc -c` of `display_manager.c`, `ui_producer.c` and
  `hal_gfx.c` with the exact `DEFINES`, `INCLUDES` and `FLAGS` `build.ninja`
  records for their objects (`-Wall -Werror -Wextra`, the toolchain `cflags`
  response file inlined): exit 0, **0 diagnostics**, objects produced --
  44 376 B, 175 340 B and 91 164 B. **Those three sizes did not move when the
  injector was added**, which is the point: every new line sits inside
  `#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)`, and `nm` on the compiled
  `hal_gfx.obj` reports no `HAL_GFX_InjectFailures`. The same two files compiled
  with the macro defined (same flags, still `-Werror`) also exit 0 with 0
  diagnostics and grow to 45 640 B / 92 568 B, with `T HAL_GFX_InjectFailures`
  present -- that is the bench build, and the only one that carries the hook.
  That is a per-object compile of three files, not a build: `pio run` (every
  other translation unit, the link step) plus a bench log remain the authority.
- **Scope, stated plainly:** detection plus a recovery ladder were added; the
  `HAL_GFX_*` drawing signatures were deliberately left `void`. Converting them to
  `hal_status_t` would touch every face, every call site and the host suites, and
  the counters already carry the information a policy needs. No SPI clock change,
  no `CMakeLists.txt` change, no task watchdog in this delta. (This delta also
  said "no `blit_rect`"; that op landed afterwards -- see the section below.)

---

### Display HAL — rect blit op, one address window per rectangle, presence gate (2026-12-07)

Branch `feat/hal-blit-rect`. A whole-bitmap blit used to cost one
`HAL_Display_BlitRow()` per row: `h` address windows (`CASET` + `RASET` each)
and two colour conversions per pixel (RGB565 -> RGB888 -> RGB565, then the
byte split). The new op sends the same pixels as **one** window and one
shift/mask per pixel. Design option A: the op takes **native RGB565** and the
driver does the hi/lo split per chunk, so there is no stage buffer and no
second conversion.

- **`display_backend_ops_t.blit_rect`** appended after `get_height`
  (`hal_display.h`), signature
  `hal_status_t (*)(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
  const uint16_t *pixels16_native)`. Append-only, so every existing
  designated initializer still means what it did. `HAL_Display_BlitRect()`
  is the router entry point, with the same guard order as `BlitRow` (state,
  degenerate rect -> `HAL_OK` with nothing on the bus, NULL buffer,
  missing op -> `HAL_ERR_DEV`, then the recursive display mutex).
- **ST7796S backend** (`hal_display_st7796s.c`): clamps the rectangle to the
  panel, sets ONE address window, ONE `RAMWR`, then streams
  `FILL_CHUNK_PIXELS` (4096 px = 8 KB) chunks through
  `st7796s_scratch_from_rgb565()` -- one shift and one mask per pixel, high
  byte first, the order `BlitRow` already produced. `taskYIELD()` every 8
  chunks, `st7796s_fill_cache_invalidate()` after the blit (it rewrites the
  shared scratch, exactly like `BlitRow`). Unclipped columns stream
  contiguously; a column-clamped rect walks rows inside the open window so
  the source stride `w` is never violated and the rows cannot shear.
- **Backends that cannot do it answer a presence query, not a doomed call.**
  MAX7219 and remote export a stub that returns `HAL_ERR_DEV` rather than
  accepting pixels they cannot show (Constitution section 12). Because
  `HAL_Display_HasBlitRect()` reports the ops table's shape, those two
  *advertise* presence, so a dense blit to them counts one failure -- which is
  not a regression: they refuse `BlitRow` as well, so no bitmap could ever reach
  them, and the row path would have counted one failure per row. The custom SDK
  table leaves the member `NULL`: `chronolink_display_driver_t` is the frozen
  third-party driver struct and has no rect member, so
  `s_custom_ops.blit_rect = NULL` is deliberate. `NULL` is a supported
  configuration, and `hal_gfx` draws those bitmaps on its row path instead
  (below). The firmware mock accepts and discards (`HAL_OK`) exactly as its
  `DrawPixel` / `FillRect` / `BlitRow` do -- its job is to prove the call path
  is wired, and a RAM framebuffer there would cost 300 KB (320 x 480 x 2) on a
  build with no PSRAM. The framebuffer-backed double that really verifies
  placement lives in `gfx_font_host_tests`.
- **Capability absence is not a bus fault.** `bool HAL_Display_HasBlitRect(void)`
  is a cold-path metadata query: true iff the active table's `blit_rect` is
  non-NULL, no lock, no bus traffic, no backend call. Deliberately not
  `HAL_CAP_BITMAP`, which predates the op, means "this backend has some
  bitmap/row path", and is `HAL_OK` for every colour backend. `hal_gfx` caches
  the answer in `s_blit_rect_op` **once per `HAL_GFX_Init()`** and gates the
  dense path on it. The reason is the counter, not the pixels:
  `gfx_note_status()` cannot tell a capability `HAL_ERR_DEV` from a wedged-bus
  `HAL_ERR_DEV`, so counting absence would march the run to
  `DM_RECOVERY_FAIL_THRESHOLD` and re-init a healthy panel that merely lacks an
  optimisation. A genuine error from an implemented op still counts, once per
  bitmap. `display_manager` re-runs `HAL_GFX_Init()` after a panel re-init, so
  the answer is re-resolved exactly when the backend can have changed.
- **`hal_gfx`**: `HAL_GFX_BlitRect()` is the new primitive and `HAL_GFX_Blit()`
  is now a call to it. The rect path is taken only when `s_blit_rect_op &&
  src_x == 0 && src_w_clip == src_w && out_w == src_w` -- one capability term
  (resolved once in `HAL_GFX_Init()`) and three geometric ones, because the op
  carries no stride parameter. (`src_x == 0` is implied by `src_w_clip ==
  src_w` given the clamp three lines above, which caps `src_x + src_w_clip` at
  `src_w`; it is kept as stated intent, and the negative controls confirm no
  edit can make it the term that fires.) Vertical clipping stays on the fast
  path (row
  pointer offset, height reduced); horizontal clipping, `src_x != 0` and a
  backend without the op fall back to the extracted `gfx_blit_rows()` loop, with
  identical pixels. `HAL_GFX_BlitScaled()` untouched.
- **Callers migrated:** `font_engine_draw_text_scaled_tinted()` (the tint
  path, whose buffer is exactly `dst_w` wide, so it takes the rect path) and
  `display_manager`'s `DM_CMD_BLIT_ICON`.
- **Observable change in the failure counters:** a 2x2 blit is now **one**
  router call, not two `BlitRow` calls, so the run grows by one. The existing
  counter checks were updated to say so; nothing else moved.
- **Host coverage (+19 checks, 91 default / 95 injection).**
  `test_st7796s_blit_rect()` counts `CASET` / `RASET` / `RAMWR` separately and
  requires 1 / 1 / 1 for a 4x3 rect, 1 / 1 / 1 again for a 320x20 rect whose
  6400 pixels need two 8 KB chunks (chunking continues the open write, it does
  not restart it), asserts the payload byte for byte against
  `src[i] >> 8`, `src[i] & 0xFF` (so a byte swap or an RGB888 round trip
  fails), asserts a panel-edge clamp drops columns without shearing
  (`w` stays the stride: row 1 starts at its own column 0), the
  zero-width/NULL/off-panel guards, and that a fill after a blit transmits its
  own colour (the scratch invalidation). `test_gfx_blit_rect()` runs the same
  bitmap through the router double: one rect call and zero `BlitRow` calls for
  an unclipped blit; `HAL_GFX_Blit()` behaves identically; vertical clipping
  stays on the fast path; horizontal clipping and `src_x != 0` fall back to
  `h` row calls and neither shears; the clip rect (not only the panel edge) is
  honoured in both axes; and one failed blit is one failure in the recovery
  counters. `test_gfx_blit_rect_absent()` pins the gate the other way round:
  with the router double answering "no rect op" (the NULL member, including the
  `HAL_ERR_DEV` the reference router gives for it) the same dense blit produces
  `BLK_H` `BlitRow` calls, zero rect calls and the same pixels the fast path
  paints, and it leaves **zero** failure ticks -- run, lifetime count and last
  error all stay 0, so `DM_RECOVERY_FAIL_THRESHOLD` is never approached;
  restoring the op makes one failing dense blit count exactly one again.
- **Six negative controls, all run (2026-12-07), each on a scratch copy of
  `chronolink_hal` (`make HAL=<scratch>/chronolink_hal OUT=<scratch>/build
  test`), against a tree whose unmodified copy passes 91/0 and 95/0.**
  Per-row window re-open fails the two one-window checks (2 failed); a swapped
  byte order in `st7796s_scratch_from_rgb565()` fails the payload check and the
  clamped-bytes check (2); `rows_contiguous` forced true fails the clamp/stride
  check (1); the rect's scratch invalidation removed fails the fill-after-blit
  check (1); the geometry guard loosened to `s_blit_rect_op && src_w_clip ==
  src_w` fails the horizontal-clip check and the clip-rect check (2, **not** the
  `src_x != 0` sub-rect check); the presence gate removed fails the absent-op
  routing/pixels check and the zero-tick check (2), while "restoring the op
  restores the counting" stays green -- so the gate, not the counters, is what
  the check is reading. Exact `FAIL` lines are in
  `gfx_font_host_tests/README.md`. Two findings from those runs:
  (1) the payload check was itself broken -- the expectation buffer was declared
  `sizeof(uint16_t[12]) * 2` = 48 bytes for a 24-byte payload, so `stored >=
  sizeof(want)` short-circuited and the check failed on correct driver code
  without comparing a single byte. It is now sized `RECT_PX * 2` once, guarded
  by a `static_assert` on the 4x3 shape, and prints a side-by-side dump on
  failure; the swapped-bytes control is what proves it now bites. The class was
  then swept through all four host suites, both directions: this was the only
  instance (the other suites compare with `memset`/`memcmp` against
  `sizeof <same object>`). The silent direction was closed too -- seven checks
  spelled the count twice (`stored >= n && bytes_all(buf, n, ...)`), so they now
  call `payload_is(n, hi, lo)` with one count, `bytes_all` refuses an odd count,
  and the fill-after-`BlitRect` check gained the capture guard it lacked. Control
  B re-measured after that refactor: **91 checks, 2 failed**, same two checks.
  (2) `src_x == 0` in the fast-path condition cannot be made load-bearing (see
  the `hal_gfx` bullet).
- **Not covered / open:** the panel is still not wired, so this is host-tested
  only (`bringup.md`). `HAL_GFX_BlitScaled` continues to convert per pixel --
  the natural next step, but a separate change with its own tests. The presence
  gate is resolved at init, not per blit: a driver registered *after*
  `HAL_GFX_Init()` keeps the cached answer, so registration must precede
  `HAL_Display_Init()` (the SDK contract already requires that), and a panel
  that comes back through `display_manager`'s recovery re-resolves. MAX7219 and
  remote advertising presence through their refusing stubs is accepted -- they
  are not colour panels and refuse `BlitRow` too, so the row path would have
  failed them harder. A v2 driver struct that appends the member would let the
  custom SDK path take the rect op.

---

### Recovery requires a panel that has drawn (2026-12-07)

Branch `feat/recovery-requires-success`, section C1 of
[DEFERRED_WORK.md](DEFERRED_WORK.md) (now closed there). The recovery ladder of
the section above reacted to a run of 8 failures without asking whether the panel
had **ever** drawn anything. A refusing backend -- `MAX7219`, `remote`, a custom
driver whose bus never came up -- answers `HAL_ERR_DEV` to every op including the
dense blit, so `HAL_Display_HasBlitRect()` is true, the run marches to 8, the
re-init "succeeds" (every refusing stub's init returns `HAL_OK`, exactly as the
ST7796S one does with nothing connected), the next frame fails again, and the
cycle repeated for ever at the 30 s cap until this rule existed: ~300 ms of
`vTaskDelay` plus a full-screen clear per attempt, on the consumer task, for a
fault a re-init cannot touch. The earlier `HAL_DISPLAY_BACKEND_NONE` guard covered
exactly one backend; this is one rule that covers every backend, present and
future. Do not read the `NONE` guard as the reason the loop stops: it never fires
for a refusing stub, which reports a real backend.

- **`hal_gfx` records whether this panel has drawn at all.** New static
  `s_ever_ok`, set inside `gfx_note_status()` on `HAL_OK` -- the single capture
  point all four router entry points (pixel, fill, row, rect) already go through,
  so no drawing site can forget it -- and cleared **only** by
  `HAL_GFX_ClearFailureState()`. Readout: `bool HAL_GFX_EverDrawn(void)`, a
  cold-path getter with a plain `bool`; `hal_gfx.h` still does not include
  `hal.h`. Hot-path cost: one store on the success branch that already existed.
  **Per incarnation, not per boot.** `display_manager` calls
  `ClearFailureState()` right after a re-init that returned `HAL_OK`, so the bit
  answers "the panel in front of me now has answered a drawing call at least
  once". A run of failures never clears it: losing the panel does not un-draw the
  frames that already reached it, and a wedged panel is exactly the case that
  must stay recoverable.
- **The re-arm path is the repaint, not the re-init.** `HAL_Display_Init()`
  (`hal_display.c:290-344`) calls only `s_ops->init()`; the ST7796S init sequence
  clears the panel by writing RAMWR data itself (the `st7796s_write_memory_prepare()`
  + clear loop inside `st7796s_run_init_sequence()`, reached from
  `HAL_Display_ST7796S_Init()`). Nothing on that path enters `hal_gfx`, so **the ~123 ms full-screen
  clear does not set the bit** -- by design, or a re-init could certify its own
  success. The bit is cleared by `ClearFailureState()`
  (`display_manager.c:373`), then `s_panel_generation++` (line 374) makes
  `ui_producer` force a repaint on its next 250 ms poll, and the first routed draw
  that succeeds sets it. Until that happens the panel counts as "has not drawn".
- **One shot per successful-draw epoch** -- a real semantic change, not a detail.
  The ladder is no longer unbounded in every case. Two paths remain:
  *re-init keeps failing* -> `ClearFailureState()` never runs, the bit and the
  run stand, and the 1/2/4/8/16/30 s ladder retries for ever (unchanged);
  *re-init succeeds but the panel still cannot draw* -> the bit is cleared, the
  run climbs back to 8, and the guard declines: **one attempt, then silence**
  until some draw succeeds, which sets the bit and re-arms recovery. Intended: a
  panel that re-initialises `HAL_OK` and still cannot draw is not helped by
  re-initialising it again, and each attempt costs ~300 ms of delays plus the
  full-screen clear. **The trade, recorded:** a panel that would have needed two
  consecutive re-inits to come back now gets one. It gets a second only if some
  draw succeeds in between -- and a panel that draws is not the case this rule is
  for.
- **`display_manager` uses it as a precondition.**
  `dm_recover_panel_if_needed()` returns before the attempt when
  `!HAL_GFX_EverDrawn()`, and logs **once** (`static bool`, at `W`, not per frame
  and not at `E`): a backend that has never drawn is a capability/build answer,
  nothing is being retried, so there is nothing to escalate. The failure run is
  deliberately **not** cleared -- if a draw later succeeds the bit sets, and
  recovery is available again on the next 8-failure run. The existing
  `HAL_DISPLAY_BACKEND_NONE` early return stays as an explicit fast path, with a
  comment saying the new rule already subsumes it (a NONE backend never sets the
  bit).
- **Honest scope.** With `CHRONOLINK_HAL_ALLOW_STUB_BACKENDS=n` (the default, in
  `components/chronolink_hal/Kconfig`) the backend choice does not offer
  `MAX7219` or `remote` at all, so **no shipped image can select a refusing
  stub**: the stub loop this closes is reachable only in an
  `ALLOW_STUB_BACKENDS=y` development build. That is why the fix is a general
  rule and not a stub special case -- the same
  eight-failures-with-no-life-ever loop exists for any backend that answers
  errors from boot, and each of those is now the same one guard rather than one
  special case per backend.
- **Host coverage: the bit, not the guard.** `test_gfx_ever_drawn()` in
  `gfx_font_host_tests` checks six properties against the router double: a
  cleared state reads false; one successful `DrawPixel` sets it; a following
  failure leaves it set (run at 1); a successful `FillRect` sets it too, so the
  bit belongs to routed success and not to one drawing call;
  `ClearFailureState()` clears it again; and N consecutive failures with no prior
  success leave it false while the run crosses `DM_RECOVERY_FAIL_THRESHOLD` --
  the policy input says "do not recover". Suite: **97 checks, 0 failed** in the
  default build (was 91) and **101 / 0** in the
  `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build (was 95).
  `display_faces_host_tests` unaffected (174).
- **Two negative controls**, each on a fresh scratch copy of `chronolink_hal`
  (`make HAL=<scratch>/chronolink_hal OUT=build_a`), run and reverted:
  (a) the `s_ever_ok = true` line deleted from the success branch ->
  `FAIL one successful routed draw sets EverDrawn: the panel has answered`,
  `FAIL a following failure leaves it set: losing the panel does not un-draw the
  frames that already reached it`,
  `FAIL a successful FillRect sets it too -- the bit is per routed success, not
  per DrawPixel` -- 97 checks, 3 failed;
  (b) the `s_ever_ok = false` line deleted from `HAL_GFX_ClearFailureState()` ->
  `FAIL a cleared state reads EverDrawn false -- a fresh incarnation of the panel
  has not drawn yet`,
  `FAIL ClearFailureState clears it again: the next verdict is about the new
  panel, not the one that failed`,
  `FAIL N consecutive failures with no prior success leave it false: the
  threshold is crossed but the policy input says do not recover` -- 97 checks,
  3 failed. The suite exits 1 and `make` exits 2 on both; the unmodified tree is
  97 / 0, so the reds are the edits. Each control leaves the other side's three
  checks green, which is why both directions needed their own checks.
- **Not covered: the guard itself.** `display_manager.c` is not compiled by any
  host suite (FreeRTOS queues, a task to run on, a real router), so the early
  return, the once-only `W` line and the untouched run have **no host coverage**
  -- code reading plus a bench observation, not a test. The bench hook is
  unaffected: `CHRONOLINK_DEBUG_FORCE_PANEL_FAULT` injects its run after a frame
  that already drew on a healthy panel, so the bit is set and the expected log
  sequence in the section above is unchanged. **PENDING BENCH** as before.

### Boot failure is now reported, not assumed — `esp_err_t` from the kernel (2026-12-07)

Branch `feat/core-os-init-status`, item B1 of
[DEFERRED_WORK.md](DEFERRED_WORK.md) (closed there; the no-rollback-candidate
behaviour it left open was **A4**, resolved 2026-12-09 with the solid red strip
fault indication). The bug: `core_os_init()` and
`core_os_start()` returned `void` and
bailed with a bare `return`, `boot_manager_init()` ignored both calls, and it
published `CORE_INIT OK` / `CORE_START OK` / `HANDOFF OK` / `READY`
unconditionally. A device whose event queue allocation failed -- no event bus,
no state manager, no display manager -- logged "boot ready".

The severity ladder is encoded **once**, at the top of `core_os.c`, and read by
`boot_manager.c`; it is not re-derived per call site:

| Failure | Severity | Return | Why that severity |
|---|---|---|---|
| either queue fails to be created | **FATAL** | `ESP_ERR_NO_MEM` | returned before `event_bus_init()`: no bus, no state manager, no display manager, and no queue to publish a failure on |
| any of the four task creates fails | **FATAL** | `ESP_FAIL`, log names the task | no dispatcher means the bus is never drained; no core1 pump means no frame is drawn |
| heartbeat timer create or start | **DEGRADED** | `ESP_LOGW`, `ESP_OK` | the bus, state manager and display manager are already up; a missing 1 Hz `EVENT_BOOT_HEALTH` is a lost signal, not a lost kernel. The previous code returned early here -- aborting init *after* the bus existed, which is the wrong severity on the wrong stage |
| `BOOT_FLAG_SAFE_MODE` in `core_os_start()` | intentional skip | `ESP_OK` | a deliberate skip is not a failure |

- **`boot_manager_init()`** checks both calls. On either failure it logs
  `ESP_LOGE` with the stage (`boot_stage_to_str()`), the subsystem and
  `esp_err_to_name(err)`, returns -1 immediately, and publishes **no** `OK`,
  `HANDOFF OK` or `READY`. `BOOT_STATUS_FAIL` is published for `CORE_START`
  only: a `core_os_init()` failure happens before `event_bus_init()`, so the bus
  is not up and the ordering constraint at the top of `boot_manager.c` still
  applies -- the log is the only evidence of that boot.
- **`app_main()`** treats a non-zero result as fatal: it logs a banner, starts no
  service, and never reaches `esp_ota_mark_app_valid_cancel_rollback()`, so the
  image is never marked valid on this path. It then **attempts rollback** —
  `esp_ota_mark_app_invalid_rollback_and_reboot()`, which with a bootable
  previous slot reverts and reboots into it and does not return. That recovery
  was in the tree before this branch and is retained here; what changed is the
  return value, which used to be logged and ignored. When the call *returns*
  there was no candidate (factory-fresh single-image device, or rollback
  disabled): one `E` line naming `esp_err_to_name()` plus "halting; serial
  recovery required", then a deliberate `vTaskDelay` halt. What a no-candidate
  device should do instead (bounded restart, visible fault on the RGB LED) is
  registered as DEFERRED_WORK.md **A4** — the rollback path itself is not in
  question there.
- **Not covered by any host suite, stated plainly:** `core_os.c`,
  `boot_manager.c` and `main.c` need FreeRTOS tasks, timers, queues and IDF
  headers; no host suite compiles them. The evidence is (a) three real `-c`
  compiles with the exact flags from `build.ninja`
  (`xtensa-esp32s3-elf-gcc`, `-Wall -Werror -Wextra -Og -std=gnu23`) and (b) the
  same three again with a stricter middle-end variant
  (`-O2 -Wformat-truncation=2 -Wformat-overflow=2 -Wstringop-overflow=4`
  appended, so it wins over `-Og`). Six compiles, six exit 0, six `.obj`
  objects produced, zero diagnostics. `-fsyntax-only` was **not** used: it skips
  the middle end and cannot see the truncation/overflow diagnostics.
- **No header regression:** `gfx_font_host_tests` re-run after the change --
  **97 checks, 0 failed** in the default build and **101 / 0** in the
  `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build, symbol check OK;
  `display_faces_host_tests` unaffected at **174 checks, 0 failures**.
- **32-bit uptime:** the wrap noted at the time was `boot_health_t.uptime_ms`
  held as a `uint32_t` (from `xTaskGetTickCount() * portTICK_PERIOD_MS`),
  ~49.7 days. Fixed in the separate uptime PR -- see **64-bit uptime in the
  boot-health payload** below.

### 64-bit uptime in the boot-health payload (2026-12-07)

Branch `feat/64bit-uptime`, item B2 of [DEFERRED_WORK.md](DEFERRED_WORK.md)
(closed there). `boot_health_t.uptime_ms` was a `uint32_t` filled from
`xTaskGetTickCount() * portTICK_PERIOD_MS`: it wrapped after ~49.7 days, and it
stopped being milliseconds the moment `CONFIG_PM_ENABLE` is turned on (the
FreeRTOS tick does not advance in light sleep). It is a clock meant to run for
years, and that number is what someone reads off a support log to answer "has
this unit rebooted since the adhan stopped?".

- **Field renamed, not widened in place:** `uint32_t uptime_ms` becomes
  `uint64_t uptime_us`. The rename is the safety property -- every reader had to
  be revisited, and a missed one is now a *compile* error instead of a silent
  truncation. Widening while keeping the name would have left the one in-tree
  reader (`examples/event_listener.c`, `%lu` with
  `(unsigned long)health->uptime_ms`) compiling clean and printing the low 32
  bits, because the explicit cast defeats `-Wformat`.
- **Source of truth:** `esp_timer_get_time()` (declared `int64_t
  esp_timer_get_time(void)` in `esp_timer.h`), microseconds since boot,
  monotonic, unaffected by ticks or light sleep. `get_uptime_us()` in
  `core_os.c` casts the result to `uint64_t` (the value is never negative, so
  the cast loses nothing); `publish_ready()` in `boot_manager.c` calls it
  directly. No `/1000`: microseconds cost nothing to publish and 2^64 us is
  ~584,000 years.
- **All four consumers:** writer `core_os.c` (1 Hz `EVENT_BOOT_HEALTH`); writer
  `boot_manager.c::publish_ready()` (`EVENT_BOOT_READY`, which deliberately
  carries a health snapshot); the struct plus `boot_event_init_health()` in
  `event_bus/include/boot_events.h`; reader `examples/event_listener.c` now
  `%llu` with `(unsigned long long)` -- not part of the build, updated because
  it is in-tree. There is no serialisation boundary to stay compatible with:
  `event_t` is memcpy'd through an in-RAM FreeRTOS queue, never persisted, never
  sent over HTTP/JSON, and no host tool parses it. That is why this is Option A
  (widen and rename) and not a second parallel field.
- **Payload size:** `boot_health_t` grows 12 -> 24 bytes (`uint64_t` forces
  8-byte alignment; the old layout packed to 12). The payload union is still 32
  bytes because `raw[32]` dominates it, so `event_t`, `event_t.data` and the
  event-queue item size are **unchanged**. Proven by `_Static_assert`s compiled
  against the new header with the firmware's own flags:
  `sizeof(uptime_us) == 8`, `sizeof(boot_health_t) == 24`,
  `sizeof(boot_event_payload_u) == 32`, `sizeof(event_t.data) == 32`; and the
  old layout, reproduced, asserts to 12.
- **No host coverage, stated plainly:** no host suite compiles `core_os.c`,
  `boot_manager.c` or `boot_events.h`. Evidence is real `-c` compiles with the
  exact recorded flags (`xtensa-esp32s3-elf-gcc -Wall -Werror -Wextra -Og
  -std=gnu23` from `compile_commands.json`, `-o` redirected to a temp path):
  `core_os.c`, `boot_manager.c` and `examples/event_listener.c`, three default
  builds plus three with the stricter middle end (`-O2
  -Wformat-truncation=2 -Wformat-overflow=2 -Wstringop-overflow=4` appended, so
  it wins over `-Og`) -- six compiles, six exit 0, zero diagnostics.
- **Two controls on the same include set, both behaved as designed:** the old
  *name* (`health->uptime_ms`) against the new header fails with "no member
  named 'uptime_ms'; did you mean 'uptime_us'?" -- that is the property the
  rename buys; and `(unsigned long)health->uptime_us` with `%lu` still compiles
  clean, which is why the cast is not treated as protection anywhere.
- **No header regression:** `gfx_font_host_tests` -- **97 checks, 0 failed**
  default and **101 / 0** in the `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build,
  symbol check OK; `display_faces_host_tests` -- **174 checks, 0 failures**.


### Event-bus subscribe failure policy (2026-12-07)

Branch `feat/subscribe-fatal`, item B3 of [DEFERRED_WORK.md](DEFERRED_WORK.md)
(closed there). The open item read "a failed subscribe is unnoticed at boot ->
make it fatal". Half of that was wrong: all ten call sites do test the return
value and log it, most with the consequence spelled out (`svc_audio`: "no adhan
will ever be received"; `svc_led`: "falls back to the 30 s tick"). What was true
is that none of them escalates.

- **Step 0: the failure cannot happen at boot.** `event_bus_subscribe()`
  returns `false` for exactly two reasons -- `q == NULL`, and a table with no
  free slot (`event_bus.c`). A duplicate `(queue, type)` returns `true`
  (idempotent, no second slot). The event *type* is never validated: a rule for
  a type nobody publishes is not something the bus can detect. There is no
  allocation, no growth, no eviction, no `event_bus_unsubscribe()`, and no
  runtime registration anywhere in the tree -- all eleven rules are registered once
  each, from `start()` functions that are themselves idempotent, called from
  `app_main()` (UI producer, `svc_time`, prayer engine, LED, audio, scheduler;
  and `ui_lvgl`, rig only, Phase 2b; **12 since the touch menu** added
  `ui_lvgl`'s `EVENT_TOUCH_INPUT`, 2026-12-26), into 16 slots. Every one of those call
  sites passes a queue it created a few statements earlier and would have
  returned an error for.
- **Therefore the escape hatch, not a new runtime path:** the honest outcome is
  the compile-time guard plus documentation, with **no behaviour change**. A
  boot-fatal branch would have been policy for an unreachable state, and since
  all six services have a documented degraded mode it would have converted a
  degraded clock into a rebooting one.
- **The guard:** `EVENT_BUS_MAX_SUBSCRIBERS` moved from `event_bus.c` into
  `event_bus.h`, next to a new `EVENT_BUS_BOOT_SUBSCRIPTIONS` (**10** in
  2026-12-07; **11** since Phase 2b, which added `ui_lvgl`'s one rule and took
  the headroom from 6 to 5; **12** since the touch menu added `ui_lvgl`'s
  second rule, 2026-12-26, headroom 5 -> 4) and
  `EVENT_BUS_BOOT_HEADROOM` (**6** in 2026-12-07;
  **5** since Phase 2b; **4** since the touch menu), with
  `_Static_assert(EVENT_BUS_MAX_SUBSCRIBERS == budget + headroom)`. Trimming the
  table, or raising the budget without the capacity, now fails the build.
- **Documentation instead of escalation:** `event_bus.h` now carries the rule
  list per owner, both `false` causes with why each is unreachable at boot, and
  the essential / non-essential split that decides what a future change should
  do. Time-essential and self-healing: `svc_time` (backoff retry + manual sync),
  `svc_prayer_engine_service` (60 s cache-key poll), `svc_scheduler` (1 Hz
  epoch poll), `svc_led` (30 s tick). Features, missed by design: `svc_audio`
  ("do NOT fail start()", section 4.3) and `ui_producer` touch (the clock face
  still runs). The rule for a failure that becomes reachable: log E naming owner
  and type at the call site, fail `start()` for a time-essential service, keep
  warn-and-continue for a feature.
- **One log-text change**, no flow change: the "table full" `ESP_LOGE` now names
  both macros to raise with the budget failure.
- **The assert bites (scratch copy, reverted):** a temp copy of `event_bus.h`
  with only `EVENT_BUS_MAX_SUBSCRIBERS` set to 8, budget left at 10, compiled
  with the recorded `event_bus.c` flags fails at the `_Static_assert` with
  `error: static assertion failed: "EVENT_BUS_MAX_SUBSCRIBERS must stay equal to the boot subscription budget plus its stated headroom: a service added a rule (raise the budget) or the capacity was trimmed (event_bus.h)"`,
  exit 1, no object; the same probe against an unmodified copy of the header
  compiles, exit 0. (Checked twice, before and after the last comment edit that
  moved the assert down one line -- which is why the line number is not quoted
  here.)
- **No host coverage, stated plainly:** `event_bus.c` is compiled by no host
  suite. Evidence is real `-c` compiles of all twelve TUs that include
  `event_bus.h` (`event_bus.c`, `core_os.c`, `boot_manager.c`, `svc_time.c`,
  `svc_network.c`, `svc_prayer_engine_service.c`, `svc_led.c`, `svc_audio.c`,
  `svc_scheduler.c`, `svc_http.c`, `svc_touch.c`, `ui_producer.c`) with the
  flags recorded in `compile_commands.json` (`xtensa-esp32s3-elf-gcc -Wall
  -Werror -Wextra -Og -std=gnu23`, `-o` redirected to a temp path): **twelve
  compiles, twelve exit 0, twelve objects, zero diagnostics.**
- **A stricter `-O2` variant also ran**, and 8 of 12 passed. The four that did
  not fail on **pre-existing `-Wall` diagnostics in code this branch does not
  touch**, which only appear once the middle end runs at `-O2`: `strncpy`
  truncation at `svc_time.c:368,450`, `svc_network.c:304`,
  `svc_prayer_engine_service.c:455,458`, and `__builtin_memcpy` array-bounds at
  `display_manager.h:295` reached through `ui_producer.c`. Nothing in
  `event_bus.h` / `event_bus.c` is implicated; those are reports, not
  regressions, and they are the reason a `-O2` build is not clean today.
- **Suites unaffected:** `gfx_font_host_tests` -- **97 checks, 0 failed** default
  and **101 / 0** in the `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build, symbol
  check OK; `display_faces_host_tests` -- **174 checks, 0 failures**.


### `-O2` diagnostics audit — one real out-of-bounds read, five proven-clean `strncpy`s (2026-12-07)

Same branch as the section above. The strict probe that proved the subscribe
budget ended 8 of 12 TUs clean and left six reported sites in code that branch
does not touch. The question was narrow -- is each one a bug? -- so the method was
to compile **every** project TU that way rather than only the lines the probe
reported.

- **Method:** each TU with the flags recorded in
  `.pio/build/single_mcu/compile_commands.json` (`-Og -Wall -Wextra -Werror
  -std=gnu23`) plus `-O2 -Wformat-truncation=2 -Wformat-overflow=2
  -Wstringop-overflow=4`, `-o` redirected into `%TEMP%`, `-c` only. **61 TUs
  swept:** 21 service/kernel/boot (`svc_*`, `core_os`, `boot_manager`,
  `boot_events`, `event_bus`, the scheduler/merge/prayer logic and the
  calculators) and 40 display/UI/HAL/`main`/driver. Vendored `mp3dec` and
  `cJSON`, and the generated sources, excluded -- not this project's code.
- **Before:** 6 non-clean TUs, 24 diagnostics -- `ui_producer.c` (14
  `-Warray-bounds` errors through `display_manager.h`), `svc_time.c` (2),
  `svc_network.c` (1), `svc_prayer_engine_service.c` (2), `svc_timetable.c` (3),
  `face0_parchment.c` (2). The last two were **not** in the original
  six: the 12-TU probe never compiled them.
- **After:** 1 non-clean TU -- `face0_parchment.c`, 2 diagnostics, both
  by design.

| Site | Diagnostic | Verdict |
|---|---|---|
| `display_manager.h:295` (via `ui_producer.c`) | `'__builtin_memcpy' forming offset [24, 30] is out of the bounds [0, 24]` | **Real bug -- out-of-bounds read. Fixed.** |
| `svc_time.c:368` | `'strncpy' output may be truncated copying 63 bytes from a string of length 63` | Not a bug: bounded write, explicit NUL on the next line |
| `svc_time.c:450` | same, "from a string of length 191" | Not a bug: the 191 is fabricated, every writer terminates |
| `svc_network.c:304` | copying 15 bytes from a string of length 15 | Not a bug: bounded, and the payload was `memset` two lines up |
| `svc_prayer_engine_service.c:455,458` | copying 15 bytes from a string of length 15 | Not a bug: exact fit by design ("Jumada al-Thani") |
| `svc_timetable.c:114` | `'%02d' directive output may be truncated writing between 2 and 11 bytes into a region of size 6` -- the same `snprintf` reported three times, once per inlined caller | Not a bug: `snprintf`-bounded, and every caller passes a real month/day |
| `face0_parchment.c:1102,1135` | the `F0T` / `F0B` directive "output truncated writing 4 bytes into a region of size 1" | Not a bug: a `cap`-agnostic API that detects truncation and returns 0 |

- **The one real bug:** the three `dm_cmd_draw_text*()` helpers in
  `display_manager.h` copied the source with a *fixed-length* loop --
  `for (i = 0; i < DM_MAX_TEXT_LEN - 1; i++) dst[i] = text[i] ? text[i] : 0` --
  i.e. they read `text[i]` for every `i` up to 31 whether or not the source was
  that long. Producers hand over much shorter objects: `char[17]` AP passphrase,
  `char[24]` Gregorian date line, `char[33]` SSID, string literals. Those reads
  were out of bounds. No symptom was ever visible -- the bytes read land *after*
  the NUL and nothing downstream reads past the NUL, so the panel never showed
  anything wrong -- but it is a genuine OOB read, it aborts under a sanitiser,
  and `-Warray-bounds` names it precisely once `-O2` inlines the loop over a
  known local: `forming offset [24, 30] is out of the bounds [0, 24] of object
  'greg_date' with type 'char[24]'`. Of the six it is the only one that is a
  defect in the code rather than an analyser that cannot see a nearby proof,
  which is why it is fixed and the other five are documented. (The default `-Og`
  build is clean, including `ui_producer.c`: the warning only appears once `-O2`
  constant-propagates the caller's buffer size through the inline.)
- **The fix:** one header-only helper, `dm_copy_text()`, used by all three
  commands. It stops at the source NUL and *then* zero-fills the tail, so the
  read never leaves the caller's object and the command stays byte-for-byte
  deterministic: two frames that draw the same text compare equal regardless of
  what was on the caller's stack past the NUL. Truncation at 31 characters is
  unchanged by that fix -- announcing it is B5 in
  [DEFERRED_WORK.md](DEFERRED_WORK.md), done separately; see "Text truncation
  guard in `dm_copy_text()`" below.
- **Evidence for the fix:** the header is included by six TUs -- `core_os.c`,
  `display_manager.c`, `ui_producer.c`, and `display_faces.c`,
  `face_assets.c`, `face0_parchment.c` (the latter three through
  `display_faces.h`). Re-measured with the same strict flags after the edit:
  `core_os.c` 0, `display_manager.c` 0, `display_faces.c` 0, `face_assets.c` 0,
  `face0_parchment.c` 2 (its own key formatters, below), and
  `ui_producer.c` -- the one that surfaces the inline over `greg_date` -- from
  **14 diagnostics / exit 1** to **0 / exit 0**.
- **Why the five `strncpy` reports are not bugs:** every one is
  `strncpy(dst, src, sizeof(dst) - 1)` followed by an explicit
  `dst[sizeof(dst) - 1] = '\0'`. The write is bounded by construction, and the
  terminator the analyser says is missing is written on the very next line --
  `-Wstringop-truncation` deliberately does not model that next statement. The
  sources are terminated in every case: `svc_time`'s `host[]` comes from
  `nvs_get_str(..., len = sizeof host)` (which terminates on success),
  `s_servers` is written only by `load_servers_from_nvs()` (both paths end NUL)
  and by a setter that rejects `strlen(host) >= SVC_TIME_NTP_HOST_MAX` before
  copying, and `svc_prayer_engine_service`'s `"Jumada al-Thani"` is exactly 15
  characters against a `char[16]` -- an exact fit, called out in the comment
  already there. `svc_time.c:450`'s "string of length 191" is the analyser giving
  up on the termination proof, not a real string: every element of `s_servers` is
  `char[SVC_TIME_NTP_HOST_MAX]` (64). `svc_network.c:304` copies into a payload
  union that was `memset` to zero two lines earlier, so the last byte is already
  NUL even when `strncpy` copies its full 15.
- **`face0_parchment.c` (new finding):** `display_face0_key()` and
  `display_face0_bake_key()` take `(char *out, size_t cap)` and are written for
  any `cap` -- they return 0 when `snprintf` truncated, so the caller can log and
  skip the frame instead of comparing a short key. GCC assumes the worst case
  (`cap` == 1) because it cannot see the caller. The one caller in the tree
  passes 256 bytes against a documented 182-byte worst case
  (`ui_producer.c`, above `s_face0_key`) and handles the 0 return, so no
  reachable truncation exists.
- **`svc_timetable.c:114` (new finding):** `mmdd_from_ymd()` formats
  `"%02d-%02d"` into a `char[6]`, which holds `MM-DD` plus the NUL only while `m`
  and `d` are two-digit; the three diagnostics are that one `snprintf` reported
  once per inlined call site (two shapes: "2 and 11 bytes into a region of size
  6" and "2 and 3 bytes into a region of size between 2 and 3"). All three call
  sites pass real calendar values (the `svc_time` snapshot, whose month/day are
  1..12 / 1..31, and the generator's own day loop), and `snprintf` bounds the
  write regardless -- so no memory bug and no reachable wrong key. Unlike the
  `display_manager.h` case the compiler has no way to know the range, and there
  is no cheaper local proof than a clamp that would also hide a genuinely bad
  caller, so it is recorded rather than patched.
- **Suites after the header change:** `display_faces_host_tests` -- **174
  checks, 0 failures**; `gfx_font_host_tests` -- **97 checks, 0 failed** default
  and **101 / 0** in the `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT` build, symbol
  check OK (`HAL_GFX_InjectFailures` absent from the default binary, present in
  the fault build). The stop-at-NUL read and the zero-filled tail are both
  observable from those suites; neither changed a pixel or a frame command.

### Task watchdog on the kernel tasks — feed on work, reboot on a wedge (2026-12-08)

Closes DEFERRED_WORK.md **B4** ("Task WDT on the UI tasks — a frozen clock should
reboot, not hang"). Branch `feat/task-wdt`, `components/core_os/src/core_os.c`
only; no new component, task, queue or event, and no `platformio.ini` /
`sdkconfig.defaults` change.

- **What step 0 found, because it changed the design.** The IDF task watchdog
  was *already* running on every boot: `CONFIG_ESP_TASK_WDT_EN=y` and
  `CONFIG_ESP_TASK_WDT_INIT=y` make `esp_system` call `esp_task_wdt_init()` from
  `freertos/app_startup.c` before `app_main()` exists,
  `CONFIG_ESP_TASK_WDT_TIMEOUT_S` is 5,
  `CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0/1` are both `y`, and
  `CONFIG_ESP_TASK_WDT_PANIC` is **off**. So a starved task already printed a
  backtrace and the system carried on — the missing half was never "watch
  something", it was "make a trip actually reboot".
- **The API is the struct one, not the old `(int, bool)` one.** IDF 6 takes
  `esp_task_wdt_config_t { uint32_t timeout_ms; uint32_t idle_core_mask; bool
  trigger_panic; }`. `esp_task_wdt_init()` therefore returns
  `ESP_ERR_INVALID_STATE` on this board (already initialized), and the code
  handles that by falling through to `esp_task_wdt_reconfigure()` — the path is
  the expected one, so it is documented rather than logged as an error. Whether
  the init or the reconfigure succeeded, the outcome is logged once
  (`Task watchdog armed: 5000 ms, panic on timeout, idle mask 0x03`).
- **Subscription happens inside each task, not in `core_os_start()`.**
  `esp_task_wdt_add(NULL)` means "the task calling me". Four calls from
  `core_os_start()` would subscribe `main` on the first and return
  `ESP_ERR_INVALID_ARG` on the next three, and the `xTaskCreatePinnedToCore()`
  handles are not kept, so the tasks could not be added by handle either.
  Each of the four loops calls `wdt_subscribe_self("<name>")` as its first
  statement; that also removes the start-up race, since these tasks preempt the
  creator the moment it returns.
- **Feed points — one per task, at the place that proves progress:** `event_disp`
  after `event_bus_receive()` returns, `state_q` after `xQueueReceive()` returns,
  `core0_task` after its 1 s `vTaskDelay()` completes, `core1_task` after
  `display_manager_process_frame_wait()` returns. In every case the feed runs on
  **both** outcomes (work found, or bounded wait expired empty). The alternative
  — feed unconditionally at the top of the loop — was rejected: it feeds a task
  spinning on a wedged call the same way it feeds a healthy one, which is the
  classic way to make a watchdog decorative.
- **Both dispatchers' waits became bounded (`CORE0_WAIT_TICKS` = 1 s).** They
  were `portMAX_DELAY`. Two reasons, and the second is the one that matters: a
  fallback feed only exists if the wait can return empty, and the 1 Hz heartbeat
  that publishes into `event_disp` is *optional* — `core_os_init()` treats a
  heartbeat timer that failed to create or start as degraded-and-continue. On
  such a boot `portMAX_DELAY` would never return, `event_disp` would never feed,
  and with panic enabled the device would reboot every five seconds, for ever.
  `state_q` has the same shape (its `g_state_queue == NULL` branch already
  polled at 100 ms; it now feeds there too). Cost: two extra wake-ups a second
  per dispatcher, both of which were already woken once a second by the
  heartbeat.
- **Why 5 s.** ~16x the slowest legitimate core-1 stall (a full panel re-init is
  ~300 ms of `vTaskDelay` plus a ~123 ms screen clear) and 5x the feed period, so
  no real frame can trip it, while a genuinely frozen pump is caught in five
  seconds instead of never. Timeout comes from `CONFIG_ESP_TASK_WDT_TIMEOUT_S`,
  not a literal.
- **Idle-task coverage is preserved, deliberately.** The reconfigure passes the
  same `idle_core_mask` (`CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0/1`) that
  `app_startup.c` used, rebuilt from the same symbols. Passing 0 would have
  silently dropped the only CPU-starvation detector in the system; passing
  anything else would have silently changed it.
- **Safe mode arms nothing.** `core_os_start()` returns before task creation when
  `BOOT_FLAG_SAFE_MODE` is set, so the watchdog block is unreachable there --
  correct, since none of our tasks is running to be watched.
- **Failure policy matches the file's severity ladder:** a failed
  init/reconfigure is one `E` line plus `ESP_OK` (degraded, tasks unmonitored), a
  failed `esp_task_wdt_add()` is one `W` line naming the task and the task runs
  unwatched, and a failed `esp_task_wdt_reset()` is one `W` line (logged once per
  task, not once per second). `CONFIG_ESP_TASK_WDT_EN=n` compiles the two helpers
  down to a warning and a no-op so the task loops carry no `#if`.
- **Cost when healthy:** one `esp_task_wdt_reset()` per feed point -- a list scan
  over six entries (four tasks + two idle tasks) under a spinlock, no allocation,
  no flash, no event. About 4 calls a second in the steady state (one per task
  per second), on tasks that are already awake.
- **What a trip now does:** panic -> backtrace -> reboot. The image is already
  marked valid by then (`esp_ota_mark_app_valid_cancel_rollback()` runs right
  after `core_os_start()` returns), so this is a plain restart, not an OTA
  rollback; a wedge that survives the restart will therefore restart again.
- **Unverified, and stated as such:** no host suite covers `core_os.c` (the four
  suites are `prayer_host_tests`, `display_faces_host_tests`,
  `gfx_font_host_tests`, `svc_backlight_host_tests`, none of which links it), so
  the subscription, the feed and the panic path are compile-verified only. The
  compile evidence is `core_os.c` compiled standalone with the flag set recorded
  in `.pio/build/single_mcu/compile_commands.json` (written by the same CMake
  configure as `build.ninja`: `xtensa-esp32s3-elf-gcc` 15.2.0,
  `-std=gnu23 -Og -gdwarf-4 -ggdb -Wall -Wextra`, plus the `toolchain/cflags`
  `-mlongcalls` / `-fno-builtin-memcpy|memset|bzero` / picolibc specs):
  **exit 0, 0 diagnostics**; and again with `-O2 -Wstringop-overflow=4` in place
  of `-Og`: **exit 0, 0 diagnostics**. The `CONFIG_ESP_TASK_WDT_EN=n` side was
  compiled as well, without touching `sdkconfig*`: a copy of the file in `%TEMP%`
  with `#undef CONFIG_ESP_TASK_WDT_EN` injected after the include block (`core_os.c`
  has no `sdkconfig.h` include of its own -- the macro arrives through the header
  chain, and IDF 6's `esp_task_wdt.h` declares the API unconditionally, so the
  `#undef` after the last `#include` is early enough and breaks no header), same two
  flag sets: **exit 0, 0 diagnostics** in both. The objects show the branch was
  really taken: zero `esp_task_wdt_*` undefined symbols against four in the enabled
  objects (`add`/`init`/`reconfigure`/`reset`), and the two `CONFIG_ESP_TASK_WDT_EN=n`
  log strings present in the `=n` object and absent from the enabled one -- i.e. the
  no-op and warn variants are genuinely free of syntax errors and unused-variable /
  unused-parameter warnings. Only `-Wunused-macros`, which is not in
  `-Wall -Wextra` and so cannot fire in any configuration this project builds,
  reports `WDT_TIMEOUT_MS`, `WDT_IDLE_CPU0_BIT`, `WDT_IDLE_CPU1_BIT` and
  `WDT_IDLE_CORE_MASK` as unused under `=n`; cosmetic, since all four are used inside
  the enabled block. Bench items:
  one `Task watchdog armed` line at boot, four `subscribed to the task watchdog`
  lines, no `task watchdog reset failed`, and one deliberate wedge (a debug build
  that holds a feed point) produces a reboot.
- **Suites: run anyway, to prove the path and re-baseline.** This delta changed no
  header and `core_os.c` is compiled by no host suite (no `Makefile` and no source
  under any `*_host_tests/` mentions `core_os`), so the four suites have **no new
  input** from this change -- that, not a missing toolchain, is why they do not
  gate it. They were still run on 2026-12-08 after the final edit, each preceded by
  `make clean` so the binaries were recompiled rather than reused (0 warnings and
  0 errors in both; the suites build `-Wall -Wextra`):
  `make -C gfx_font_host_tests test` -> **97 checks, 0 failed** (default) and
  **101 checks, 0 failed** (`-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT`), symbol check
  `OK: absent from the default binary, present in the -D..._FORCE_PANEL_FAULT one`,
  exit 0; `make -C display_faces_host_tests test` ->
  `PASSED (174 checks, 0 failure(s))`, exit 0. Both match the baseline recorded
  above (`prayer_host_tests` and `svc_backlight_host_tests` were not part of this
  pass: they cover nothing this delta touches either). Host toolchain, for future
  passes: `D:\tools\msys64\ucrt64\bin\gcc.exe` / `g++.exe` -- that directory *is* on
  the user `PATH`, as is `nm` -- and `D:\tools\msys64\usr\bin\make.exe`, which is
  **not** on the default PowerShell `PATH`. So a pass starts with
  `$env:Path = "D:\tools\msys64\usr\bin;$env:Path"`; without it `make` is simply
  "not recognized", which reads like "no toolchain" and is not.
- **Known exposure, carried forward rather than papered over:** `trigger_panic`
  turns today's idle-starvation *print* into a *reboot*. The trips are the same
  ones that already log today (~300 ms panel re-init, ~1 s background timetable
  regen at `tt_regen` priority 1, flash writes during OTA); all sit inside 5 s on
  paper, none has been measured on hardware under load. If a legitimate long
  compute ever starts tripping it, the fix is to make that compute yield -- not
  to widen the timeout until the watchdog stops noticing.

### Kconfig audit — every symbol classified, one duplicate route collapsed (2026-12-08)

Audit of `DEFERRED_WORK` A2. Method: enumerate every `config` in every local
Kconfig, then grep each `CONFIG_<name>` across the sources **and** every
`CMakeLists.txt`. The original review's "dead Kconfig" finding came from
skipping the CMake half; trusting only the CMake half is the mirror mistake, and
this pass found one case of each direction.

**Premises corrected while doing it:**

- `components/chronolink_hal/Kconfig` holds **15** symbols, not 13: twelve
  `CHRONOLINK_*` plus `PDL_PIN_I2C_SCL`, `PDL_PIN_I2C_SDA`, `PDL_I2C_FREQ_HZ`.
- It is not the only local Kconfig: `main/Kconfig.projbuild` (ten `BOARD_*`
  pins) and `components/audio_test/Kconfig` (two symbols) exist as well. Both
  are covered at the end of this section.
- Six `CONFIG_CHRONOLINK_*` names are read by code but defined by **no** Kconfig
  anywhere. That is the same defect in the opposite direction (a knob that
  cannot be turned), so they are listed separately below.

Symbol by symbol (all paths relative to the repo root, verified 2026-12-08):

| Symbol | Type | Default | Classification | Evidence | Action |
|---|---|---|---|---|---|
| `CHRONOLINK_USE_MOCK_DISPLAY` | bool | n | **KEEP** (live) | `components/chronolink_hal/CMakeLists.txt:38` adds `src/hal_display_mock.c`; `src/hal_display.c:63-68` includes the header and sets `BACKEND_MOCK_ENABLED=1`; `src/hal_display.c:247-248` returns `HAL_DISPLAY_MOCK_OPS` **first** in `hal_display_select_ops()`; `:268` maps it back to `HAL_DISPLAY_BACKEND_MOCK`; `src/hal_display_mock.c:5` defines `keep_display_caps`, which `src/hal_init.c:60-67` holds a reference to | none. Not dead — CMake and source both read it. It only *looked* unread because the gfx host suite uses its own double instead |
| `CHRONOLINK_HAL_ALLOW_STUB_BACKENDS` | bool | n | **KEEP** (Kconfig-only gate; no code reference is correct here) | `Kconfig:47` and `:56` (`depends on`) | none. Gating proof below |
| `CHRONOLINK_HAL_DISPLAY_BACKEND_NONE` | choice | choice default | **KEEP** | `Kconfig:26`; `src/hal_display.c:300-304` returns `HAL_OK` and warns "headless"; `Kconfig:67` (`MUTEX depends on !NONE`) | none |
| `CHRONOLINK_HAL_DISPLAY_BACKEND_ST7796S` | choice | y (`sdkconfig.single_mcu:3628`) | **KEEP** (live) | `CMakeLists.txt:25` adds the driver; `src/hal_display.c:39-44` include + `BACKEND_ST7796S_ENABLED=1`; the panel draws | none |
| `CHRONOLINK_HAL_DISPLAY_BACKEND_MAX7219` | choice | invisible while the gate is n | **KEEP** (gated stub) | `CMakeLists.txt:29`; `src/hal_display.c:46-51`; every op returns `HAL_ERR_DEV` (`src/hal_display_max7219.c:42`, `:51`) | none — deleting the stub is a policy call, not a defect |
| `CHRONOLINK_HAL_DISPLAY_BACKEND_REMOTE` | choice | same | **KEEP** (gated stub) | `CMakeLists.txt:33`; `src/hal_display.c:53-58`; `src/hal_display_remote.c:37`, `:43` | none |
| `CHRONOLINK_HAL_DISPLAY_MUTEX` | bool | y (`sdkconfig.single_mcu:3630`) | **KEEP — the "dead and dangerous" suspicion is refuted** | all five references are inside the guard: `src/hal_display.c:31`, `:80-82` (the `s_mutex` variable itself), `:89-94`, `:99-101`, `:307-317` (creation) | none |
| `CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM` | int | 2 | **KEEP** (live) | `src/hal_display_st7796s.c:63-73` derives `ST7796S_SPI_HOST` from it | none |
| `CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ` | int | 20 | **KEEP** (live) | `src/hal_display_st7796s.c:75-81` | none |
| `CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB` | int | 8 | **KEEP** (live) | `src/hal_display_st7796s.c:84-89` -> `FILL_CHUNK_PIXELS` (`:95`) -> `_Static_assert` (`:115-118`) | none |
| `CHRONOLINK_HAL_ST7796S_WIDTH` | int | 320 | **KEEP** (live) | `include/hal_display_st7796s.h:51-57` -> panel-native `ST7796S_WIDTH` -> `ST7796S_FRAME_W/H` (orientation block, `src/hal_display_st7796s.c:176-184`, transposed when the board header sets `PDL_DISPLAY_ORIENTATION_LANDSCAPE`) -> address windows, clip bounds, `GetWidth/GetHeight` | none |
| `CHRONOLINK_HAL_ST7796S_HEIGHT` | int | 480 | **KEEP** (live) | `include/hal_display_st7796s.h:59-65` -> same chain as the width row | none |
| `PDL_PIN_I2C_SCL` | int | 17 | **REMOVED 2026-12-14** (was KEEP — suspicion refuted) | `include/pdl_pins.h` (`PDL_PIN_I2C_SCL`) -> `src/hal_i2c_esp32.c:70` -> `.scl_io_num` (`:111`); `include/board_pins.h:63-71` does *not* hardcode: it prefers `CONFIG_PDL_PIN_I2C_SCL` and keeps 17 only as the last fallback. Now a plain literal in the board header (V4 17, rig 15) | none |
| `PDL_PIN_I2C_SDA` | int | 18 | **REMOVED 2026-12-14** (was KEEP — suspicion refuted) | `include/pdl_pins.h` (`PDL_PIN_I2C_SDA`) -> `src/hal_i2c_esp32.c:69` -> `.sda_io_num` (`:110`); `include/board_pins.h:51-59`. Now a plain literal in the board header (V4 18, rig 16) | none |
| `PDL_I2C_FREQ_HZ` | int | 100000 | **WIRE (dead)** | stated in three headers, anchored on the symbol rather than a line: `PDL_I2C_FREQ_HZ` in `include/pdl_pins.h`, `BOARD_I2C_FREQ_HZ` in `include/board_pins.h:74-82`, and the HIL mirror in `components/hil/include/pin_config.h:39-42`; consumed by **none** — `src/hal_i2c_esp32.c:46-47` defines its own `HAL_I2C_FREQ_HZ 400000` and `:114` uses that | see "proven wiring" below; this is known issue 2 |

**`ALLOW_STUB_BACKENDS` gate — confirmed working.** A production build cannot
select a refusing backend, and this is provable from the generated config rather
than argued: `sdkconfig.single_mcu:3626` carries
`# CONFIG_CHRONOLINK_HAL_ALLOW_STUB_BACKENDS is not set`, and there is **no**
`CONFIG_CHRONOLINK_HAL_DISPLAY_BACKEND_MAX7219` or `..._REMOTE` line in that
file at all — Kconfig never emitted them, i.e. the entries do not exist for that
build, and the choice's default is `NONE` (`Kconfig:26`). Two more layers hold
even if someone hand-edits the file: `hal_display.c:46-51` / `:53-58` gate the
header includes, `CMakeLists.txt:29` / `:33` gate the sources, and a selected
stub fails loudly (`HAL_Display_Init()` returns `HAL_ERR_DEV`, every op too)
instead of drawing nothing.

**Read by code, defined by no Kconfig** — the opposite defect (a knob that
cannot be turned). All are harmless today; two are now gone:

| Name | Where read | Reality |
|---|---|---|
| `CONFIG_CHRONOLINK_V4_DISPLAY` | `hal_init.c` — `#ifdef` at 18 and a `#ifdef/#else/#endif` wrapping the display init (before the edit: lines 124 / 160 / 167) | no Kconfig defines it, so it was always false: only the `#else` branch ever compiled, and both branches called `HAL_Display_Init()` identically. **Removed 2026-12-08** |
| `CONFIG_CHRONOLINK_GFX_WIDTH` / `_GFX_HEIGHT` | `hal_init.c` (before the edit: lines 141-142) | inside a commented-out block; never preprocessor-visible. Removed with that block |
| `CONFIG_CHRONOLINK_HAL_SENSOR_BME280` / `_VEML7700` | `components/hil/include/sensor_api.h:25`, `:30` | comment text only; the real gate is `PDL_HAS_SENSOR_BME280` (`hal_init.c:143`). No action |
| `CONFIG_CHRONOLINK_TEST_HOOKS` | `components/svc_http/src/svc_http.c:1829` (guard around the test hooks, closed at `:2503`), `:2522` (`max_uri_handlers`), `:2557` (the `/debug/*` routes) | always false, but every site is `#if defined(CONFIG_...) \|\| defined(CHRONOLINK_TEST_HOOKS)` and the plain macro **is** defined by `[env:single_mcu_test]` (`platformio.ini:34`) — the mechanism works and obeys .clinerules (plain macro, never a faked `CONFIG_`). The `hal_display_st7796s.c:182` scratch-ownership assert and the `display_manager.h:319` `dm_copy_text()` truncation guard read the plain macro alone, with no `CONFIG_` alias arm. The dead alias arm is harmless; left in place |

**The two neighbouring Kconfigs:**

| Symbol(s) | File | Classification | Evidence |
|---|---|---|---|
| `BOARD_LCD_CS/DC/RST/BL` | `main/Kconfig.projbuild` | **REMOVED 2026-12-14** (was KEEP — live) | **live** at the audit: `include/board_pins.h:8-38` -> `src/hal_display_st7796s.c` (`.spics_io_num = BOARD_LCD_CS`, DC/RST/BL). Removed six days later for a different reason — a Kconfig default cannot follow the `-D BOARD_*` flag: on the rig it would have driven CS 10 / DC 4 / RST 16 / BL 8, and GPIO16 is the rig's I2C SDA. `board_pins.h` still resolves `BOARD_LCD_*` from `PDL_PIN_*` and its two asserts catch a stale persisted sdkconfig. V4 effective values unchanged: 10 / 4 / 16 / 8. See "ES3C40P rig pin map + board capabilities…" |
| `BOARD_I2C_SDA` / `BOARD_I2C_SCL` | `main/Kconfig.projbuild` | **REMOVED 2026-12-12** | was a second source for a pin that already has one: read only in the `#elif` arms of `include/board_pins.h`, reachable only while `CONFIG_PDL_PIN_I2C_*` was absent, and the HAL Kconfig defines those unconditionally; `hal_i2c_esp32.c` reads `pdl_pins.h`, never `board_pins.h`, for I2C. Both `config` entries are gone, as are all three `#elif` arms (SDA, SCL, and `CONFIG_BOARD_I2C_FREQ_HZ` — a symbol no Kconfig ever declared). The macros `BOARD_I2C_SDA`/`_SCL` remain in `board_pins.h`, resolved from `CONFIG_PDL_PIN_I2C_SDA`/`_SCL` with 18/17 as literals fallback, so the generated `sdkconfig.h` still resolves SCL 17 / SDA 18 / 100000 Hz. Since 2026-12-14 they alias `PDL_PIN_I2C_SDA`/`_SCL` directly (the `CONFIG_PDL_PIN_I2C_*` symbols are gone too) |
| `BOARD_AUDIO_I2S_BCLK/WS/DOUT`, `BOARD_AUDIO_SD_MODE` | `main/Kconfig.projbuild` | **REMOVED 2026-12-14** (was: dead, known issue 12 — closed) | deleted with the whole file `main/Kconfig.projbuild`. No driver ever read them; the audio HAL reads `PDL_PIN_I2S_*` / `PDL_PIN_AUDIO_SD_MODE` from the board header |
| `AUDIO_TEST_ENABLE` (+1) | `components/audio_test/Kconfig` | **KEEP** (live) | `components/audio_test/CMakeLists.txt:6`, `main/main.c:55`, `:262` |

**The review's claim — verdict.** _"The ST7796S `target_compile_definitions`
block now duplicates the source-level `#ifndef CONFIG_*` derivation"_: **true in
substance, misdescribed in detail, and now closed.** The block did not set
`CONFIG_*` symbols (that would be the .clinerules anti-pattern); it set the
*derived* macros — `ST7796S_SPI_HOST=SPI2_HOST`, `ST7796S_SPI_CLOCK_HZ=20000000`,
`ST7796S_DMA_CHUNK_BYTES=8192`, `ST7796S_WIDTH=320`, `ST7796S_HEIGHT=480` — which
`hal_display_st7796s.c:63-89` and `hal_display_st7796s.h:42-56` derive from the
same Kconfig symbols. Both routes were correct. The second was redundant, and
because a `-D` is expanded before the source is preprocessed it also made the
source-level derivation dead code in the firmware build.

Equivalence was measured, not assumed, from the recorded flags in
`.pio/build/single_mcu/compile_commands.json` (`-E -dM` on the driver source):

```
with the -D:    ST7796S_WIDTH 320   ST7796S_HEIGHT 480   SPI_CLOCK_HZ 20000000
                DMA_CHUNK_BYTES 8192                    SPI_HOST SPI2_HOST   (literals)
without the -D: ST7796S_WIDTH CONFIG_CHRONOLINK_HAL_ST7796S_WIDTH  ...and so on;
                SPI_HOST still SPI2_HOST (the source maps value 2 -> SPI2_HOST)
```

Both resolve to the same numbers because `sdkconfig.single_mcu:3636-3644` holds
2 / 20 / 8 / 320 / 480. Compiling the driver with the five `-D`s stripped:
**exit 0, 0 diagnostics**, 148 688 B object, and the fill path's `movi`
immediates `0x13f` (319) and `0x1df` (479) are `ST7796S_WIDTH-1` /
`ST7796S_HEIGHT-1` — the derived size really reaches code. Second witness: the
host suite compiles the same sources against its own
`gfx_font_host_tests/stubs/sdkconfig.h` (same `CONFIG_*` names), and its
`CONFIG_..._DMA_CHUNK_KB=4` build asserts that the chunk, the store count and
the `st7796s_fill_scratch()` clamp all move with the symbol.

**Consumer census — every user of the five derived macros, whole tree.** The
equivalence check above only had to hold for the translation units that could
see the deleted `-D`s, and `target_compile_definitions(... PRIVATE)` put them on
**all 18** `chronolink_hal` sources (`compile_commands.json`), so all 18 are in
scope. The census below is the whole repository, not just that component:

| Macro | Every consumer |
|---|---|
| `ST7796S_SPI_HOST` | `hal_display_st7796s.c:568`, `:601`, `:607` — no other file |
| `ST7796S_SPI_CLOCK_HZ` | `hal_display_st7796s.c:592`, `:607` — no other file |
| `ST7796S_DMA_CHUNK_BYTES` | `hal_display_st7796s.c:563`, `:578`, `:581`, `:115` (`_Static_assert`); text only in `hal_spi.h:13` |
| `FILL_CHUNK_PIXELS` (derived from the chunk) | `hal_display_st7796s.c:95`, `:359`, `:817`, `:964`, `:1122`, `:1233` |
| `ST7796S_WIDTH` / `ST7796S_HEIGHT` | resolver `hal_display_st7796s.h:51-65` (now the **panel-native** pair); consumer `hal_display_st7796s.c` -- the orientation block (`:176-184`) turns them into `ST7796S_FRAME_W/H`, and that is what every address window, clip bound, clear count and `GetWidth/GetHeight` reads (2026-12-16), so the raw pair is referenced only there and in the last-resort fallback at `:100-106`; host consumer `gfx_font_host_tests/test_gfx.cpp:570` (`PANEL_PIXELS_TEST`, compiled as C++ with `-DBOARD_V4` — panel-native, unchanged) |
| `ST7796S_FRAME_W` / `ST7796S_FRAME_H` | **new 2026-12-16**, driver-local (`hal_display_st7796s.c:178-183`). Derived from the panel-native pair plus the board fact `PDL_DISPLAY_ORIENTATION_LANDSCAPE`; equals 320x480 on V4/host, 480x320 on the ES3C40P rig. Single source of the display frame |

No other header exports them and no test double defines them: the stubs define
the `CONFIG_*` names (`gfx_font_host_tests/stubs/sdkconfig.h`), which *is* the
surviving route. `hal_display.c:41` includes the panel header but reads none of
its macros. So the correct claim is "every consumer resolves through the single
remaining route", not "the driver still compiles".

**All 18 TUs recompiled with the route removed** (recorded flags, the five `-D`s
stripped): **18/18 exit 0, 0 diagnostics**. Objects: driver 148 688 B,
`hal_display.c` 81 056 B, `hal_gfx.c` 98 588 B, `hal_i2c_esp32.c` 45 968 B,
`hal_init.c` 15 000 B.

**Object-level equivalence, not just "it compiles".** Against the driver object
the last firmware build left behind
(`.pio/build/single_mcu/components/chronolink_hal/src/hal_display_st7796s.c.o`):
all **100** ELF sections carry the same name and size except `.debug_line`
(+188 B) and `.debug_str` (+94 B), and all **45** defined symbols have identical
name, size and address. The debug-only delta is explained by the reference
object being **9 minutes older** than the source it was built from (22:44 vs
22:53), i.e. stale before this audit — not by the macro route, which produced
the same immediates either way (`0x13f` = 319, `0x1df` = 479).

**Host suites re-run after the removal** (same sources, same recipes as the two
`Makefile`s): `gfx_font_host_tests` — 4 objects and the link, exit 0, 0
diagnostics, **97 checks, 0 failed**, and its `CONFIG_..._DMA_CHUNK_KB=4` copy
still reports `chunk 4096 B, Fill stored 2048 words (307200 bytes)`.
`display_faces_host_tests` — **174 checks, 0 failures**. The gfx suite is the
second witness for the surviving route: it compiles the real driver against
`stubs/sdkconfig.h`, which defines the same `CONFIG_*` names and **no** derived
macro, so a header that stopped deriving the panel size or the chunk would fail
there and nowhere else.

**Two stale comments corrected in the same change** — both still described the
deleted route as live: `hal_display_st7796s.c:37-60` and
`hal_display_st7796s.h:30-41`; `hal_gfx.h:14-19` no longer recommends a
`target_compile_definitions` override. Comment-only: after the edit the three
affected TUs compile again exit 0, 0 diagnostics, and their defined-symbol
tables are byte-for-byte the same as the pre-edit objects (42 / 43 / 45
symbols).

**The rule from this audit is now written down, not just inferred.**
[docs/CONFIGURATION_RULES.md](CONFIGURATION_RULES.md) is the canonical statement
of where a setting may live and who may read it (runtime NVS/JSON vs Kconfig vs
board header vs CMake vs test stub, the pin rule, Kconfig-only symbols, and the
mandatory a-h change checklist). It is enforced from `.clinerules`
("Configuration and pin changes (MANDATORY)"), carried as one invariant in
[CHRONOLINK_CONSTITUTION.md](CHRONOLINK_CONSTITUTION.md) §4, indexed in
[README.md](README.md), and cross-linked from
[Architecture.md](Architecture.md) §5-§6. A2 in
[DEFERRED_WORK.md](DEFERRED_WORK.md) keeps only its two open decisions
(`PDL_I2C_FREQ_HZ` ownership; legacy pin-source consolidation), each with the
gate that unblocks it, plus the registered CI lint for this class of defect.

**Proven actions taken:**

1. **Deleted** the `target_compile_definitions` block and its two `math(EXPR)`
   lines from `components/chronolink_hal/CMakeLists.txt`, replaced by a comment
   naming the single route. No value changes: the derivation produces the
   identical five.
2. **Deleted** the two `#ifdef CONFIG_CHRONOLINK_V4_DISPLAY` blocks from
   `components/chronolink_hal/src/hal_init.c`. Token-neutral by measurement:
   with the same flags the file's preprocessed token stream (comments stripped,
   whitespace normalised) hashes to the same SHA-256 before and after
   (`a8e14e78...c46c3e0`), and the edited file compiles **exit 0, 0
   diagnostics**.

Both need a **reconfigure, not just a rebuild**: PlatformIO's
`is_cmake_reconfigure_required()` never looks at a *component* `CMakeLists.txt`,
so bump the root file's mtime
(`(Get-Item CMakeLists.txt).LastWriteTime = Get-Date`) before `pio run`. After
that the console should still show `SPI initialized host=... clk=20000000` and a
normal 320x480 paint.

**Proven wiring, deliberately not applied — `PDL_I2C_FREQ_HZ`.** The knob is
dead (three headers derive it, no `.c` consumes it) and the bus therefore runs
at the driver's private 400 kHz while Kconfig claims 100 kHz — known issue 2,
now with a located cause. The one-line fix is
`components/chronolink_hal/src/hal_i2c_esp32.c:46-47`:

```c
#ifndef HAL_I2C_FREQ_HZ
#define HAL_I2C_FREQ_HZ PDL_I2C_FREQ_HZ   /* was: 400000 */
#endif
```

Not applied on purpose: it changes the I2C bus speed on the PCB (400 kHz -> the
Kconfig value, 100 kHz today) for the RTC, all three sensors and the touch
panel. That is a hardware-visible timing change that needs a bench run, and the
alternative -- delete the knob and record 400 kHz as the fixed value --
contradicts the pin-map documentation. It needs an owner decision, so the issue
stays open.

**On `CHRONOLINK_HAL_DISPLAY_MUTEX` keeping default y:** the suspicion that
turning it off would silently drop protection is wrong. With it off the
`s_mutex` variable does not exist at all and `display_lock()` returns true, so
nothing pretends to be protected; the help text already limits it to single-task
systems.

**Negative control for the next pass:** flip one KEPT symbol and watch exactly
one thing move. `CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB=4` fails only the
chunk-wiring check in `gfx_font_host_tests` when the derivation is broken --
that check unwires the symbol and fails for no other reason.

### Single-consumer scratch assert in the ST7796S backend (2026-12-09)

The shared fill DMA scratch (`st7796s_fill_dma_buf`) is single-consumer **by
contract**: the display pump in `core1_task`, via `display_manager`. The router
mutex serialises access, which stops a data *race* but not a second *drawing*
task: it lets each caller finish a whole call, so a second task interleaves
chunks with the pump's and tears the frame, and `font_engine`'s static 512 B tint
table ("one consumer (core1_task), no lock") gets rebuilt underneath it. Nothing
enforced that, so a second drawing task would have surfaced on the glass as a
torn or half-painted face -- indistinguishable from a panel fault -- and cost a
bench session to trace back.

`hal_display_st7796s.c` now records the calling task on first use
(`s_scratch_owner`) and `assert()`s every later claim against it. Claimed by each
function that reads, writes, allocates or frees the scratch --
`st7796s_fill_scratch()`, `ensure_fill_dma_buf()`,
`st7796s_scratch_from_rgb565()`, the init full-panel clear, `Fill`,
`FillRect`, `BlitRow`, `BlitRect`, `Deinit` -- before its first touch. In a
test-hook build the cost is one `xTaskGetCurrentTaskHandle()` compare per call,
never per pixel.

"One task for ever" would have been a **false positive on every boot**: the init
sequence's full-panel clear runs inside `HAL_Init()` -> `HAL_Display_Init()`, on
the boot task, *before* `core_os_start()` creates `core1_task`. The contract
asserted is therefore one consumer *at a time*, with two hand-off points that
release the record: `Init()` at the end of the init sequence (after the clear,
before `st7796s_initialized = true`) and `Deinit()` after freeing the block. The
`display_manager` recovery ladder (`HAL_Display_Deinit()` -> `HAL_Display_Init()`
on `core1_task`) is then a legal re-claim rather than a violation.

The whole mechanism is gated on the plain `CHRONOLINK_TEST_HOOKS` macro
(`-DCHRONOLINK_TEST_HOOKS=1` in `[env:single_mcu_test]`, `platformio.ini:34`),
never on `NDEBUG`: ESP-IDF 6 defines `NDEBUG` in no build, so an `NDEBUG` gate
would have shipped the assert in every image -- which is what the first cut of
this change did. With the hook macro absent (production `[env:single_mcu]`) the
owner store, both helpers and every claim site preprocess away.

Verification:

- `hal_display_st7796s.c` compiles with the flags recorded in
  `.pio/build/single_mcu/compile_commands.json` for this file: **exit 0, 0
  diagnostics**, at the recorded `-Og` and again at `-O2`; and again with those
  same flags plus `-DCHRONOLINK_TEST_HOOKS=1`: **exit 0, 0 diagnostics**.
- The gate is live in both directions, measured rather than assumed.
  `xtensa-esp32s3-elf-nm -u` on the recorded-flags object: **0** references to
  `xTaskGetCurrentTaskHandle`; on the same flags plus `-DCHRONOLINK_TEST_HOOKS=1`:
  **1** (148,888 vs 152,960 bytes). Preprocessed, `s_scratch_owner` appears **0**
  times without the macro and **6** times with it.
- `gfx_font_host_tests`: **97 checks, 0 failed** default and **101, 0** with
  `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT=1`, plus the `HAL_GFX_InjectFailures`
  symbol check, `make test` exit 0 -- unchanged counts, because the suite's single
  fixed-host-task double cannot reach the violation. The suite's `CFLAGS` now pass
  `-DCHRONOLINK_TEST_HOOKS=1`, which is what keeps this block compiled (and under
  `-Wall -Wextra`) in CI: `firmware-ci.yml:63` builds only `[env:single_mcu]`.
- **Negative control** (throwaway TU in `%TEMP%` that `#include`s the real driver
  source, so nothing in the tree was modified to run it), built twice from the
  same source with a switchable `xTaskGetCurrentTaskHandle()`: with
  `-DCHRONOLINK_TEST_HOOKS=1`, the same task re-claiming after a release passes
  and a second task claiming while the first holds aborts with `Assertion
  failed: s_scratch_owner == current, ... hal_display_st7796s.c, line 211`;
  without the macro the identical code path reaches "the assert did not fire" and
  exits 0 -- the production behaviour, proved instead of assumed.

Scope note: the assert is compiled into **`[env:single_mcu_test]` only**. The
production image (`[env:single_mcu]`, the one CI builds and the one that is
flashed) carries no owner store, no compare and no
`xTaskGetCurrentTaskHandle()` call, so the one-drawing-task contract is enforced
on a test bench, not in the field. That is the deliberate trade for a zero-cost
production build: a future second drawing task is caught by
`pio run -e single_mcu_test`, not by a panic on a customer's wall. Nothing in the
tree today draws off `core1_task`: the only `HAL_Display_Deinit()` callers are
`display_manager.c:362` (the recovery path, already on `core1_task`) and
`hil/src/display_api.c:35` (`display_deinit()`, which has no caller).
The host double gained `TaskHandle_t` and a fixed non-NULL
`xTaskGetCurrentTaskHandle()` (`gfx_font_host_tests/stubs/freertos/FreeRTOS.h`) so
the first-claim branch actually runs instead of the assert passing by accident on
`NULL == NULL`.

### Text truncation guard in `dm_copy_text()` (2026-12-09)

`dm_cmd_draw_text()`, `dm_cmd_draw_text_scaled()` and `dm_cmd_draw_text_tint()`
copy a producer's string into `char text[DM_MAX_TEXT_LEN]` -- 32 bytes, 31 usable
-- and up to now everything from the 32nd character on was dropped without a
word. A producer bug (a mosque label, SSID or date line that grew past the
buffer) therefore reached the glass as a plausible-looking cut-off line instead
of as an error. That is B5 in [DEFERRED_WORK.md](DEFERRED_WORK.md).

Step 0 moved the fix. The copy is *not* in `display_manager.c`: that file only
forwards `cmd->arg.text*.text` to `font_engine_draw_text*()` at dispatch time, by
which point the dropped characters are gone and truncation is undetectable. It is
one header-only helper, `dm_copy_text()` (`display_manager.h:315`), and all three
builders call it, so the guard goes there and covers all three at once.

`ESP_LOGW` was the first choice and was rejected on an invariant, not on taste:
`display_manager.h` must stay free of ESP-IDF headers, because `display_faces.h`
is included by `display_faces_host_tests`, which has no `stubs/` directory
precisely because nothing it compiles includes an ESP-IDF header
(`display_faces_host_tests/Makefile:13`, `display_manager.h:145-150`,
`display_manager.c:12-18`, `display_faces.h:34-36`, `gfx_font_host_tests/Makefile:60`).
The guard is therefore `assert()` under the plain `CHRONOLINK_TEST_HOOKS` macro --
the same lever as the ST7796S scratch-ownership assert above -- with `<assert.h>`
and `<string.h>` as the only conditional includes, both freestanding C. No stub
appears anywhere.

Three details that are not accidental:

- The length is measured with `strlen()`, which stops at the caller's NUL and so
  reads no further than the copy loop already does. Probing
  `text[DM_MAX_TEXT_LEN - 1]` instead would be an out-of-bounds read for the
  `char[17]` / `char[24]` objects the producers really pass -- exactly the defect
  fixed on 2026-12-07.
- `CHRONOLINK_TEST_HOOKS`, never `NDEBUG`, for the reason recorded at
  `hal_display_st7796s.c:182`: ESP-IDF 6 defines `NDEBUG` in no build, so an
  `NDEBUG` gate would ship in every image.
- The copy itself is untouched: 31 characters fit, the 32nd onwards is dropped,
  the tail is still zero-filled. Nothing about what reaches the panel changed --
  this only makes a bench notice.

Verification:

- **18 compiles, 6 TUs** (every TU that includes `display_manager.h`:
  `display_manager.c`, `ui_producer.c`, `face0_parchment.c`, `display_faces.c`,
  `face_assets.c`, `core_os.c`), each with the flags recorded in
  `.pio/build/single_mcu/compile_commands.json` without the macro and again with
  `-DCHRONOLINK_TEST_HOOKS=1`, plus `-O2` variants for the first three: **exit 0,
  0 warnings, 0 errors** (the recorded flags carry `-Werror`).
- **The gate is live in both directions, measured.** `nm -u` for `__assert_func`:
  **0** on the production objects and **1** on the hook objects, in exactly the
  TUs that instantiate a builder (`ui_producer.c`, `display_faces.c`).
  `face0_parchment.c` and `display_manager.c` read 0/0 because neither calls a
  text builder -- which is also why their object sizes are identical in both
  builds (113,856 B and 45,936 B at `-Og`). Preprocessed: the guard's assert
  message appears **0** times without the macro and **2** times with it, in both
  TUs. `ui_producer.c`'s 15 other `__assert_func` references are pre-existing
  (`configASSERT` / ESP-IDF) and stay put; the count moves 15 -> 16.
- **Negative control** (throwaway TU in `%TEMP%`, host `gcc`, nothing in the tree
  modified): 31 characters pass in both builds; a 32- and a 39-character string
  make the production build print "no assert" and store a 31-character string,
  while the hook build aborts with `Assertion failed: strlen(text) <
  (size_t)DM_MAX_TEXT_LEN ... display_manager.h, line 337`; `text == NULL` takes
  the clearing path in both. The boundary is exactly 31/32, so the guard cannot
  false-positive on a full line.
- **Host suites**: `gfx_font_host_tests` **97/0** and **101/0** with the
  `HAL_GFX_InjectFailures` symbol check, `display_faces_host_tests` **185/0**,
  `svc_backlight_host_tests` **48/0**, `prayer_host_tests` PASS -- all `make test`
  exit 0, all counts unchanged from before the guard. `display_faces_host_tests`
  now passes `-DCHRONOLINK_TEST_HOOKS=1` (`Makefile:37`), which its `nm` confirms
  (`display_faces.o` carries `__assert_func`): face 0 is the tree's biggest text
  producer, and that suite is the only place in CI that *executes* the guard,
  because `firmware-ci.yml:63` builds only `[env:single_mcu]`.

Scope note: the guard is compiled into `[env:single_mcu_test]` and the two host
suites that include the header, and into nothing else. The production image
(`[env:single_mcu]`, the one CI builds and the one that is flashed) carries no
`strlen` call and no compare for it -- measured above, not assumed. It also only
sees what is handed *to* a builder: a producer that truncates the line itself
first -- `face0_parchment.c`'s `snprintf` into `char[DF_CMD_TEXT_MAX + 1]`,
`ui_producer.c`'s 15-character SSID -- is still silent, and bounding a producer's
own formatting is a separate job.

### ES3C40P rig pin map + board capabilities folded into the board headers (2026-12-14, branch `feat/es3c40p-stage1`)

RIG Stage 1. The rig environments (`single_mcu_rig`, `single_mcu_rig_test`,
`single_mcu_rig_debug`) compile again: `pdl_pins_es3c40p.h` is populated and
its `#error` placeholder is gone. No V4 pin value changed.

**Rig pin map** (source: ES3C40P spec §4.2, manufacturer IO-allocation
worksheet, `board_connections.json/md`; the manufacturer's example configs are
NOT a source — one puts the LCD reset on GPIO18, which is the touch reset).
Golden-reference asserts pin every value and every sentinel:

| Function | Rig value | Note |
|---|---|---|
| SPI SCLK / MOSI / MISO / CS | 12 / 11 / 13 / 10 | native SPI2 IOMUX quartet, as on V4 |
| TFT DC / BL | 46 / 45 | both strapping pins (boot mode / VDD_SPI select) |
| TFT RST | `-1` | sentinel: panel RESET tied to CHIP_PU; driver uses SWRESET |
| SD CS | `-1` | sentinel: SDIO 4-bit, no driver (stage 2) |
| I2C SCL / SDA | 15 / 16 | the XTAL_32K_P/N pads; no 32 kHz crystal fitted |
| I2S BCLK / WS / DOUT | 5 / 7 / 6 | into the **ES8311** codec (I2C 0x18 on the shared bus, MIC ADC in); its analog output feeds the **FM8002E** amp -> speaker. Two chips in series, both fitted |
| `PDL_PIN_AUDIO_SD_MODE` | `-1` | sentinel: FM8002E `/SHUTDOWN` on GPIO1 is **active low** (manual §3.2 item 4: LOW enables, HIGH = shutdown, HIGH is the default state) and not firmware-owned; R26 pulls the line up, so the amp is **disabled at boot** (corrected 2026-12-24 - the original text said the opposite, which was wrong) |
| WS2812B DIN | 42 | |
| Touch RST / INT | 18 / 17 | |
| `PDL_PIN_LED_STATUS` / `PDL_PIN_RTC_INT` | `-1` | no status LED; RTC breakout unfitted |
| `PDL_PIN_SAFE_MODE` | `0` | BOOT key on GPIO0 (spec §4.2 "Button IO0", `board_connections.json` `"boot_active_low": 0`, IO worksheet GPIO0 = BOOT); development/recovery only, no firmware path reads it — kept so validation and the PINDBG dump cover GPIO0 |

Rig capabilities: all four fitted-part flags are 0 (breakout not fitted). The
RTC driver still probes 0x68 and soft-fails; the sensor drivers are not
registered until the flags are flipped to 1.

**Capabilities moved from `pdl_capabilities.h` (deleted) into both board
headers**, reached through `pdl_pins.h`. Live flags moved unchanged
(`PDL_HAS_RTC_DS3231M` 1/0, `PDL_HAS_SENSOR_SHT4X` 1/0, `_BME280` 0/0,
`_VEML7700` 1/0). Zero-consumer flags **deleted, not moved**:
`PDL_HAS_DISPLAY_ST7796` (its only reader was a log line, `pdl_board_esp32.c:653`),
`PDL_HAS_DISPLAY_MAX7219`, `PDL_HAS_WIFI`, `PDL_HAS_BLE`,
`PDL_HAS_AUDIO_MAX98357A`. `PDL_HAS_DFPLAYER` (0/0) was added here to feed
`g_board_info.has_dfplayer` and removed again on 2026-12-15 (no reader; no
board carries a DFPlayer). `g_board_info` now derives every field from the
board header plus `PDL_BOARD_ID` / `PDL_BOARD_NAME` (no literals); `name` is
`PDL_BOARD_NAME` (`"ChronoLink V4"`, was `"ChronoLink V4 (ESP32-S3)"`, and
nothing reads it). `PDL_BOARD_ES3C40P_RIG` added to `pdl_board_id_t`.

**Kconfig pin removal (CHECKLIST ANSWERS).** (a) class: fixed board facts.
(b) intent source: the board schematic → resolver: the board header selected
by `-D BOARD_*` → consumers: `hal_i2c_esp32.c` (`PDL_PIN_I2C_*`),
`hal_display_st7796s.c` via `board_pins.h` (`BOARD_LCD_*`), `hil/pin_config.h`
(`PIN_DISPLAY_*`, `PIN_I2C_*`); the audio pins are read only as
`PDL_PIN_I2S_*` / `PDL_PIN_AUDIO_SD_MODE` by `hal_audio_max98357a.c`.
(c) grep both directions found the expected
duplicate, plus one **wrong expectation**: `BOARD_LCD_CS/DC/RST/BL` were *live*
(`board_pins.h:8-38` → `hal_display_st7796s.c`), not dead. They were removed
anyway, with `main/Kconfig.projbuild` (the whole file — its remaining entries
were the dead `BOARD_AUDIO_*`), because a Kconfig default cannot follow the
`-D BOARD_*` flag: on the rig those defaults would have driven CS 10 / DC 4 /
RST 16 / BL 8 and **GPIO16 is the rig's I2C SDA**, and the CS/DC asserts would
have failed the build. `components/chronolink_hal/Kconfig` lost
`PDL_PIN_I2C_SCL/_SDA` (its menu is now "Chronolink HAL I2C Bus", holding only
`PDL_I2C_FREQ_HZ`, which is kept and still unconsumed — issue 2).
(d) no second source left; `board_pins.h` aliases straight onto the board
header and keeps its two `PDL_STATIC_ASSERT`s as a stale-sdkconfig tripwire;
`pin_config.h:39-41` now aliases `BOARD_I2C_FREQ_HZ` instead of restating
`CONFIG_PDL_I2C_FREQ_HZ` + 100000. (e) **effective V4 values, before → after:**
CS 10 → 10, DC 4 → 4, RST 16 → 16, BL 8 → 8, SCL 17 → 17, SDA 18 → 18, I2C
frequency 100000 → 100000 (still unused by the driver). Persisted
`sdkconfig.single_mcu`, `_test`, `_debug` and the tracked
`sdkconfig.single_mcu_rig` were deleted (build artifacts; all four held the
removed `CONFIG_BOARD_*` / `CONFIG_PDL_PIN_I2C_*` lines) and
`sdkconfig.single_mcu_rig*` added to `.gitignore`. (f) no behaviour change on
V4; the rig's behaviour is unverified by definition (**bench gate**: `pio run -e
single_mcu_rig`, then `docs/bringup.md` stages 0/1/2). (g) docs updated:
`boards.md`, `hardware.md`, `CONFIGURATION_RULES.md`, `hal.md`, `hil.md`,
`boot.md`, `bringup.md`, `Architecture.md`, `DEFERRED_WORK.md`, this file.
(h) no component `CMakeLists.txt` change.

**Pin sentinel handling added so the rig boots.** `pdl_board_esp32.c`: the
display pin block required a non-zero RST mask and returned
`ESP_ERR_INVALID_ARG` for `-1` (boot halt); RST is now optional (mask built
from whichever pins exist) and the `-1` sentinels are `>= 0`-guarded in
`validate_pdl_pins()` (RST, and BL for consistency). `hal_display_st7796s.c`:
when `BOARD_LCD_RST < 0` the init issues `SWRESET` (0x01) after SPI init and
waits the datasheet's **120 ms** before `st7796s_run_init_sequence()`; the V4
GPIO-reset path is unchanged and sends no extra byte. Verified by reading only
— the host suites and both firmware envs still need a run (GATE).

Night lamp: `HIL_NIGHTLAMP_LED_COUNT` is **1** (was 8) for all three rig envs,
including the dev-only `single_mcu_rig_debug` in `platformio.local.ini`.

### Multi-board dispatcher verified; docs promoted to authoritative reference (2026-12-15, branch `docs/multi-board-guide`)

Multi-board dispatcher verified: **V4 byte-identical**, the rig environment
builds clean, and the host suites pass (`gfx_font_host_tests` with
`-DBOARD_V4`, `display_faces_host_tests`, `svc_backlight_host_tests`,
`prayer_host_tests`). This change is documentation only; no code was touched.

The docs are now the authoritative reference for anyone adding a board or
reading the architecture:

- [boards.md](boards.md) rewritten as the definitive guide: Architecture
  Overview, Available Boards (with key differences), Building for a Board (all
  six environments), a six-step "How to Add a New Board" procedure (header,
  dispatcher, PlatformIO envs, `pdl_board.h` enum, docs, verify), Common
  Pitfalls, Pin Validation, Capability System and Stage-2 Deferrals.
- [hardware.md](hardware.md): board selection is a PlatformIO `-D BOARD_*`
  flag; Kconfig holds build-time preferences (console, display backend,
  `PDL_I2C_FREQ_HZ`), not the board. Pin-source wording corrected to the board
  headers (`pdl_pins_v4.h` via `pdl_pins.h`).
- [bringup.md](bringup.md): `0.1.1 Multi-Board Builds` explains the dispatcher,
  the env selection commands and why the rig build omits audio/SD/RTC; the
  expected serial table now includes `Board: <PDL_BOARD_NAME>`; the rig BOOT key
  on GPIO0 is noted. Corrected two stale statements: the backlight is not driven
  by `pdl_board_init()` (it is dark until `svc_backlight_start()` applies the
  level), and the rig's headless debug env is `single_mcu_rig_debug`.
- [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md): section 1 gains a "Board
  selection" subsection; sections 3 and 8 cross-reference boards.md; section 3
  states the board headers are the single pin source.
- [hal.md](hal.md): dispatcher and board headers named in section 1, HAL drivers
  documented as board-agnostic readers of `PDL_PIN_*` in section 3, section 4
  pin table labelled as V4, section 8 notes the capability system is not
  Kconfig.
- [Architecture.md](Architecture.md) section 1.1: dispatcher pattern and file
  tree; section 6 gains a "new board" bullet.
- `.clinerules`: new "Board Selection" section.

Supported boards at this snapshot:

| Board | Flag | PlatformIO envs | Status |
|-------|------|-----------------|--------|
| ChronoLink V4 | `BOARD_V4` | `single_mcu`, `single_mcu_test`, `single_mcu_debug` (dev-only) | Production; V4 byte-identical |
| ES3C40P Rig | `BOARD_ES3C40P_RIG` | `single_mcu_rig`, `single_mcu_rig_test`, `single_mcu_rig_debug` (dev-only) | Bring-up; builds clean, panel confirmed on the glass since 2026-12-16 and again 2026-12-18 (LVGL bench label, P1 rig gate); ST7796S init fix (CSCON unlock) landed 2026-12-16 -- see "ST7796S rig init: CSCON unlock" below; display frame resolved to 480x320 landscape from the board header, second bench pass passed 2026-12-16 (full-glass fill, UI reflowed, upright at the rig row `0xE8`) -- see "ST7796S landscape display frame" below |

Deferred (stage 2): ES8311 codec driver (and the FM8002E amp gate), SDIO
support, RTC/sensor breakout wiring, and display backend unification into the
board headers -- details in [boards.md](boards.md) "Stage-2 Deferrals".

### `PDL_HAS_DFPLAYER` capability chain removed (2026-12-15, branch `chore/remove-dfplayer-capability`)

Tree-wide case-insensitive search for "dfplayer" (excluding `.git`/`.pio`):
four definition sites and doc references only. No code read the macro or
`g_board_info.has_dfplayer`; the struct is initialised with designated
initializers only, so removing a field cannot shift another one. Same failure
class as `PDL_HAS_AUDIO_MAX98357A` (deleted 2026-12-14): the DFPlayer is a
phantom from an older hardware generation; V4 uses the MAX98357A with software
MP3 decoding.

Removed: `#define PDL_HAS_DFPLAYER` in `pdl_pins_v4.h` and
`pdl_pins_es3c40p.h`, the `bool has_dfplayer;` field from `pdl_board_info_t`
(`pdl_board.h` keeps a dated comment explaining why), and the
`.has_dfplayer = PDL_HAS_DFPLAYER != 0,` initializer in `pdl_board_esp32.c`.
No other capability flag was touched. Docs: [boards.md](boards.md) and
[hal.md](hal.md) drop the table row, the template line and the `g_board_info`
field lists; `g_board_info` line refs updated `151-159` -> `151-158`;
"all five `PDL_HAS_*`" corrected to "all four" in [boards.md](boards.md) and
[bringup.md](bringup.md).

Gate (pending, human): `pio run -e single_mcu`, `pio run -e single_mcu_rig`.

### `POST /debug/panel` — ES3C40P panel bring-up harness (2026-12-16)

The rig panel is powered (backlight on via `svc_backlight`) but draws **nothing**,
and no log line can say whether the fault is the init sequence, the address
window, MADCTL/COLMOD, or the wiring. This change adds a
`CHRONOLINK_TEST_HOOKS`-gated diagnostic endpoint that measures instead of
guessing. **No driver behaviour changed in this change** -- the harness ships
first. The probes then retired the `SWRESET -> 10 ms -> SLPOUT` gap in
`st7796s_run_init_sequence()`
([hal_display_st7796s.c](../components/chronolink_hal/src/hal_display_st7796s.c))
as a suspect and located the real fault -- extension registers written outside
the CSCON unlock; the rig-gated fix is the next section.

Layers, top to bottom: `POST /debug/panel` in `svc_http` -> `hil_display_diag.h`
(new, `components/hil/src/hil_display_diag.c`, thin forwarders, one call per
action) -> `HAL_Display_ST7796S_TestHook_*` probes in the ST7796S driver (raw SPI
stays in the driver, as it must) -> the panel. `HAL_Display_TestHookPause/Paused`
(`hal_display.c`) is the quiesce request: the flag lives in the router, so
`display_manager` can honour it without naming a driver. While paused, `dm_pump()`
drops queued frames (`xQueueReset`) and stops a frame in flight at its next
command boundary; on resume it bumps `s_panel_generation`, which is the existing
panel-recovery signal, so `ui_producer` repaints everything on its next 250 ms
poll.

Quiesce is a handshake, not a delay. The pump **acknowledges** from each stop
point (`HAL_Display_TestHookAckPause()`, three sites in `dm_pump()`: the paused
early-return, the per-command break, the post-loop abandon), the handler polls
`hil_display_diag_pause_acked()` (`HAL_Display_TestHookPauseAcked()` = paused AND
acked) for **500 ms in 10 ms steps** -- `DEBUG_PANEL_ACK_TIMEOUT_MS` /
`DEBUG_PANEL_ACK_STEP_MS`, file-scope constants where the 150 ms settle macro
used to be; no Kconfig -- and **refuses to probe** with **503**
and `{"quiesced":false,"error":"pump did not park"}` when the ack never arrives.
Every response carries `quiesced`. `TestHookPause()` clears the ack *before*
publishing the request, and clears it on release as well, so a pump that acks
between the two stores cannot have its ack wiped and no stale ack survives into
the next session. Why the ack and not the flag: the flag is sampled only at stop
points, and a full-panel fill is ~125 ms of synchronous SPI at 20 MHz, so
`paused == true` alone does not mean "nothing in flight" -- `quiesced == true`
does. The pump also caps its own park at 100 ms in test-hook builds (its idle
`xQueueReceive()` timeout is 1 s), otherwise an idle pump would miss the 500 ms
budget; the same cap cuts `resume` latency from up to ~1 s to ~100 ms. The
handler then runs the probe on the **HTTP task**; the driver's test-build
scratch assert is satisfied by the release/claim pair in
`st7796s_probe_begin()/_end()`, and -- for `gfx`, the one probe that goes through
the production `display_fill()` path, which claims the scratch and keeps it -- by
`HAL_Display_ST7796S_TestHook_ReleaseScratch()` before and after that call
(`hil_display_diag_gfx_fill`); release is an unconditional, idempotent store and
the ownership assert lives only in the claim, so that sequence is sound. `gfx`
also takes the router's display mutex, which used to mean waiting up to ~125 ms
behind a fill in flight; with the pump parked that wait is gone.

Actions: `raw?color=`, `gfx?color=` (`display_fill()`, the production path),
`wake` (SLPOUT + 120 ms + DISPON), `reinit` (the whole `Init()`), `madctl?val=`,
`colmod?val=` (hex), `dc?level=0|1|toggle`, `id` (RDDID), `resume`. Colours are
`red|green|blue|white|black`. Every probe returns the wire report: command bytes
in order, address window, payload bytes, pixels streamed, DC level (driven-pad
shadow -- the pad is output-only, so `gpio_get_level` is not readable),
driver-cached MADCTL, init flag, any readback, and the achieved `quiesced`
state. Decision table and the bench
procedure: [bringup.md](bringup.md) "Panel bring-up diagnostics".

Gating and cost: the handler, the HIL adapter, the driver probes and the pause
request/ack are all under `#ifdef CHRONOLINK_TEST_HOOKS` -- the plain macro defined by
`[env:single_mcu_test]` (`platformio.ini:34`) and inherited by
`[env:single_mcu_rig_test]` (`platformio.ini:76`), which is the env the bench
flashes for this endpoint. `single_mcu`, `single_mcu_rig` and their debug
siblings never define it (`CONFIG_CHRONOLINK_TEST_HOOKS` does not exist as a
Kconfig symbol; it survives only as a legacy alias in the
`#if defined(...) || defined(...)` guards, never as a second source).
`hil_display_diag.c` compiles to an empty translation unit in production, and
`max_uri_handlers` is 18 only in the hooked build (16, unchanged, otherwise).
`svc_http`'s `REQUIRES` gained `hil`. *(2026-12-26: both counts gained the 7
captive-portal probe routes -- 25 hooked / 22 production, two slots of headroom
each; the captive catch-all is a 404 error handler and costs no slot. See the
OOBE captive-portal entry below.)*

Gate (pending, human): `pio run -e single_mcu` (expect **no** `debug/panel`
string in the ELF -- CI greps for it), `pio run -e single_mcu_rig` and
`pio run -e single_mcu_rig_test`; the `hil` CMakeLists change needs the root
`CMakeLists.txt` mtime bump first ([bringup.md](bringup.md) §0.2).
Hardware verification of the harness is the bring-up session itself.

### ST7796S rig init: CSCON unlock, `BOARD_ES3C40P_RIG`-gated (2026-12-16, branch `feat/es3c40p-panel-bringup`)

Follow-up to the `POST /debug/panel` harness, same day. The probes localised the
rig's blank panel: `raw?color=red` reported `quiesced: true`, `cmds` =
`2A/2B/2C`, `window` `[0,0,319,479]`, `data_bytes` 307208, `pixels` 153600 and
the glass stayed black; `wake` changed nothing; the module's factory demo
rendered on the same panel, FPC and wiring. The fault was in the init sequence:
the ST7796S extension register set (`INVCTR` 0xB4, `DISFUNC` 0xB6, `DOCA` 0xE8,
`PWCTR2/3` 0xC1/0xC2, `VMCTR1` 0xC5, `GMCTRP1/N1` 0xE0/0xE1) is only honoured
after the `CSCON` unlock (`0xF0 0xC3`, `0xF0 0x96`), which the legacy block in
`st7796s_run_init_sequence()` never sent -- so the rig's glass silently ignored
every power/VCOM/gamma write. That also retires the `SWRESET -> 10 ms -> SLPOUT`
gap as a suspect (the panel was awake all along).

Change, all in `st7796s_run_init_sequence()`
([hal_display_st7796s.c](../components/chronolink_hal/src/hal_display_st7796s.c)):
three new command defines (`ST7796S_CSCON`, `ST7796S_DISFUNC`, `ST7796S_DOCA`) and
the legacy block (`FRMCTR1` 0xB1 through `GMCTRN1` 0xE1, between the shared
`INVON` and the shared address window) split on `#if defined(BOARD_ES3C40P_RIG)`.
The rig branch sends the reference sequence (TFT_eSPI `ST7796_Init.h`,
Waveshare-validated): CSCON unlock, `INVCTR` 0x01, `DISFUNC` `80 02 3B`, `DOCA`
`40 8A 00 00 29 19 A5 33`, `PWCTR2` 0x06, `PWCTR3` 0xA7, `VMCTR1` 0x18, 120 ms,
gamma +/- (reusing the existing `gamma_pos[]`/`gamma_neg[]`, already
byte-identical to the reference arrays), 120 ms, CSCON lock -- every `esp_err_t`
checked and mapped like the rest of the function. The `#else` branch is the V4
legacy text verbatim.

Gating: board flag only (`BOARD_ES3C40P_RIG`), no Kconfig entry, no new pin
macro. V4 renders correctly from the legacy table, and `single_mcu` must stay
byte-identical (1,312,265 bytes before the change; any delta is a defect -- the
pre-LVGL exact-byte rule, superseded 2026-12-19 by the reformed V4 gate:
`nm` invariant + band, see "V4 gate — reformed 2026-12-19"). No
change to the quiesce handshake, `/debug/panel` or the scratch hand-off. The
host suite (`gfx_font_host_tests`) compiles the file with neither board macro,
i.e. the legacy branch. The stale "`SWRESET -> 10 ms -> SLPOUT` gap is the
suspect" comments in `hal_display_st7796s.h` and in the `TestHook_Wake` probe are
rewritten to the bench finding. Docs: [bringup.md](bringup.md) "Rig panel
bring-up: root cause and resolution" (new) plus its decision-table rows 4-6; the
row "raw blank -> driver init or wiring" is resolved.

Deferred: unifying the V4 and rig glass tables (one sequence, or a per-panel
table) needs the V4 panel on the bench.

Gate (human): `pio run -e single_mcu` (flash size must stay 1,312,265 -- a
pre-LVGL exact-byte check; the live rule is the reformed V4 gate),
`pio run -e single_mcu_rig`, `pio run -e single_mcu_rig_test`; flash
`single_mcu_rig_test` and confirm the panel renders at boot with no `wake`
probe; host suite green.

### CI fix: ST7796S probe block gated on `ESP_PLATFORM` too (2026-12-16, branch `feat/es3c40p-panel-bringup`)

The `gfx-font-host-tests` job failed at link with a multiple definition of all
eight `HAL_Display_ST7796S_TestHook_*` probes. Cause: the Makefile compiles
`hal_display_st7796s.c` with `-DCHRONOLINK_TEST_HOOKS=1` **and** links
`chunk4k_driver.c`, which `#include`s the same source for its 4 KB-chunk copy
and renames only the `HAL_Display_ST7796S_*` family -- so both objects defined
the probes. Fix, one guard in
[hal_display_st7796s.c](../components/chronolink_hal/src/hal_display_st7796s.c):
`#if defined(CHRONOLINK_TEST_HOOKS) && defined(ESP_PLATFORM)` around the probe
definitions (header declarations, `chunk4k_driver.c`, the Makefile and CI
unchanged). `ESP_PLATFORM` is ESP-IDF's own compile definition
(`tools/cmakev2/project.cmake` appends it; `tools/cmake/build.cmake` sets the
same property), so target translation units keep all eight probes and a host
build -- which has no panel and no `/debug/panel` -- defines none. The plain
`CHRONOLINK_TEST_HOOKS` gate on the scratch-ownership assert and the DC shadow
is unchanged, so the host suite still compiles and checks those blocks.

Verified on the host toolchain: `make -C gfx_font_host_tests test` **exit 0**,
97 checks / 0 failed default and 101 / 0 with the injection build, symbol check
OK; `nm` on `build/hal_display_st7796s.o` and `build/chunk4k_driver.o` shows **0**
`TestHook` symbols. Compiling the driver with `-DBOARD_V4` alone: 0 `TestHook`
symbols, 0 diagnostics. With `-DCHRONOLINK_TEST_HOOKS=1 -DESP_PLATFORM=1` (target
analogue): **8** symbols, 0 diagnostics under `-Wall -Wextra`, on both
`BOARD_V4` and `BOARD_ES3C40P_RIG`. Gate (human): `pio run -e single_mcu`
(flash size must stay 1,312,265) and `pio run -e single_mcu_rig_test`.

### ST7796S landscape display frame, board-gated (2026-12-16, branch `feat/es3c40p-panel-bringup`)

The ES3C40P rig's glass is mounted landscape (480 wide x 320 high). The bench
probe of the same day (`POST /debug/panel` on `single_mcu_rig_test`, every
report `"quiesced":true`, `cmds` = `["0x36"]`, cache echoing the value written)
established that **MV = 1 swaps the ST7796S address space to 480x320**, that
**BGR (bit 3) keeps the face's colours right** (teal/gold, no red/blue swap),
and that a runtime `madctl` + `resume` on the old image cannot give a clean
landscape: the HAL still programmed its window from the panel-native size
(0..319 x 0..479) and streamed a 320x480 buffer, so with MV set the data wrapped
into a 180-degree stale band (confirmed on `0x28`). What was missing was the
**display frame**, not the MADCTL byte.

Change (two code files):

- [pdl_pins_es3c40p.h](../components/chronolink_hal/include/pdl_pins_es3c40p.h):
  the fixed board fact `PDL_DISPLAY_ORIENTATION_LANDSCAPE 1` plus a golden
  assert. V4 is untouched and carries no `0` twin -- the driver tests
  `#if defined(...) && (...)`, so absence means portrait. Not a `PDL_HAS_*`
  flag (no `g_board_info` field, same-set rule does not apply), not a Kconfig
  entry, not a build flag (docs/CONFIGURATION_RULES.md section 2/3).
- [hal_display_st7796s.c](../components/chronolink_hal/src/hal_display_st7796s.c):
  the orientation block (`:123-200`). `ST7796S_ORIENT_ROW` and
  `ST7796S_FRAME_W/H` come from one `#if` on the board fact;
  `ST7796S_WIDTH/HEIGHT` stay panel-native. MADCTL comes from the single table
  `kSt7796sOrientMadctl` -- native `0x48` (`MX | BGR`), landscape `0xE8`
  (`MY | MX | MV | BGR`) -- there is no byte at a write site -- plus a
  `_Static_assert` that the active row carries MV whenever the frame is
  transposed. Every address window, clear count, clip bound, the raw-fill probe
  (`:1453`, `:1463`) and `HAL_Display_ST7796S_GetWidth/Height` (`:1383`,
  `:1388`) read `ST7796S_FRAME_W/H`. `st7796s_current_madctl` starts at `0xFF`
  (non-zero, so the byte keeps its `.data` slot: the V4 layout does not move)
  and the init sequence stores the table row, so the image's MADCTL is read
  from the table in one place.
- [hal_display_st7796s.h](../components/chronolink_hal/include/hal_display_st7796s.h):
  comments only; the API and `ST7796S_WIDTH/HEIGHT` are unchanged.

Effective values: V4 (`single_mcu`) display frame 320x480, MADCTL `0x48` --
unchanged; rig (`single_mcu_rig*`) display frame 480x320, MADCTL `0xE8` (seeded
`0x68`, corrected to `0xE8` on the second bench pass the same day).
Upward chain unchanged in shape: `HAL_Display_GetWidth/Height` ->
`HAL_GFX_Init` / `HAL_GFX_GetDisplayWidth/Height` -> `display_manager` ->
`ui_producer`. `HAL_Display_SetMadctl()` is still a raw write and does not
re-resolve the frame.

Touch unchanged: `HIL_TOUCH_MAX_X/Y` 479/319 and `svc_touch`'s `PANEL_W/H`
480/320 were already 480x320, so on the rig the published touch frame and the
panel now agree; whether the module needs a `touch_rotation`/mirror is the
separate rig tap test (coordinates still unverified). *(Superseded 2026-12-26:
the bonded FT6336U reports the panel's own 320x480, so the pair is 319/479 and
the rig needs `touch_rotation` 1 -- see "Touch frame measured + clamp swapped"
below.)*

Docs in the same change: `bringup.md` (Stage 1 item 5, probe-report fields,
decision-table rows, new "ES3C40P orientation: landscape display frame" section
with the second-pass criteria and the MX/MY candidates), `boards.md` (board
row, rig paragraph, capability note, new-board template),
`hal.md` ("Orientation and the display frame", Kconfig register row, touch
paragraph), `CONFIGURATION_RULES.md` (board-fact examples).

Second bench pass (2026-12-16, rebuilt `single_mcu_rig_test` at 192.168.68.109):
the resolved frame is confirmed -- `gfx?color=white` filled the whole 480x320
glass with no wrap and no stale residue (`pixels` 153600, `window`
`[0,0,479,319]`), and `ui_producer` reflowed to landscape with no app-layer
change. The seeded `0x68` (`MX | MV | BGR`) drew the face **horizontally
mirrored** with the vertical correct; with MV set the horizontal address order
is MY and the vertical is MX, so the landscape row is **`0xE8`
(`MY | MX | MV | BGR`)** -- the only line of that change
(`ST7796S_MADCTL_LANDSCAPE`, `hal_display_st7796s.c:176-180`). V4
(`ST7796S_MADCTL_NATIVE`, `0x48`) is untouched: the wire byte count is the same
and the V4 table index is still the constant row 0, so the flash-size gate is
re-run to confirm `single_mcu` is still 1,312,265 bytes.

Gate (human): `pio run -e single_mcu` (**flash size must stay 1,312,265** --
re-run pending after the `0x68` -> `0xE8` row edit), `pio run -e single_mcu_rig`,
`pio run -e single_mcu_rig_test`, `make -C gfx_font_host_tests test` (host
builds with `-DBOARD_V4`, so the expected MADCTL wire byte stays `0x48`). On the
rig the second pass already met: `reinit` -> `madctl` equals the rig row,
`gfx?color=white` -> full glass, `resume` -> upright face. The rig row is the
only line that changes if the face is upside down or mirrored (`0x68` / `0xA8` /
`0xE8` / `0x28`).

### LVGL Migration Program (started 2026-12-17)

Canonical plan: **[LVGL_MIGRATION_PLAN.md](LVGL_MIGRATION_PLAN.md)** — phases
(P0..P5), bench gates, rollback, abort criteria, memory rules, the
single-drawing-task contract and the deletion rule. That document is the
authority; this section is the **record**.

- **Current phase: P2c-1** — branch `feat/lvgl-views-indicators` (P2b was on
  `feat/lvgl-prayer-ui`): the prayer face (2a, skeleton:
  `components/ui_lvgl/src/ui_prayer_face.c` — navy panel, a 12-hour clock fed
  from `svc_time`, a status line and five prayer cards) replacing P1's bench
  label on the rig; **fed** in 2b (the clock and the Gregorian / Hijri dates,
  the prayer payload through the event bus into the cards and the solar status
  line, the sensor chips); **two layouts** in 2c-1 (adhan / iqamah, chosen at
  boot from NVS). The blocks below are the record: "Phase 2a change", "Phase 2b
  change" and "Phase 2c-1 change". **P1 is merged**
  (`feat/lvgl-core-integration`: `components/ui_lvgl` is the rig's only drawing
  backend) and **its rig gate PASSED 2026-12-18** (5-minute watch, no reset).
  The Phase 2a branch builds: clean `single_mcu` = **1,324,249 B flash /
  61,004 B RAM** — a link-order move with no LVGL symbol linked (the "Phase 2a
  change" block below); the face itself has not been on glass yet. The phase
  figures are historical measurements: the live rule is the **V4 gate —
  reformed 2026-12-19** bullet below.
  **P0 is merged** (`feat/lvgl-phase-0-psram`: the fitted 8 MB octal PSRAM
  through Kconfig only plus the boot log) **and its bench gate PASSED on the rig
  2026-12-17** (`serial-logs/boot-COM11-20261217-171009.log`); the one P0
  sub-item still outstanding is the **V4 unit's** own PSRAM line, tracked as its
  own open item below.
- **Rollback point: tag `pre-lvgl-baseline`** (exists in the repo; created
  before P0) plus the human's saved `firmware.bin` / `bootloader.bin` /
  `partitions.bin` zip built from that tag. **One tag, no waypoint-tag chain**
  — a failed phase is reverted by its PR. Plan B if the programme is abandoned
  is Option 1 (pre-baked static bitmaps on the existing font engine), launched
  from that tag (`LVGL_MIGRATION_PLAN.md` §2). The binaries zip is still a
  human deliverable at the tag.
- **Phase 0 change** (two code files + the config files):
  - `sdkconfig.defaults` and every persisted `sdkconfig.<env>` (`single_mcu`,
    `single_mcu_test`, `single_mcu_rig`, `single_mcu_rig_test`, plus the two
    dev-only `single_mcu_debug` / `single_mcu_rig_debug`) carry the same six
    lines: `CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_MODE_OCT=y`,
    `CONFIG_SPIRAM_SPEED_80M=y`, `CONFIG_SPIRAM_BOOT_INIT=y`,
    `CONFIG_SPIRAM_USE_MALLOC=y`, `CONFIG_SPIRAM_IGNORE_NOTFOUND=y`. The
    persisted files said `# default:` / `# CONFIG_SPIRAM is not set` at
    `:1819-1820` (inside the "ESP PSRAM" group, `:1816-1821`); mirroring them
    is what makes the change effective without deleting the files. No Kconfig
    entry was added, and **no `CONFIG_*` was put in `platformio.ini`** — PSRAM
    is a build-time product choice, which is Kconfig's job
    (`CONFIGURATION_RULES.md` §2).
    `SPIRAM_MALLOC_ALWAYSINTERNAL` and `SPIRAM_MALLOC_RESERVE_INTERNAL` are
    **deliberately left at the IDF defaults** (16384 / 32768): an unexpected
    `malloc()` must not starve the internal SRAM the display DMA scratch and
    Wi-Fi need. `CONFIG_SPIRAM_IGNORE_NOTFOUND=y` makes "PSRAM absent" a
    warning instead of a boot abort, and keeps the Wi-Fi/LWIP buffer defaults
    at their no-PSRAM values (Kconfig help,
    `components/esp_psram/Kconfig.spiram.common`). Oct is unambiguous (the
    N16R8's PSRAM is octal); 80 MHz is the top OCT speed without
    `IDF_EXPERIMENTAL_FEATURES` (`SPIRAM_SPEED_120M` needs `SPIRAM_MODE_QUAD`).
  - `components/chronolink_hal/src/hal_init.c`: `log_psram_status()`, called at
    the top of `HAL_Init()` (after IDF heap init, before `pdl_board_init()`),
    prints `PSRAM: total=%u KB free=%u KB`, or
    `PSRAM not found; continuing on internal SRAM` when the total is 0. The
    query is `heap_caps_get_total_size()` / `heap_caps_get_free_size()` with
    `MALLOC_CAP_SPIRAM` from `esp_heap_caps.h` — **not** `esp_psram.h` — so it
    is version-stable and still compiles with `CONFIG_SPIRAM` off (it reports
    0). Log only: no panic, no assert, no allocation, no behaviour change.
    `heap` is already in the component's `REQUIRES`
    (`components/chronolink_hal/CMakeLists.txt:57`), so no CMake change and no
    root-`CMakeLists.txt` mtime bump (checklist step h) is needed.
- **Gate re-baseline — twice: 2026-12-18 (P1) and then Phase 2a.** P0 measured
  `single_mcu` at **1,324,249 B flash / 61,004 B RAM** (+11,984 vs the
  1,312,265 `pre-lvgl-baseline` figure) and predicted the V4 image would stay
  byte-identical through Phase 1. The 2026-12-18 clean build then put the gate
  at **1,322,425 / 61,020** and the P0 pair was recorded as withdrawn
  (its clean had printed `[WinError 32]`, so it was taken to have linked stale
  objects). **The Phase 2a clean build reproduces the P0 pair exactly —
  1,324,249 / 61,004 — so the P0 measurement is no longer anomalous.** The
  2026-12-18 figure is superseded rather than withdrawn: the link line moved
  (`ui_lvgl`'s `REQUIRES`; the elimination is in the "Phase 2a change" block).
  The P1-era intermediate 1,323,433 / 61,020 (pre-fix P1) still has its
  `[WinError 32]` clean and stays withdrawn. **Live gate until the 2026-12-19
  reform: 1,324,249 B flash / 61,004 B RAM** — a historical measurement now;
  the rule is the **V4 gate — reformed 2026-12-19** bullet below.
- **P0 bench gate — PASSED on the rig (2026-12-17)**,
  `serial-logs/boot-COM11-20261217-171009.log`: `esp_psram: Found 8MB PSRAM
  device` / `Speed: 80MHz` (lines 49-50), `esp_psram: SPI SRAM memory test OK`
  (line 52), `HAL_INIT: PSRAM: total=8192 KB free=8180 KB` (line 84), with
  Wi-Fi associated (`SK360`, `Got IP: 192.168.68.109`, lines 220 / 235), NTP
  synced (line 239), display `480x320` (line 111) and the touch probe up
  (`HAL_TOUCH: FT6336U present at 0x38`, line 227), and no panic or abort in
  the log. P0 is merged. The earlier "Human gate (pending)" wording here
  covered **both** boards and is replaced by this PASS plus the open item
  below.
- **Open item — V4-unit PSRAM confirmation (the only P0 sub-item still
  outstanding).** P0's gate required the PSRAM line on the **V4 and** the rig;
  the rig passed 2026-12-17, the V4 unit has not yet reported
  `PSRAM: total=~8192 KB` on its own serial. Close it by flashing
  `pio run -e single_mcu` on the V4 PCB and reading the `HAL_INIT: PSRAM: ...`
  line. It is **not** a P1 blocker (the rig is P1's bench) and it does not
  make the P0 gate "pending" again.
- **Pin gate (passed 2026-12-17, before any edit):** no `PDL_PIN_*` in
  `pdl_pins_v4.h` or `pdl_pins_es3c40p.h` falls in **GPIO 33-37**, the octal
  PSRAM reservation (`boards.md` "Available Boards", `hardware.md` §1.2). V4
  uses 0-6, 8-13, 16-18, 21, 47, 48; the rig 0, 5-7, 10-13, 15-18, 42, 45, 46.
- **Phase 1 change** (branch `feat/lvgl-core-integration`; **additions only** —
  nothing is deleted, plan §7): LVGL 8.3.x becomes the rig's only drawing
  backend. One new component plus four code/config edits (`pdl_pins_es3c40p.h`,
  `main/main.c`, `main/CMakeLists.txt`, `sdkconfig.defaults`) and the doc
  updates:
  - **Start site: `main/main.c:218-237`.** `app_main()` calls
    `lvgl_port_start()` in the slot that held `ui_producer_start()`, chosen by
    `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)` (the board header
    macro, `boards.md`); the `#else` arm still reads `ui_producer_start();`, so
    the V4 translation unit is unchanged. A failed start is logged
    (`ESP_LOGE`, non-fatal) and the rest of the app band keeps running — the
    same treatment `ui_producer_start()`'s own failure gets. **`core_os.c` is
    not touched** and stays backend-agnostic: `ui_producer` is the only caller
    of `display_manager_submit_frame()`, so with no producer `core1_task` blocks
    on an empty frame queue and never draws. That is the rig-gating — a
    start-site switch, not a flag inside the pump (`LVGL_MIGRATION_PLAN.md` §5).
  - **`components/ui_lvgl`** (app band, layer 6): `include/lvgl_port.h` +
    `src/lvgl_port.c`. `CMakeLists.txt` compiles the single source and
    `REQUIRES chronolink_hal esp_common esp_hw_support esp_system esp_timer
    freertos heap log`; `main/CMakeLists.txt` appends `ui_lvgl` to `REQUIRES`,
    which is a component-CMake edit and therefore needs the one-off root
    `CMakeLists.txt` mtime bump before the build (see the build gotchas).
    LVGL itself comes from `components/ui_lvgl/idf_component.yml`
    (`lvgl/lvgl: "~8.3.0"`), **unconditional for both boards**: no `-D BOARD_*`
    reaches CMake's configure step, so a manifest `rules:` block would have
    nothing to key on and a second knob would duplicate the header's fact. The
    V4 exclusion is the empty translation unit — LVGL's objects are compiled for
    both envs, but nothing on V4 references them, so no archive member links.
  - **Flush path:** one `HAL_Display_BlitRect(x, y, w, h, pixels16_native)` per
    invalidated area (`hal_display.h`: native RGB565 in, the ST7796S backend
    does the high-byte-first wire split). Hence `LV_COLOR_16_SWAP` must be 0,
    `_Static_assert`ed at `lvgl_port.c:83`; colour depth at `:76` and
    `LV_TICK_CUSTOM == 0` at `:87` (`#error`) are gated the same way. The flush
    is the only `HAL_Display_BlitRect()` caller on a `PDL_UI_BACKEND_LVGL` board,
    so the driver's `st7796s_scratch_claim()` assert (`CHRONOLINK_TEST_HOOKS`
    only, `hal_display_st7796s.c:296`) now pins the scratch to `lvgl_task`; the
    `Init()` `st7796s_scratch_release()` is what hands it over from the boot
    clear, which is why that release point matters more, not less, with LVGL.
  - **Task geometry (`lvgl_task`):** **core 1**, priority **2**, **8192 B** stack,
    **10 ms** poll period — one 10 ms tick at `CONFIG_FREERTOS_HZ=100`, and the
    figure the boot line prints
    (`LVGL_TASK_CORE`/`_PRIO`/`_STACK_BYTES`/`_PERIOD_MS`/`_PERIOD_TICKS`,
    `lvgl_port.c:59-73`); it was 5 ms, which is the Phase 1 defect below —
    created **last** in `lvgl_port_start()` — after the draw strips, the display
    driver and the tick timer, so it cannot see a half-built port
    (`lvgl_port.c:441-447`). Core 1 is plan §4's drawing core (core 0 stays
    Wi-Fi/sensors/services). Core 1 also holds the kernel's `core1_task`
    (`core_os.c:514-520`, priority 5): on the rig it only wakes on its bounded
    receive, finds the frame queue empty, feeds the watchdog and never draws,
    because nothing calls `display_manager_submit_frame()`. LVGL's priority 2
    therefore sits below it (and below the kernel's core-0 tasks) on purpose —
    the source comment's "nothing else of ours runs on core 1" means no other
    *drawing* work: a flush is a long SPI burst with no contention to lose.
    8192 B is a first value, not a measurement: the one-shot high-water
    log at 64 `lv_timer_handler()` calls (`lvgl_port.c:280-297`) prints the real
    figure for a later cut. A second `lvgl_port_start()` returns
    `ESP_ERR_INVALID_STATE` — one display, one flush owner.
    **Bench lines to read — the order is fixed by *where* each is logged, not by
    which task prints it.** `draw strips: 38400 B x 2 (480x40 px each): buf1 ...
    internal=1 dma=1, buf2 ... internal=1 dma=1` (`:388-392`) is logged by
    `lvgl_port_start()` on its **calling** core while the port is still being
    built — i.e. **before the task exists** — so it always prints **first**.
    `lvgl_task started: core 1, prio 2, stack 8192 B, 10 ms period (1 tick(s) of
    10 ms; requested 10 ms)` (`:242-247`, logged by the task itself on **core
    1**) and `LVGL 8.3.x started: 480x320, colour 16-bit, swap=0,
    full_refresh=0, strip 40 lines, tick 1 ms (LV_TICK_CUSTOM=0)` (`:459-463`,
    logged by `lvgl_port_start()` on **core 0** immediately after the create at
    `:441-447`) run on **different cores and may interleave either way**. The
    stack high-water line (`:280-297`, after 64 `lv_timer_handler()` calls) is
    **last**, and prints `no timer ready` instead of `waited 4294967295 ms` when
    LVGL has no timer armed.
  - **Config: Kconfig only, no `lv_conf.h`.** Ten `CONFIG_LV_*` lines in
    `sdkconfig.defaults` (six set, four explicitly `is not set`; the tenth is
    `LV_COLOR_DEPTH_32`, switched off by the choice) — all of them
    LVGL's own Kconfig entries (registry component,
    `managed_components/lvgl__lvgl/Kconfig`), none a project symbol and none
    faked as a `-D` build flag: `LV_CONF_SKIP=y` (LVGL's default; the IDF glue
    adds `LV_CONF_INCLUDE_SIMPLE`, so Kconfig is the single source),
    `LV_COLOR_DEPTH_16` (also the default), `LV_COLOR_16_SWAP` off,
    `LV_TICK_CUSTOM` off, `LV_MEM_SIZE_KILOBYTES=32` (LVGL's default, pinned not
    tuned), `LV_USE_LABEL=y`, `LV_FONT_MONTSERRAT_14` +
    `LV_FONT_DEFAULT_MONTSERRAT_14` (both already the defaults, pinned).
    `LV_BUILD_EXAMPLES` is the one default that would have changed behaviour
    (default **y**) and is switched off. Every `select` in that Kconfig is
    LVGL-internal, so adding the block cannot move an existing `CONFIG_*`. The
    draw strips are `heap_caps_malloc(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)`:
    two of 480x40x2 = 38,400 B each (76,800 B total) — a runtime allocation,
    not a build knob.
    Effective values (persisted `sdkconfig.<env>` is a build artifact and must
    be mirrored or deleted to take effect): `CONFIG_LV_CONF_SKIP=y`,
    `CONFIG_LV_COLOR_DEPTH_16=y`, `CONFIG_LV_COLOR_16_SWAP=n`,
    `CONFIG_LV_TICK_CUSTOM=n`, `CONFIG_LV_MEM_SIZE_KILOBYTES=32`,
    `CONFIG_LV_BUILD_EXAMPLES=n` — on the rig image only; on V4 the symbols exist
    but no LVGL code is referenced. Pre-build check against the fetched
    component's own files (`managed_components/lvgl__lvgl/Kconfig`,
    `lv_conf_kconfig.h`, `lv_conf_internal.h`): all ten symbols exist with the
    defaults recorded above (`LV_CONF_SKIP=y`, choice default
    `LV_COLOR_DEPTH_16`, `LV_MEM_SIZE_KILOBYTES` range 2-128 default 32,
    `LV_COLOR_16_SWAP` `depends on LV_COLOR_DEPTH_16` and defaults n,
    `LV_TICK_CUSTOM` defaults n, `LV_BUILD_EXAMPLES` is the one default that is
    `y` (`default y if !LV_CONF_MINIMAL`), `LV_CONF_MINIMAL` itself defaults n),
    and
    `lv_conf_internal.h` resolves an absent `CONFIG_LV_X` to `0` — so the
    `is not set` lines hold even before the first rig build.
  - **Routes investigated and dead** (so nobody re-derives them):
    `EXCLUDE_COMPONENTS` applies to local components only, not managed ones, so
    it cannot keep LVGL out of the V4 build; PlatformIO's `espidf.py` forwards
    neither `build_flags` nor `board_build.cmake_extra_vars` into CMake's
    configure step, so neither can carry a board switch into a manifest
    `rules:`; the CMake include set PIO uses is written by PIO internals
    (`toolchain/cflags`), not by our CMakeLists.
  - **Deferred, recorded:** `POST /debug/panel` is a second drawer on
    `single_mcu_rig_test` once LVGL owns the panel (its quiesce parks the legacy
    pump, which no longer draws) →
    [DEFERRED_WORK.md](DEFERRED_WORK.md) C4.
  - **V4 byte gate — re-baselined 2026-12-18: 1,322,425 B flash / 61,020 B RAM**
    (`pio run -e single_mcu`, clean build whose clean printed **no** error).
    Historical measurement — the live rule is the **V4 gate — reformed
    2026-12-19** bullet below. **Superseded for Phase 2a by 1,324,249 /
    61,004** — the link line moved when `ui_lvgl`'s `REQUIRES` grew. The
    **Phase 2a change** block below carries the mechanism, the correction and
    the measurement.
    **This supersedes both earlier figures:** 1,324,249 / 61,004 (recorded at
    P0) and 1,323,433 / 61,020 (recorded for P1 before the Phase 1 fix). Both
    of those cleans printed `[WinError 32] The process cannot access the file
    ... .pio\build\single_mcu` and then "Please manually remove the file ...":
    the clean reported **SUCCESS** but did **not** remove the directory, so the
    builds that followed linked **stale objects**. The 2026-12-18 clean printed
    no error and is the first trustworthy measurement; **the −1,008 B flash
    against 1,323,433 is stale-vs-clean, not a regression** (RAM is unchanged:
    61,020 B both times).
    **V4 carries zero LVGL — four checks, all re-runnable:**
    (1) `nm firmware.elf | grep '\blv_'` → empty;
    (2) `chronolink_v4_os.map`: no `.text.lv_*` / `.rodata.lv_*` input sections;
    (3) `Select-String -Path .pio\build\single_mcu\chronolink_v4_os.map -Pattern
    'liblvgl__lvgl\.a\('` → empty (no archive member extracted);
    (4) the map shows only `LOAD …liblvgl__lvgl.a` / `LOAD …libui_lvgl.a`.
    **Compiled is not linked:** LVGL **is compiled** for V4 — the build log
    carries `Compiling .pio/build/single_mcu/managed_components/lvgl__lvgl/...`
    and `Archiving .../liblvgl__lvgl.a` — it is simply **not linked into the
    image**, which is why (1)-(3) hold. The delay fix and its zero-tick
    `_Static_assert` sit inside `#if defined(PDL_UI_BACKEND_LVGL)`
    (`lvgl_port.c:37-467`; `#else` at `:468`), so V4 compiles only the
    unchanged `#else` stub, and the `#else` arm in `main/main.c` is still
    `ui_producer_start();`. **This was the live gate at 1,322,425 B flash /
    61,020 B RAM until Phase 2a re-baselined it to 1,324,249 / 61,004** (see the
    Phase 2a block). Both pairs are historical measurements now: the live rule
    is the **V4 gate — reformed 2026-12-19** bullet below. What does not move:
    a symbol, a map section or an archive member in the V4 image is still a
    defect (reformed rule, item a).
  - **V4 gate — reformed 2026-12-19 (Phase 2c-1). REPLACES the exact-byte rule**
    (and the "any later move is a defect" wording) used from P0 through the
    first 2c-1 build. The exact-byte gate fired four times on link-order layout
    noise and never once on a real defect. The rule now:
    - **a. HARD INVARIANT (zero tolerance).** `nm` on the `single_mcu`
      `firmware.elf` must be **EMPTY** for `\blv_|dm_refuse|ui_prayer_face|
      ui_face_` — `nm .pio\build\single_mcu\firmware.elf | Select-String
      '\blv_|dm_refuse|ui_prayer_face|ui_face_'` prints nothing. **Any hit =
      STOP**: that is a real leak into V4, not layout.
    - **b. BYTE BAND (smoke alarm, not a fail).** centre **1,324,249 B flash /
      61,020 B RAM**, band **+/-2 KB flash / +/-64 B RAM**. Outside the band ->
      investigate with a map diff; it is not an automatic rejection.
    - **c. ATTRIBUTION.** Every move is explained (link order / config / new
      code) and recorded in the phase's block. **RAM moving is the stronger
      signal** — it means new V4 statics.
    - **Evidence — five clean `single_mcu` measurements, `nm` empty in all
      five:**

      | flash (B) | RAM (B) | phase |
      |---|---|---|
      | 1,324,249 | 61,004 | Phase 0 and Phase 2a |
      | 1,322,425 | 61,020 | Phase 1 clean |
      | 1,322,593 | 61,036 | Phase 2b |
      | 1,323,153 | 61,020 | Phase 2c-1 initial |
      | 1,324,249 | 61,020 | Phase 2c-1 fix round (current) |

      Spread: 1,824 B flash, 32 B RAM — all five sit inside the band above. The
      `nm` invariant is what protects V4. The clean-build measurement rule
      below is unchanged.
  - **Rig band — re-centred 2026-12-19 (Phase 2c-1 fit addendum):
    1,585,641 B flash / 95,260 B RAM**, band width unchanged: **+/-8 KB flash /
    +/-64 B RAM** (clean `single_mcu_rig`). **Superseded since by Phase 2c-2:
    1,589,725 / 95,644** is the rig centre of record (de-dup build — the 2c-2
    verification block). **Superseded: 1,585,233 / 95,244**
    (the font-16 build, number kept for the record; the fit addendum adds +408
    B flash / +16 B RAM -- `face_log_fit()` / `face_log_heap()` helpers, the
    fit / heap format strings, the log-once flags). Previous centre 1,570,361 /
    95,228 -> **+14,872 B flash / +16 B RAM**. Attribution:
    `CONFIG_LV_FONT_MONTSERRAT_16=y` added a fourth `glyph_bitmap` of `0x2b52`
    = 11,090 B plus its glyph_dsc / cmap / kern tables, and the 12-hour jamat
    + validity-predicate code and strings.
  - **Measurement rule — clean builds only, and a clean that errors is invalid.**
    A gate number is recorded from this, and only this:

    ```powershell
    pio run -e single_mcu -t clean
    if (Test-Path .pio\build\single_mcu) { throw "clean FAILED: dir still present" }
    pio run -e single_mcu
    ```

    **Never record a gate number from a run whose clean printed an error.** A
    `[WinError 32]` clean is usually VS Code / CMake tools / an antivirus
    holding the handle: close them, remove `.pio\build\single_mcu` manually,
    confirm it is gone, then build. Incremental numbers are not comparable to a
    gate and are never recorded as one. (Plan: §0 "Gate numbers".)
  - **Phase 1 defect — `lvgl_task` delayed zero ticks and starved IDLE1 (bench
    2026-12-18, fixed on the branch).** The first `single_mcu_rig` flash reset
    every **~7.4 s**: `task_wdt` abort, the prio-2 task never giving the CPU up.
    **Root cause:** `CONFIG_FREERTOS_HZ=100` (`sdkconfig.defaults` does not raise
    it; both persisted `sdkconfig.single_mcu` and `sdkconfig.single_mcu_rig` say
    `CONFIG_FREERTOS_HZ=100`), so one tick is 10 ms and
    `pdMS_TO_TICKS(LVGL_TASK_PERIOD_MS=5)` evaluates `(5 * 100) / 1000 == 0` in
    integer arithmetic (`freertos/projdefs.h:46`). **`vTaskDelay(0)` does not
    block — it yields**, so `lvgl_task` (prio 2, core 1) spun while **IDLE1**
    (prio 0) never ran; the task watchdog watches the idle tasks through
    `WDT_IDLE_CORE_MASK` (`core_os.c:129`, printed as `idle mask 0x03` at boot)
    and aborts at `WDT_TIMEOUT_MS` 5000 (`core_os.c:107`) — the 7.4 s is the 5 s
    timeout plus the reset and boot. Two log facts corroborate the same cause
    rather than being separate faults: 64 `lv_timer_handler()` calls in ~240 ms
    (well under 5 ms each — a task that never slept a tick), and the high-water
    line printing `waited 4294967295 ms`, which is `lv_timer_handler()`'s
    `LV_NO_TIMER_READY` sentinel (`0xFFFFFFFF`,
    `managed_components/lvgl__lvgl/src/misc/lv_timer.h:28`) — a code, not a
    duration. **Fix — `components/ui_lvgl/src/lvgl_port.c` only, nothing else
    touched:** (1) the period is **10 ms**, a whole tick, guarded by
    `_Static_assert(pdMS_TO_TICKS(LVGL_TASK_PERIOD_MS) > 0, ...)` (`:108-111`),
    so the rounding is a **build error** instead of a boot loop; (2) the delay is
    `pdMS_TO_TICKS(wait_ms)` clamped to **>= 1 tick** (`:312-316`) — the belt for
    a value that is not a whole tick; (3) the handler's return is capped at the
    period and `LV_NO_TIMER_READY` is treated as "no timer", never as a duration
    (`:263-278`), so a long LVGL idle can neither oversleep the watchdog budget
    this task is subscribed to nor stall the poll; (4) the boot line prints the
    **effective** period — ticks x `portTICK_PERIOD_MS` (`:242-247`) — so at
    100 Hz it reads `10 ms period (1 tick(s) of 10 ms; requested 10 ms)`; (5) the
    high-water line prints `no timer ready` instead of `4294967295 ms`
    (`:280-297`). The old code comment's premise that `lv_timer_handler()`
    "already waited" was wrong for v8.3 and is gone: `lv_timer_handler()` runs
    the timers that are due and returns, the caller owns the delay
    (`lv_timer.c:67-145`), so that `vTaskDelay()` is the task's **only** pacing —
    which is exactly why a zero-tick delay was a spin. **`CONFIG_FREERTOS_HZ` was
    NOT raised** (100 -> 1000 changes what a raw tick means for every task and
    every `portTICK_PERIOD_MS` consumer, and moves the V4 image; that is a
    separate decision, not a Phase 1 fix). The fix is inside the board guard
    (`:37-467`), so it cannot move the V4 image: the 2026-12-18 clean gate
    measurement (1,322,425 B; **later superseded by the Phase 2a re-baseline,
    1,324,249 B**) was taken **with the fix on the branch**, and its difference
    from the withdrawn 1,323,433 B is the clean-vs-stale correction, not this
    fix (see the two bullets above). `lvgl_task` is the component's
    **only** delay site: `src/lvgl_port.c` + `include/lvgl_port.h`
    hold one `vTaskDelay()` and one `pdMS_TO_TICKS()` pair, both in this loop —
    no other task, no sub-tick delay anywhere else in `ui_lvgl`. Plan rule
    added: `LVGL_MIGRATION_PLAN.md` §0 "any `pdMS_TO_TICKS(<10)` is a zero-tick
    trap at `CONFIG_FREERTOS_HZ=100`".
  - **Rig gate — PASSED 2026-12-18** (`pio run -e single_mcu_rig`, hooks off;
    **5-minute watch, no reset**; rig clean image **1,467,489 B flash / 94,572 B
    RAM**). Log evidence, in the order the order note above predicts:
    `draw strips: 38400 B x 2 (480x40 px each) ... internal=1 dma=1` (**both**
    buffers), `lvgl_task started: core 1, prio 2, stack 8192 B, 10 ms period
    (1 tick(s) of 10 ms; requested 10 ms)`, `LVGL 8.3.11 started: 480x320,
    colour 16-bit, swap=0, full_refresh=0, strip 40 lines, tick 1 ms
    (LV_TICK_CUSTOM=0)`, then the stack high-water line **5528 B free of 8192**
    (~2.6 KB used) carrying the `(no timer ready ...)` wording — no
    `4294967295`. Wi-Fi + NTP + touch + audio + scheduler healthy on core 0, and
    the **label on glass**. The earlier attempt the same day reset every ~7.4 s
    (the zero-tick defect above) and its log ended before the label was
    confirmed; the re-run after the fix is what passes.
    **P1 as planned is not fully closed by this run** — what the plan's §1 P1 row
    still asks for and this bench watch did not cover:
    `single_mcu_rig_test` showing no scratch-assert fire (it is expected to trip
    the assert only if the probe is used, C4); the V4 unit booting and rendering
    through the old path unchanged — it rides on the same V4 bench run as the
    open V4-unit PSRAM item above; and the host suites.

- **Phase 2a change** (branch `feat/lvgl-prayer-ui`; **additions plus the P1
  bench label's removal**, plan §7). One new source/header pair plus edits to
  `lvgl_port.c`, `ui_lvgl/CMakeLists.txt`, `sdkconfig.defaults`,
  `display_manager.{c,h}` + its `README.md`, and this document:
  - **`components/ui_lvgl/src/ui_prayer_face.c` + `include/ui_prayer_face.h`
    (new, layer 6).** The product face as a skeleton: screen background
    `#0B101B` at `LV_OPA_COVER` with pad/border/radius/scroll cleared, a
    **Montserrat 40** near-white `#F8FAFC` clock label top left
    (`ui_prayer_face_update_time()`), a **Montserrat 20** gold `#F5B041` status
    line (`"Waiting for prayer times"`), and a transparent flex row along the
    bottom (84 px high, 14 px off the edge, 8 px column gap) holding **five**
    `lv_flex_grow 1` cards — `#1F2C46` fill at `LV_OPA_COVER`, 1 px `#33456F`
    border, radius 10 — each with a white Montserrat 14 name label
    (Fajr/Dhuhr/Asr/Maghrib/Isha, indexed by `svc_config_prayer_t`, asserted at
    compile time against `SVC_CONFIG_PRAYER_COUNT`). Every surface is opaque on
    purpose: the theme in use is the light one (`CONFIG_LV_THEME_DEFAULT_DARK`
    is not set) and its `styles->scr` paints the screen a light grey at
    `LV_OPA_COVER` (`lv_theme_default.c:251-256`), so a translucent background
    or card would show that grey through, not the navy. **Verified at run time,
    not by eye:** `ui_prayer_face_init()` reads the screen's resolved background
    back out of LVGL and logs it — `screen bg readback: bg_opa=… (want 255),
    bg_color.full=0x… (want 0x0883), lv_color_to32=0x… (0x0B101B as RGB565) ->
    OK|MISMATCH` — followed at the end of init by `screen identity:` and a
    `parent chain[…]` walk from the clock label up to the screen, which says
    whether `scr` is the object the display actually paints. Colours and
    geometry are file-local macros, not configuration. The whole body sits under
    the same `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)` board
    guard as `lvgl_port.c`, so on V4 it is an **empty translation unit** and the
    V4 image does not move.
  - **Single-owner contract, enforced at run time.** `ui_prayer_face_init()`
    records `xTaskGetCurrentTaskHandle()`, and both update functions refuse any
    caller that is not the LVGL task (`ESP_ERR_INVALID_STATE`, one warning per
    boot) instead of writing into the tree — LVGL is not thread-safe and that
    task is its only owner (plan §5). The header states the contract too.
  - **Clock feed — `lvgl_port.c`.** `lvgl_feed_clock()` re-reads
    `svc_time_get_epoch()` on a **200 ms** throttle (`LVGL_CLOCK_POLL_MS`,
    tick-converted and asserted non-zero: five reads a second instead of the
    hundred a per-iteration read at the 10 ms loop period would cost) and calls
    `ui_prayer_face_update_time()`; the face formats with `localtime_r()` (the
    POSIX TZ `svc_time` installs) as 12-hour `H:MM:SS AM/PM` via `strftime`
    (`%I:%M:%S %p`, leading zero stripped) and only calls `lv_label_set_text()`
    when the string changed — one label invalidation per second, not per poll
    (plan §3's dirty-zone floor). It is a **poll, not a one-shot**, because on
    the rig `svc_time_start()` runs *after* `lvgl_port_start()` (`main/main.c`)
    and the first polls legitimately answer `ESP_ERR_INVALID_STATE`. The
    placeholder stays on the glass until then. `strftime` rather than
    `snprintf("%02d")`: `tm_min`/`tm_sec` are ints with no range the compiler
    can see, and `"%02d"` of either is a `-Wformat-truncation` warning into a
    16-byte line.
  - **`ui_prayer_face_update_prayers()` — validated stub, `ESP_ERR_NOT_SUPPORTED`.**
    Phase 2b fills the cards from that payload; until then the return mirrors
    the truth (nothing was drawn) and one log line records that the payload
    already carries what the cards need — `fajr…isha_sec`, `jamat_sec[]` /
    `jamat_tomorrow_sec[]`, and `sunrise_sec` / `sunset_sec` for the Fajr-window
    rule (`svc_prayer_engine_service.h:80-81`, TASK 0 audit; both raw engine
    output, no adhan offset applied). **Superseded by the Phase 2b change
    below**: the body now draws the cards, the Hijri date and the status line
    from that payload and returns `ESP_OK`.
  - **Kconfig — two fonts, no new symbol.** `sdkconfig.defaults` gains
    `CONFIG_LV_FONT_MONTSERRAT_20=y` and `CONFIG_LV_FONT_MONTSERRAT_40=y`
    (LVGL's own registry entries; 14 was already pinned). `LV_USE_FLEX` is
    LVGL's default-on and is **not** pinned; the face asserts it at compile time
    (`#error` naming the `CONFIG_` line), the same way the three font sizes are
    asserted. A persisted `sdkconfig.<env>` beats `sdkconfig.defaults`, so the
    two lines had to reach the files that exist: **`sdkconfig.single_mcu` and
    `sdkconfig.single_mcu_rig` both carry `CONFIG_LV_FONT_MONTSERRAT_20=y` /
    `_40=y`** (lines 3858 / 3877 in each) — **V4's config matches the defaults,
    no drift**. V4 holding still is *not* a font fact: the fonts are **on** in
    V4 and the image is still LVGL-free, because nothing references the archive
    (the re-baseline below). **Do not diverge V4's config from
    `sdkconfig.defaults` to "protect" the gate** — that would be drift for no
    benefit.
  - **`components/ui_lvgl/CMakeLists.txt`** adds the new source and
    `svc_config`, `svc_prayer_engine_service`, `svc_time` and `hil` to
    `REQUIRES` — include paths only on V4, where both objects are empty. A
    changed `REQUIRES` does **not** reconfigure CMake: bump the root
    `CMakeLists.txt` mtime if a header is not found (`CONFIGURATION_RULES.md`
    step h). **It does move the V4 link line:** those entries reorder the
    archives, and that is the one V4-reachable structural change on this branch
    — the re-baseline below.
  - **Single drawer, guarded (same branch).** On a board whose header sets
    `PDL_UI_BACKEND_LVGL`, `display_manager_submit_frame()` now **refuses every
    submit** — `false` plus one warning per boot, checked before the
    initialised/empty tests: LVGL owns the panel there and the legacy pump must
    not draw it. `false` is the function's existing failure answer, the
    rejection sits at the one public way into the frame queue (so no future
    caller can slip past the fact that `ui_producer` is never started), and on
    V4 the block preprocesses away, leaving the V4 translation unit unchanged.
    `display_manager.h` states the contract; `README.md` carries the rule.
  - **V4 byte gate — re-baselined for Phase 2a: 1,324,249 B flash / 61,004 B
    RAM** — historical measurement; the live rule is the **V4 gate — reformed
    2026-12-19** bullet above. (Clean `pio run -e single_mcu`; Δ **+1,824 B
    flash / −16 B RAM** against the 1,322,425 / 61,020 of 2026-12-18.)
    **Size-identical to the P0 measurement** — V4 is back to its pre-LVGL
    footprint, and the P0 pair
    withdrawn in the "Gate re-baseline" bullet above is withdrawn no longer.
    - **No Phase-2a code is in the V4 image.** `nm firmware.elf | grep '\blv_'`
      → empty; `nm firmware.elf | grep 'dm_refuse'` → empty; both new guard
      blocks (the `ui_prayer_face.c` body and `display_manager.c:437-472`)
      preprocess away under
      `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)`.
    - **Mechanism — link order, by elimination.** (a) the new
      `#include "pdl_pins.h"` in `display_manager.c` is inert: the file's only
      board-macro conditionals are the two new guard blocks, and
      `CHRONOLINK_TEST_HOOKS` / `CHRONOLINK_DEBUG_FORCE_PANEL_FAULT` come from
      build flags, not the board header; (b) `sdkconfig.defaults` changed only
      two font symbols plus comments; (c) fonts 20/40 are **on** in V4's
      persisted config and the image is still LVGL-free — the gate is
      font-insensitive because LVGL is unlinked, not because the fonts are off.
      The one V4-reachable structural change left is `ui_lvgl`'s `REQUIRES`
      gaining `svc_config`, `svc_prayer_engine_service`, `svc_time` and `hil`,
      which reorders the archives in the link line. **Leading hypothesis, not a
      proof**: the re-runnable check is the `LOAD …` order in
      `chronolink_v4_os.map` against the 1,322,425 build.
    - **Correction (recorded).** An earlier wording in this file — that fonts
      20/40 being off in `sdkconfig.single_mcu` was what held the V4 image
      still — is **false**: the fonts are on in V4 and the image carries no
      LVGL. V4's config matches `sdkconfig.defaults` (**no drift**), and none
      should be introduced to "protect" the gate.
    - **This was the live gate at 1,324,249 B flash / 61,004 B RAM until the
      2026-12-19 reform** (band centre now 1,324,249 / 61,020; see "V4 gate —
      reformed 2026-12-19"). 1,322,425 / 61,020 (2026-12-18) was not wrong — it
      is superseded because the link line moved, and it stays in the record
      with its date.
  - **Rig (Phase 2a): not recorded yet.** No `single_mcu_rig` image size and no
    on-glass check of the face appears here; `sdkconfig.single_mcu_rig` carries
    `CONFIG_LV_FONT_MONTSERRAT_20/40=y`, so it is buildable. (Rig recorded
    later: 2b 1,566,225 B flash / 95,084 B RAM; 2c-1 fix round 1,585,233 B
    flash / 95,244 B RAM, superseded by the fit-addendum build 1,585,641 /
    95,260 B RAM — the rig band centre, see "V4 gate — reformed 2026-12-19".)

- **Phase 2b change** (same branch `feat/lvgl-prayer-ui`, additions only; no
  V4 source path touched). The face is fed: clock + dates, the prayer payload
  through the event bus, the solar state machine, and the sensor chips. Files:
  `components/ui_lvgl/src/ui_prayer_face.c` + `include/ui_prayer_face.h`,
  `components/ui_lvgl/src/lvgl_port.c`, `components/ui_lvgl/CMakeLists.txt`,
  `components/event_bus/include/event_bus.h`, this document,
  `docs/Architecture.md`, `docs/DEFERRED_WORK.md`.
  - **TASK 0 audit (the payload already carries what the rules need).**
    `svc_prayer_engine_times_t` (`svc_prayer_engine_service.h:30-111`) has
    **no `tomorrow_fajr_sec` field** -- the nearest are
    `jamat_tomorrow_sec[]` (:74), which is jamat, not Fajr. It does not need
    one: `midnight_sec` (:82) **is** the Islamic midnight -- the engine computes
    `sunset + (fajr + 24 h - sunset) / 2`, floored at Isha, relative to the
    wrapped sunset so it may exceed 86400 (`PrayerTimes.cpp:379-391`, `:413`) --
    and `zawal_start_sec` (:83) is the legal start of the zawal band
    (`svc_prayer_engine_service.c:408-418`: astronomical transit minus
    `zawal_buffer_min`). The face uses both as given and re-derives neither;
    where the spec's formula would have used tomorrow's Fajr, today's is what
    the engine itself uses, and the one place a wrap is unavoidable (the Isha
    last-30-minutes countdown) uses today's Fajr + 24 h, the legacy wrap
    (`ui_producer.c:732-737`). `EVENT_PRAYER_TIMES_UPDATED = 96` is a **signal
    only** (`event_bus.h:52`, `svc_prayer_engine_service.h:10-13`: payload 32 B
    vs struct 156 B); the time events are `EVENT_TIME_UPDATE = 1` (published on
    a successful NTP sync only) and `EVENT_TIME_DATE_CHANGED = 6`. The sensor
    API is HIL `sensor_api.h` (`sensor_get_temperature` / `_humidity`, backed by
    `HAL_Sensors_Read()`): a `bool` -- `*out` is set to `0.0f` on failure, so the
    flag, never the value, decides. `HAL_Sensors_Init()` only inits drivers the
    board header advertises (`hal_init.c:174-194`), and **the ES3C40P rig
    advertises none** (`pdl_pins_es3c40p.h:50-52`: SHT4x 0, BME280 0, VEML7700
    0), so on the rig both chips are permanently hidden -- by design, not a
    fault.
  - **Cross-core hand-off (no `lv_*` from core 0).** `lvgl_port_start()` creates
    a depth-4 FreeRTOS queue (32 B `event_t` signals) and registers ONE
    subscriber rule, `(s_prayer_q, EVENT_PRAYER_TIMES_UPDATED)`. The kernel's
    `event_dispatch_task` on core 0 can only `xQueueSend()` into it.
    `lvgl_task` on core 1 drains it non-blocking every 10 ms pass
    (`lvgl_feed_prayers()`), and only then calls
    `svc_prayer_engine_service_get_times()` (the service's own mutex-protected
    snapshot copy) and `ui_prayer_face_update_prayers()`. A 30 s safety poll
    covers a dropped signal (a full subscriber queue drops that copy and counts
    it). A failed queue create or subscribe is a `W` line naming the degraded
    mode (stale by up to 30 s), never a failed start -- the feature-level arm of
    the subscribe failure policy. **This adds the eleventh boot rule**, so
    `event_bus.h` moves `EVENT_BUS_BOOT_SUBSCRIPTIONS` 10 -> 11 with
    `EVENT_BUS_BOOT_HEADROOM` 6 -> 5 (capacity stays 16; both macros feed only a
    `_Static_assert`, so no V4 code changes), and `ui_lvgl`'s `REQUIRES` gains
    `event_bus`.
  - **Clock + dates.** `ui_prayer_face_update_time()` now also writes the
    Gregorian date (`strftime` `"%a %d %b %Y"`, the legacy string) and the local
    time-of-day the state machine compares against, then re-derives the status
    line. The **Hijri line** comes from the payload's `hijri_day/month/year`
    (the service fills them from `svc_config_get_hijri_date()`,
    `svc_prayer_engine_service.c:440-461`) as `DD/MM/YYYY`, the legacy form
    (`ui_producer.c:690-696`); the face implements no arithmetic of its own (the
    short month names come from `components/svc_config/src/hijri_calendar.h`
    through the service -- the face includes no calendar header). Both dates
    are right-aligned in the
    header (Gregorian y=14, Hijri y=42) rather than literally under the clock:
    the status line owns y=66 on the left.
  - **RTC trust (added beyond the numbered steps).** `lvgl_feed_clock()` now
    reads `svc_time_get_snapshot()` and draws nothing while `rtc_untrusted` is
    set: svc_time marks the snapshot `valid = true` **and** `rtc_untrusted =
    true` when the RTC lost power (`svc_time.c:999-1014`), so an epoch-only read
    would paint an untrusted time on the wall. The legacy face draws `--:--`
    there (`ui_producer.c:1728-1733`); here the placeholder stays. The prayer
    service already refuses to publish in that state
    (`svc_prayer_engine_service.c:292-295`), so the cards keep `--:--` too.
  - **Solar state machine** (in `ui_prayer_face.c`, core 1, re-derived on every
    clock poll). Windows Fajr `[fajr, sunrise)`, Dhuhr `[dhuhr, asr)`, Asr
    `[asr, maghrib)`, Maghrib `[maghrib, isha)`, Isha `[isha, midnight)`; zawal
    `[zawal_start_sec, dhuhr_sec)` suspends all of it with `"Zawal* no prayer"`.
    Inside a window: `"Dhuhr* 15m elapsed"` (`"1h 05m elapsed"` past an hour),
    switching in the window's **last 30 min** to `"Next Asr in 25m"`; outside
    every window `"Next Asr in 25m"` / `"Next Asr in 2h 05m"` (**status-line
    countdown superseded by Phase 2c-2**: the line renders the current state
    only and is empty in a gap; the countdown is the next-prayer block's).
    Countdowns round
    **up** (never "0m"); before Fajr and after Islamic midnight the target wraps
    to today's Fajr + 24 h. A sentinel (`UINT32_MAX`), an empty window or
    `valid == false` leaves the cards on `--:--` and the status line on its
    placeholder -- a sentinel is never rendered and never does arithmetic. The
    separator is U+2022 (bullet): U+00B7 (the middle dot) is **not** in LVGL's
    shipped Montserrat cmap ranges (`-r 0x20-0x7F,0xB0,0x2022`). The comparison
    is local time-of-day (what the clock label shows); the epoch-only rule is
    about firing an adhan in `svc_scheduler`, not about a label re-derived every
    poll.
  - **Cards.** Five adhan times in 12-hour `H:MM AM/PM` (Montserrat 14, same hour
    convention as the clock). Active card: gold `#F5B041` 2 px border and name;
    next prayer: cyan `#38BDF8` 2 px; otherwise the base 1 px `#33456F`.
  - **Sensor chips.** `ui_prayer_face_update_sensors()` draws a chip only for a
    reading present **and** in range (-40..85 C, the BME280's, the narrower of
    the two; 0..100 %RH; NaN fails the test), formatted in integer arithmetic
    (degrees via `\u00B0`, `"45% RH"`) -- no float formatter is assumed in a
    picolibc build. Anything else HIDES the chip (`LV_OBJ_FLAG_HIDDEN`); no
    `0.0` and no `--` is ever shown. Polled from the LVGL task at 5 s.
  - **Verification state.** No on-glass run of Phase 2b appears here yet: the
    logs to look for are `subscribed to EVENT_PRAYER_TIMES_UPDATED (queue depth
    4, ...)` and the new `prayer face built: ... (board: SHT4x=0, BME280=0)`.
    **V4 measured: 1,322,593 B flash / 61,036 B RAM** (clean `single_mcu`,
    `nm` `lv_`/`dm_refuse` empty; -1,656 B flash / +32 B RAM vs the Phase 2a
    pair -- the `event_bus` REQUIRES link-order move, explained the same way).
    **Rig measured: 1,566,225 B flash / 95,084 B RAM.** Both are historical
    measurements: the live rule is the **V4 gate — reformed 2026-12-19** bullet
    above (the 2b V4 pair sits inside the band).
  - **Tag annotation discrepancy — recorded 2026-12-19; the tag is NOT rewritten
    or re-pushed.** The annotated tag `lvgl-p2b-verified` quotes `Rig:
    1,467,489/94,572. V4 gate: 1,322,425/61,020` — the Phase 1 clean figures,
    not Phase 2b's. The measured 2b values are **1,322,593 B flash / 61,036 B
    RAM** (V4) and **1,566,225 B flash / 95,084 B RAM** (rig). The tag stays as
    tagged; this note is the correction.

- **Phase 2c-1 change** (branch `feat/lvgl-views-indicators`; additions to
  `ui_lvgl` plus the required uses in the face and the port; no V4 source path
  touched). The face gains two layouts, chosen at boot from NVS and passed
  into `ui_prayer_face_init()`: the face-selection enum, the boot load, the
  pure command core, per-mode status rules and the named Hijri date. Files: new
  `components/ui_lvgl/include/ui_face_mode.h`,
  `components/ui_lvgl/src/ui_face_mode.c`; edited
  `components/ui_lvgl/src/ui_prayer_face.c`,
  `components/ui_lvgl/include/ui_prayer_face.h`,
  `components/ui_lvgl/src/lvgl_port.c`, `components/ui_lvgl/CMakeLists.txt`,
  `components/svc_prayer_engine_service/include/svc_prayer_engine_service.h`
  (the `hijri_month_name_short` comment only), this document,
  `docs/DEFERRED_WORK.md`.
  - **Scope as shipped — AdhanView is the verified 2c-1 face.** SHIPPED and
    VERIFIED: **AdhanView** — the named Hijri date, the per-mode status
    machine, the `jamat fit:` / `adhan fit:` and `lvgl heap:` init logs, the
    V4 `nm`-empty invariant and the measured sizes below. IMPLEMENTED BUT
    DEFERRED, **not glass-verified**: IqamahView (the dual-density card — jamat
    at Montserrat 16 over the dim adhan at Montserrat 14), the NVS / console
    face selection (`ui_face_mode_load()` + the pure `ui_face_cmd()` core; the
    transport is [DEFERRED_WORK.md](DEFERRED_WORK.md) C5) and the on-glass
    Qaza rejection (a Fajr jamat inside 10 min of sunrise falls back to the
    adhan with a `W`). All three are in the tree and compiled into the same
    image as AdhanView (the switch is a boot-time NVS read, so the measured
    sizes below cover both layouts); none has been seen on glass.
    `UI_FACE_DEFAULT` stays `"adhan"` (`ui_face_mode.c`), so an unprovisioned
    board boots AdhanView. Registered in [DEFERRED_WORK.md](DEFERRED_WORK.md)
    C6; no document may describe IqamahView as glass-verified until a rig run
    records it.
  - **Boot-only face selection, no transport.** NVS namespace `ui_lvgl`, key
    `face`, value `"adhan"` or `"iqamah"`. `lvgl_port_start()` calls
    `ui_face_mode_load()` once, before the task exists (NVS is already up:
    `boot_manager_init()` runs `nvs_flash_init()` first), and keeps the answer
    in the file-static `s_face_mode`; `lvgl_build_face()` passes it to
    `ui_prayer_face_init(s_disp, s_face_mode)`. A change takes effect on the
    next boot -- the tree is built once and nothing swaps it at run time.
    `ui_face_mode.c` is the third empty translation unit on V4 (same
    `PDL_UI_BACKEND_LVGL` guard as `lvgl_port.c`) and the only file in the
    component that names NVS; `ui_lvgl`'s `REQUIRES` gains `nvs_flash` -- the
    only new entry. No `esp_console`, no `linenoise`, no USB-JTAG driver and no
    HTTP route is added.
  - **`ui_face_mode_load()` never fails.** Stored value valid -> that mode;
    namespace/key absent -> `UI_FACE_DEFAULT` (a compile-time bench override
    in `ui_face_mode.c`, `"adhan"`) when it parses, else adhan with a `W`;
    stored value neither name (or longer than the 15-character buffer ->
    `nvs_get_str` `ESP_ERR_NVS_INVALID_LENGTH`) -> adhan with a `W` naming the
    stored string; any other NVS error -> adhan with a `W` naming
    `esp_err_to_name()`. A bad store can never keep the panel from starting.
    The answer is remembered in `s_active`/`s_loaded` so `ui_face_cmd("show")`
    can say whether a stored value still needs a reboot. Log lines (TAG
    `ui_face`): `face mode: %s (NVS ui_lvgl/face)`; `face mode: %s (NVS
    ui_lvgl/face absent; UI_FACE_DEFAULT "%s")`; `UI_FACE_DEFAULT "%s" is
    neither "adhan" nor "iqamah": using adhan`; `face mode: stored NVS
    ui_lvgl/face="%s" is not "adhan" or "iqamah" -> adhan`; `face mode: NVS
    ui_lvgl/face read failed (%s) -> adhan`.
  - **`ui_face_cmd(arg, out, out_len)` -- the pure command core.** `"adhan"` /
    `"iqamah"`: parse, `nvs_set_str()` + `nvs_commit()` under `NVS_READWRITE`,
    answer `face = %s (saved; reboot to apply)`; `"show"`: report what the next
    boot will use (`face = %s`, plus `(stored; reboot to apply)` or `(default;
    reboot to apply)` when it differs from `s_active`; an invalid stored value
    answers `ESP_OK` with a line saying so); an unknown word writes the usage
    line and returns `ESP_ERR_INVALID_ARG`; NVS errors are returned with their
    name in `out`. It makes no LVGL call and has no task affinity, and it has
    **no caller in this release** -- the transport is deferred
    (`docs/DEFERRED_WORK.md` section C5: product path = web UI at Phase 4,
    debug path = UART0 REPL behind a compile gate on the rig test image,
    production ships no serial console).
  - **Two layouts.** `ui_prayer_face_init(disp, mode)` rejects any value other
    than `UI_FACE_ADHAN`/`UI_FACE_IQAMAH` with `ESP_ERR_INVALID_ARG`, records
    `s_requested_mode`, builds the tree once in the adhan geometry and calls
    `face_apply_layout_mode(mode)` at the end, so an iqamah boot starts
    restyled rather than waiting for a first snapshot.
    `face_apply_layout_mode()` swaps the primary card label's font and row
    (Montserrat 14 at y=22 in ADHAN; Montserrat 16 at y=20 in IQAMAH --
    **superseded for ADHAN by 2c-2**, both layouts now use Montserrat 16 and the
    ADHAN rows are derived from the real font line heights, see "Phase 2c-2
    change" below) and
    shows/hides the per-card secondary label `s_card_sub[]` (Montserrat 14,
    `#9FB3D1`, y=45, created hidden), which carries the adhan under the jamat
    in IQAMAH and is kept in step even while hidden. BOTH layouts print 12-hour
    `H:MM AM/PM` like the clock (`face_format_hhmm24` now serves only the
    rejection warnings). The 16 px jamat font is MEASURED, not guessed: in the
    shipped LVGL Montserrat data (adv_w + kerning classes, the arithmetic
    `lv_txt_get_size()` performs) over all 1,440 `H:MM AM/PM` strings the
    worst is 74 px at 16 (`10:00 AM`; `10:04 AM`, `10:40 AM`, `10:44 AM` tie),
    82 px at 18 and 91 px at 20 (`10:48 AM`; `10:00 AM` is 90 px there), and
    63 px at 14 (`10:48 AM`; `10:00 AM` is 62 px); the flex row (`lv_flex.c`:
    `grow_unit = grow_max / grow_sum`, remainder to the last card) with the
    first 2c-1 geometry (pad 6 / gap 8) gave cards 81,81,82,82,82 -> content
    width (`width - pad_l - pad_r - 2*border`; the highlighted card's border is
    2 px) 67/68 px, 65/66 highlighted -- only 14 fitted, nothing >= 16. Card pad
    is now 2 horizontal (`FACE_CARD_PAD_H`; vertical stays 6) and gap 4
    (`FACE_CARD_GAP`): cards 84,85,85,85,85 -> content 78/79 px at rest, 76/77
    px highlighted, so 16 px fits with the required >= 2 px margin even on the
    narrowest (Fajr) card and 18 px does not. `CONFIG_LV_FONT_MONTSERRAT_16=y`
    was ADDED to `sdkconfig.defaults` for it (the face `#error`s if the symbol
    is off).
  - **Jamat validity (fiqh invariant).** A jamat is drawn, and used as a status
    anchor, only when `face_jamat_valid()` accepts it: `jamat set && jamat >=
    adhan && jamat < window_end`, and for Fajr also `jamat <= sunrise -
    FAJR_JAMAT_MARGIN_SEC` (`#ifndef`-guarded default 600 s = 10 min;
    `-DFAJR_JAMAT_MARGIN_SEC=<s>` overrides). `window_end` is the end ADHAN
    mode has used since 2b (`face_adhan_and_end()`: Fajr sunrise, Dhuhr asr,
    Asr maghrib, Maghrib isha, Isha `midnight_sec`) -- one helper now feeds the
    status machine, the layout choice and the validation. A Fajr jamat at or
    after sunrise would lead a Qaza prayer as ada. Unset (`UINT32_MAX`) and
    invalid are treated identically: never an anchor, never a countdown target,
    never rendered; that card shows the adhan in its primary row (the big 16 px
    row) with the secondary row hidden. A jamat is never clamped or adjusted.
    The service is not the guard: `svc_prayer_engine_service` ACCEPTS a jamat
    at or after the window end — `merge_jamat()`
    (`svc_prayer_engine_service.c:161-163`) logs `timetable jamat[<name>]=<v>
    >= next=<n> -- accepting (mosque authority)` and keeps the file value
    (`merge_logic_jamat_resolve()`, `prayer_host_tests/test_merge_logic.cpp`).
    So an after-sunrise Fajr jamat reaches the face and is rejected here. The
    service-side reject/clamp is deferred with IqamahView
    ([DEFERRED_WORK.md](DEFERRED_WORK.md) C6). Bench note: that `W` repeats at
    boot — it prints once per `recalculate()` call, and the function runs at
    start and again on the first NTP sync — a log-once cleanup registered in
    C6, non-blocking.
  - **Degrade.** `face_layout_choose()` runs in `ui_prayer_face_update_prayers()`
    before `face_apply_times()`: an IQAMAH boot whose usable snapshot has no
    VALID jamat for any prayer (unset and invalid count the same) is drawn in
    the ADHAN layout with one `W` (`iqamah view degraded: no jamat configured`)
    per boot, following any per-prayer rejection warnings; before the first
    snapshot, or with an unusable one, the requested layout stands on its
    placeholders; a later snapshot that carries a valid jamat returns to IQAMAH
    silently (`face_apply_layout_mode` is idempotent on the current layout).
  - **Per-mode status rules** (only the anchors move; the window ends are the
    same in both layouts -- they are the next prayer's adhan, sunrise after
    Fajr and `midnight_sec` after Isha):

    | | UI_FACE_ADHAN | UI_FACE_IQAMAH |
    |---|---|---|
    | anchor for window start, elapsed and countdown | adhan time | jamat time (`jamat_sec[]`) when `face_jamat_valid()` accepts it; unset or invalid = no anchor: never active, never a target |
    | Fajr window | `[fajr, sunrise)` | `[fajr jamat, sunrise)` |
    | Dhuhr / Asr / Maghrib window | `[adhan, next adhan)` | `[jamat, next adhan)` |
    | Isha window | `[isha, midnight_sec)` | `[isha jamat, midnight_sec)` |
    | valid jamat | n/a | `jamat >= adhan && jamat < window_end`; Fajr also `jamat <= sunrise - FAJR_JAMAT_MARGIN_SEC` |
    | zawal band | `[zawal_start_sec, dhuhr_sec)` | same -- bounded by the Dhuhr **adhan** so an unset jamat cannot switch the guard off |
    | wrap after the last anchor | today's Fajr + 24 h | first prayer with a valid jamat + 24 h |
    | no anchor at all | unreachable (adhan is set when the snapshot is usable) | cannot be reached: the degrade runs first |

    Isha ends at `midnight_sec` in BOTH layouts (it is `end[]` in
    `face_status_compute()`); `fajr + 24 h` appears only in `face_next_target()`
    as the countdown wrap after midnight, which is 2b's. An earlier draft of
    this table lumped Isha in with `[adhan, next adhan)` -- the table was wrong,
    the code was not, and ADHAN mode is behaviourally identical to Phase 2b.
    The texts are unchanged (`Dhuhr <bullet> 15m elapsed`, `Next Asr in 25m`,
    `Zawal <bullet> no prayer`, ...; the status-line countdown in that list
    was removed by Phase 2c-2); with no set anchor the status line falls
    back to its placeholder instead of indexing `-1`.
  - **Named Hijri date.** `ui_prayer_face_update_prayers()` now draws the Hijri
    date from the payload's own fields -- `hijri_day`, `hijri_month_name_short`
    (`svc_prayer_engine_service.h:110`) and `hijri_year` -- as
    `<day> <short month> <year> AH` (`17 Jumada I 1448 AH`), replacing 2b's
    `DD/MM/YYYY`. Placeholder `--- --- ---- AH`; a day/month/year out of range
    leaves the placeholder rather than a partial date; the name is copied into
    a NUL-terminated local (16-byte field) before formatting. An EMPTY month
    name falls back to the numeric `17/06/1448 AH` and logs once -- never a
    name-less `17  1448 AH`. `FACE_DATE_TEXT_MAX` 20 -> 24 with a
    `_Static_assert` on the 22-character worst case (the numeric fallback is at
    most 12). The face still includes no `hijri_calendar.h`.
  - **Log lines added:** `ui_prayer` `face layout: requested %s, drawn %s` (end
    of init; the pair to `ui_face`'s `face mode:` line), `ui_prayer`
    `iqamah view degraded: no jamat configured` (once), the jamat-rejection
    warnings from `face_jamat_valid()` (once per boot per prayer, times in
    24-hour HH:MM): `fajr jamat 07:58 >= sunrise 07:52 - rejected (Qaza);
    showing adhan`, `fajr jamat 07:45 within 10 min of sunrise 07:52 - rejected
    (Qaza); showing adhan`, `<prayer> jamat HH:MM >= <end> HH:MM - rejected;
    showing adhan` (end = asr / maghrib / isha / midnight for Dhuhr / Asr /
    Maghrib / Isha), `<prayer> jamat HH:MM < adhan HH:MM - rejected; showing
    adhan`, the Hijri fallback `hijri month name empty: showing numeric date
    17/06/1448 AH (logged once)`; the `prayer face built:` line drops "with
    adhan times" (`%d cards`) so it is true in both layouts. Fit-margin
    addendum: `ui_prayer` `jamat fit: worst %d px vs content %d px (margin
    %d)` and `adhan fit: worst %d px vs content %d px (margin %d)`, measured
    once at the end of init with `lv_txt_get_size()` against the narrowest
    *highlighted* card's content width (each card's content width minus the
    2 px the wider highlight border takes), and `ESP_LOGW` naming the string
    when a margin is below 2 px; then `lvgl heap: free %lu B of %lu B
    (biggest block %lu B, used %u%%, frag %u%%, %lu allocs)` from
    `lv_mem_monitor()` -- the LVGL-heap headroom 2c-2's hot swap has to fit
    in (two faces' widgets held briefly). Both card time labels (the jamat
    primary row and the adhan sub row) are pinned to `lv_obj_set_style_pad_all`
    0 and `LV_LABEL_LONG_CLIP`: the label constructor sets
    `LV_LABEL_LONG_WRAP` (`lv_label.c:717`), which folds a 1 px overshoot into
    a second line inside the 70 px card as soon as the label's width is
    constrained, and `LV_LABEL_LONG_DOT` acts only after that overflow and
    writes `.` over the tail (a truncated time shown as a time). CLIP keeps
    one line and cuts at the object edge.
  - **Verification state — MEASURED 2026-12-19 (both rebuilds done, `nm`
    EMPTY, font-16 persisted-config mirror done).** The first 2c-1 build
    measured **V4 1,323,153 B flash / 61,020 B RAM** (+560 / -16 vs 2b's
    1,322,593 / 61,036: the `nvs_flash` REQUIRES link-order move) and **rig
    1,570,361 B flash / 95,228 B RAM** (+ the new strings and the `s_card_sub`
    widget tree). The fix round (12-hour jamat, Montserrat 16, card pad 2 /
    gap 4, validity predicate, Hijri fallback) measured **V4 1,324,249 B flash
    / 61,020 B RAM**
    (clean `single_mcu`, `nm` empty for `\blv_|dm_refuse|ui_prayer_face|
    ui_face_`; +1,096 B flash / 0 B RAM vs the first 2c-1 build -- RAM flat, so
    no new V4 statics; the flash delta is the re-configure / link-order move
    that enabling the font's Kconfig line causes, and the 16 px font object
    itself is unreferenced on V4) and **rig 1,585,233 B flash / 95,244 B RAM**
    (**+14,872 B flash / +16 B RAM** vs 1,570,361 / 95,228:
    `CONFIG_LV_FONT_MONTSERRAT_16=y` added a fourth `glyph_bitmap` of `0x2b52`
    = 11,090 B plus its glyph_dsc / cmap / kern tables, and the 12-hour jamat
    + validity-predicate code and strings). Under the **V4 gate — reformed
    2026-12-19** these are the band centres: V4 1,324,249 / 61,020 +/-2 KB /
    +/-64 B, rig **1,585,641 / 95,260** +/-8 KB / +/-64 B (fit-addendum build,
    since superseded by the 2c-2 rig centre 1,589,725 / 95,644; V4 measured
    1,322,473 / 61,020 for 2c-2, inside the band; +408 B flash / +16 B RAM over
    the font-16 build 1,585,233 / 95,244 —
    **superseded**, number kept: `face_log_fit()` / `face_log_heap()` helpers,
    the fit / heap format strings, the log-once flags).
    `CONFIG_LV_FONT_MONTSERRAT_16=y` is in `sdkconfig.defaults` and was
    mirrored into the persisted `sdkconfig.single_mcu_rig` / `_rig_test` for
    the rig rebuild (a persisted `sdkconfig.<env>` beats `sdkconfig.defaults`
    — the rule is [CONFIGURATION_RULES.md](CONFIGURATION_RULES.md) section 2;
    the persisted files are git-ignored, so a fresh clone regenerates from
    the defaults). Fit log (addendum, measured at init from the shipped font
    data): `jamat fit: worst 74 px vs content 76 px (margin 2)` and
    `adhan fit: worst 63 px vs content 76 px (margin 13)` against the
    narrowest HIGHLIGHTED card (Fajr: 84 px - 2*2 pad - 2*2 border = 76 px).
    The exact 74 px worst-case string is **`"10:00 AM"`** at Montserrat 16
    (`"10:04 AM"`, `"10:40 AM"`, `"10:44 AM"` tie; over all 1,440
    `H:MM AM/PM` strings); the 14 px worst is `"10:48 AM"`, 63 px. No host
    test covers the face (LVGL widget code), and no on-glass run of 2c-1 is
    recorded here yet: the verified scope is **AdhanView**, while the
    IqamahView bench signs below are expectations, not observations (its
    checks are deferred — [DEFERRED_WORK.md](DEFERRED_WORK.md) C6). The new
    fit / heap init lines have not been read in a serial log yet. Bench signs
    (AdhanView): `ui_face: face mode: adhan (NVS ui_lvgl/face absent;
    UI_FACE_DEFAULT "adhan")` then `ui_prayer: face layout: requested adhan,
    drawn adhan`. For IqamahView, when it is taken up: with `iqamah` stored
    and a reboot, `ui_face: face mode: iqamah (NVS ui_lvgl/face)` and
    `ui_prayer: face layout: requested iqamah, drawn iqamah` (or the degrade
    `W` plus `drawn adhan`); a Fajr jamat inside 10 minutes of sunrise shows
    the rejection `W` and that card's adhan in the big row.

- **Phase 2c-2 change** (branch `feat/lvgl-adhan-composition`; additions to
  `ui_lvgl` only, no V4 source path touched). AdhanView composition: the adhan
  time row is promoted to Montserrat 16 and centred with the name, the middle
  band is filled (next-prayer block + speaker / night-lamp indicators), and the
  two indicators are fed from the existing core-1 poll path. Files:
  `components/ui_lvgl/src/ui_prayer_face.c`,
  `components/ui_lvgl/include/ui_prayer_face.h`,
  `components/ui_lvgl/src/lvgl_port.c`, `components/ui_lvgl/CMakeLists.txt`
  (`REQUIRES` gains `svc_led` only), this document.
  - **Card balance (ADHAN).** The primary time label is Montserrat 16 in BOTH
    layouts now (ADHAN was 14): the worst 12-hour string at 16 is 74 px
    (`10:00 AM`) against 76 px of highlighted content on the narrowest card, so
    the fit margin is still 2 px; `face_log_fit()` measures the same two strings
    as before (`jamat fit:` is the Montserrat 16 row -- now the adhan row too;
    `adhan fit:` is the Montserrat 14 IQAMAH sub-row, 63 px, margin 13) and
    does not warn. Rows are DERIVED at init from the real font line heights
    (`lv_font_get_line_height()`: 16 px at 14, 18 px at 16) and the resting
    card geometry in `face_card_adhan_rows()`: content height 84 - 2*6 pad -
    2*1 border = 70, block 16 + 4 gap + 18 = 38, so **name y=16, time y=36**
    (was name 2 / time 22, 2 px above the block and 32 px below it); 16 px
    above and 16 px below at rest, 16/14 on a highlighted card (2 px border).
    IQAMAH rows untouched (name 2, jamat 20, adhan 45). `pad_all` 0 and
    `LV_LABEL_LONG_CLIP` unchanged.
  - **Middle band (y=88..222, 134 px between the status line and the card
    row), two columns on one top line.** Left, the next-prayer block from the
    existing `face_next_target()` answer (no new time maths; `face_refresh_
    status()` writes it from the same `next`/diff the cyan card uses; since the
    amendment below it is the only countdown on the face): `NEXT` caption
    Montserrat 14 dim (#9FB3D1) **y=96** (16 px line
    96..112), prayer name Montserrat 20 white **y=114** (22 px line 114..136),
    bare countdown Montserrat 40 gold **y=140** (44 px line 140..184, 38 px
    above the card row top edge at 222). `--` placeholder on each row until a
    usable snapshot and a clock exist (no sentinel rendered); the countdown
    text is `face_format_remaining()` ("25m", "1h 59m", "1d 23h"),
    round-up-to-the-minute; the status line's separate countdown formatter was
    removed by the amendment below. Measured
    widths from the shipped font data: widest countdown "10h 05m" 172 px and
    widest name "Maghrib" 87 px from x=20 -> ends at most x=192; the chips are
    right-aligned against x=460 and the widest ("-12.3 C" with the degree sign)
    is 82 px -> starts at x=378. Right, unchanged sensor chips (temp y=96, hum
    y=126, Montserrat 20, hidden when absent) with the **indicator row at
    y=152** under them: speaker glyph at Montserrat 16 right-aligned
    (`-FACE_PAD_X`), night-lamp dot (12 px circle) in a fixed slot to its left
    at right offset 46 (x 422..434, 8 px clear of the widest glyph) and **y=155**
    (152 + (18 - 12) / 2 from the real line height).
  - **Status indicators.** Speaker: `LV_SYMBOL_MUTE` when the adhan is OFF,
    `LV_SYMBOL_VOLUME_MAX` otherwise -- both glyphs present in the FontAwesome5
    subset of the shipped Montserrat 14/16/20 (`0xF026`/`0xF028`; measured at 16:
    8x14 and 18x16 px). Night lamp: a **drawn** circle because no moon glyph
    exists in that subset and no new font is added -- gold filled when
    `commanded_on`, dim 2 px outline when configured and dark, HIDDEN when the
    lamp is off/absent. Source of the two states: there is **no svc_audio
    getter** (svc_audio.h exports only `svc_audio_start()`), so the adhan
    enable/mute state is `svc_config_get()` -> `adhan_mode ==
    SVC_CONFIG_ADHAN_OFF`; the night lamp is `svc_led_get_state()` -> `mode !=
    SVC_LED_MODE_OFF`, `commanded_on` (svc_backlight has no night-lamp state --
    `night_lamp_enable` is a stored-only LCD-night-mode key). Both getters are
    documented safe from any task and are called by the new
    `lvgl_feed_indicators()` on lvgl_task (core 1), guarded at compile time by
    `#if (PDL_PIN_I2S_DOUT >= 0)` / `#if (PDL_PIN_WS2812B_DIN >= 0)`, on **two
    separate cadences** because their worst-case cost and change rate differ:
    the lamp is polled every **1 s** (`svc_led_get_state()`, 100 ms lock
    timeout -> worst case a 100 ms stall of the 10 ms loop, once a second)
    because a lamp window boundary can move it at any second; the adhan
    config is polled every **10 s** (`svc_config_get()`, 1 s lock timeout ->
    worst case a 1 s UI stall, once every 10 s) because `adhan_mode` only
    changes when an operator saves it on the web portal, so a 10 s lag on the
    glyph costs nothing while a 1 Hz poll would put that 1 s stall in front of
    the loop ten times as often. The last reported pair is kept in
    function-static state, so a pass that refreshes only one source hands the
    face the other source's previous answer, and a read that fails keeps the
    last state (a transient lock timeout cannot blink an indicator off). The
    `svc_config_t` snapshot is function-static (8 KB task stack). `svc_led`
    starts at main.c step 9, after lvgl_port at step 5, so the lamp indicator
    appears on the first 1 s poll after svc_led starts. `ui_lvgl`'s `REQUIRES`
    gains **`svc_led`** only (svc_config was already listed).
  - **Log lines added/changed (TAG `ui_prayer`):** `prayer face built: clock 40
    px, status 20 px, %d cards, Gregorian + Hijri dates, next-prayer block;
    sensor chips, speaker and lamp indicators hidden until their source reports
    (board: SHT4x=%d, BME280=%d, I2S DOUT=%d, WS2812B DIN=%d)`; new `status
    indicators: speaker y=%d slot=%d (I2S DOUT pin %d), lamp y=%d d=%d right
    offset=%d (WS2812B DIN pin %d); next block y=%d/%d/%d` (one line at init,
    the board-fact pair to the sensor line). TAG `ui_lvgl`: `ui_prayer_face_
    update_indicators() failed: %s (logged once)` if the face refuses a call.
    The fit / heap lines are unchanged in text.
  - **Amendment (2026-12-19, observed on glass at 00:23): the status line
    renders the CURRENT state only; the next-prayer block owns the countdown.**
    At 00:23 the status line read `Next Fajr in 5h 58m` while the block showed
    `NEXT / Fajr / 5h 58m` — in a gap the 2b status rule IS the countdown the
    block now prints, so the same number appeared twice. Fixed by
    construction: `face_countdown_text()` and `FACE_LAST30_SEC` are deleted
    (dead after the change) and `face_status_compute()` renders

    | state | status line | NEXT block |
    |---|---|---|
    | active window (incl. its last 30 min) | `Dhuhr <bullet> 15m elapsed` | next anchor name + remaining time |
    | gap (no window running) | *(empty string; label object kept, nothing moves)* | next anchor name + remaining time |
    | zawal band | `Zawal <bullet> no prayer` | next anchor name + remaining time |
    | no snapshot / no clock | `Waiting for prayer times` | `--` / `--` |

    `face_next_target()` and the window maths are untouched: the target and its
    seconds still leave `face_status_compute()` for the cyan card and the
    block. The Phase 2b lines that name a status-line countdown
    (`Next Asr in 25m`) are history — that text now exists only in the block.
  - **Verification state — measured 2026-12-19/20; superseded numbers kept.**
    Rig, clean `single_mcu_rig`, **de-dup build 1,589,725 B flash / 95,644 B
    RAM** — the rig centre, **-272 B flash / 0 B RAM** vs **1,589,997 / 95,644**
    (**superseded, number kept**: the pre-de-dup 2c-2 build), the delta being
    `face_countdown_text()` + the last-30-min branch + its `"Next %s in ..."`
    format string removed. 1,589,997 was +4,356 B flash / +384 B RAM over the
    previous centre 1,585,641 / 95,260 (outside +/-64 B on RAM, which is why it
    was re-centred); attribution: the static `svc_config_t` snapshot in
    `lvgl_feed_indicators()`, the latched indicator state (last reported audio
    / lamp pair), the two throttle counters, five new label pointers (next
    title / name / count, speaker, lamp) and the lamp-state cache. V4, clean
    `single_mcu`, **1,322,473 B flash / 61,020 B RAM**: `nm` EMPTY for
    `\blv_|dm_refuse|ui_prayer_face|ui_face_`, **-1,776 B flash / 0 B RAM**
    against the band centre 1,324,249 / 61,020 — inside the +/-2 KB band;
    attribution: `svc_led` added to `ui_lvgl` `REQUIRES` (link-order shift;
    every `ui_lvgl` object is empty on V4, no new V4 static). lvgl heap at
    init: **20,968 B free, biggest 20,860 B, 37% used, 266 allocations**; fit:
    `jamat fit:` margin 2, `adhan fit:` margin 13. `REQUIRES` changed -> the
    root `CMakeLists.txt` mtime bump (`.clinerules` "Build gotchas") is required
    for this build.
  - **On glass, rig, 20 Dec 2026 01:03.** Status line EMPTY in a gap; the NEXT
    block owns the countdown (`Fajr` / `5h 18m`); cards vertically balanced;
    speaker glyph rendered; Hijri date named (`10 Rajab 1448 AH`).

- **Phase 2c-3 change (moon phase disc + header place name; not yet built or
  seen on hardware).** Files: `components/ui_lvgl/src/ui_prayer_face.c`,
  `components/ui_lvgl/include/ui_prayer_face.h`,
  `components/ui_lvgl/src/lvgl_port.c`, this document. No `REQUIRES` change.
  - **Moon disc replaces the lv_arc ring.** At 86% the ring read as a thin
    sliver. The dial is now ONE plain transparent 50x50 box at the same
    y (`FACE_MOON_TOP`), painted by `face_moon_draw()` on `LV_EVENT_DRAW_MAIN`
    -- the same custom-draw pattern as the solar arc strip (`face_arc_draw()`),
    no canvas, no mask, no image, no new font. It draws the SVG's own fills
    (`#16203A` disc with the 1 px `#2C3C60` rim, via the existing
    `face_arc_disc()` helper) and then the lit `#E8F0FF` region row by row:
    for scanline `dy` (`u = dy / r`, `f = sqrt(1 - u^2)`, `r = 21` = the spec's
    27 in a 64 viewBox scaled to the 50 px dial) the limb is `r * f` and the
    terminator is `sgn * a * f` from the centre with `a = |2k - 1| * r`
    (`|cos(theta)|`; `k` = illuminated fraction, `theta = 2 pi age / syn`) and
    `sgn = +1` while `k <= 0.5` (bulges towards the lit side: crescent) and
    `-1` while `k > 0.5` (bulges away: gibbous). `k = 0.5` gives the straight
    diameter; `k = 1` gives the full row. Side rule: **waxing (age < syn/2) is
    lit on the right, waning on the left** (`[cx + xoff, cx + limb]` vs
    `[cx - limb, cx - xoff]`). A lit circle with a bg-coloured ellipse punched
    out is NOT this shape (it leaves a sliver on both limbs at every phase).
    Exact for crescent, quarter, gibbous and full; 43 one-pixel `lv_draw_rect`
    calls on the stack when the object is invalidated; `face_moon_update()`
    sets `s_moon_k` / `s_moon_wax` and calls `lv_obj_invalidate()`, so the
    per-tick cost and the lv_mem delta are ~0 (`lv_arc` -> plain box is one
    widget of the same count, no new object, no new label; the only lv_mem
    change is the one-shot `lv_obj_add_event_cb` at init, same as the arc
    strip's). The `"Moon: NN%"` gold line, the phase name, the `"Day n of 29"`
    line and the strip height are unchanged. `LV_USE_ARC` is no longer required
    by this file (the `#if !LV_USE_ARC` `#error` is removed; the Kconfig
    default stays on, no `sdkconfig.defaults` edit). Deviation: the spec's
    drop-shadow glow and three crater circles are omitted.
  - **Header place name.** The header is "ChronoLink <place>": a new label
    (`s_place`, Montserrat 8, `#93A6C4` = `--muted`, `.p-head` size per
    tools/face1.html:106-110) 7 px after the brand, filled by the new
    `ui_prayer_face_update_place(const char *place)` from `lvgl_port.c`'s
    existing 10 s `svc_config_get()` read with `cfg.location_name` (the full
    field, **verbatim**: the spec's `split(',')[0]` and CSS `uppercase` are
    NOT done in the view). Created EMPTY and HIDDEN; NULL or `""` hides it
    (never a blank or `"--"`). Slot: `sun_up_x = 480 - (11 + date_w + 8 +
    sun_dn_w + 7 + sun_up_w) = 256`, `place_x = 11 + brand_w + 7 = 65`,
    `slot = 184 px` (~) -- brand 47, date 88, sun lines 55 + 55 from the
    shipped font data; `LV_LABEL_LONG_CLIP` at that width, the exact runtime
    pair is logged at init (`place=<w>/<slot>`). The sunrise / sunset lines and
    the Gregorian date do not move (right-aligned). The Zawal pill now follows
    the brand + place group (`face_header_pill_place()`) and is clamped to the
    slot's end. "Horsham, UK" at M8 is ~54 px, so the preset fits untouched.
  - **Cross-checks.** (a) The spec's Hijri crescent is an inline SVG
    (`.moon-i`, 11x11 gold), not a glyph; the shipped Montserrat subsets hold
    no crescent codepoint (`U+263D`, `U+263E`, `U+1F319` all absent -- the
    sparse cmap lists only ASCII + the FontAwesome offsets), so the mark is
    **skipped** (no new font, no drawn glyph added). (b) The `tabular hijri .
    adjustment 0 d` micro-line stays **omitted** (deviation 2; the face now
    does receive the offset -- see Phase 2c-4 below -- but only as the gate of
    the offset-0 consistency check, not as a rendered field).

- **Phase 2c-4 change (solar-panel polish: fixed clock/pill slots, astro-source
  Iftar, Hijri roll at sunset, rig-only sighting offset).** Files:
  `components/ui_lvgl/src/ui_prayer_face.c`,
  `components/ui_lvgl/include/ui_prayer_face.h`,
  `components/ui_lvgl/src/lvgl_port.c`, this document. No `REQUIRES` change.
  **Not yet built or seen on hardware.**
  - **Fixed slots, clock (deviation 9).** The three clock labels are sized and
    placed ONCE at init (`face_clock_measure()` -> `face_clock_layout()`), and
    then only their text changes: the 5 Hz clock poll never re-measures or
    re-aligns. Measured with `lv_txt_get_size()` over every string the
    formatter can produce (every hour 1..12 x 00..59, the placeholder, every
    second 00..59, both meridiems) with the shipped Montserrat and kerning on:
    **HH:MM 105 px** (widest `"10:00"`, narrowest `"1:11"` at 54 -> 51 px of
    travel inside the slot; the formatter drops `%I`'s leading zero, so the
    single-digit hours are legal and narrower than `"11:11"` at 69), **SS
    27 px** (narrowest 14), **AP 23 px** (AM and PM both 23). Placement:
    x = 11 / 121 / 154, ending at **x = 177**, **138 px clear** of the moon
    block at x = 315. Each label gets its slot as width, its own `line_height`
    as height, `LV_TEXT_ALIGN_LEFT` and `LV_LABEL_LONG_CLIP`; both dimensions
    are explicit so `lv_obj_refresh_self_size()` returns early
    (`lv_obj_pos.c:621-623`) and a text change never marks the screen dirty
    for re-layout, and CLIP sets the label's `expand` flag
    (`lv_label.c:205-206`) so the text is measured unwrapped instead of
    wrapped at the slot width (the box is the style width,
    `lv_obj_pos.c:99-100`; a glyph past the slot is clipped by the object's
    own coords, `lv_refr.c:140-145`). One init log: `clock plan: slots HH:MM
    %d (narrowest %d, travel %d), SS %d (narrowest %d), AP %d -> x %d..%d,
    %d px clear of the moon block at x=%d`, plus an `ESP_LOGW` if the slots
    ever reach the moon block. The deviation header's earlier "36 px" figure
    (105 - 69, i.e. measured against `"11:11"`) is corrected to **51 px** in
    the header and in the clock-block comment.
  - **Fixed slots, status pill (deviations 9 and 11).** Badge slot = the
    widest badge word (`"ELAPSED"` 39 px at M8) + 2 x 6 px pad + 2 x 0 border
    = **51 px**; status slot = the widest of the five strings
    `face_pill_measure()` builds (the four sentences `face_status_compute()`
    can produce -- ELAPSED has two forms, and NEXT and IQAMAH now draw the
    same one -- plus the placeholder) at M12 with the recolor markup parsed
    (`LV_TEXT_FLAG_RECOLOR`): the idle placeholder `"Waiting for prayer
    times"` = **146 px**; the state sentences measure `"#F5B041 Maghrib#
    #93A6C4 in# #F8FAFC 00:00:00#"` 121, `"... • just started#"` 128,
    `"... • 12h 59m#"` 109, `"#FF8FC0 No prayer# #93A6C4 for# #F8FAFC 59m#"`
    110 (and the sub-minute countdown `"#F5B041 Maghrib# #F8FAFC now#"` 79 --
    `"<prayer> now"`, no `in`). Pill = 2 x 1
    border + 2 x 8 pad + 51 + 6 gap + 146 = **221 x 21 px** (M12 line height
    15 + 2 x 2 pad + 2 x 1 border) inside the 22 px `FACE_SENS_H` row.
    `FACE_PILL_PAD_V` 3 -> 2, `FACE_PILL_BORDER_W` 1. The pill keeps
    `LV_SIZE_CONTENT` height but both children are explicitly sized (badge 51
    x M8 line 10 + 2 x 2 pad, status 146 x M12 line 15), so the pill's height
    is constant too and the speaker glyph and the lamp dot hold one x for the
    whole boot. Badge text is centred, the status text left-aligned, so the
    air a short sentence leaves collects at the pill's right end, never
    between the labels. One init log: `sensor row plan: badge slot %d, status
    slot %d -> pill %d x %d in a %d px row; worst row %d of %d px (chips
    %d+%d, pill %d, speaker %d, lamp %d)` -- worst case 85 + 6 + 69 + 6 + 221
    + 6 + 18 + 6 + 12 = **429 of 458 px** (29 px spare), with an `ESP_LOGW`
    when the row overflows, when the pill is taller than the row, or when the
    pill's width passes `FACE_CONTENT_W - 6 - speaker` (the clamp that keeps
    its right edge at speaker x - 6; the fixed slots are never clipped to
    make room).
    - **Amendment (2026-12-21, from the glass):** the first on-glass run showed
      the sentence whole and unclipped but the **badge's left edge reading as
      cut**, and the owner ruled that the status word belongs only in the
      badge. Two changes: (a) deviation 11 -- the sentence drops the word the
      badge already carries, so the four sentences are `"Maghrib in
      00:00:00"` (NEXT and IQAMAH), `"Maghrib • 12h 59m"` / `"Maghrib • just
      started"` (ELAPSED) and `"No prayer for 59m"` (ZAWAL, unchanged); the
      spec's `"Next %s in %s"` (:1065/:1242), `"%s iqamah in %s"`
      (:1063/:1231) and `"<dur> elapsed"` (:904/:1234) are not reproduced.
      (b) `FACE_BADGE_PAD_H` 5 -> 6 with the badge's border term spelled out
      (`FACE_BADGE_BORDER_W` 0 -- `.p-badge` has no border, the fill is the
      box), so `badge_w = 39 + 12 + 0 = 51` and the pill's 8 px left pad keeps
      that box edge clear of the pill's own 1 px border. Measured with the
      same LVGL font tables (advance + kern replica validated 11/11 against
      the compiled harness): badge 51, status 146, pill 221 x 21, worst row
      429/458.
  - **Footer Iftar is the astronomical sunset.** `face_apply_times()` writes
    the footer from `s_times.sunset_sec`, not `maghrib_sec` (the adhan prayer:
    committee rule / `maghrib_angle` / adhan offset / an uploaded timetable's
    maghrib, none of which move `sunset_sec`) and not `iftar_sec` (a timetable
    OVERRIDE of the same instant). `sunset_sec` is the same value the header's
    sun-down glyph prints, so the header and the footer cannot disagree.
    Logged once per snapshot: `iftar footer: sunset_sec=%lu ("%s",
    astronomical) iftar_sec=%lu =sunset| (override) maghrib_sec=%lu =sunset|
    (adhan)` (the suffix compares each field against `sunset_sec`).
  - **Hijri line rolls at sunset, not at civil midnight (deviation 10).** The
    snapshot's `hijri_*` fields are the conversion of the CIVIL date, and the
    Islamic day turns at ghurub. `lvgl_port.c` now pushes TWO precomputed
    Islamic days for the local date through the new
    `ui_prayer_face_update_hijri(&today, &after_sunset)`: `today` =
    `svc_config_get_hijri_date()` on the local date, `after_sunset` = the same
    conversion on the local date + 1 (built by `timegm()` at 12:00 UTC,
    +86 400 s, `gmtime_r()` -- noon is 12 h from either midnight and
    `timegm()` applies no POSIX TZ or DST rule, as in `svc_time.c`). The face
    renders and caches both strings once per push (`"<day> <month> <year>
    AH"`, year and "AH" in gold; the short month name, the full name when the
    short one is empty, the numeric `d/m/y AH` when both are, logged once; an
    invalid variant renders `--- --- ---- AH`, never a partial date) and then,
    on every 5 Hz clock poll, selects on the snapshot's **astronomical**
    `sunset_sec`: `s_now_tod >= sunset_sec` -> after-sunset variant. Per-tick
    cost is one compare plus `face_set_text()`'s `strcmp`; the swap lands
    within one 200 ms poll of the boundary. With no usable `sunset_sec` the
    face falls back to turning on the CIVIL date (`s_now_ymd >
    s_hijri_fb_ymd`, latched in `s_hijri_civil_turned` so the label turns
    once, logged once). `face_apply_times()` no longer writes the Hijri label
    (single writer: `face_hijri_apply()`); `ui_prayer_face_update_prayers()`
    now only supplies the roll boundary and the consistency check below. The
    moon block is unchanged and independent of the offset.
  - **Rig-only sighting offset, display only.** New
    `ui_prayer_face_set_hijri_offset(int8_t)`, called by `lvgl_port.c` on the
    same 10 s `svc_config_get()` poll with `cfg.hijri_offset_days` (clamped to
    -3..+3, the range `svc_config_set_hijri_offset()` enforces, logged once;
    an unchanged value is a no-op). The offset is NOT applied to the date
    here: it is already inside both pushed days
    (`svc_config_get_hijri_date()` does `jd += offset_days` itself). The face
    holds it for one thing -- the offset-0 consistency check: at offset 0 the
    snapshot's `hijri_year/month/day` and the first pushed variant are the
    same conversion of the same local date, so a disagreement is a real one
    and is logged once (`hijri skew at offset 0: ...`), the pushed variant
    staying on the glass; at a non-zero offset the two sides can differ
    legitimately (the prayer snapshot lags a `svc_config` edit), so the check
    is skipped. The `"tabular hijri . sighting +0 d"` micro-line stays
    **omitted** (deviation 2 reworded: the offset is known now, but it is a
    check gate, not a rendered field).
  - **`lvgl_port.c`: the config poll is no longer pin-gated.** The 10 s
    `svc_config_get()` block (adhan mute, header place name, Hijri pair and
    offset) was inside `#if (PDL_PIN_I2S_DOUT >= 0)`; only `have_audio` /
    `audio_muted` are now gated, so the place label and the Hijri line work on
    every LVGL board. The new `lvgl_feed_hijri()` is **edge-triggered** on
    (local ymd, `hijri_offset_days`, `hijri_calc_method`) plus a `pushed_real`
    flag: a 10 s poll that saw nothing move costs three comparisons and
    returns; the conversions and the renders run only when one of them
    differs. Trust is the clock feed's test (`svc_time_get_snapshot()` ==
    `ESP_OK` && `valid` && `!rtc_untrusted`); without it an invalid pair is
    pushed so the label returns to the placeholder instead of keeping a stale
    date. Every failure path (failed read, `timegm`/`gmtime_r`, a refused face
    call) returns WITHOUT latching, so the next 10 s tick retries.
    `#include <string.h>` / `<time.h>` added; no `REQUIRES` change, no
    `sdkconfig.defaults` change.
  - **`face_abort()` unchanged on purpose.** It clears the widget handles only
    (its existing contract). The value / cache statics -- including the newer
    `s_clock_*_slot` / `_min` / `s_clock_end_x`, `s_hijri_pair_set`,
    `s_hijri_shown`, `s_hijri_offset_set`, `s_hijri_fb_ymd`,
    `s_hijri_civil_turned`, `s_pill_w` / `s_badge_slot_w` / `s_status_slot_w`,
    `s_meals_logged` (was `s_iftar_logged`; renamed 2026-12-27) and the Hijri
    log flags -- keep their initialisers. There
    is no second init path (`ui_prayer_face_init()` returns
    `ESP_ERR_INVALID_STATE` once built, and `lvgl_build_face()` runs once; a
    `false` result leaves the face dark for the boot), so resetting only the
    new statics would imply a full reset next to the ~30 older ones it already
    leaves alone.
  - **Verification state: BUILT AND PARTLY ON GLASS (2026-12-21).**
    `pio run -e single_mcu_rig` and `-e single_mcu` both clean, no warnings
    from the changed files.
    - **Rig size:** **1,666,493 flash / 96,668 RAM** (+5,108 / +316 vs the
      pre-branch 1,661,385 / 96,352). The original 1,666,393 measurement
      predated commit `540852c` (pill de-duplication), which added ~100 B of
      rodata; RAM is unchanged.
    - **V4 size:** **1,324,253 flash / 61,004 RAM** -- RAM byte-identical, and
      `nm` on `.pio\build\single_mcu\firmware.elf` is EMPTY for
      `\blv_|dm_refuse|ui_prayer_face|ui_face_` (the gate holds). The +176 B
      flash is the `git describe` version string
      (`lvgl-p2d-solar-panel-1-g6b4788d`), not code.
    - **LVGL heap after the face is built:** free 15,484 B, biggest free block
      15,364 B, used 53%, 380 allocations (-248 B vs the pre-branch run).
    - **Clock plan (init log):** slots HH:MM **105** / SS **27** / AP **23**,
      x **11..177**, **138 px** clear of the moon block at x=315.
    - **Sensor row plan (init log, first run):** pill **243 x 21** in the
      22 px `FACE_SENS_H` row; badge slot **49**, status slot **170**; worst
      row **451 of 458 px**. Superseded the same day by the badge/sentence
      fix: badge **51**, status **146**, pill **221 x 21**, worst row **429**
      -- see the amendment above (the init log prints these on the next run).
    - **Iftar source (footer log):** `iftar_sec` = `sunset_sec` = **57420**
      (3:57 PM astronomical); `maghrib_sec` **57600** (4:00 PM) -- the 180 s
      committee margin stays on the card only, as designed.
    - **Hijri pair:** precomputed civil `"11 Rajab 1448 AH"`, after-sunset
      `"12 Rajab"`; `hijri_offset_days` +0, display-only (no double-apply --
      `svc_config_get_hijri_date()` already carries it); the civil-date
      fallback logs once when `sunset_sec` is unusable.
    - **Card fit margins:** 24 / 43 / 11 px, unchanged.
    - **On glass:** the NEXT pill is whole and the sentence is unclipped, but
      the **badge's left edge read as cut** -- badge internal padding raised
      5 -> 6 px each side and its border term made explicit
      (`FACE_BADGE_BORDER_W` 0), so the badge box is now 51 px (39 text + 12
      pad) and the pill 221 x 21, worst row 429/458; the sentence also drops
      the word the badge carries (deviation 11). Rest of the face as planned:
      place `"Horsham, UK"`, moon 93% waxing gibbous lit on the right, Hijri
      `11 Rajab` at 00:46 local.
    - **Pending observation (not a failure):** the ELAPSED pill's bottom edge,
      the 12:59 -> 1:00 hour transition (the 51 px travel inside the HH:MM
      slot) and the 15:57 sunset roll were not yet seen on the glass.
  - **Amendment (2026-12-27, branch `feat/ui-prayer-face-refinements`):** the
    pill is now budget-sized (status slot **169**, pill **244 x 21**, worst row
    **452 of 458**, pill left edge ~23 px further left), the countdown's last
    60 s read `"<prayer> Now"`, the footer's Sehri end prints `fajr_sec`
    (deviation 12, `docs/prayer-times-model.md` §2.2) and the zawal band's
    opening time is a magenta caption under the arc. `s_iftar_logged` is
    renamed `s_meals_logged`. See the "Prayer face refinements" section below;
    the 221 / 146 / 429 figures above are that PR's history. **Follow-up
    (2026-12-28, same branch):** on the glass items 2/3/4 were correct, but the
    pill's left 23 px were clipped by its right-hand group (LVGL 8.3
    `calc_content_width()` cannot grow a `LV_SIZE_CONTENT` flex box pinned to
    the right edge); the group's width is now computed explicitly
    (`face_sens_group_size()`) and logged as computed vs measured. Not yet on
    the glass.

### Software volume moved into the audio HAL (2026-12-22, branch `feat/audio-output-hal`)

The adhan volume ceiling is now a **board fact owned by the MAX98357A driver**
instead of a constant inside `svc_audio` (design rev 6,
`docs/audio-adhan-design.md` §3.1; AMEND-1 applied).

- **`chronolink_hal/src/hal_audio_max98357a.c`** — `AUDIO_VOLUME_MAX_Q15` is
  derived from `PDL_AUDIO_GAIN_DB` (the schematic fact that also selects the
  SD_MODE strap): 12 dB strap (shipped V4, JP1 1-2) -> **19074** (-4.7 dBFS),
  15 dB strap (JP1 2-3) -> **13503** (-7.7 dBFS); a strap with no row is an
  `#error`, so the ceiling cannot drift from the fitted resistor.
  `HAL_Audio_SetVolume(0..100)` clamps to 100 and stores
  `percent * AUDIO_VOLUME_MAX_Q15 / 100` — state only, no I2S call, valid
  before or after `HAL_Audio_Init()`, and `HAL_Audio_Init()` re-arms the
  multiplier to the ceiling so a playback never inherits the previous level.
  `HAL_Audio_ApplyVolume(pcm, samples)` scales a mono buffer **in place** as
  `((int32_t)sample * q15 + 16384) >> 15` — no second buffer anywhere, no clamp
  and no per-sample branch (the multiplier is always < 32768), and `s` / `-s`
  stay within one count. Both sit behind the same
  `#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0` guard as the
  SD_MODE state (never a bare `#if`: an undefined macro would read `0 >= 0`,
  i.e. true), so the ES3C40P
  rig (pin `-1`) has no strap to derive a ceiling from and keeps honest
  `HAL_ERR_DEV` stubs (buffer byte-identical).
- **`hil`** — `audio_api.h` / `audio_api.c` gain `audio_set_volume()` and
  `audio_apply_volume()` (`bool` pass-throughs, like the rest of the adapter).
  *(2026-12-24: `audio_apply_volume()` is deleted -- `audio_play_pcm()` carries
  the volume; see the `refactor/audio-volume-into-play` section below.)*
- **`svc_audio.c`** — its own `AUDIO_VOLUME_MAX_Q15` constant and per-sample
  multiply are gone. It calls `audio_set_volume()` once per playback (step 6b,
  right after `audio_init()`, H3 sampling point unchanged) and
  `audio_apply_volume()` once per decoded buffer before `audio_play_pcm()`. A
  false from the setter is a DEBUG note, not a failure class: the adhan still
  plays, unattenuated. *(2026-12-24: the per-buffer apply call is gone with the
  verb -- the loop is downmix -> SHORT cap -> `audio_play_pcm()` -- and a failed
  volume step is now a REFUSAL, not unattenuated playback; see the
  `refactor/audio-volume-into-play` section below.)*
- **`svc_config.h`** — comment only: the `adhan_volume` comment still said the
  HAL reports `HAL_ERR_DEV` from `HAL_Audio_SetVolume()` and that `svc_audio`
  scales itself. Getter/setter semantics (0..100, clamped) unchanged.
- **New host suite `hal_audio_host_tests/`** — `make -C hal_audio_host_tests
  test` -> **73 checks, 0 failures** at that point (96 after the output-order
  tests added later the same day). The real driver is compiled three times:
  shipped 12 dB (`-DBOARD_V4`), 15 dB (`-include
  stubs/gain15/gain_override_15db.h`) and the amplifier-less rig
  (`-DBOARD_ES3C40P_RIG`). Covers the ceiling per board, Init re-arming it, the
  percent -> Q15 mapping (0 % exactly zero, monotone, 100 % = the ceiling,
  101/200/255 clamped), the multiply against a `floor(x*g/32768 + 0.5)` double
  oracle on edges and 3000 random samples, negative symmetry, guard samples
  around the in-place batch, null / zero-length arguments, and the rig stub's
  byte-identical buffer. CI job `hal-audio-host-tests` (path filters for the
  suite, `hal_audio_max98357a.c`, `hal_audio.h` and the three pin headers).
- **Not changed:** `svc_audio` task/stack/queue, the decode loop's bounds, the
  MAX98357A I2S clock, and the resident RAM figures (the scale is in place).
- **Hardware verification pending:** audible level at 100 / 50 / 0 % on the V4
  board (`software volume 100 % -> Q15 19074 of ceiling 19074` in the log), no
  clipping at 100 %, and the clamp line for a stored value above 100.

### Audio output bring-up/teardown order moved into the driver (2026-12-22, branch `feat/audio-backend-selector`)

The MAX98357A bring-up/teardown sequence belongs with the driver that owns the
part, not with `svc_audio`, so it now lives there. Additive only: every existing `HAL_Audio_*` symbol is
unchanged (`audio_test.c` and `hal_audio_host_tests` still link them).

- **`chronolink_hal/src/hal_audio_max98357a.c`** — new
  `HAL_Audio_OutputStart()` (existing `HAL_Audio_AmpSetEnabled(true)` — which
  blocks through the 10 ms tON guard — then existing `HAL_Audio_Init()`) and
  `HAL_Audio_OutputStop()` (existing `amp_release()`, then existing
  `HAL_Audio_Deinit()`). The reason is cited where it is enforced: tON
  7-7.5 ms (datasheet EC table), so the amp is enabled and settled BEFORE the
  first sample (its attack would otherwise be truncated), and the amp is off
  before the clocks stop -- our conservative order; at our BCLK (1.4112 MHz)
  the datasheet's click-and-pop section says clock/SD_MODE sequencing does not
  affect click-and-pop ("clocks must not precede enable" is the 256 kHz BCLK
  mode, which we do not use). A failed `Init` unwinds the amplifier inside the
  driver. On a board with `PDL_PIN_AUDIO_SD_MODE < 0` (ES3C40P rig)
  `OutputStart` fails `HAL_ERR_DEV` and does not touch I2S: that build has no
  audio output path this backend can drive (the sentinel pin, the ES8311 codec
  has no driver here, MCLK is not in the pin table), so `svc_audio` publishes
  `EVENT_AUDIO_ERROR` (HAL_INIT) and skips the adhan exactly as before this PR.
  **INTERIM** until `PDL_AUDIO_BACKEND_*` selects a backend per board — no
  board `#if` added in `svc_audio`.
- **`hil`** — `audio_api.h` / `audio_api.c` forward `audio_output_start()` /
  `audio_output_stop()`.
- **`svc_audio.c`** — the amp-enable + `audio_init()` pair and the amp-disable
  + `audio_deinit()` pair are replaced by those two calls. Step 6b
  (`audio_set_volume()`), `silence_flush()` and the `publish_error` stage/code
  (`SVC_AUDIO_STAGE_HAL_INIT` / `SVC_AUDIO_ERR_INIT`) are unchanged; the two old
  failure paths (3a' amp enable failed, 3a init failed) are one now, with the
  amplifier unwound inside the driver and only `dec_close()` + `fclose()` left
  for the service to run.
- **Host suite `hal_audio_host_tests/`** — `make -C hal_audio_host_tests test`
  -> **96 checks, 0 failures** (73 before). Three new tests, read off the
  doubles' new call-order log: `test_output_start_amp_before_clocks()`,
  `test_output_stop_amp_before_channel()`,
  `test_rig_output_start_fails_without_output_path()` (the rig start is refused
  `HAL_ERR_DEV` and the I2S/GPIO seam records no call at all).
- **Pending bench:** the adhan still sounds (the host tests cover the order,
  not the amplifier).

### Audio I2S plumbing split out of the MAX98357A driver (2026-12-23, branch `feat/audio-i2s-split`)

The generic half of the I2S TX channel moved out of `hal_audio_max98357a.c`
into a new board-agnostic unit inside the same component. **No behaviour
change:** the nine public `HAL_Audio_*` symbols, their signatures and
the serial log lines are byte-identical, and `svc_audio`, the HIL and
`audio_test` are untouched. The one API difference is the new
`mclk_pin` field in `hal_audio_i2s_cfg_t` (internal header), which the
MAX98357A driver fills with `I2S_GPIO_UNUSED` — the value the helper used to
hardcode.

- **New `chronolink_hal/include/hal_audio_i2s.h` + `src/hal_audio_i2s.c`** — the
  channel (`I2S_NUM_0`, master, `auto_clear`, 16-bit Philips mono, MCLK from
  the caller), `HAL_AUDIO_CHUNK_SAMPLES` 1024, the 1000 ms
  per-chunk write timeout (`HAL_AUDIO_WRITE_TIMEOUT_MS`), the cooperative stop
  flag, and the two clock-order rules (`i2s_channel_disable()` before
  `i2s_del_channel()`; one `i2s_channel_enable()` so BCLK and LRCLK start
  together). API: `hal_audio_i2s_start(cfg)` / `_write()` / `_request_stop()` /
  `_stop()` / `_state()`. It includes **no board header**, holds no chip logic
  (the only chip name in it is the datasheet citation for the two clock-order
  rules), has no `#if BOARD_*`, takes the four pin fields (`mclk_pin`,
  `bclk_pin`, `ws_pin`, `dout_pin`) and the sample rate from
  `hal_audio_i2s_cfg_t`, and is internal to the component (the public contract is
  still `hal_audio.h`). `HAL_AUDIO_I2S_HANDLE_STUCK` makes a handle that
  `i2s_del_channel()` refused to free a refusal (`HAL_ERR_INIT`) instead of a
  leak.
- **`chronolink_hal/src/hal_audio_max98357a.c`** — keeps everything that is the
  part's: the SD_MODE gate and its `-1` guard, the 10 ms tON guard, the
  `AUDIO_VOLUME_MAX_Q15` ceiling table, `SetVolume`/`ApplyVolume`, the 44.1 kHz
  rate (`HAL_AUDIO_MAX98357A_RATE_HZ`), and the `OutputStart`/`OutputStop`
  order. It now builds `hal_audio_i2s_cfg_t` from `PDL_PIN_I2S_*` plus
  `.mclk_pin = I2S_GPIO_UNUSED` (MAX98357A has no MCLK pin and derives its clock
  from BCLK -- a chip fact, so the driver states it and includes
  `driver/i2s_std.h` for the macro instead of the helper defaulting it; the
  ES8311 needs a real MCLK on GPIO4) and branches
  on `hal_audio_i2s_state()`; the retained-handle refusal still happens before
  the amplifier is enabled, so the rig's `OutputStart` still fails `HAL_ERR_DEV`
  and touches no I2S.
- **`chronolink_hal/CMakeLists.txt`** — `src/hal_audio_i2s.c` added.
- **Host suite `hal_audio_host_tests/`** — the Makefile compiles
  `hal_audio_i2s.c` **once** with no board flag and links it next to the three
  driver copies (the firmware shape). `make -C hal_audio_host_tests test` ->
  **109 checks, 0 failures** (96 before the split + 13 new: V4 Init passes
  `MCLK = I2S_GPIO_UNUSED`, `din` unused, and a direct
  `hal_audio_i2s_start()` with `mclk_pin = 4` seen as 4 at the seam -- the
  check that fails if the helper ever hardcodes MCLK again).
- **Docs:** new "Audio I2S plumbing" subsection in `hal.md` (with the
  constraint -> enforcement mapping: LRCLK prohibition and LRCLK-start timing in
  the helper, tON and the ramp-down in the chip driver), §6 Audio row,
  `Architecture.md` layer 2 row plus a note that the helper is HAL-internal and
  not a layer, `ROADMAP.md` Phase 3 follow-ups (A backend selector, B ES8311 on
  this helper, C rig `PDL_PIN_AUDIO_AMP_EN` cleanup, plus the open ES8311
  volume-interface question), `boards.md` host-suite description, and the
  comment-only `svc_audio.c` / `audio_test.c` references.
- **Build (measured 2026-12-23, human):** `pio run -e single_mcu` -> V4 **61 020 B
  RAM / 1 324 629 B flash**; `pio run -e single_mcu_rig` -> ES3C40P rig
  **96 636 B RAM / 1 653 201 B flash**. Baseline before the split: V4 61 020 /
  1 324 569, rig 96 668 / 1 651 945, so V4 **RAM is byte-identical** (+60 B flash)
  and the rig **RAM is -32 B** (+1 256 B flash). That -32 B is link layout, not
  source state: the split adds one 4-byte `TAG` pointer per file (absorbed by
  padding on V4), and the rig's static set is a strict subset of V4's, so a
  *decrease* cannot be new state. V4 `nm` gate re-checked: no LVGL symbol, no
  `dm_refuse` (empty). Host suite **109 checks / 0 failures**. (The `45 916 /
  1 225 617` figures at `STATUS.md:312` are from an earlier phase and are not the
  baseline for this change.)
- **CI path filter gap closed:** `.github/workflows/host-tests.yml` now lists
  `components/chronolink_hal/src/hal_audio_i2s.c` and
  `components/chronolink_hal/include/hal_audio_i2s.h` in both `paths:` lists
  (pull_request and push) next to `hal_audio_max98357a.c`, so a PR touching only
  the helper runs `hal-audio-host-tests`.
- **Bench:** unchanged from the 2026-12-22 entry — the adhan still sounds, and
  the audible level at 100 / 50 / 0 % is still a bench item.

### Audio ops vtable + per-board backend selector (2026-12-23, branch `feat/audio-ops-vtable`)

The audio HAL now dispatches through a const verb table and the MAX98357A
driver is V4-only hardware. **V4 behaviour unchanged**: the nine public
`HAL_Audio_*` symbols, their signatures and the serial log lines of the V4 path
are unchanged, and `svc_audio` is untouched.

- **`hal_audio.h`** — coarse contract `hal_audio_ops_t` (`name`,
  `output_start`, `output_stop`, `play`, `set_volume`, `apply_volume`; a `stop`
  slot was listed here at first and removed later on the same branch, see the
  correction below; `apply_volume` followed it out on 2026-12-24, so the table
  is **four** verbs today -- see `refactor/audio-volume-into-play` below) plus
  `const hal_audio_ops_t *hal_audio_get_ops(void)`.
  `HAL_Audio_Init()`, `HAL_Audio_Deinit()` and `HAL_Audio_AmpSetEnabled()` are
  deliberately NOT verbs: they are the driver's bring-up contract and stay
  public HAL functions. The backend tables are selector-internal (declared in
  `hal_audio_selector.c` only). The contract paragraphs that said INTERIM
  "until `PDL_AUDIO_BACKEND_*`" now describe the landed rule.
- **New `chronolink_hal/src/hal_audio_selector.c`** — the only file that names a
  backend table. `#if (defined(PDL_AUDIO_BACKEND_MAX98357A) +
  defined(PDL_AUDIO_BACKEND_NONE)) != 1` -> `#error "exactly one
  PDL_AUDIO_BACKEND_* must be defined"`; one extern and one `#elif` branch per
  backend. There is no ES8311 branch -- that driver does not exist yet.
- **`hal_audio_max98357a.c`** — board header included first, then the whole file
  behind `#if defined(PDL_AUDIO_BACKEND_MAX98357A)`; the `#else` is one harmless
  `typedef` so the TU is not empty. The ops table (`hal_audio_max98357a_ops`)
  points straight at the public `HAL_Audio_*` symbols (no thunks). The internal
  `PDL_PIN_AUDIO_SD_MODE >= 0` guards stay (a board could strap SD_MODE to VDD);
  their `#else` branches now read "MAX98357A selected but SD_MODE not under
  firmware control" / "SD_MODE tied to VDD", and the ES8311 / MCLK / INTERIM
  wording is gone.
- **New `chronolink_hal/src/hal_audio_none.c`** — `.name = "NONE"`:
  `output_start()` logs one `W` and returns `HAL_ERR_DEV`; every other verb
  returns `HAL_ERR_DEV` silently; no statics, no one-shot flag. It exports the
  table and nothing else -- the three `HAL_Audio_*` stubs it briefly carried
  went away with the dead HIL wrappers (correction below).
- **Board headers** — `pdl_pins_v4.h`: `PDL_AUDIO_BACKEND_MAX98357A 1`;
  `pdl_pins_es3c40p.h`: `PDL_AUDIO_BACKEND_NONE 1` (never the other one as `0`).
- **HIL `audio_api.c`** — the per-board verbs call
  `hal_audio_get_ops()->verb()` directly: no cached copy, no `s_ops` static, no
  NULL check. Positive evidence: `audio_api.c.o` defines 7 `T` verbs plus one
  `b`, `s_is_playing` (`audio_api.c:34`, 1 B, V4 `0x3fcac870`); the only other
  file-scope static is `TAG` (`:33`), which folds to a flash string and has no
  symbol -- there is no ops-pointer object in the TU. `s_is_playing` is
  pre-existing, not added by this branch: every pre-branch build
  (`single_mcu_test` / `single_mcu_debug` 2026-12-15, `single_mcu_rig_test`
  2026-12-17, `single_mcu_rig_debug` 2026-12-19) carries the same 1 B
  `b s_is_playing` from `audio_api.c.o`; the constraint itself is the
  `docs/hal.md` "Getter" row. The
  `s_ops` that `nm firmware.elf` prints (`0x3fcabe08`, 4 B) is
  `hal_display.c.o`'s display-router pointer (`.bss.s_ops`), another TU.
- **`audio_test.c`** — goes through the HIL (`audio_output_start()`,
  `audio_play_pcm()`) instead of `HAL_Audio_*`, so it runs on any backend and
  fails honestly on NONE; `audio_test/CMakeLists.txt` gains `hil` in `REQUIRES`.
- **`chronolink_hal/CMakeLists.txt`** — `hal_audio_selector.c` and
  `hal_audio_none.c` added (needs a clean build, docs/boards.md).
- **Host suite `hal_audio_host_tests/` — retargeted; `make -C
  hal_audio_host_tests test` -> 120 checks, 0 failures** (109 - 18 deleted
  MAX98357A-on-rig-pins checks + 36 new; the correction below removes 7 more;
  138 after the 2026-12-24 volume-into-play change).
  `driver_rig.c` now includes `hal_audio_none.c`; the rig tests drive
  `hal_audio_none_ops` DIRECTLY (there is one selector object in the binary,
  built for V4 -- a second would define `hal_audio_get_ops` twice). Deleted:
  `test_rig_has_no_volume_path` (10 checks) and
  `test_rig_output_start_fails_without_output_path` (8). New:
  `test_none_backend_verbs_are_honest_failures` (now 14),
  `test_v4_selector_dispatches_to_the_driver` (now 15: non-NULL, named
  `MAX98357A`, five pointer-identity checks against the public symbols, then
  table/direct agreement). `driver_v4_gain15.c` also renames
  `hal_audio_max98357a_ops`; the gain override still sees the backend macro
  because it pulls the real dispatcher in before the file gate.
- **CI:** `hal_audio_selector.c` and `hal_audio_none.c` added to both `paths:`
  lists of `hal-audio-host-tests`.
- **Correction, same branch (2026-12-23) — dead HIL wrappers + dead `stop`
  verb.** `audio_init()`, `audio_deinit()` and `audio_amp_set_enabled()` had
  **zero callers** anywhere in `components/*/src|include` and `main/*.c`
  (`svc_audio` drives `audio_output_start()` / `audio_output_stop()`), so they
  were deleted from `audio_api.c` and `audio_api.h`, and the three `HAL_ERR_DEV`
  stubs in `hal_audio_none.c` that existed only to link them were deleted too.
  `HAL_Audio_Init` / `_Deinit` / `_AmpSetEnabled` stay public HAL functions
  (V4 host suite links them directly; `HAL_Audio_Stop()` likewise). The `stop`
  verb was removed from `hal_audio_ops_t` **and** both tables (`.stop =
  HAL_Audio_Stop` in `hal_audio_max98357a_ops`, `none_stop` in
  `hal_audio_none_ops`) -- nothing called it. Host-delta: deleted
  `test_none_hal_entry_points_are_honest_stubs` (5 checks) and the `stop`
  assertion in each of `test_none_backend_verbs_are_honest_failures` and
  `test_v4_selector_dispatches_to_the_driver` (1 + 1); `driver_rig.c` loses its
  three `rig_HAL_Audio_*` renames and wrappers, `volume_probe.h` loses
  `rig_hal_init` / `rig_hal_deinit` / `rig_hal_amp_set_enabled`;
  `hal_audio_none.c` now exports `hal_audio_none_ops` only. **Nothing calls
  `hal_audio_i2s_request_stop()` except `HAL_Audio_Stop()`, which nothing
  calls** -- the abort path has no trigger, kept deliberately and registered as
  [DEFERRED_WORK.md](DEFERRED_WORK.md) A7. `make -C hal_audio_host_tests -B
  test` -> **120 checks, 0 failures**, no warnings (138 as of 2026-12-24).
- **Build figures: pending** — human to run `pio run -e single_mcu` and
  `pio run -e single_mcu_rig` (expect the V4 flash to move by the selector object
  and the rig to replace the MAX98357A driver with `hal_audio_none.o`).
- **Bench:** unchanged -- audible level at 100 / 50 / 0 % still outstanding.

### Audio volume folded into `play()` (2026-12-24, branch `refactor/audio-volume-into-play`)

The `apply_volume` verb left `hal_audio_ops_t` and `audio_apply_volume()` left
the HIL: the table is **four** verbs and the per-frame multiply happens inside
the backend's `play()`. **V4 behaviour unchanged** -- the same Q15 ceiling, the
same rounding, the same samples written to I2S.

- **Why:** the per-frame scale is the MAX98357A's implementation detail (that
  part has no digital volume control at all). An ES8311 has a real DAC volume
  register and needs no per-frame step, so a mandatory verb would force that
  driver, and every future one, to implement something it does not do. `play()`
  now means "get these samples to the speaker at the configured volume": its
  buffer is **mutable and consumed**, a software backend scales in place before
  the write, a hardware-volume backend writes the samples as passed.
- **Caller audit:** `audio_apply_volume()` had exactly one caller
  (`components/svc_audio/src/svc_audio.c:642`). No other TU, test harness entry
  or script named it or the vtable slot.
- **`hal_audio.h`** — `hal_audio_ops_t` is `name` / `output_start` /
  `output_stop` / `play` / `set_volume`; `play` takes a non-const `int16_t *`
  with the mutable/consumed contract spelled out at the slot and at
  `HAL_Audio_Play()`. `HAL_Audio_ApplyVolume()` stays a public HAL function
  with unchanged math, marked "not a vtable verb": `HAL_Audio_Play()` is
  defined in terms of it and the host suite measures the multiply directly.
- **`hal_audio_max98357a.c`** — `HAL_Audio_Play()` calls
  `HAL_Audio_ApplyVolume()` on the buffer and then `hal_audio_i2s_write()`.
  `.apply_volume` removed from the table.
- **Correction, same branch (2026-12-24) — a failed volume step is a refusal,
  not a fallback.** The first cut of `HAL_Audio_Play()` ignored the apply's
  `HAL_ERR_DEV` ("no volume path, play anyway"). That was wrong: a backend that
  cannot attenuate must not emit samples at an unknown level -- 0 dBFS into the
  strapped 12 dB gain sits 4.7 dB above the -4.7 dBFS ceiling, demanding ~7.4 W
  against the 2.5 W rail limit (2.5 W x 10^0.47 = 7.38 W;
  `docs/audio-adhan-design.md` §3.1). `HAL_Audio_Play()` now returns the
  apply's status and calls `hal_audio_i2s_write()` **not at all**. Consequences:
  a MAX98357A build with `SD_MODE` not under firmware control emits no audio
  (it used to play unattenuated); `audio_play_pcm()` returns false for that too,
  so `svc_audio` reports it through the existing write-failure branch
  (`EVENT_AUDIO_ERROR`, no new stage or error class); no shipped board changes
  (V4 has `SD_MODE = GPIO2`, and the rig already fails in
  `audio_output_start()` before a sample is decoded). Comments in `hal_audio.h`,
  `audio_api.h`, `svc_audio.c` and the driver's `#else` branches were corrected
  with it.
- **`hal_audio_none.c`** — `none_apply_volume()` deleted, `none_play(int16_t *)`
  kept `HAL_ERR_DEV`; the table now has four verbs.
- **`audio_api.h` / `audio_api.c`** — `audio_play_pcm(int16_t *, size_t)`,
  `audio_apply_volume()` deleted from both, comments retargeted to "play()
  applies the stored volume".
- **`svc_audio.c`** — the apply call, the `vol_warned` note that depended on it
  and the stale comments about an "applier" are gone; the buffer loop is
  downmix -> SHORT cap -> `audio_play_pcm()`. Still no Q15 constant and no
  per-sample multiply in the service.
- **`audio_test.c`** — its chunk helper takes a mutable buffer
  (`play_buffer_chunked(int16_t *buf, ...)`) since the samples are consumed.
- **Host suite `hal_audio_host_tests/` — `make -C hal_audio_host_tests test`
  -> 138 checks, 0 failures** (127 before the refusal follow-up below). The I2S
  seam double now copies the first 8 samples it is handed, so "the scaled
  sample crossed the seam, not the caller's input" is observable; new
  `test_play_applies_the_stored_volume()` (9 checks) asserts the in-place
  scale, that the buffer is consumed, the seam copy, an unchanged byte count,
  and 0 % reaching the seam as silence. The NONE backend's `apply_volume` check
  and the selector's fifth-verb pointer assertion went with the slot; the
  selector now drives `ops->play()`. New
  `test_play_refuses_when_the_volume_step_fails()` (6 checks): the apply is
  failed at runtime with a NULL buffer, `HAL_Audio_Play()` returns
  `HAL_ERR_DEV`, the seam saw zero bytes and zero samples, and a control play
  on the same open channel then succeeds and writes 8 bytes (proving the
  channel was up during the refusal).
- **Correction, same branch (2026-12-24) — the refusal on a VALID buffer.**
  `HAL_Audio_Play()` does not test `pcm` itself; `HAL_Audio_ApplyVolume()`'s
  argument guard returns `HAL_ERR_DEV` for `pcm == NULL`, so on the shipped
  12 dB / 15 dB builds the test above reaches Play's refusal branch through that
  guard, not through a missing volume path. The build where the apply fails for
  **any** buffer (MAX98357A with `SD_MODE` not under firmware control, volume
  block compiled out) was compiled by nothing: new `driver_v4_nosd.c` +
  `stubs/nosd/nosd_override.h` (real V4 header and golden asserts first, then
  `PDL_PIN_AUDIO_SD_MODE = -1`; same shape as the 15 dB override) and new
  `test_play_refuses_a_valid_buffer_without_a_volume_path()` (5 checks):
  `set_volume(60)` is `HAL_ERR_DEV` (proves the override landed), `play()` on a
  valid buffer is `HAL_ERR_DEV`, the buffer is **byte-identical**, the seam saw
  zero bytes and the I2S/GPIO call log is empty. That copy shares
  `hal_audio_i2s.c`'s single channel with the V4 object, so the suite never
  initialises it (its `Init`/`Deinit` are not exported through
  `volume_probe.h`) and the empty log is what proves the shared channel was not
  entered. 133 + 5 = **138 checks**. The refusal comments in
  `hal_audio_max98357a.c`, `hal_audio.h`, `audio_api.h`, the test header,
  `hal.md`, `hil.md`, `Architecture.md`, `audio-adhan-design.md` and
  `hal_audio_host_tests/README.md` now state the margin as full scale sitting
  4.7 dB above the -4.7 dBFS ceiling (~7.4 W demanded of a 2.5 W rail) instead
  of "4.7 dB over the rail limit".
- **Docs:** `hal.md`, `hil.md`, `Architecture.md`,
  `audio-adhan-design.md` (rev 10), `svc_config.h`'s `adhan_volume` comment and
  `hal_audio_host_tests/README.md` updated in the same change; the refusal
  follow-up swept the same files plus the `#else` comments in
  `hal_audio_max98357a.c` and the `audio_play_pcm()` contract in `audio_api.h`.
- **Build figures: pending** — human to run `pio run -e single_mcu` and
  `pio run -e single_mcu_rig` (expect no flash change: the same code, one
  fewer function pointer per table).
- **Bench:** unchanged -- audible level at 100 / 50 / 0 % still outstanding, and
  now also the 0 % path through `play()`.

### ES3C40P rig audio facts recorded; inverted amp-polarity comment fixed (2026-12-24, branch `fix/rig-audio-pin-facts`)

- **The bug (comment only, no logic).** `pdl_pins_es3c40p.h`'s audio block said
  the rig amplifier's `/SHUTDOWN` was "active LOW ... so the amplifier is
  ENABLED whenever that line is high" and that "Writing 1 here would drive the
  pin high and enable the amplifier permanently". Both sentences were backwards
  and the first contradicted itself. Manual §3.2 item 4 (p12) reads
  "SHUTDOWN ... 低电平使能，默认状态为高电平": **LOW enables, HIGH is shutdown**,
  and HIGH is the part's default state. With R26 pulling the net up and
  firmware not driving GPIO1, the amplifier is **disabled at boot** -- the safe
  default, which the comment now states explicitly. The `-1` sentinel and the
  correct reason for it are unchanged: the MAX98357A driver models active-HIGH
  SD_MODE, the wrong polarity for this part, so its enable write would hold the
  part in shutdown.
- **Same inverted claim swept:** `docs/boards.md` "Common Pitfalls" (it also
  said `1` would enable the amplifier) and the 2026-12-14 rig pin-map row in
  this file (`1` would enable the amp); both now name the default state and
  cite the manual clause. `docs/bringup.md`'s stage-4 row gained the "LOW
  enables, HIGH = shutdown, disabled until something drives it low" wording.
- **No `PDL_PIN_I2S_MCLK`.** Nothing on the rig consumes it (the only backend is
  `hal_audio_none.c`; the MAX98357A driver passes `I2S_GPIO_UNUSED`), and an
  unread macro is the trap being cleared. GPIO4 is recorded in
  [hardware.md](hardware.md) §2.3 and in `hal.md`'s MCLK row instead; the macro
  lands with the ES8311 driver.
- **New `docs/hardware.md` §2.3 "ES3C40P rig audio chain":** pin map with
  sources (IO1 amp enable active low, IO4 MCLK, IO5 BCLK, IO6 DOUT, IO7 WS high =
  right, IO8 DIN unused, IO15/IO16 I2C); ES8311 at `0x18` on the **same I2C0
  bus** as the FT6336U at `0x38`, the bus owned by `hal_i2c_esp32.c`
  (`HAL_I2C_Init()` is already idempotent and lazily called by every
  `HAL_I2C_Read/Write`, so the codec uses `HAL_I2C_*` and does no bus init of
  its own); R24 = R25 = R28 = 20K with **`A_VD = 2 x (Rf/Ri)` = 2 (+6 dB), NOT
  unity** (FM8002E 功能说明 / 桥路设置; the typical diagram's first-stage `AV =
  -1` label is not the whole amplifier -- the earlier "1:1" reading was wrong);
  **1.1 W into 8 ohm / 1.6 W into 4 ohm at 1 % THD** to design against, 1.6 / 2.4 W
  at 10 % THD, the manual's 1.5 / 2 W being near-10 % figures -- **never 3 W**;
  separate ME6217C33M5G 800 mA audio LDO;
  ES8311 DAC volume `0x32` (-95.5..+32 dB, 0.5 dB steps, `0xBF` = 0 dB,
  `0xBE` = -0.5 dB, `0x00` = -95.5 dB default; mute `0x31`, DRC `0x33`/`0x34`;
  `reg = (dB + 95.5) * 2`); the open bench items (U6 marking SC8002B vs FM8002E,
  JP3 speaker impedance, ES8311 full-scale output); and a new **OPEN, design**
  block: who owns the I2C0 init, and what happens to audio when touch fails.
  The sticky-latch half is now tracked as **DEFERRED_WORK A8** (2026-12-24):
  `i2c_disabled` is set only by pin validation (`:95-97`) and really is
  permanent, while a `param_config()`/`driver_install()` failure (`:118-131`) is
  not latched and already retries -- both return `HAL_ERR_INIT`, so a caller
  cannot tell "misconfigured" from "not up yet". Affects touch, RTC and sensors
  today, not only the future codec.
- **Datasheet facts added to `hardware.md` §2.3 (2026-12-24), each cited:**
  FM8002E `T_D` = **100 ms** wake-up (over ten times the MAX98357A `tON`
  7-7.5 ms) -> `output_start()` waits >= 100 ms, use 120-150 ms; 4.2 uA in
  shutdown and the datasheet **recommends** the pull-up the rig has (R26); Ci
  **0.1-0.39 uF** with CB 1 uF recommended (the "rig fits 1 uF (C41/C48), so a
  pop on enable is hardware" reading is **withdrawn** -- corrected below under
  "Amp input-cap roles"); ES8311 full scale = **AVDD / 3.3 Vrms -> 1.0 Vrms at
  3.3 V** (DS §7, "DAC Analog Output") with per-pin-vs-differential **still
  ambiguous**; ES8311
  traps: `SDP_IN_WL` (`0x09` bits 4:2) resets to 24-bit (**set `0x09 = 0x0C`**,
  16-bit/left/unmuted -- otherwise every frame misreads while I2C ACKs),
  `DRC_EN` (`0x34` bit 7) **must stay 0** or `DAC_VOLUME` becomes DRC max gain,
  liveness probe `0xFD` = `0x83` / `0xFE` = `0x11` read before configuring.
  **PROVISIONAL ceiling** (assumptions stated, not shipped): worst case 1.0 Vrms
  per pin -> 2.0 Vrms differential, `A_VD = 2`, 4 ohm: 1.6 W needs 2.53 Vrms at
  the load -> 1.27 Vrms from the codec -> -4.0 dB -> `0x32` = `0xB7` at 100 %;
  8 ohm needs only -2.6 dB, so -4 dB covers both. Pending U6 marking and JP3
  impedance; relax after bench measurement. ROADMAP follow-up B carries the
  same prerequisites, the >= 100 ms wait in the bring-up order, and the init
  must-set list.
- **`docs/ROADMAP.md` Phase 3 follow-up B** now lists the ES8311 prerequisites
  (the three bench items, the I2C0 bus-ownership design question above,
  `PDL_PIN_I2S_MCLK` 4 and `PDL_PIN_AUDIO_AMP_EN` 1 active-low added *with*
  their consumer, bring-up order I2S+MCLK -> codec I2C -> DAC unmute -> amp
  enable LOW) and notes that `set_volume` = reg `0x32` with `play()` leaving
  samples untouched is already the shape the contract has since the
  volume-into-play refactor. **Follow-up C** now says the rename is *not*
  cosmetic: GPIO1 shows as `-1` in PINDBG and its `s_assigned_pins[]` entry is
  skipped today, so after the rename the pin-conflict audit gains coverage --
  a functional change needing its own check.
- **History kept, not rewritten:** the 2026-12-14 rig pin-map row (`:2350`) keeps
  its corrected facts and now carries "corrected 2026-12-24 - the original text
  said the opposite, which was wrong". The `boards.md` Common Pitfalls bullet and
  the `bringup.md` §1 rig row carry no date (live reference text, not a dated
  entry), so they were fixed in place without an annotation.
- **Rig-build readers of `PDL_PIN_AUDIO_SD_MODE`** (sizes the rename to
  `PDL_PIN_AUDIO_AMP_EN`): `pdl_pins_es3c40p.h:185` (definition) and `:255`
  (golden assert); `pdl_board_esp32.c:130-134` (`PINDBG_AUDIO_SD_MODE` macro ->
  -1), `:243` / `:263` (PINDBG format + argument, prints -1), `:310-312`
  (`s_assigned_pins[]` entry, compiled under `#ifdef`, skipped at `:371` because
  it is -1); `:458-463` and `:624-653` are compiled out on the rig
  (`>= 0` guard). `audio_test.c:129-130` reads it but the file is behind
  `CONFIG_AUDIO_TEST_ENABLE`, which is not set for the rig. Comments only:
  `hal_audio.h`, `audio_api.h`, `hal_gpio_esp32.c:16`, `audio_test.h:11`.
  `hal_audio_max98357a.c` is **not** a rig reader at all -- its whole body is
  behind `#if defined(PDL_AUDIO_BACKEND_MAX98357A)` (`:37`), so its `:60`,
  `:105`, `:558`, `:580` references do not compile.
- **Amp input-cap roles -- SOURCE CONFLICT, the schematic is followed
  (2026-12-24, docs only).** Manual §3.2 item 4 (p11-12, 中文版 -- the EN
  edition prints it on p13) states "C41、C48、C49为输入耦合电容。C44、C45为滤波电容"
  and names U6 as the FM8002E; the LCDWiki schematic
  (`http://www.lcdwiki.com/res/ES3C40P/4.0inch_ESP32-S3_Display_Schematic.pdf`,
  "Hardware schematic diagram", Altium plot, single sheet -- **not in this
  repo**) shows the opposite: **C41 1 uF = BYPASS** (U6 pin 2 -> GND, the
  datasheet's `CB`), **C48 1 uF + C49 10 uF = VDD bulk decoupling** (pin 6 ->
  GND), **C44/C45 0.39 uF = `Ci`**, **C42/C43/C46/C47** = the RC compensation
  around the R24/R25/R28 gain network. Recovery method, so a future reader can
  re-verify: the PDF is encrypted with an empty user password, and the
  connectivity was recovered by extracting the plot's vector line segments and
  tracing wire contiguity around U6 with the component pin-number labels -- a
  **geometry trace of the drawing, not a parsed netlist**; re-trace or buzz the
  board before it gates a decision. The schematic wins on two independent
  corroborations -- it reproduces the FM8002E typical application (`Ci`
  0.39 uF, `CB` 1.0 uF, supply bulk) and its pin numbering matches the
  datasheet pin table (1 SHUTDOWN, 2 BYPASS, 3 +IN, 4 -IN, 5 VO1, 6 VDD,
  7 GND, 8 VO2) pin for pin. **Pop-suspect bullet withdrawn** (`Ci` is inside
  the recommended 0.1-0.39 uF, so the oversize-cap premise is unsupported):
  pop control is sequencing -- `T_D` >= 100 ms, codec unmuted before amp
  enable -- not a hardware defect. ROADMAP follow-up B's prerequisite was
  rewritten to match. **U6 marking stays OPEN, bench:** the schematic symbol
  says SC8002B, the manual and the wiki say FM8002E -- documents do not settle
  it.
- **Build figures: pending** -- comment-only edit inside a header and docs; no
  preprocessor output changes, so both images are expected to be identical.
  Human to run `pio run -e single_mcu` / `pio run -e single_mcu_rig` (or accept
  the host suite as sufficient for a comment change).

### ES8311 codec + FM8002E backend: the rig's NONE backend is replaced (2026-12-24, branch `feat/audio-es8311-backend`)

> **SUPERSEDED IN PART 2026-12-26** (vendor-stack entry below): the hand-rolled
> register table, its read-back proof and its asserted trap bytes are removed;
> the ceiling is the vendor hw_gain term now, not -4.0 dB / `0xB7`; the rig no
> longer goes through `hal_audio_i2s.c` at all. Kept as history.

- **First sound on the rig.** New `components/chronolink_hal/src/hal_audio_es8311.c`
  (behind `#if defined(PDL_AUDIO_BACKEND_ES8311)`), the four-verb table
  `hal_audio_es8311_ops` (`.name = "ES8311"`), selected by
  `hal_audio_selector.c` (`PDL_AUDIO_BACKEND_MAX98357A` + `PDL_AUDIO_BACKEND_ES8311`
  is now the pair it counts; both the rig's old `PDL_AUDIO_BACKEND_NONE` term and
  `hal_audio_none.c` are **deleted** -- no board selected it, so the selector,
  `chronolink_hal/CMakeLists.txt`, the host suite, `volume_probe.h` and the CI
  path list stopped carrying it).
- **Contract split, deliberately asymmetric.** `set_volume` writes the ES8311's
  DAC register `0x32` over I2C (hardware volume: 0 % = the `0x31` mute bits,
  1..100 % = `floor(pct * 183 / 100)`, 100 % = the PROVISIONAL -4.0 dB ceiling
  `0xB7`, floored not rounded), and `play()` passes the samples to
  `hal_audio_i2s_write()` **untouched** -- no scaling, the opposite of the
  MAX98357A path and correct for this part. `HAL_Audio_ApplyVolume()` is kept
  public and answers `HAL_ERR_DEV` ("no software scaling step here").
- **Bring-up order (hardware.md 2.3).** I2S + MCLK -> liveness probe (`0xFD`
  = `0x83`, `0xFE` = `0x11`; mismatch = `HAL_ERR_DEV`, no register written, the
  channel is released) -> register init -> unmute DAC (`0x31` = `0x00`) ->
  amp enable **LOW** (GPIO1, ACTIVE LOW) -> wait `T_D` (120 ms; >= 100 ms
  required). `HAL_Audio_OutputStart()` **is** `HAL_Audio_Init()`; teardown
  (`OutputStop` = `Deinit`) is mute `0x31` = `0x60`, amp HIGH, stop I2S. An idle
  teardown touches neither the codec nor the gate.
- **The two traps, asserted and commented in the driver:** `0x09 SDP_IN = 0x0C`
  (16-bit, I2S, left, unmuted -- the default 24-bit misreads every frame while
  I2C still ACKs) and `0x34` DRC_EN (bit 7) **= 0** (or `0x32` stops being a
  volume); both have `PDL_STATIC_ASSERT`s that pin the field values.
- **Clock manager 0x01-0x08 derived for MCLK = 256 x 44 100 = 11 289 600 Hz**
  in a comment block: `0x01` = `0x3F` (MCLK pin, all branches on), `0x02` = `0x00`
  (DIV_PRE 1, MULT x1), `0x03`/`0x04` = `0x10` (OSR, valid at the 256 x fs ratio),
  `0x05` = `0x00` (ADC/DAC div 1), `0x06` = `0x03` (BCLK_INV 0, DIV_BCLK 4-1;
  inert -- the codec is an I2S slave, `MSC` = 0 in `0x00`), `0x07` = `0x00` /
  `0x08` = `0xFF` (LRCK divider 256 - 1). **Doc gap found and recorded** in
  hardware.md 2.3: the analog power-up registers (`0x0B`-`0x14`, `0x37`, `0x45`,
  the reset bytes) are not stated in that section; they are the ESP-IDF
  `esp_codec_dev` vendor values (`es8311_open` / `es8311_start`), cited in the
  driver and marked for bench confirmation.
- **`hal_audio_i2s_cfg_t` gained `mclk_multiple`** (0 = helper default): the
  helper could only express 256 implicitly through `I2S_STD_CLK_DEFAULT_CONFIG`,
  and the ES8311's register values depend on that exact ratio. Both drivers now
  pass `I2S_MCLK_MULTIPLE_256`; the stub records it at the seam.
- **Board header (rig):** `PDL_AUDIO_BACKEND_ES8311 1` replaces
  `PDL_AUDIO_BACKEND_NONE`; `PDL_PIN_I2S_MCLK 4` and `PDL_PIN_AUDIO_AMP_EN 1`
  (documented ACTIVE LOW) landed with their consumer, plus a golden assert for
  both. `pdl_board_esp32.c` gains both pins in `s_assigned_pins[]` (duplicate
  audit) and `validate_output_pin(PDL_PIN_AUDIO_AMP_EN)`; the pin is still
  driven only by the audio driver (R26 holds the amplifier off at boot).
- **I2C:** every register access goes through `HAL_I2C_Write()` /
  `HAL_I2C_Read()` at `0x18`; the driver never calls `HAL_I2C_Init()` (the HAL
  owns the bus -- DEFERRED_WORK A8; asserted by a call counter in the suite).
- **Host suite: 138 -> 224 checks** (`hal_audio_host_tests`, `make -C
  hal_audio_host_tests test`). New I2C seam doubles capture every register write
  and answer the chip-id reads; new tests: probe-first + mismatch refusal, the
  derived init table (0x01-0x08, `0x09` = `0x0C`, `0x34` bit 7 = 0, `0x32` =
  `0xB7`, `0x31` = 0x00, order vs the amp gate and the T_D delay), the percent
  -> `0x32` mapping (0 % mute, 50 % = 91, 100 % = 0xB7, clamping, failed-write
  honesty), play-through-untouched, stop order (mute -> gate HIGH -> channel),
  idle stop touches nothing; `test_init_arms_the_ceiling` and
  `test_helper_takes_the_callers_mclk` also pin `mclk_multiple` (256, 512).
  `driver_rig.c` now `#include`s the real `hal_audio_es8311.c` with every public
  symbol renamed `rig_*`.
- **Docs:** hardware.md 2.3, boards.md, bringup.md, hal.md, hil.md,
  Architecture.md, audio-adhan-design.md, ROADMAP.md (follow-up B marked
  landed), `hal_audio_host_tests/README.md`, `audio_test.c` / `audio_test.h`,
  `.github/workflows/host-tests.yml` (paths swapped to `hal_audio_es8311.c`, plus
  `hal_i2c.h`).
- **Build figures: pending** -- human to run `pio run -e single_mcu_rig` and
  `pio run -e single_mcu` (a new source file is in the component CMakeLists, so
  a CMake reconfigure is needed: bump the root `CMakeLists.txt` mtime or delete
  `.pio/build/`).
- **Bench (first sound):** probe the codec, confirm the register init, confirm
  the -4.0 dB PROVISIONAL ceiling against a scope, and settle the two open items
  it rests on (**U6 marking** SC8002B vs FM8002E, **JP3 impedance**).

### Bench console: trigger an adhan from the console (2026-12-24, branch `feat/audio-playback-trigger`)

- **One new public verb: `esp_err_t svc_audio_play_asset(const char *path)`.** It
  is the trigger seam and nothing else -- the caller names the file, the service
  plays it. It does **not** decide which file per prayer: Fajr -> `fajr.mp3` is a
  separate PR (ROADMAP Phase 3, audio-adhan-design 1.2), so the scheduler path
  still plays the one v1 asset and the API header says so.
- **One playback body, two callers.** `play_adhan(const prayer_time_event_t *)`
  became `playback_run(const playback_request_t *)` -- `asset_path` +
  `prayer_id` + `scheduled_epoch` + a `manual` flag -- reached through a new
  `play_asset()` wrapper that owns the new `s_playing` flag. `handle_event()`
  (scheduler) and `audio_task()` (bench) both go through it, so the two cannot
  drift. The wrapper clears the flag on every early return (class 1 asset-absent
  and class 3a output-start-failed included), which assignments inside the body
  would not: a stuck flag would refuse every trigger until reboot.
- **The API posts, it never plays.** `svc_audio_play_asset()` validates and then
  `xQueueSend()`s the path into a new one-slot `s_manual_queue`; the audio task
  drains it and runs the same `audio_output_start()` -> `audio_play_pcm()` ->
  `audio_output_stop()` sequence on its own task (design 5-I2). Refusals:
  `ESP_ERR_INVALID_ARG` for NULL/empty/`>= SVC_AUDIO_PATH_MAX` (**64 B**, refused
  never truncated -- a truncated path is a different file),
  `ESP_ERR_INVALID_STATE` when a playback is active, a request is already
  queued, or `svc_audio_start()` has not run; the playback in flight is not
  disturbed (v1 has no pre-emption).
- **`adhan_mode` OFF does not silence a manual trigger** (`manual` flag): OFF is
  a scheduling policy and is also what a fresh `svc_config` starts with, so
  honouring it here would make the command a no-op out of the box. The
  configured `adhan_volume` is still used and the run is FULL (SHORT is a policy
  too). A manual playback publishes `EVENT_AUDIO_STARTED` / `_COMPLETED` (or
  `_ERROR`) with `prayer_id = SVC_AUDIO_PRAYER_MANUAL` (0xFF) and
  `scheduled_epoch = 0`, and logs as `Manual` (`prayer_name()`).
- **The audio task's idle wait is bounded** (`AUDIO_IDLE_POLL_MS` = 100):
  `xQueueReceive(s_queue, ..., 100 ms)` replaces `portMAX_DELAY` so a queued bench
  trigger is picked up within 100 ms -- 10 wakeups/s at idle, none during a
  playback. `s_queue`'s contract with `event_bus_subscribe()` is untouched; a
  queue set was rejected as a third kernel object for a bench-only wake path.
- **`audio_test` registers the two console commands** (`play_adhan`,
  `play_fajr`; `CONFIG_AUDIO_TEST_ENABLE` builds only) from the new
  `audio_test_console_start()`: an `esp_console` REPL over **USB-Serial-JTAG**
  (`esp_console_new_repl_usb_serial_jtag`, the console this board actually has),
  `esp_console_register_help_command()` so `help` lists them, prompt
  `chronolink>`, no history file (no second writer on `/storage`). Each command
  calls `svc_audio_play_asset()` with a **bench literal** (`/storage/adhan.mp3`,
  `/storage/fajr.mp3`) and prints "already playing" on `ESP_ERR_INVALID_STATE`.
  `audio_test` `REQUIRES` gained `svc_audio` + `console`.
- **What `audio_test` does at boot is unchanged** (commands only): with the gate
  ON `app_main()` runs `audio_test_init()` -- HARDWARE mode calls
  `audio_output_start()` and leaves it started -- then plays a 440 Hz 1 s tone
  and the 3-beep sequence; the REPL starts after them so the prompt is last.
  Removing the tones is a separate decision *(2026-12-28: taken -- the 3-beep
  sequence and the 500 ms pause are gone, and the tone is now the boot chime at
  half the configured `adhan_volume`, restored as soon as it ends; see the
  boot-chime entry below)*. The left-on output does not break a
  following playback: both backends guard a second start, and the playback's own
  `audio_output_stop()` then tears the output down.
- **Kconfig:** `CONFIG_AUDIO_TEST_ENABLE=y` in `sdkconfig.single_mcu_rig` ONLY
  (`# CONFIG_AUDIO_TEST_SIMULATION is not set` beside it); `sdkconfig.single_mcu`
  and the shared defaults stay OFF.
- **Host suite: 295 checks, 0 failures** (`make -C hal_audio_host_tests -B
  test`) -- the suite is HAL-level; `svc_audio` has no host tests. **Builds:**
  `single_mcu` (gate OFF, no console) and `single_mcu_rig` both SUCCESS -- see
  the figures in the 2026-12-26 entry below.

### ES8311: the vendor stack replaces the hand-rolled register table (2026-12-26, branch `feat/audio-es8311-rig-clean`)

- **Why.** The hand-rolled table never produced sound on the rig. A working
  project on the **identical board** (same ES8311, same FM8002E, same pins, same
  I2C address) runs espressif/esp_codec_dev:
  <https://github.com/rooyster/es3c40p-rtsp-viewer/blob/main/audio.c>. Adopted
  it; the register table, its read-back proof and its `PDL_STATIC_ASSERT` trap
  bytes are **removed** (the `0x13` HPSW = 0 "trap 3" hypothesis is withdrawn in
  `docs/hardware.md` 2.3 -- the reference runs the vendor's `0x13 = 0x10`
  unmodified).
- **New:** `components/chronolink_hal/idf_component.yml` pins
  `espressif/esp_codec_dev: "^1.3.0"` (the 1.x line -- 2.0 is a rewrite with a
  different API and a `usb_host_uac` dependency on this target); the manager
  resolved **1.6.2**, which `dependencies.lock` records with its hash.
  `hal_audio_es8311.c` is rewritten around `es8311_codec_new` /
  `esp_codec_dev_open(bits 16, channel 1, 44100)` / `esp_codec_dev_write` /
  `esp_codec_dev_set_out_vol` / `esp_codec_dev_set_out_mute` /
  `esp_codec_dev_close`; the SAME four verbs and the same public `HAL_Audio_*`
  entry points. `es8311_regs.h` is reduced to the I2C address (`0x18`) and the
  chip-id pair (`0xFD`/`0xFE` + the two expected values) -- the datasheet facts
  the HAL and the bench `audio_peek` still use.
- **What the driver still owns** (the vendor has no equivalent): its own I2S
  channel (`i2s_new_channel` + `i2s_channel_init_std_mode`, 16-bit **MONO**
  slots, 44.1 kHz, `mclk_multiple` 256 = 11 289 600 Hz, `din` unused, left for
  `esp_codec_dev_open()` to enable, `tx_handle` handed to the vendor data
  interface), the chip-id probe (esp_codec_dev's ES8311 does NOT probe -- it
  writes its sequence and reports success on anything that ACKs at 0x18), the
  FM8002E gate + `T_D` (120 ms), the `HAL_AUDIO_CHUNK_SAMPLES` chunking and the
  cooperative stop flag in `play()`, the volume percentage, and the bring-up
  order probe -> codec stack -> open -> init volume -> amp LOW -> `T_D`.
  **`hal_audio_i2s.c` / `hal_audio_i2s.h` are V4-only again and byte-identical to
  `main`** on this branch (the helper gained no field here); so are
  `hal_audio_max98357a.c` and `pdl_pins_v4.h`.
- **Two deliberate differences from the reference:** `pa_pin = -1` (the gate,
  its `T_D` and the "codec unmuted before amp" order stay in
  `HAL_Audio_AmpSetEnabled()`; the vendor's `es8311_enable` would enable the PA
  first and wait nothing), and `ctrl_if` is a local `audio_codec_ctrl_if_t`
  adapter over `HAL_I2C_Write()` / `HAL_I2C_Read()` -- there is **no bus handle
  to expose**: `hal_i2c_esp32.c` owns I2C0 with the legacy `driver/i2c.h`, so
  `audio_codec_new_i2c_ctrl` would need either a new-driver handle (a full HAL
  migration) or `CONFIG_CODEC_I2C_BACKWARD_COMPATIBLE` (raw port behind the HAL
  mutex). The adapter keeps the HAL's mutex and A8.
- **Behaviour changes:** `HAL_Audio_SetVolume()` on the rig now needs the output
  open (`HAL_ERR_DEV` otherwise -- the vendor refuses a write on a closed
  device); 0 % also calls `esp_codec_dev_set_out_mute(true)`; 100 % is the
  vendor's hw_gain term (`pa_voltage` 5.0 V / `codec_dac_voltage` 3.3 V =
  +3.6 dB -> `0x32` = `0xC6`), superseding the hand-derived -4.0 dB / `0xB7`
  ceiling -- the PROVISIONAL ceiling note and its bench gate are kept in
  `docs/hardware.md` 2.3. `HAL_Audio_Init()` arms `ES8311_VOL_INIT_PCT` = **80**
  (the reference-proven level on this board); a failed step logs
  `bring-up step N (<name>) failed` with its code.

- **Observability (2026-12-26):** `audio_test` gained `audio_peek <reg_hex>` --
  READ-ONLY `HAL_I2C_Read` at 0x18, full 0x00-0xFF range (0xFA/0xFC/0xFD/0xFE
  included), never writes, 0xFC bits 6:4 decoded as `FLAG_CSM_CHIP -> Sn`,
  registered in the console `help`. `audio_output_start()` and every
  `audio_play_pcm()` call log their return code; `main.c` no longer discards
  `audio_test_play_beep_sequence()`'s return (that function was removed on
  2026-12-28 with the beeps -- see the boot-chime entry). `HAL_Audio_Init()` prints one
  bring-up summary line (`es8311_codec_new` / `esp_codec_dev_new` /
  `esp_codec_dev_open` / `set_out_vol(80)` codes + `gpio_get_level()` read-back
  of amp GPIO1).

- **ES3C40P I2S DOUT/DIN swap (2026-12-26):** `PDL_PIN_I2S_DOUT` is **GPIO8**
  (ESP32 TX -> ES8311 DSDIN) and a new `PDL_PIN_I2S_DIN` is **GPIO6** (ES8311
  ASDOUT, mic, unused -- the driver still passes `I2S_GPIO_UNUSED`). The manual's
  `I2S_DO = 6` / `I2S_DI = 8` are the **codec's** pin names, not the ESP32's.
  Authority: LCDWiki's own xiaozhi package `board quandong-s3-dev/config.h`
  (`AUDIO_I2S_GPIO_DOUT = 8`, `AUDIO_I2S_GPIO_DIN = 6`, identical in v1.7.6 /
  v2.0.2 / v2.1.0), corroborated by the LCDWiki ES3C40P page and ESP-IDF issue
  19052 comment 18; counter-evidence on record (rooyster/es3c40p-rtsp-viewer
  `board_pins.h` uses DOUT = 6 / DIN = 8) so it is not re-litigated blind.
  Golden asserts: DOUT == 8, guarded `#if defined(DIN)` DIN == 6 and DOUT != DIN;
  `PDL_PIN_I2S_DIN` is in `pdl_board_esp32.c`'s pin-owner table (the duplicate
  check now covers GPIO6). `HAL_Audio_AmpSetEnabled()` configures the amp gate
  **`GPIO_MODE_INPUT_OUTPUT`** so the bring-up summary's `gpio_get_level()`
  read-back reports the real pad, not a disabled input buffer (one new host
  check). `audio_test` no longer prints the hard-coded "Channel: BOTH (mono
  duplicated)" line -- **dropped, not flipped**: the HIL exposes no channel/slot
  fact to derive it from. Docs: `docs/hardware.md` 2.3, `docs/boards.md`,
  `docs/bringup.md`, `hal_audio_host_tests/README.md`. **Acceptance gate for
  this change: SOUND AT BOOT on the rig -- not a green host suite.**

- **Host suite:** the esp_codec_dev API is stubbed
  (`hal_audio_host_tests/stubs/esp_codec_dev*.h` + doubles in `test_volume.cpp`);
  the rig tests pin the wrapper -- probe first and its refusal before any vendor
  call, codec configuration, open stream, the volume percentage (0 % = the mute
  call, 100 % = the ceiling, > 100 clamped), mono passthrough + chunking,
  bring-up/teardown order, idle stop, the control adapter's routing to the I2C
  seam. **295 checks, 0 failures** (was 224 on `main`), no compiler warnings.
- **Builds (2026-12-25, this tree):** `pio run -e single_mcu_rig` **SUCCESS**
  (RAM 29.6 % = 96 860 / 327 680 B, Flash 41.2 % = 1 727 381 / 4 194 304 B) and
  `pio run -e single_mcu` **SUCCESS** (RAM 18.6 % = 61 036 / 327 680 B, Flash
  31.6 % = 1 324 509 / 4 194 304 B); no compiler warnings. One benign vendor
  Kconfig warning: `espressif__esp_codec_dev/Kconfig:4` names
  `option env="ESP_IDF_VERSION"` and the environment variable is not set.
- **Docs updated in the same change:** `docs/hardware.md` 2.3 (switch recorded
  with the reference URL, hand-rolled table marked removed, ceiling note
  rewritten around hw_gain 5.0/3.3), `docs/hal.md` (ES8311 backend row, host-test
  count), `docs/Architecture.md`, `docs/boards.md`, `docs/bringup.md`,
  `docs/ROADMAP.md` (follow-up B), `docs/audio-adhan-design.md` (bench trigger,
  host-coverage note), `hal_audio_host_tests/README.md` + Makefile.
- **Still open / PENDING (human, on hardware):** **SOUND AT BOOT on the rig**
  (flash `single_mcu_rig`, listen -- the acceptance gate for the DOUT/DIN swap),
  `audio_peek fd` -> `0x83` and `audio_peek fe` -> `0x11` (plus `audio_peek fc`),
  `play_adhan` / `play_fajr` from the USB-Serial-JTAG console with
  `/storage/adhan.mp3` on the card, and the 100 % ceiling against the FM8002E
  rail (bench gate in `docs/hardware.md` 2.3).
- **Deferred:** the V4 vs `main` RAM/Flash delta for the added managed component
  is not diffed (only the absolute figures above are recorded); the
  `ESP_IDF_VERSION` Kconfig env warning from the vendor component; the
  `wifi:m f null` console log storm seen on the rig during bring-up (unrelated
  to audio, own ticket).

### OOBE captive portal + the EAGAIN send fix (2026-12-26, branch `feat/oobe-captive-portal`)

- **Problem.** With no saved credentials the device raised the provisioning AP
  (`ChronoLink-<MAC4>`, WPA2) and served the portal at `192.168.4.1`, but a
  phone that joined it only ever showed **"Connected, no internet"**: nothing
  answered UDP/53 (so the OS probe hostnames did not resolve) and nothing
  answered the probe URLs, so the sign-in sheet never appeared and the
  installer had to type the IP by hand. The setup page
  (`index_html.c`, 94 763 B of HTML — 24 681 B gzipped since 2026-12-26)
  also half-rendered under load with
  `httpd_sock_err: error in send : 11` (EAGAIN).
- **DNS hijack -- `components/svc_network/src/captive_dns.c` + `.h`** (private
  header beside the source, not in the public `svc_network.h` API). A UDP/53
  task answers EVERY A-record query with the provisioning AP's own IPv4
  address -- read from `s_ap_netif` at AP entry, not a literal -- so
  `captive.apple.com`, `connectivitycheck.gstatic.com`,
  `www.msftconnecttest.com` and anything typed land on the device. Modeled on
  the ESP-IDF example `examples/protocols/http_server/captive_portal`
  (`dns_server.c`) with three deliberate differences: no name table (this
  device has one useful answer, itself) and the QNAME is echoed rather than
  parsed; non-A questions get an empty NOERROR instead of silence; stop is
  **cooperative** (SO_RCVTIMEO 250 ms + a flag, the task closes its own
  socket) because the example `vTaskDelete()`s the task from the caller, which
  can land between `socket()` and `recvfrom()` and leak the fd. The task is
  created once (4 KB stack, prio 5) and parked between AP sessions.
- **Owner / placement.** `svc_network` owns the AP's lifetime: the hijack
  starts in `start_ap_mode()` after the mode is published (so BOTH entry paths
  get it, including the recovery branch that returns right after) and stops in
  `svc_network_stop()` before `esp_wifi_stop()` -- the one teardown path, so
  it cannot outlive the AP. `svc_network`'s `REQUIRES` gained `lwip`
  (`lwip/sockets.h`; `esp_netif` only requires it privately). The HTTP probe
  handlers live in `svc_http` because they need its `httpd_handle_t`.
- **HTTP side (`svc_http.c`), AP mode only.** One handler
  (`captive_redirect_handler`) is registered for the seven OS probe URIs --
  `/generate_204`, `/gen_204` (Android), `/hotspot-detect.html`,
  `/library/test/success.html` (iOS), `/connecttest.txt`, `/ncsi.txt`
  (Windows), `/redirect` -- and answers `302 Found` + `Location:
  http://192.168.4.1/` **with a small HTML body** (iOS only treats the answer
  as a portal when it carries content). The catch-all (any unmatched GET in AP
  mode -- Firefox's `/success.txt`, a favicon, a typed name) is registered as
  the httpd **404 error handler**, not a wildcard URI: it costs no
  `max_uri_handlers` slot and `uri_match_fn` stays `NULL`, so matching for the
  existing routes is unchanged. Both are gated on `svc_network_is_ap_mode()`
  exactly like `provisioning_exempt()`: outside AP mode a probe URI sends the
  stock 404 and returns `ESP_FAIL` (socket closed), and the error handler falls
  through to the stock 404 page -- **STA operation is unchanged**.
  `max_uri_handlers` 16 -> **22** production / 18 -> **25** hooked (20 / 23
  routes used, two slots of headroom each).
- **EAGAIN fix.** In `httpd_config_t` (`svc_http.c`): `max_open_sockets`
  7 -> **13** (a phone opens several connections at once -- OS probes, the
  page, favicon, a re-request -- and the stock 7-session table LRU-purges them
  mid-transfer, which is the truncated page) and `send_wait_timeout`
  5 -> **10 s** (one `send()` that makes no progress inside the window aborts
  the whole response: `httpd_send_all()` -> `ESP_ERR_HTTPD_RESP_SEND`). In
  Kconfig (`sdkconfig.defaults`, mirrored into the persisted
  `sdkconfig.single_mcu`, `sdkconfig.single_mcu_rig` and
  `sdkconfig.single_mcu_rig_debug` -- the persisted file wins):
  `CONFIG_LWIP_MAX_SOCKETS` 10 -> **16** (`httpd_start()` refuses
  `max_open_sockets + 3 > LWIP_MAX_SOCKETS`),
  `CONFIG_LWIP_TCP_SND_BUF_DEFAULT` 5760 -> **11520**,
  `CONFIG_LWIP_TCP_WND_DEFAULT` 5760 -> **11520**,
  `CONFIG_LWIP_TCP_RECVMBOX_SIZE` 6 -> **10** (the Kconfig help's own
  formula, WND/MSS + 2). Reviewed and left alone:
  `CONFIG_HTTPD_MAX_REQ_HDR_LEN` (1024) and `CONFIG_HTTPD_MAX_URI_LEN` (512)
  -- the probes are ~30 bytes; the httpd task stack (8192) is a
  `httpd_config_t` field, not Kconfig; `CONFIG_LWIP_TCP_MSL` (60000) -- a
  TIME_WAIT shortage shows as a refused or queued connection, not as a send
  EAGAIN.
- **Builds (2026-12-26, this tree, no compiler warnings):**
  `pio run -e single_mcu_rig` **SUCCESS** (RAM 29.7 % = 97 228 / 327 680 B,
  Flash 41.3 % = 1 731 497 / 4 194 304 B; the 2026-12-25 figures for `main`
  were 96 860 / 1 727 381, so **+368 B RAM / +4 116 B flash**) and
  `pio run -e single_mcu` **SUCCESS** (RAM 18.7 % = 61 408 / 327 680 B, Flash
  31.6 % = 1 325 505 / 4 194 304 B; baseline measured on this branch's `main`,
  `fa277ea`: 61 024 / 1 324 357, so **+384 B RAM / +1 148 B flash**). The V4
  board files were not touched (`pdl_pins_v4.h`, `hal_audio_max98357a.c`,
  `hal_audio_i2s.c` byte-identical to `main`); the V4 delta is the shared
  `svc_http` / `svc_network` code plus the LWIP table growth, and the captive
  code is compiled in but inert on the site WiFi. ELF string check: the probe
  URIs are present in both images; `debug/panel` and `debug/ntp` remain absent
  from the production images.
- **Host suite:** `make -C hal_audio_host_tests -B test` -> **PASSED (295
  checks, 0 failures)** -- unchanged, no audio code was touched.
- **Docs in the same change:** `docs/bringup.md` Stage 6 (join AP -> the sheet
  opens the portal by itself; two new risk points; a "Sign in to network"
  record row), `docs/Architecture.md` 4.3 (one bullet: the two halves and the
  AP-mode gate), this entry, the `svc_network` section, the ownership-matrix
  rows for `svc_network` / `svc_http`, and the stale `max_uri_handlers`
  counts in the 2026-12-16 panel-harness entry.
- **PENDING (human, on hardware):** flash the rig, boot with no saved WiFi ->
  AP up -> a phone joins `ChronoLink-<MAC4>` -> "Sign in to network" prompt
  appears by itself -> tap it -> the setup page opens -> enter the home WiFi ->
  the device reconnects as STA and syncs NTP -> **no**
  `httpd_sock_err: error in send : 11` while the page loads. Plus the STA
  negative check on the V4 image: the probe URIs still 404 on the site WiFi.
- **Not in scope / not changed:** the web UI HTML/JS, audio, display, prayer
  and V4 board code; the provisioning idle-timer policy (a probe request still
  does not touch the idle window).

### WiFi power save off + mesh-node selection + gzipped setup page + ETag revalidation + httpd send timeout (2026-12-26, branch `fix/web-throughput-gzip`)

- **Problem (bench measurement, rig).** Fetching the setup page (`GET /`,
  94 763 B of HTML) ran at about **1 967 B/s** and `ping` from the laptop to
  the device averaged **77 ms** (max ~120 ms, drifting sawtooth), although the
  link was on a fast PHY rate and the LWIP window was already 11 520 B. The
  ceiling was not LWIP and not the page size alone: `esp_wifi` starts in
  **modem sleep** (`WIFI_PS_MIN_MODEM`), the default, so the radio sleeps
  between DTIM beacons and every TCP window it misses is held for the next
  beacon. That is the 77 ms ping RTT and the per-window trickle, and it is
  also what makes one stalled `send()` hold the single httpd task for the
  whole `send_wait_timeout`. Three fixes, all in the serving path (five once
  Scope 1b and the Scope 4 send timeout are counted).
  A **second, independent cause** showed up on the bench once Scope 1 was in:
  the board was associated to the **farthest** of several mesh nodes that all
  broadcast the one SSID (`rssi: -85 dBm` in the boot log) -- ping 6 ms,
  throughput still 1 566-2 039 B/s. That is Scope 1b below, the fourth fix.
- **Root cause, resolved on hardware (2026-12-26).** The stalled `GET /` was
  **single-task starvation in `esp_http_server`**: the server is one task and
  serves one connection at a time, so concurrent / stale browser connections (a
  phone or laptop left with tabs open, re-requesting the page and the probe
  URIs) held the task while their own `send()`s crawled, and `GET /` waited
  behind them -- which is why the same request read as **0 bytes in 30 s** in
  one capture and as a **~2 KB/s trickle** in another. **With the browsers
  closed the same 24 681 B body is instant.** Two exonerations on the way: an
  A/B that served the gzip body from a **RAM copy** instead of the flash array
  measured the same **~2 KB/s**, so neither flash nor RAM is the cause (that
  hunk was reverted; `get_html_handler()` is back to one `httpd_resp_send()`
  from `index_html_gz`, with a neutral "under investigation" note corrected to
  "TCP send path" and then to the starvation finding), and the radio was
  already out -- ping **6 ms**, RSSI **-40 dBm** on the very link that stalled.
  **Final fix set for this branch: `WIFI_PS_NONE` + gzip + mesh-node selection
  + `send_wait_timeout = 3`.**
- **Scope 1 -- WiFi power save (`components/svc_network/src/svc_network.c`).**
  `disable_wifi_power_save()` (line 1137) calls `esp_wifi_set_ps(WIFI_PS_NONE)`,
  logs `WiFi power save: NONE (mains-powered)` at INFO, and only WARNs on
  failure (the link still works, it just keeps the old latency profile). It is
  called from **both** `esp_wifi_start()` success paths -- the AP path in
  `start_ap_mode()` (line 1223) and the STA path in `svc_network_start()`
  (line 1560) -- because the setup page is served in AP mode. It must come
  after `esp_wifi_start()` (the driver rejects `esp_wifi_set_ps()` before the
  interface exists). Rationale in one line: this is a wall clock on mains and
  never on a battery, so link latency beats modem sleep. `CONFIG_PM_ENABLE`
  stays off; no Kconfig entry was added -- the setting is a runtime call, not a
  build option.
- **Scope 1b -- mesh-node selection (same file, `svc_network.c`).** The
  STA config left `wifi_sta_config_t.scan_method` at `WIFI_FAST_SCAN` (the
  enum's zero value, and what `memset` gives): the scan ends at the **first**
  beacon whose SSID matches, so with one SSID across several mesh nodes the
  station associates to whichever node answers first, not the strongest --
  and `sort_method` never gets the chance to rank anything. The config now sets
  `scan_method = WIFI_ALL_CHANNEL_SCAN` and
  `sort_method = WIFI_CONNECT_AP_BY_SIGNAL` (line 1532), so every channel is
  scanned and the matching BSSIDs are ranked by signal. Note
  `WIFI_CONNECT_AP_BY_SIGNAL` is also the zero value of its enum, so
  `scan_method` is the effective change; the sort is spelled out to keep the
  intent visible across a future enum reorder. `threshold.rssi` is
  **deliberately left unset**: a floor makes the station refuse an AP it can
  hear, and in a weak-signal home that trades a slow link for no link at all;
  the connect decision stays "any matching node", only the order changed. New
  INFO line in the GOT_IP handler (line 1095) -- `AP BSSID <mac> rssi <n> dBm
  channel <c>` via `esp_wifi_sta_get_ap_info()` -- once per link that reaches
  an IP, so the node choice is visible in a field log; a failed read is a WARN,
  never a link problem. It is read at GOT_IP rather than at
  `WIFI_EVENT_STA_CONNECTED` because the connected event carries the BSSID but
  **no RSSI**. No Kconfig entry and no build flag: both are `wifi_config_t`
  members. Cost: a full scan visits every channel before associating, so the
  first connect after boot (or after a disconnect) takes one scan pass longer
  than the fast scan did -- a one-off per connect, not per packet, and it
  happens before GOT_IP so no traffic is delayed by it.
- **Scope 2 -- LWIP: verified, nothing to change.** `sdkconfig.defaults`
  lines 205-208 already hold `CONFIG_LWIP_MAX_SOCKETS=16`,
  `CONFIG_LWIP_TCP_SND_BUF_DEFAULT=11520`, `CONFIG_LWIP_TCP_WND_DEFAULT=11520`,
  `CONFIG_LWIP_TCP_RECVMBOX_SIZE=10`, and the persisted (gitignored)
  `sdkconfig.single_mcu`, `sdkconfig.single_mcu_rig` and
  `sdkconfig.single_mcu_rig_debug` already carry 11 520 for both the send
  buffer and the window, so the effective value in the built image is 11 520.
  The `tcp tx win: 5760` line in `logs/cap.txt` is an old capture, not the
  current config. No `sdkconfig.defaults` edit, so **no `sdkconfig.*` delete and
  no full rebuild is needed for this branch**. **Superseded 2026-12-27 by Phase E**
  (`CONFIG_LWIP_TCP_SND_BUF_DEFAULT` / `CONFIG_LWIP_TCP_WND_DEFAULT` 23040,
  `CONFIG_LWIP_TCP_RECVMBOX_SIZE` 18, plus
  `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y` -- the bulk-throughput section at the
  end of this file; the four lines now sit further down `sdkconfig.defaults`
  because the dated rationale blocks were added above them).
- **Scope 3 -- gzip + revalidation.**
  - `tools/gzip_index.py` (new, stdlib only -- `gzip`, `pathlib`, `argparse`;
    `compresslevel=9`, `mtime=0` so the same page always produces the same
    bytes and the ninja cache stays warm) turns `www/index.html` into an
    `index_html_gz[]` array plus `index_html_gz_len` and the two ETag strings.
    Measured on the current page: **94 763 B raw -> 24 681 B gzip (26.0 %)**;
    the script self-checks the `gzip.decompress` round trip.
  - `components/svc_http/CMakeLists.txt` runs that script at **CMake configure
    time** into the component build directory (never committed, so it cannot go
    stale in the tree) and adds the generated `.c` to `SRCS`. It is NOT an
    `add_custom_command`, for two reasons recorded in the file: the early
    expansion pass includes component CMakeLists in script mode
    (`CMAKE_BUILD_EARLY_EXPANSION`, where `add_custom_command` is not
    scriptable), and component `SRCS` are made absolute while CMake's Ninja
    generator writes a custom command output as a build-root-relative path --
    ninja then has no rule for the object's source. A `file(GLOB ...
    CONFIGURE_DEPENDS)` on the page and the script re-runs CMake (and so
    re-gzips) whenever either changes.
  - `components/svc_http/src/svc_http.c` -- `get_html_handler()` (line 414):
    substring test for `gzip` in `Accept-Encoding` (64-byte buffer; a truncated
    or absent header falls back to the raw array, which is always a valid
    answer); `Cache-Control: no-cache`, `Vary: Accept-Encoding` and an `ETag`
    (`"94763-bef7f470"` raw, `"94763-bef7f470-gz"` gzip) on both forms;
    `If-None-Match` (exact or `*`) answers `304 Not Modified` with an empty
    body; `Content-Encoding: gzip` is set only on the gzip branch.
    `esp_http_server` has no API to suppress `Content-Length`, so the 304
    carries `Content-Length: 0` -- noted in the code.
- **Scope 4 -- `send_wait_timeout` 10 s -> 3 s (`components/svc_http/src/svc_http.c`,
  `svc_http_start()`).** One send that cannot make progress inside the window
  aborts the response (`httpd_send_all()` -> `ESP_ERR_HTTPD_RESP_SEND`), but
  because the server is a **single task** that deadline is not per-client: it
  is how long one stalled client blocks **every** other client. 10 s was the
  wrong number for a one-task server and is what turned a stale browser socket
  into a 10 s hole for every other request; **3 s** bounds the damage. It costs
  nothing legitimate -- the gzip body is 24 681 B and reads well within 3 s, so
  a slow client is not truncated. With the root cause above fixed this is the
  safety net for the next phone that leaves a socket open, and it is a member
  of `httpd_config_t`, so no Kconfig and no LWIP table change.
- **Builds (2026-12-26, this tree -- Scopes 1, 1b and 3 -- no compiler warnings
  beyond the pre-existing `ESP_IDF_VERSION` vendor Kconfig warning; both
  figures reproduced on two consecutive identical runs):** `pio run -e
  single_mcu_rig` **SUCCESS** (RAM 29.7 % = 97 244 / 327 680 B, Flash 41.9 % =
  1 757 233 / 4 194 304 B; the OOBE entry's figures for the same tree were
  97 228 / 1 731 497, so **+16 B RAM / +25 736 B flash**) and `pio run -e
  single_mcu` **SUCCESS** (RAM 18.7 % = 61 420 / 327 680 B, Flash 32.3 % =
  1 353 337 / 4 194 304 B; baseline 61 408 / 1 325 505, so **+12 B RAM /
  +27 832 B flash**). The flash growth is the second copy of the page
  (24 681 B gzip array beside the 94 763 B raw one -- the raw copy stays,
  identity fallback for clients without gzip); Scope 1b adds +808 B (rig) /
  +796 B (V4) of that -- the new BSSID/RSSI log line and the `esp_wifi_sta_
  get_ap_info()` call -- and no static RAM. The gzip-only tree measured
  1 756 425 / 1 352 541.
  Environment note from this session: the first `single_mcu` configure failed
  with `managed_components/lvgl__lvgl/demos/music/assets/
  img_lv_demo_music_btn_list_pause.c does not exist` after the component
  manager re-fetched `managed_components/`; deleting `managed_components/`
  (generated, gitignored) and rebuilding fetched a complete copy and the build
  passed.
- **Host suite:** `make -C hal_audio_host_tests -B test` -> **PASSED (295
  checks, 0 failures)** -- no audio code was touched.
- **Scope 4 build check (2026-12-26, this tree):** `pio run -e single_mcu_rig`
  **SUCCESS** -- RAM 29.7 % = **97 244** / 327 680 B, Flash 41.9 % = **1 757 233**
  / 4 194 304 B; `pio run -e single_mcu` **SUCCESS** -- RAM 18.7 % = **61 420** /
  327 680 B, Flash 32.3 % = **1 353 337** / 4 194 304 B. Both are **byte-identical
  to the pre-Scope-4 figures** above: 10 -> 3 is a constant fold, no code or
  table grew. Host suite re-run for this change: **PASSED (295 checks, 0
  failures)**.
- **Measured on hardware (2026-12-26):** ping **6 ms** (was 77 ms), link RSSI
  **-40 dBm** (was -85 dBm on the far mesh node), and `GET /` with gzip
  **instant** when no browser was holding connections -- these three close the
  earlier (b), (c) and (e) questions and are what identified the starvation
  root cause recorded above.
- **PENDING (human, on hardware) -- what is still open:** (a) the boot log
  carries `WiFi power save: NONE (mains-powered)` (svc_network.c:1184) --
  **corrected 2026-12-27: the `tcp tx win: <n>` half of this check has no
  producer in the tree.** A grep of `components/`, `main/` and the IDF `lwip` /
  `esp_netif` sources finds no such log line; the only copy is the old
  `logs/cap.txt` capture quoted above. The window size can therefore be read
  only from the sdkconfig, and since Phase E it is 23040;
  (d) a phone reload of `/` answers **304** and re-renders the page; (f) with a
  browser left open on `/` the setup page still loads within a few seconds (the
  starvation case is gone, not merely masked) and a client that vanishes
  mid-send costs the server ~3 s instead of ~10 s. Closed on hardware
  2026-12-26: (b) ping 6 ms, (c) gzip `GET /` instant, (e) link RSSI -40 dBm.
  The 1 967 B/s / 77 ms / -85 dBm readings stay recorded above as the "before".
- **Not in scope / not changed:** the web UI HTML/JS, audio, display, prayer
  and board code, the LWIP table, and any Kconfig symbol.

### OOBE WiFi QR setup screen (LVGL) (2026-12-26, branch `feat/oobe-wifi-qr-screen`)

**What it is.** While `svc_network` is in AP mode the rig's panel shows a
dedicated setup screen instead of the prayer face: the title
"ChronoLink Setup", a **180 x 180** dark-on-light QR encoding
`WIFI:T:WPA;S:<ssid>;P:<pass>;;`, the SSID and the passphrase in plain text
under it, and the portal hint "Join this WiFi, then open 192.168.4.1". The
moment the AP goes down (phone saved home credentials, or the provisioning
idle/absolute timeout fired) the screen is deleted and the face screen is
loaded back -- in the same `lvgl_task` iteration, before the feeds run.

- **Files:**
  - `components/ui_lvgl/src/lvgl_port.c` -- new "OOBE provisioning screen"
    section (`lvgl_setup_teardown()` :844, `lvgl_setup_build()` :869,
    `lvgl_setup_fill()` :965, `lvgl_feed_setup()` :1058) and its call at the
    top of the loop (:1113). While `lvgl_feed_setup()` returns true the four
    face feeds (`prayers`, `clock`, `sensors`, `indicators`) are **skipped**,
    which is what keeps the face from redrawing under or over the setup
    screen; they resume on the tick the panel is handed back (their throttles
    only ever make them more due, never less).
  - `components/ui_lvgl/CMakeLists.txt` -- `svc_network` added to `REQUIRES`
    (app band -> service, the downward direction; header only on V4, where
    all three objects are empty, so the V4 link line reorders at most).
  - `sdkconfig.defaults` -- **`CONFIG_LV_USE_QRCODE=y`** (see the Kconfig note
    below).
- **Identity: read on entry, never cached.** `svc_network_get_ap_ssid()` (cap
  33: 32-char 802.11 SSID + NUL) and `svc_network_get_ap_passphrase()` (cap
  **17**, the getter's own `AP_PASS_BUF_LEN`: a smaller buffer is
  `ESP_ERR_INVALID_ARG`, not a short read) are read on the LVGL task (core 1)
  and kept nowhere in this file. The passphrase is a per-entry random draw that
  `svc_network` clears in `svc_network_stop()`, so no copy survives a
  stop/start: the screen is deleted when `svc_network_is_ap_mode()` goes false
  and rebuilt from the getters on the next entry. Only two places hold it --
  the QR canvas and the passphrase label -- both children of the setup screen.
- **Not ready yet:** `ESP_ERR_INVALID_STATE` is the documented "AP up, identity
  not generated" and the expected answer on the first ticks of an AP session.
  The screen shows **"Preparing setup..."** and `lvgl_setup_fill()` is retried
  every tick, so no half identity is ever drawn (the legacy
  `render_ap_screen()` policy). Any other error is logged once. The 4.1 KB QR
  canvas is only created once both getters have answered.
- **Auto-dismiss, no leak:** teardown loads the face screen **first**
  (`lv_scr_load(s_face_scr)`, captured with `lv_disp_get_scr_act()` before the
  setup screen is loaded), then `lv_obj_del()`s the setup screen, which takes
  the QR canvas, the four labels and the placeholder with it; `lv_qrcode.c`'s
  destructor frees the canvas buffer back to the LVGL pool. A build that fails
  part-way deletes what it created before returning, so a retry cannot pile
  objects up. `lv_scr_load()` is used, never `lv_scr_load_anim(..., auto_del)`
  -- the face screen must survive.
- **What it does NOT show:** the API token. This screen exists to join a WiFi
  network, not to start a web session. The WiFi credentials are shown in plain
  text on purpose (they are the fallback the QR exists for).
- **Two literals restated, both documented in the code:** the palette
  (`LVGL_SETUP_COLOR_*`, mirroring `ui_prayer_face.c`'s private `FACE_COLOR_*`)
  and the portal address `192.168.4.1` (the same literal the legacy AP screen
  draws, `ui_producer.c:1567-1570`; `svc_network` has no getter for the AP's IP
  -- `svc_network_get_ip_str()` is the STA address and is NULL while the AP is
  up).
- **Kconfig (change checklist a-c-e):** `CONFIG_LV_USE_QRCODE` is a build-time
  feature gate (a). Intent source `sdkconfig.defaults` (this change);
  resolution point LVGL's own Kconfig -> `sdkconfig.h` ->
  `lv_conf_internal.h:2165-2169` (`LV_USE_QRCODE`); consumers
  `managed_components/lvgl__lvgl/src/extra/libs/qrcode/lv_qrcode.c` (compiled
  only when on) and `lvgl_port.c:793` (`#error` gate) / `:1011` / `:1023` (the
  calls). Effective value **n -> y** in both build trees. LVGL's default for it
  is n and both persisted configs said `# CONFIG_LV_USE_QRCODE is not set`, so
  the line was mirrored into `sdkconfig.single_mcu` and
  `sdkconfig.single_mcu_rig` (git-ignored; a fresh clone regenerates it from
  the defaults -- the same one-line mirror used for the LWIP symbols).
  `LV_USE_CANVAS`, which the QR widget's base class needs, is LVGL's
  default-on and was already `y` in both files; not pinned.
- **LVGL heap:** the QR canvas is an `INDEXED_1BIT` buffer,
  `((180+7)>>3) * 180 + 8` palette = **4,148 B**, plus ~1 KB of objects. The
  face is measured at 15,484 B free / 15,364 B biggest block after it is built
  (see "LVGL heap after the face is built" above), so the setup screen fits
  with roughly 10 KB still free.
- **Builds (2026-12-26, this tree, branch `feat/oobe-wifi-qr-screen`, both
  after a forced CMake reconfigure -- `REQUIRES` and `sdkconfig.defaults`
  both changed, so LVGL and the framework rebuilt):**
  `pio run -e single_mcu_rig` **SUCCESS** -- RAM **97,280** / 327,680 B
  (29.7 %), Flash **1,767,961** / 4,194,304 B (42.2 %); baseline on `main`
  97,244 / 1,757,233, so **+36 B RAM / +10,728 B flash** (the QR encoder
  `qrcodegen` + `lv_qrcode` + the setup screen). `pio run -e single_mcu`
  **SUCCESS** -- RAM **61,404** / 327,680 B (18.7 %), Flash **1,353,329** /
  4,194,304 B (32.3 %); baseline 61,420 / 1,353,337, so **-16 B RAM / -8 B
  flash** (link order only; the three `ui_lvgl` objects stay empty). The V4
  gate holds: `nm firmware.elf` is **EMPTY** for
  `\blv_|dm_refuse|ui_prayer_face|ui_face_`, and `lv_qrcode*` is absent from
  the V4 image. Rig `nm` carries `lv_qrcode_create`, `lv_qrcode_update`,
  `qrcodegen_encodeBinary` and the four `lvgl_setup_*`/`lvgl_feed_setup`
  symbols. No new compiler warnings (only the pre-existing
  `ESP_IDF_VERSION` Kconfig warning).
  Environment note: the first rig build died with `internal compiler error:
  Segmentation fault` in the framework's `esp_lcd_panel_rgb.c:741` during the
  full rebuild; the identical retry succeeded -- a gcc crash, not this code.
- **Host suite:** `make -C hal_audio_host_tests -B test` -> **PASSED (295
  checks, 0 failures)** -- no audio code touched. `make` is not on the default
  PATH on this machine; it is `D:\tools\msys64\usr\bin\make.exe`.
- **PENDING (human, on hardware):** factory-reset the rig -> the panel shows
  the QR plus the SSID and passphrase lines; a phone camera scan joins the AP
  `ChronoLink-<MAC4>`; entering the home WiFi -> the AP goes down and the panel
  auto-returns to the clock face. Boot log expected in order: `setup screen
  loaded: waiting for the AP identity` -> `setup QR drawn: <n> B join string
  for SSID ChronoLink-<MAC4>` -> (after credentials) `setup screen dismissed:
  provisioning AP down, face restored`. Also unmeasured on hardware: the
  screen's own LVGL heap cost after a teardown/entry round trip (read the
  `lvgl heap:` line -- the face's build-time line should be the same before
  and after).
- **Not in scope / not changed:** `ui_producer.c` (the legacy AP screen is
  untouched and still serves the V4 path), the HTTP portal and the API token,
  the audio / prayer / scheduler / network services, and any git operation.

### Setup-AP timeout crash fix + `wifi_set` / `api_token` bench commands (2026-12-26, branch `feat/oobe-wifi-qr-screen`)

**What it is.** Three bench-facing changes for the OOBE path: one crash fix and
two serial-console commands; no new device feature surface.

- **Crash fix — a setup AP with no credentials reboots instead of
  re-initialising WiFi in place.** When the provisioning idle (15 min) /
  absolute (30 min) timeout expired on a device that still had nothing in NVS
  `wifi`, `recovery_exit_worker()` ran the documented chain:
  `svc_network_stop()` -> 10 min cooldown -> `s_setup_reentry_timer` ->
  `setup_reentry_worker()` `stop()` + `start()`. Every cycle is a full
  `esp_wifi_stop()` / `esp_wifi_deinit()` / `esp_netif_destroy_default_wifi()`
  teardown followed by `esp_wifi_init()`, and after a few cycles the driver's
  internal event-buffer allocation failed (`alloc eb len=752 type=4 fail`)
  before the WiFi task dereferenced the NULL it had been handed:
  `LoadProhibited`. `recovery_exit_worker()` now reads NVS first, and when it is
  still empty calls `esp_restart()` (log: `setup AP timed out with no credentials
  stored; rebooting for a clean setup AP`) before any teardown. A clean boot
  rebuilds the driver from an unfragmented heap and lands on the first-boot
  setup AP, so the bench gets a stable AP with a fresh passphrase instead of a
  panic.
  - **Unchanged on purpose:** the first-boot AP path in `svc_network_start()`
    (no credentials -> `AP_MODE_SETUP`); the Recovery exit (it has credentials
    to return to -> STA); and the Setup exit that DID get credentials during the
    session (the portal's `/api/wifi` -> cooldown + re-entry, whose `start()`
    takes the STA branch).
  - File: `components/svc_network/src/svc_network.c` -- `recovery_exit_worker()`,
    plus the `esp_system.h` include comment (now naming `esp_restart()`) and the
    `arm_setup_reentry()` comment (a setup exit with no credentials no longer
    comes through it).

- **`wifi_set <ssid> <pass>` -- serial provisioning for the bench.** New command
  on the existing `audio_test` console (USB-Serial-JTAG REPL):
  `svc_network_set_credentials(argv[1], argv[2])` then `esp_restart()`, printing
  `creds saved, rebooting to STA` on success. It is the bench bypass for the
  whole OOBE path -- no AP to join, no QR to scan, no portal -- and it applies
  the credentials by rebooting, because `svc_network_set_credentials()` only
  writes NVS (`svc_network.h`: "Does NOT reconnect") and the console must not
  drive `svc_network_stop()` / `svc_network_start()` against the network
  service's own workers. On `ESP_ERR_INVALID_ARG` (empty SSID, ssid > 32,
  pass > 64) or an NVS write failure it prints
  `wifi_set: refused (<code>) -- nothing stored, not rebooting` and does **not**
  reboot. A passphrase with spaces uses the console's own quoting
  (`wifi_set MyNet "my pass phrase"`); an open network is the empty string
  (`wifi_set MyNet ""` -- `esp_console_split_argv()` yields a real empty argv
  entry for `""`).
  - Files: `components/audio_test/src/audio_test.c` (includes `svc_network.h` +
    `esp_system.h`, `cmd_wifi_set()`, `s_wifi_set_cmd`, its registration, and the
    `bench console up` line, which now lists all five commands),
    `components/audio_test/CMakeLists.txt` (`svc_network` added to `REQUIRES`
    with a comment; `esp_system` is an implicit common requirement, which is why
    `svc_http.c` can call `esp_restart()` without listing it).
- **`svc_http_get_api_token(char *out, size_t cap)` -- the token readout.**
  New public accessor (`svc_http.h`, defined at the end of `svc_http.c`): copies
  the 16-hex API token out NUL-terminated. `ESP_ERR_INVALID_ARG` for a NULL
  `out` or `cap < 17` (a token that does not fit is never truncated, same rule
  as `svc_audio_play_asset()`), `ESP_ERR_INVALID_STATE` when
  `s_server == NULL || s_api_token[0] == '\0'` -- i.e. `svc_http_start()` never
  ran or failed at `httpd_start()`; both `s_api_token` and `s_server` are
  written only inside `svc_http_start()`. Read-only by construction: it never
  generates, rotates or logs the token, so it cannot lock an installer out.
  `memcpy` of `sizeof(s_api_token)` includes the terminator. The copy is not
  constant-time on purpose -- this is an accessor, not a comparison;
  `require_auth()` keeps `ct_str_eq()`. This is also the seam the future Device
  Info screen will read.
- **`api_token` -- print it on the bench console.** `argv`-less command on the
  same `audio_test` REPL (`argc != 1` -> `usage: api_token   (no arguments)`),
  reads into a 64-byte buffer and prints `api token: <16 hex>`; on error prints
  `api_token: unavailable (<code>) -- HTTP server not up` and returns 1 (never
  prints an unwritten buffer, never crashes). `main.c` starts `svc_http_start()`
  before `audio_test_console_start()`, so `INVALID_STATE` here means the HTTP
  server itself is down.
  - **Trust model:** physical access to the USB-Serial-JTAG console IS the
    credential -- same as `wifi_set`, and the same physical-possession argument
    the provisioning AP relies on. Bench-only: `audio_test.c` is compiled only
    with `CONFIG_AUDIO_TEST_ENABLE` (rig), never on V4, so the production image
    has no such command. `audio_test` `REQUIRES` gained `svc_http` (comment in
    `CMakeLists.txt`; no cycle -- `svc_http` requires nothing from `audio_test`).
- **Builds (2026-12-26, this tree, after the root `CMakeLists.txt` mtime bump --
  the `audio_test` `REQUIRES` change needs a CMake reconfigure):**
  `pio run -e single_mcu_rig` **SUCCESS** -- RAM **97,276** / 327,680 B
  (29.7 %), Flash **1,769,113** / 4,194,304 B (42.2 %); before this change
  97,260 / 1,767,181, so **+16 B RAM / +1,932 B flash**. `pio run -e single_mcu`
  **SUCCESS** -- RAM **61,408** / 327,680 B (18.7 %), Flash **1,353,509** /
  4,194,304 B (32.3 %); before 61,424 / 1,352,197, so **-16 B RAM / +1,312 B
  flash**. Rig `nm` carries `cmd_api_token`, `s_api_token_cmd`,
  `cmd_wifi_set`, `s_wifi_set_cmd`, `svc_network_set_credentials` and
  `svc_http_get_api_token`. V4 `nm` carries **none** of the console symbols
  (`cmd_api_token`, `s_api_token_cmd`, `cmd_wifi_set`, `s_wifi_set_cmd`):
  `audio_test.c` is not compiled there (`CONFIG_AUDIO_TEST_ENABLE` is n), and
  `svc_http_get_api_token` is dropped by `--gc-sections` because nothing
  references it on that image (`svc_network_set_credentials` stays -- the web
  portal's `POST /api/wifi` uses it). No new
  compiler warnings (only the pre-existing `ESP_IDF_VERSION` Kconfig warning).
- **Host suite:** `make -C hal_audio_host_tests test` -> **PASSED (295 checks, 0
  failures)** -- no host-testable code touched.
- **Docs updated in the same change:** `docs/Architecture.md` §4.3 (mermaid +
  prose), `docs/boot.md` (setup-exit paragraphs), `docs/bringup.md` (item 7,
  timeout expectations), `docs/STATUS.md` (this section, the Setup AP timeout
  parity row, the `svc_network` timeout bullet).
- **PENDING (human, on hardware):** on the rig, factory-reset -> let the setup AP
  time out with nothing stored -> the serial log shows
  `setup AP timed out with no credentials stored; rebooting for a clean setup AP`,
  the board comes back with the setup screen and a new passphrase, and no
  `alloc eb len=752` / `LoadProhibited` appears; then `wifi_set <ssid> <pass>` in
  the console -> `creds saved, rebooting to STA` -> the next boot connects as
  STA. And `api_token` in the console -> `api token: <16 hex>` matching the value
  in NVS / the web UI's Setup Authentication field; a `POST /api/reboot` with
  that token as `X-Chronolink-Auth: Bearer <token>` answers 200.

### Touch menu overlay + Device Info screen (LVGL) (2026-12-26, branch `feat/touch-menu-device-info`)

**What it is.** The rig's clock face now has an on-device settings sheet: a
**long-press (>= 500 ms)** anywhere on the face, or a **tap in the top-right
50 x 50 px corner**, opens a semi-transparent overlay over the face with the
controls a user needs without a browser or a serial cable -- backlight,
adhan volume, adhan mode, night lamp, Test adhan, Device info, Close -- and the Device Info
page shows the IP, the firmware version, the API token as text and a QR that
encodes `CHRONOLINK_TOKEN:<token>`. The overlay closes on Close, on the Close
button of either page, or after **10 s with no touch** (auto-dismiss).

- **Files:**
  - `components/ui_lvgl/include/ui_menu.h` + `src/ui_menu.c` (new, the whole
    body under the board guard, so V4 compiles an empty TU): the overlay, its
    two pages, the gesture detector and the actions. Public surface:
    `ui_menu_init()`, `ui_menu_on_touch()`, `ui_menu_poll()`,
    `ui_menu_is_open()`, `ui_menu_close()` -- all on the LVGL task, enforced at
    run time by an owner-task handle (one warning per boot) the way
    `ui_prayer_face.c` does.
  - `components/ui_lvgl/src/lvgl_port.c`: the `EVENT_TOUCH_INPUT` subscription
    (`s_touch_q`, depth 8, in `lvgl_port_start()` after the prayer queue), the
    drain (`lvgl_feed_touch()`, new "Touch feed" section) called once per
    10 ms iteration, `ui_menu_init()` in `lvgl_task`, and the setup-screen
    hand-over (the menu is closed on the tick `lvgl_feed_setup()` returns true
    and touch is discarded while the setup screen owns the panel).
  - `components/ui_lvgl/CMakeLists.txt`: `src/ui_menu.c` added to `SRCS`;
    `svc_touch`, `svc_backlight`, `svc_audio`, `svc_http` and `esp_app_format`
    added to `REQUIRES` (comment in the file). Root `CMakeLists.txt` mtime
    bumped -- an `SRCS`/`REQUIRES` change needs the CMake reconfigure
    (`.clinerules` "Build gotchas").
  - `components/event_bus/include/event_bus.h`: **the twelfth boot rule**
    (`ui_lvgl` `EVENT_TOUCH_INPUT`) is listed, and
    `EVENT_BUS_BOOT_SUBSCRIPTIONS` 11 -> **12** with
    `EVENT_BUS_BOOT_HEADROOM` 5 -> **4** (capacity 16 unchanged, the equality
    `_Static_assert` still holds).
- **Why an overlay on `lv_layer_top()` and not a screen.** `lv_scr_load()`
  would replace the display's active screen, and the face's screen is what
  `lvgl_setup_teardown()` loads back; the top layer also needs no cooperation
  from `ui_prayer_face.c` (the face's screen, widget tree and layout constants
  are untouched, and its feeds keep running behind the sheet -- the clock ticks
  through the 94 % navy, 240/255). The top layer sits above every screen, so the
  port's setup-screen edge closes the menu instead of letting it cover the
  setup QR.
- **Touch model: raw events, no LVGL input device** (the shape `ui_producer.c`
  uses for its control page). `svc_touch` publishes display-space coordinates
  (rotation/mirroring applied) on `EVENT_TOUCH_INPUT`; the port drains the
  8-deep queue every 10 ms and hands each 6-byte payload to
  `ui_menu_on_touch()`. The gesture is decided while the menu is closed and an
  action runs on **DOWN** while it is open -- which is what makes a long-press
  that opened the menu unable to click the button under the finger when it
  lifts. A MOVE of more than 24 px cancels the press; a press that hit a button
  is marked spent before the action runs, so holding Close cannot re-open the
  sheet. `ui_menu_poll()` fires the 500 ms long-press while the finger is
  still down and the 10 s auto-dismiss; any touch event restarts the 10 s.
- **Geometry: one source of truth per control.** `menu_close_rect()`,
  `menu_step_rect()`, `menu_wide_rect()`, `menu_hijri_rect()`,
  `menu_hijri_value_rect()`, `menu_info_back_rect()` and
  `menu_qr_box_rect()` return the same `ui_menu_rect_t` that positions the
  widget and that the hit test (`s_rect[]`, half-open edges) reads, the shape
  `ui_producer.c`'s `control_layout()` uses. The two right-hand corners and the
  close button derive their x from `lv_disp_get_hor_res()`; the y column is
  fixed and `_Static_assert`-gated inside the 480 x 320 frame. The sheet is
  **seven rows at 32 px with 4 px of air** since the Hijri row was added
  (2026-12-26): `UI_MENU_ROW_COUNT 7`, `UI_MENU_ROW_STEP 36`, last row
  `UI_MENU_ROW_HIJRI 6`, so `44 + 6 x 36 + 32 = 292` clears the status line,
  which moved 272 -> `UI_MENU_STATUS_Y` **296** (ends 312, inside the 320 px
  panel). The air is what bought the row; every touch target kept its 32 px
  height. `_Static_assert`s gate the last-row index, the Hijri `+` button
  ending inside the right margin (180 + 48 + 140 + 48 = 416 <= 464), the
  status line inside the panel and the last row above it. It was six rows at
  32 px / 6 px of air, and five at 36 / 8 before that. The root's background opacity is pinned as a number,
  `UI_MENU_ROOT_OPA` = **240** = 94 % of LVGL's 0..255 scale (asserted into
  `(LV_OPA_90, LV_OPA_COVER]`), and the `menu opened` line prints
  `bg opa 240/255 (94%)` -- it was 204 (`LV_OPA_80`, 80 %) until the 2026-12-26
  bench found the clock face still out-reading the rows; 240 leaves the face as
  a faint background and is still below `LV_OPA_COVER`, so the sheet stays an
  overlay rather than a screen.
- **Hit test: strictly inside, nothing runs on the background.** `menu_hit_test()`
  returns the first `s_rect[]` that *strictly* contains the point (half-open on
  every edge, so a point on a right/bottom edge and the 4 px of air between two
  rows belong to no button), never matches a control the current page did not
  build (zero rect), and refuses any coordinate outside the display frame the
  sheet was drawn in (`lv_disp_get_hor_res/ver_res`; a zero frame skips the
  check). `UI_MENU_BTN_NONE` is the background: `menu_run_action()` is only
  reached when the hit test returns a real button, so a tap on bare sheet, in a
  gap or off-frame does nothing. Every press logs one line on the LVGL task --
  `touch DOWN (400,300) -> background (btn -1, settings page)` /
  `touch DOWN (300,130) -> adhan mode (btn 4, settings page)` -- which is what
  separates a tap that missed from a coordinate that arrived in another frame
  (answered 2026-12-26: the panel reports 320x480 portrait, the rig publishes
  480x320 at `touch_rotation` 1, see "Touch frame measured" below).
- **Main page, and what each control calls:** Backlight `-`/`+` 10 % per tap
  (`svc_backlight_get_percent()` / `svc_backlight_set_percent()`; in AUTO mode
  the setter stores the number without moving the pad, and the status line says
  so); Adhan volume `-`/`+` 10 % (`svc_config_get()` -> `adhan_volume`,
  `svc_config_set_adhan_volume()`); Adhan mode cycles **OFF -> FULL -> SHORT**
  (`svc_config_set_adhan_mode()` -- a 3-state cycle, not a 2-state switch: the
  enum has three values and hiding SHORT would make it unreachable from the
  panel); **Night lamp** cycles **OFF -> MANUAL -> AUTO** (`led_mode`, the
  WS2812B strip of `svc_led` -- *not* `night_lamp_enable`, the LCD night mode):
  the row reads `svc_config_get()->led_mode` and writes through
  `svc_led_set_mode()`, which persists via `svc_config_set_led_mode()` and
  wakes `svc_led`'s task, so the strip follows in under a second rather than on
  the 30 s tick (the web UI's `POST /api/config` and `ui_producer.c`'s control
  page call the same setter, one key). The schema has no forced-on override,
  so **MANUAL is the "on" state and the manual window lights the strip**
  (`led_manual_on_min`..`led_manual_off_min`, default 20:00-07:00 local); the
  status line prints that window with the state (`night lamp MANUAL: on
  20:00-07:00`) and the row prints the enum's own words -- OFF / MANUAL / AUTO,
  the vocabulary `svc_led.c`, `ui_producer.c`, the web UI and `GET /api/config`
  already use; **Test adhan** (`svc_audio_play_asset("/storage/adhan.mp3")`, a
  full manual playback -- `adhan_mode` OFF does not silence it, `svc_audio.h`);
  **Device info**; **Close**. Every service return is checked and lands on the
  status line with its code name as well as the log.
- **Device Info page:** `IP: <addr>` from `svc_network_get_ip_str()` (NULL ->
  `IP: not connected`, never `0.0.0.0`); `Firmware: <version>` and
  `Build: <date> <time>` from `esp_app_get_description()` -- the running image's
  own descriptor, i.e. what OTA and `esp_ota_get_partition_description()`
  report (no second version constant); the 16-hex token from
  `svc_http_get_api_token()` (the accessor the previous section added -- this
  is the "future Device Info screen" it named) and a **QR encoding
  `CHRONOLINK_TOKEN:<token>`**. A token error (server not up) draws
  `unavailable (<code>)` and **no QR**: a QR of an empty or stale string would
  scan as a credential that is not the token. The token lives only in label
  text and the QR canvas, both children of the overlay, both freed with it.
- **QR geometry:** payload 33 bytes (`CHRONOLINK_TOKEN:` + 16 hex) fits QR
  version 3 at ECC M (42 bytes); 29 modules at 6 px = **174 px**, and
  `lv_qrcode_update()` leaves no inner margin at that size (174 / 29 = 6
  exactly), so the white card around it (12 px each side, 198 x 198) is the
  quiet zone a scanner needs. `lv_qrcode_create()` / `lv_qrcode_update()` are
  the same widget the OOBE setup screen uses; the canvas is an `INDEXED_1BIT`
  buffer of `((174+7)>>3) * 174 + 8` = **3,836 B** of the 32 KB LVGL pool,
  created only while the info page is up.
- **Heap:** the overlay, its body, the page and the QR canvas exist only while
  the menu is open; switching pages cleans the body first (the two pages never
  share the heap) and Close/auto-dismiss is one `lv_obj_del()` of the overlay
  root. Each open and close logs one `lvgl heap: free ...` line so the bench
  can read the cost and its return against the face's build-time figure
  (15,484 B free after the face, above).
- **Not in scope:** no keyboard, no WiFi join, no reboot, no factory reset (the
  web UI keeps those); the face code, the legacy `ui_producer` control page, the
  HTTP portal and the audio/prayer/scheduler services are untouched; no new
  Kconfig symbol (the fonts and `CONFIG_LV_USE_QRCODE` were already on, and
  `ui_menu.c` `#error`-gates every symbol it names).
- **Builds (2026-12-26, this tree, after the root `CMakeLists.txt` mtime bump):**
  `pio run -e single_mcu_rig` **SUCCESS** -- RAM **97,420** / 327,680 B
  (29.7 %), Flash **1,778,445** / 4,194,304 B (42.4 %); before this change
  97,276 / 1,769,113, so **+144 B RAM / +9,332 B flash** (the menu code, its
  page strings, and the archive reorder from five new `REQUIRES` entries).
  `pio run -e single_mcu` **SUCCESS** -- RAM **61,420** /
  327,680 B (18.7 %), Flash **1,352,573** / 4,194,304 B (32.2 %); before
  61,408 / 1,353,509, so **+12 B RAM / -936 B flash** -- inside the V4 gate's
  +/-2 KB / +/-64 B band (link order only). Rig `nm` carries `ui_menu_init`,
  `ui_menu_on_touch`, `ui_menu_poll`, `ui_menu_is_open`, `ui_menu_close`,
  `menu_open`, `menu_build_main`, `menu_build_info`, `menu_build_page`,
  `menu_run_action`, `esp_app_get_description`, `svc_http_get_api_token`,
  `svc_audio_play_asset`, `svc_backlight_set_percent`,
  `svc_network_get_ip_str`. V4 `nm` is **EMPTY** for
  `\blv_|dm_refuse|ui_prayer_face|ui_face_|ui_menu|svc_http_get_api_token` (the
  gate holds, and this change adds `ui_menu` to the prefixes checked). No new
  compiler warnings (only the pre-existing `ESP_IDF_VERSION` Kconfig warning).
- **Host suite:** `make -C hal_audio_host_tests test` -> **PASSED (295 checks,
  0 failures)** -- no host-testable code touched.
- **Docs updated in the same change:** `docs/Architecture.md` (the `ui_lvgl`
  component row, the dependency mermaid -- `svc_http` added as a service node
  and `ui_lvgl`'s service edges -- and the "12 rules" paragraph),
  `docs/bringup.md` (Stage 2, "Rig only -- the LVGL touch menu": the bench
  steps and the log lines), `docs/DEFERRED_WORK.md` (the budget history),
  `docs/STATUS.md` (this section, the event-bus rule tally above, the
  `EVENT_BUS_BOOT_SUBSCRIPTIONS` history).
- **PENDING (human, on hardware):** on the rig, long-press the face -> the
  "Settings" sheet appears with `menu opened (long-press)` and the
  `menu open: lvgl heap free ...` line; `+`/`-` move the backlight and the
  volume and the status line names the new value; the mode button cycles
  OFF -> FULL -> SHORT; Test adhan plays; Device info shows the IP, the
  firmware string and the token, and a phone camera scans the QR as
  `CHRONOLINK_TOKEN:<16 hex>` identical to the web UI's Setup Authentication
  field; Close returns to the clock and `menu closed (close button)` prints the
  same free figure as the face's build-time `lvgl heap:` line; leaving the sheet
  untouched for 10 s logs `auto-dismiss: no touch for 10 s` + `menu closed
  (auto-dismiss)`.

**Night-lamp row (same branch, 2026-12-26).** The main page gained a sixth
row -- **"Night lamp"**, the Adhan-mode row's twin (one wide cycler button,
same rect function feeding the layout and the hit test): its label reads
`Lamp: <MODE>` from `svc_config_get()->led_mode` when the page is built and
after every action, and a tap cycles **OFF -> MANUAL -> AUTO -> OFF** through
`svc_led_set_mode()` (persists via `svc_config_set_led_mode()`, then wakes
`svc_led`'s task -- sub-second, not the 30 s tick). The three states are
`svc_config_led_mode_t`: `OFF`=0, `MANUAL`=1 (the "on" state, lit inside
`led_manual_on_min`..`led_manual_off_min`, default 20:00-07:00, lux ignored,
no forced-on override in the schema), `AUTO`=2 (Maghrib -> sunrise AND lux
hysteresis; on the rig `PDL_HAS_SENSOR_VEML7700` is 0, so AUTO holds the lamp
dark -- `svc_led` never reads a missing sensor as darkness -- and **MANUAL is
the state that lights the strip on the bench**). The label keeps the enum's
words (MANUAL, not ON) because
`svc_led.c`, `ui_producer.c`, the web UI and `GET /api/config` say the same;
the status line adds the window for MANUAL. Rows went 36 px / 8 px air ->
32 px / 6 px air to fit the sixth row (`44 + 5 x 38 + 32 = 266`, 6 px above the
status line at 272); frame, Close button and the Device Info page unchanged.
No new `REQUIRES` entry (`svc_led` was already listed for the port's indicator
poll), no new config field, no new NVS key. Opacity: `UI_MENU_ROOT_OPA` is
**240/255** since the 2026-12-26 fix below (it was 204); the `menu opened` line
prints `bg opa 240/255 (94%), 6 rows`. **Builds and the rig bench for this row
are pending** (human runs `pio run -e single_mcu_rig` / `-e single_mcu`,
`make -C hal_audio_host_tests -B test` and the V4 `nm` gate; this change adds
no host-testable code).

**Menu opacity + strict hit test (same branch, 2026-12-26, second round).** Two
bench findings, both in `ui_menu.c`, no API/config/NVS/`REQUIRES` change:

1. **Overlay too transparent.** `UI_MENU_ROOT_OPA` 204 -> **240** (LVGL 0..255,
   i.e. 94 %) because the clock face still read through the rows at 80 % and the
   buttons did not stand out. Still below `LV_OPA_COVER`, so it stays an overlay
   (the clock keeps ticking visibly behind the sheet). The assertion moved from
   `== LV_OPA_80` to `> LV_OPA_90 && <= LV_OPA_COVER`, the `menu opened` line now
   prints `bg opa 240/255 (94%)`, and `ui_menu.h` / the "Geometry" bullet above
   were corrected with it.
2. **Ghost touches on the background.** `menu_hit_test()` now states and enforces
   three rules that were previously implicit: half-open rects (already the case
   -- so no overlap or oversize rect existed to fix), zero rects for controls the
   page did not build, and **a coordinate outside the display frame is never a
   hit**. Only a real button reaches `menu_run_action()`; a miss is the
   background and runs nothing (no close-on-background: with the touch frame
   still unverified, a stray sample would dismiss the sheet silently).
   Every press now logs one line on the LVGL task --
   `touch DOWN (x,y) -> <name> (btn N, settings page)` where `<name>` is
   `background`, `backlight -`, `backlight +`, `adhan volume -`,
   `adhan volume +`, `adhan mode`, `night lamp`, `test adhan`, `device info`,
   `close` or `back` (and the page word is `device info` on the second page) --
   so the bench can tell "the tap missed" from "the coordinate
   arrived in another frame". The log is the diagnostic for the leading
   hypothesis (control-frame mismatch): the rig's panel is scanned portrait and
   the display frame is landscape via MADCTL `MV`, while the HIL clamps the
   FT6336U to 479x319 (`HAL_TOUCH_MAX_X/Y`); an axis-transposed touch frame
   would map a tap on a left-column label onto a `-` rect, which is exactly the
   reported symptom. That is a HIL/config question (`HAL_TOUCH_MAX_X/Y` +
   `touch_rotation`), out of scope for this UI fix and left for the bench data.
   **Builds and the rig bench pending** (human runs `pio run -e single_mcu_rig`,
   `pio run -e single_mcu`, `make -C hal_audio_host_tests -B test` and the V4
   `nm` gate). *(Answered the next session -- see "Touch frame measured + clamp
   swapped" below.)*

**Menu Hijri row + touch log level (2026-12-26, third round).** Bench finding:
the menu had no way to correct the Hijri date on the panel, and the touch
diagnostic was invisible.

1. **Seventh row: Hijri date.** One row `[ - ] [ date ] [ + ]` at
   `UI_MENU_ROW_HIJRI` (6, asserted last), label `Hijri date` in the left
   column, value at `UI_MENU_HIJRI_VALUE_W` (= the wide-button 140 px, the row
   that has to hold `15 Dhul Hijjah 1448`, 19 chars, so M14 with
   `LV_LABEL_LONG_CLIP` rather than wrap). `UI_MENU_ROW_STEP` 38 -> 36 and
   `UI_MENU_STATUS_Y` 272 -> 296 bought the row without shrinking any touch
   target; the 4 px of air between rows is the whole price (it was 6). Buttons
   `UI_MENU_BTN_HIJRI_DOWN` / `_UP` -> `menu_act_hijri(+-1)`: reads
   `svc_config_get()`, clamps with `SVC_CONFIG_HIJRI_OFFSET_MIN/MAX` (the two
   macros the setter and `POST /api/config` share), calls
   `svc_config_set_hijri_offset()`, refreshes the row and puts the resulting
   date on the status line (`Hijri 16 Dhul Hijjah 1448 (offset +1)`); a tap at
   the limit says `Hijri offset is already at its limit` and logs nothing. The
   row's text (`menu_hijri_text()`) is built exactly as the face's line is --
   `svc_time_get_snapshot()` `valid && !rtc_untrusted` gate, then
   `svc_config_get_hijri_date()` on the LOCAL date, no offset arithmetic of its
   own (the offset is applied once, inside the converter). `--` while the clock
   is untrusted. The face's own Hijri line follows on `lvgl_port.c`'s 10 s
   `lvgl_feed_hijri()` poll. `svc_time.h` added to the includes (no new
   `REQUIRES`: the component was already listed).
2. **Touch DOWN log is now INFO.** `svc_touch.c` logged its `DOWN raw (x,y) ->
   display (x,y)` pair at `ESP_LOGD`, and the persisted
   `sdkconfig.single_mcu`'s `CONFIG_LOG_MAXIMUM_LEVEL=3` compiles that out of
   the image -- so the one line the bench needed to compare a tap with the
   `ui_menu` hit-test line could never appear without a sdkconfig edit and a
   full rebuild (`esp_log_level_set()` cannot restore it). It is `ESP_LOGI` now,
   still one line per press (never per sample; MOVE and the synthetic UP stay
   silent), so a stock build prints both halves of the comparison. Docs updated
   with it: `bringup.md` §0.3 and the Touch stage step 2 (which no longer ask
   for LOG level 4), and the touch paragraph above.
3. **Touch misalignment is NOT fixed by this change.** Bench report: only some
   buttons fire, and the `-`/`+` controls act at the wrong place. The hit-test
   rects are shared with the widgets (one rect function per control), and the
   half-open hit test with the 4 px of air cannot turn a tap on the middle of a
   button into a neighbouring one -- so the fault is upstream of `ui_menu.c`,
   in the coordinate frame: `touch_rotation` / `touch_mirror_x` /
   `touch_mirror_y` (`POST /api/config`), or the HIL's `HAL_TOUCH_MAX_X/Y`
   = 479 x 319 clamp against a panel that is scanned in the other orientation.
   The instrument is now on by default: read `svc_touch: DOWN raw (x,y) ->
   display (x,y)` against `ui_menu: touch DOWN (x,y) -> <name>` for the same
   finger position, then sweep the 16 rotation x mirror combinations in
   `docs/bringup.md` Stage 2 and record the winner in `hardware.md` §5. **Open
   — needs the bench.**
4. **The clamp now reports what it destroys.** `HAL_TOUCH_Read()` clamped to
   479 x 319 and said nothing, so a reported y of 470 and a reported y of 319
   arrived upstairs as the same 319 -- the one measurement that settles
   `hardware.md` §5.1 (a) (does the bonded FT6336U report the panel's native
   320x480 or the landscape 480x320?) was not obtainable from the log. One `W`
   line per press now: `press (raw_x,raw_y) clamped to (x,y) by the 480x320
   frame: edge noise, or the panel reports another frame`, gated by a
   `s_clip_logged` flag so it fires on the first clipped
   sample of a press only (a MOVE-only press included, since `svc_touch` handles
   one whose DOWN was missed) and cleared on `NONE`/deinit. A press inside the
   frame logs nothing. **A line on a mid-glass tap means the frame is wrong, and
   the fix is `HAL_TOUCH_MAX_X/Y` *and* `HIL_TOUCH_MAX_X/Y` -> 319/479** (they must stay
   equal, `touch_api.h`), which turns `svc_touch`'s derived frame into
   rot 0/2 -> 320x480 and rot 1/3 -> 480x320 -- no new transform code, because
   `PANEL_W/H` already derive from `HIL_TOUCH_MAX_*`. Not changed here: the swap
   moves a real value that only the bench can confirm, and the default
   `touch_rotation` (0) would then have to become 1 or 3 for the landscape rig.
5. **Builds and the rig bench pending** (human runs `pio run -e single_mcu_rig`,
   `pio run -e single_mcu`, `make -C hal_audio_host_tests -B test` and the V4
   `nm` gate; this change adds no host-testable code).

**Touch frame measured + clamp swapped (2026-12-26, fourth round).** One bench
session settled `docs/hardware.md` §5.1 (a) and (b) and explained the menu taps
that logged `-> background`.

1. **The FT6336U reports the panel's native 320x480 portrait frame.** With the
   menu open, four taps on the right-hand `[+]` buttons (row 0 Backlight, row 1
   Adhan volume; hit rect x 308..356) logged
   `svc_touch: DOWN raw (53,135)`, `(56,150)`, `(99,144)`, `(98,140)` and
   `ui_menu: touch DOWN (53,135) -> background (btn -1, settings page)` for all
   four. Read through a quarter turn -- `(479 - raw_y, raw_x)` -- they land on
   (344,53) (329,56) (335,99) (339,98): row 0 (y 44..76), row 1 (y 80..112),
   inside the `[+]` column, in the order the operator tapped them. No other
   mapping puts four independent taps inside one 48 px-wide button. The old
   clamp (479/319) **never fired** in the session -- every raw coordinate was
   inside it -- so the `W` line could not have answered the question; the
   `DOWN raw -> display` pair (raised to INFO one round earlier) did.
2. **Clamp swapped to 319/479.** `HAL_TOUCH_MAX_X/Y` and `HIL_TOUCH_MAX_X/Y`
   are the panel's own frame now, and `touch_api.c` `_Static_assert`s that the
   two pairs are equal (both headers said "must stay equal"; nothing checked
   it). `svc_touch`'s `PANEL_W/H` derive from the HIL pair, so its frame table
   becomes rot 0/2 -> 320x480 and rot 1/3 -> 480x320 with **no transform code
   touched**: the rig wants **rotation 1, no mirror** -- `(479 - raw_y, raw_x)`
   -- and V4, whose display keeps the panel's portrait axes, keeps rot 0. The
   clamp `W` line stays, reworded to `... by the 320x480 panel frame: edge noise,
   or this panel reports another frame`, and is now a regression guard: a line on
   a mid-glass press means a different panel or bonding, not a mis-set rotation.
3. **The factory default stays rotation 0** (identity). Identity is the
   documented design (`svc_config.c`: nothing is silently rotated before an
   installer has tuned it on glass), and the frame is a panel fact rather than a
   rotation, so a fresh rig board needs `touch_rotation` 1 set once -- portal
   Touch Panel card or `POST /api/config` -- which persists in NVS.
   **Open question:** if a factory-fresh rig must work out of the box, the
   default has to become board-derived (`PDL_DISPLAY_ORIENTATION_LANDSCAPE`) or
   the rig's NVS has to be seeded; that is a config-ownership decision and is not
   taken here.
4. **Still open on the bench:** the Hijri row (date vs face, ± steps and the ±3
   clamp, persistence, status-line and log agreement) and a corner-tap open
   (`ui_menu` wants x >= 430; the session's one corner tap was raw (0,51) ->
   (428,0), 2 px short, so it is consistent with the mapping but is not proof).
5. **Builds pending** (human runs `pio run -e single_mcu_rig`, `pio run -e
   single_mcu`, `make -C hal_audio_host_tests -B test`, V4 `nm` gate). No
   `platformio.ini`, `sdkconfig.defaults` or component `CMakeLists.txt` change,
   so no CMake reconfigure: the HAL touch TU, the HIL adapter and `svc_touch`
   recompile. Docs in the same change: `hardware.md` §5.1 (the measurement,
   (a) and (b) closed), `hal.md`, `hil.md`, `bringup.md` Stage 2, and the touch
   sections of this file.

### Bulk-throughput diagnostics: `heap` / `wifi_bw` / `heapmon` bench commands, `req` trace lines and `/debug/bw` (2026-12-27, branch `fix/http-bulk-throughput-diag`)

**What it is.** Read-only diagnostics for the open `GET /` stall on the rig:
headers answer in ~11 ms, the body trickles at 0.5-2 KB/s, `/api/config`
(1 834 B) is instant, ping is perfect at 32 B and 1 400 B DF with 0 % loss, on
PC (Ethernet) and phone (WiFi) alike. Two suspects remain: 2.4 GHz 40 MHz
airtime, or WiFi TX-buffer / internal-DMA-RAM starvation (the earlier AP crash
logged `wifi:alloc eb len=752 type=4 fail`). Diagnostics only: no config
schema, no NVS, no `sdkconfig.defaults`, no V4 file, no audio/prayer/scheduler
logic. (Phases A-D below are diagnostics only. The **Phase E fix** at the end of
this section is a behaviour change, does touch `sdkconfig.defaults`, and closed
the stall: `GET /` 0.195 s / ~498 KB/s against the 506 B/s baseline. Its bench
instruments were then gated to the test-hook builds.)

- **`heap` -- serial console (`components/audio_test/src/audio_test.c`,
  `cmd_heap()`).** No arguments (`argc != 1` -> `usage: heap   (no arguments)`).
  Read-only, allocates nothing. One line per capability through
  `heap_caps_get_free_size()` / `heap_caps_get_largest_free_block()`
  (`esp_heap_caps.h`), plus `esp_get_minimum_free_heap_size()`:
  ```
  heap: internal free=<n> largest=<n>
  heap: dma free=<n> largest=<n>
  heap: spiram free=<n> largest=<n>
  heap: 8bit free=<n> largest=<n>
  heap: min_free=<n> (since boot)
  ```
  Caps: `MALLOC_CAP_INTERNAL`, `MALLOC_CAP_DMA`, `MALLOC_CAP_SPIRAM`,
  `MALLOC_CAP_8BIT` (internal + PSRAM). `min_free` is the since-boot low-water
  mark, so a transient collapse the instantaneous counters have recovered from
  still shows.
- **`wifi_bw <20|40>` -- serial console (same file, `cmd_wifi_bw()`).**
  `esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20 | WIFI_BW40)`, then read back
  with `esp_wifi_get_bandwidth(WIFI_IF_STA, &bw)` and log the result:
  `wifi_bw: STA bandwidth requested <want>, read back <20 MHz (HT20) | 40 MHz
  (HT40) | other> (<enum int>)` at INFO plus `wifi_bw: STA bandwidth = <rb>
  (requested <want>)` on the console. Any argument other than `20` or `40` (or
  a wrong argc) is refused with
  `usage: wifi_bw <20|40>   (STA channel width in MHz, runtime only)`. A set
  or readback failure prints the driver's `esp_err_to_name()` and returns 1
  (`-- is the STA up?` covers `ESP_ERR_WIFI_NOT_INIT` /
  `ESP_ERR_WIFI_NOT_STARTED`). **Runtime only**: no NVS write, no sdkconfig, no
  Kconfig -- the next boot returns to the image's width.
  **Enum naming (deviation from the task text, checked against the installed
  framework):** ESP-IDF 6 has no `WIFI_BW_HT20` / `WIFI_BW_HT40`.
  `components/esp_wifi/include/esp_wifi_types_generic.h` defines
  `wifi_bandwidth_t` as `WIFI_BW20 = 1`, `WIFI_BW40 = 2`, `WIFI_BW80`,
  `WIFI_BW160`, `WIFI_BW80_BW80`; the command uses `WIFI_BW20` / `WIFI_BW40`,
  the same two widths under the framework's real names.
- **`html start` / `html end` heap lines (`components/svc_http/src/svc_http.c`,
  `get_html_handler()` ONLY).** One line before and one after the single body
  `httpd_resp_send()`, exact format:
  `html %s: internal=%u dma=%u largest_dma=%u bytes=%u`, with `"start"` /
  `"end"`, `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`,
  `heap_caps_get_free_size(MALLOC_CAP_DMA)`,
  `heap_caps_get_largest_free_block(MALLOC_CAP_DMA)` and the body length
  (`index_html_len` raw / `index_html_gz_len` gzip). The two sends collapsed
  into one `httpd_resp_send(req, body, len)` behind a `body` / `len` pair; the
  send path, timeouts and socket config are unchanged, and the 304 branch keeps
  its own early return (no body, no lines). **Test-hook builds only since the
  Phase E cleanup (2026-12-27):** both lines sit in `#if HTTP_TRACE_ENABLED`
  blocks -- the `CHRONOLINK_TEST_HOOKS` condition -- so the production image
  carries no `largest_dma=` string. See the gate note at the end of the `req`
  bullet below.
- **`req` trace line (`components/svc_http/src/svc_http.c`, `req_trace()` at the
  top of the file).** One INFO line per served request, exact format:
  `req %.64s: fd=%d cli=%u mode=%s bytes=%u build_us=%lld send_us=%lld us=%lld
  err=%s` -- the URI, `httpd_req_to_sockfd()` (`fd`),
  `httpd_get_client_list()`'s open-socket count (`cli`),
  `svc_network_is_ap_mode()` / `svc_network_is_connected()` (`AP` / `STA` /
  `-`), the body bytes handed to the socket layer, then the three microsecond
  phases from `esp_timer_get_time()`: `build_us` = handler entry to the instant
  before the send (JSON build, NVS read, heap reads), `send_us` = the send call
  itself (every retry inside `httpd_send_all()` included), `us` = the total.
  `esp_timer` was added to the component's `REQUIRES` for the clock: it is NOT
  one of `requires_common` (`freertos esp_hw_support heap log soc hal esp_rom
  esp_common esp_system cxx esp_libc esp_stdio`), and the 100 Hz tick is 10 ms,
  far too coarse to split a handler from its socket write.
  Instrumented handlers: `GET /` (both the body path and the 304 early return,
  `bytes=0`), `/api/config` (success and the 500 path), `/api/prayers`,
  `/api/timetable`, the captive 302 (`captive_redirect_handler()`, H2 --
  `req->uri` is the **actual** redirected URI, which is how a browser's
  `/favicon.ico` shows up as a second `GET /` in AP mode) and the stock-404
  branch of `captive_not_found_handler()`. `send_json()` became
  `send_json_len(req, root, &len)` plus a one-line `send_json()` wrapper, so the
  JSON handlers report `bytes` without serialising twice; passing the length
  explicitly is identical to `HTTPD_RESP_USE_STRLEN` (which is `-1`, i.e. the
  framework did the same `strlen`). Read-only: no allocation, no blocking, no
  change to the send path, the timeouts or the socket config.
  **Gate (cleanup after the Phase E win, 2026-12-27):** `req_trace()`, its two
  helpers (`req_trace_open_clients()`, `req_trace_mode()`), the six call sites,
  the two `html` lines and every `esp_timer_get_time()` reading in the
  instrumented handlers now sit inside `#if HTTP_TRACE_ENABLED` blocks --
  `HTTP_TRACE_ENABLED` is `1` only when
  `CONFIG_CHRONOLINK_TEST_HOOKS || CHRONOLINK_TEST_HOOKS`, the same condition
  `/debug/bw` uses, and timestamp variables are declared inside the `#if` too so
  the production build has no unused-variable warning. The production image
  (`single_mcu`, `single_mcu_rig`) therefore prints no INFO line per served
  request at `LOG_DEFAULT_LEVEL=INFO` and carries neither format string. CI
  proves it: `.github/workflows/firmware-ci.yml`, step "Production image must not
  carry the throughput trace strings", greps the V4 ELF for `build_us=` and
  `largest_dma=`. To re-instrument a build, flash `single_mcu_rig_test` or add
  `-DCHRONOLINK_TEST_HOOKS=1`.
- **`GET /debug/bw?n=<bytes>[&chunk=<bytes>][&src=gz|raw]`** -- test-hooks only
  (`#if defined(CONFIG_CHRONOLINK_TEST_HOOKS) || defined(CHRONOLINK_TEST_HOOKS)`,
  the same gate as `/debug/ntp`, `/debug/audio` and `/debug/panel`), so neither
  the route nor the `"/debug/bw"` string exists in the production image. Streams
  `n` bytes of the page's own flash arrays in `chunk`-sized
  `httpd_resp_send_chunk()` calls -- `src=gz` (default) is the 24 681 B
  `index_html_gz`, `src=raw` the 94 763 B `index_html` -- with **no allocation
  and no .bss** (the payload is already in flash, so the probe cannot move the
  heap numbers an adjacent `html`/`bw` pair reads). `n` is required and range
  checked (`1..len(src)`), `chunk` defaults to 4096 and is bounded `256..16384`;
  the parser is digits-only with the bound checked per digit
  (`debug_bw_parse_ul()`), so `" 12"`, `"-1"` and `"12x"` are rejected where
  `strtoul()` would accept the first two. Logs `bw start: src=… n=… chunk=…
  cli=… mode=… internal=… dma=… largest_dma=…`, one
  `bw chunk <i>: <len> B in <us> us (<Bps> B/s) sent=<have>/<n>` per chunk, and
  `bw end: src=… n=… chunk=… chunks=… us=… Bps=… term_us=… err=…`. A failure
  mid-body logs `bw chunk <i>: … failed after <us> us (<err>) -- <have> of <n>
  bytes sent, aborting` and returns the send error **without** the zero-length
  terminator, so the client sees a truncated response instead of an apparently
  complete one. `max_uri_handlers` in the test-hook env is 25 -> 26 (13
  production routes + 7 probe URIs + 4 debug routes = 24, two slots of headroom;
  the production figure stays 22).
- **`heapmon <seconds>` -- serial console (same file, `cmd_heapmon()`).**
  `1..60` seconds, one sample every 250 ms (4 Hz at the 100 Hz tick), the
  `heap` free/largest pair for INTERNAL and DMA plus the SPIRAM free size and
  the since-boot minimum (it drops `heap`'s `8bit` row and the SPIRAM largest
  block):
  `heapmon: t=<ms> internal=<n> largest=<n> dma=<n> largest_dma=<n> spiram=<n>
  min_free=<n>`, framed by `heapmon: <s> s, <n> samples every 250 ms (console
  busy until done)` and `heapmon: done (<n> samples)`. `t` is the offset from
  the first sample so the lines can be lined up against the timestamped
  `svc_http` log lines. Wrong argc / a non-numeric or out-of-range argument
  prints `usage: heapmon <seconds>   (1..60, one sample every 250 ms)` or
  `heapmon: '<arg>' is not a whole number of seconds in 1..60` and returns 1.
  Read-only (no allocation, no WiFi call, no NVS); the REPL task is blocked for
  the duration, which is the one deliberate side effect, and Ctrl-C does not
  interrupt it (the console has no signal handling).
- **Files.** `components/audio_test/src/audio_test.c` (two includes, four
  commands added across the two batches, four `esp_console_cmd_t` entries +
  registrations, block comment and the `bench console up` line now list eight
  commands: play_adhan / play_fajr / audio_peek / wifi_set / api_token / heap /
  wifi_bw / heapmon),
  `components/audio_test/CMakeLists.txt` (`heap` + `esp_wifi` in `REQUIRES`;
  `heap` is an IDF common requirement and only documents the dependency,
  `esp_wifi` is new and is why a CMake reconfigure is needed; `heapmon` adds no
  dependency -- `<stdlib.h>`/`freertos/task.h` are already included),
  `components/svc_http/src/svc_http.c` (`esp_heap_caps.h` + `esp_timer.h`
  includes, the two `html` lines, `req_trace()` and its six call sites,
  `send_json_len()`, `captive_*` instrumentation, the `/debug/bw` handler and
  its three helpers, the `/debug/bw` route, `max_uri_handlers` 26, the `592 KB`
  comment corrected to the real sizes, handler comments),
  `components/svc_http/CMakeLists.txt` (`heap` + `esp_timer` in `REQUIRES` --
  `esp_timer` is new and is the second reason a CMake reconfigure is needed),
  `docs/bringup.md` (the `592 KB` page size and the stale `10 s`
  `send_wait_timeout` corrected, plus a pointer to the `req` line and
  `/debug/bw`), `docs/STATUS.md` (this section, and the three other `592 KB`
  mentions corrected to 94 763 B raw / 24 681 B gzip),
  `.github/workflows/firmware-ci.yml` (the same "production image must not
  expose /debug/..." grep the other three debug routes already have).
- **Builds pending (human, after a root `CMakeLists.txt` mtime bump -- a
  component `REQUIRES` change does not trigger CMake reconfigure):**
  `pio run -e single_mcu`, `pio run -e single_mcu_rig` and
  `pio run -e single_mcu_rig_test`; host suite
  `make -C hal_audio_host_tests -B test` (expect 295 checks / 0 failures, no
  audio code touched). **The diagnostic image is `single_mcu_rig_test`, and
  it needs one manual step:** `/debug/bw` needs `CHRONOLINK_TEST_HOOKS` (that
  env) while `heapmon` needs `CONFIG_AUDIO_TEST_ENABLE` (only the persisted
  `sdkconfig.single_mcu_rig` has it), and `sdkconfig.single_mcu_rig_test` does
  not exist in the tree -- a first build of that env would generate it from
  `sdkconfig.defaults` with `AUDIO_TEST_ENABLE` **n**, i.e. `/debug/bw` but no
  bench console. Copy the rig's persisted config first
  (`Copy-Item sdkconfig.single_mcu_rig sdkconfig.single_mcu_rig_test`, both
  git-ignored). No Kconfig or `sdkconfig.defaults` change was part of Phases
  A-D: `AUDIO_TEST_ENABLE` stays a per-image choice. **Phase E below is the
  first `sdkconfig.defaults` change on this branch**; its four lines have their
  own "Phase E build steps" bullet and had to be mirrored into the persisted
  configs before the bench run (done, see the "Phase E result" bullet).
  V4 `nm` gate expected unchanged: `audio_test.c` is not
  compiled there (`CONFIG_AUDIO_TEST_ENABLE` is n), so `cmd_heap`, `cmd_wifi_bw`,
  `cmd_heapmon`, `s_heap_cmd`, `s_wifi_bw_cmd` and `s_heapmon_cmd` stay absent
  from the V4 image. The `svc_http` trace additions are behind
  `HTTP_TRACE_ENABLED`, so they too exist only in the test-hook env: `/debug/bw`,
  its handler and the `debug/bw` string, and the `build_us=` / `largest_dma=`
  format strings, must all be absent from the V4 image (CI greps for them).
- **Bench check (once built, on the rig):** `heap` -> five lines; `wifi_bw 40`
  then `wifi_bw 20` -> readback matches and `GET /` body rate is compared
  between the widths; during a `GET /`, the serial log shows
  `html start: ...` before the body and `html end: ...` after it -- a falling
  `internal` / `dma` / `largest_dma` across the pair points at RAM starvation,
  a flat pair leaves airtime as the suspect. `wifi_bw 30` prints the usage
  line.
- **Diagnostic protocol (Phases B + C + D, run before any behaviour change).**
  Image: `single_mcu_rig_test` with `sdkconfig.single_mcu_rig_test` copied from
  `sdkconfig.single_mcu_rig` (see "Builds pending"), so both `/debug/bw` and the
  bench console exist in the one flashed image; the `req` line is in every
  test-hook build (gated by `HTTP_TRACE_ENABLED`, see the gate note above).
  Commands are typed into the `chronolink>` REPL on
  `/dev/ttyACM*` / `COM*` (USB-Serial-JTAG, 115200), the `curl`s run on the PC.
  (1) `heapmon 30` on the console, then `curl -o NUL -w "%{time_total} %{size_download}"
  http://<ip>/` (and with `Accept-Encoding: gzip`) from the PC while it samples;
  (2) the same for `/debug/bw?n=24681`, `/debug/bw?n=24681&chunk=1024`,
  `/debug/bw?n=94763&src=raw`; (3) `curl` `/api/config`, `/api/prayers` and
  `/debug/bw?n=0` (expect 400 `bad_n`) plus `/debug/bw?n=1&chunk=99` (expect 400
  `bad_chunk`); (4) repeat in AP mode (phone/laptop joined to
  `ChronoLink-<MAC4>`) to see the captive 302 trace lines for `/favicon.ico`.
  Readings: `send_us` >> `build_us` on `GET /` and a slow `/debug/bw` put the
  bottleneck below the handler; a fast `/debug/bw` with a slow `GET /` puts it in
  the page handler or its payload; `cli > 1` during a request is H1 (the single
  httpd task head-of-line blocked); a falling `internal`/`dma`/`largest_dma` in
  `heapmon` or across the `html` pair is RAM starvation. No behaviour change
  (`keep_alive_enable`, buffer sizes, chunking) was made until this baseline
  was read -- it has now been read (next two bullets), and Phase E is the first
  behaviour change on the branch. The `GET /` body path is still one
  `httpd_resp_send()`, and the 4 KB chunking of `/debug/bw` is a probe, not
  production behaviour.
- **Baseline measured (2026-12-27, rig, STA `192.168.68.108`, RSSI -32 dBm,
  Phases A-D complete).** ping 11 ms average (link layer clean); `GET /`
  (94 763 B raw) **~506 B/s**; `GET /debug/bw?n=24681` (24 681 B in 4 KB
  chunks) **6.72 s, ~3.6 KB/s**. **The synthetic stream crawling at the same
  rate as the real page is the finding that matters**: `/debug/bw` does no
  handler work, builds no JSON, reads no FATFS and no NVS, and allocates
  nothing while it streams, so **H7 (handler / cJSON / filesystem) and H8 (NVS)
  are dead**. What remains is the TCP/IP -> WiFi TX path, or internal-RAM
  starvation blocking the TX buffer pool -- the earlier
  `wifi:alloc eb len=752 type=4 fail` is the driver failing to allocate a
  dynamic TX buffer, which is DMA-capable internal RAM, and this image also
  carries LVGL's two 38 400 B internal+DMA draw strips. Power save is not the
  cause: `svc_network.c:1182` already calls `esp_wifi_set_ps(WIFI_PS_NONE)`, so
  the modem is not sleeping between DTIM beacons. `cli > 1` in the `req` lines
  is still worth reading for H1, but a single-client synthetic body is slow too.
- **Phase E -- network/stack tuning (2026-12-27, same branch; FIRST behaviour
  change on the branch).** Four changes, each reversible by one line;
  `CONFIG_FREERTOS_HZ` is explicitly **not** touched (last resort).
  - **(a) `svc_http_start()`: `config.keep_alive_enable = true`.** With it,
    `httpd_accept_conn()` sets `SO_KEEPALIVE` plus `TCP_KEEPIDLE` /
    `TCP_KEEPINTVL` / `TCP_KEEPCNT` on every accepted socket
    (`httpd_main.c:98-127`), using the config values when non-zero and httpd's
    own defaults while they are 0 -- 5 s idle, 5 s interval, 3 probes
    (`httpd_main.c:30-32`), so a peer that vanished without a FIN is reaped in
    ~20 s instead of holding one of the 13 session slots on a single-task
    server. `keep_alive_idle` / `_interval` / `_count` are left 0 on purpose (no
    second copy of those numbers). `LWIP_TCP_KEEPALIVE` is 1 in the port's
    `lwipopts.h:1015`, so the three `TCP_KEEP*` options resolve.
  - **(b) `sdkconfig.defaults` LWIP TCP tuning**:
    `CONFIG_LWIP_TCP_SND_BUF_DEFAULT` 11520 -> **23040** (16 x MSS),
    `CONFIG_LWIP_TCP_WND_DEFAULT` 11520 -> **23040**,
    `CONFIG_LWIP_TCP_RECVMBOX_SIZE` 10 -> **18** (the Kconfig's own formula,
    WND/MSS + 2 = 23040/1440 + 2, `components/lwip/Kconfig:708-711`).
    `CONFIG_LWIP_TCP_MSS` reviewed and **left at 1440** (range 536..1460, the
    IPv6-safe maximum for a 1500 B MTU; it is the Kconfig default, so no line is
    carried). These are headroom, not the fix: 506 B/s is ~0.3 % of what the old
    11 520 B window already allowed at an 11 ms RTT.
  - **(c) `sdkconfig.defaults` `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`** -- the
    one line aimed at the suspected root cause. It makes the WiFi and LWIP
    allocations try PSRAM first and fall back to internal RAM
    (`components/esp_psram/Kconfig.spiram.common:100-106`), which hands internal
    DMA-capable RAM back to the 32 dynamic WiFi TX buffers
    (`CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM`). Cost: that memory sits behind the
    cache, so WiFi/LWIP accesses are slower -- revert this line first if the
    bench numbers get worse.
  - **(d) `httpd_sock_nodelay()` -- TCP_NODELAY on the two bulk senders only**
    (`GET /` body path and `/debug/bw`; the JSON handlers keep Nagle so their
    header+body pair still coalesces into one segment, which is one WiFi TX
    buffer instead of two). IDF 6 has **no** `CONFIG_LWIP_TCP_NODELAY` and
    esp_http_server sets `TCP_NODELAY` only in its error path
    (`httpd_txrx.c:500`, behind `CONFIG_HTTPD_ERR_RESP_NO_DELAY`, which is `y`),
    so the chunked writer's three `send()` calls per chunk (`"<hex>\r\n"`, the
    chunk, `"\r\n"`) were exposed to Nagle holding a partial segment. At the
    measured 11 ms RTT that is ~1 % of the 6.72 s: the cheap part of the fix,
    not the cause.
  - **Config ownership (docs/CONFIGURATION_RULES.md section 7).** Intent source:
    `sdkconfig.defaults` for (b) and (c), `httpd_config_t` in `svc_http.c` for
    (a) and (d). Resolution points: `sdkconfig.h` -> lwIP / esp_wifi for (b) and
    (c); `httpd_accept_conn()` and `httpd_send_all()` for the two socket-level
    flags. Consumers: `components/lwip` (TCP_SND_BUF, TCP_WND, RECVMBOX_SIZE),
    `components/esp_psram` + `esp_wifi` (SPIRAM_TRY_ALLOCATE_WIFI_LWIP, read by
    the WiFi and LWIP allocators), `components/esp_http_server` (the keepalive
    block). Effective values are the mirrored lines in each persisted
    `sdkconfig.<env>`, never the default -- see the build step below. Note that
    `SPIRAM_IGNORE_NOTFOUND=y` keeps `CONFIG_LWIP_WND_SCALE` unreachable **and**
    `CONFIG_ESP_WIFI_RX_BA_WIN` at its 6 default (both depend on
    `SPIRAM_TRY_ALLOCATE_WIFI_LWIP && !SPIRAM_IGNORE_NOTFOUND`), so the window
    stays capped at 65535 and no window-scaling line is carried.
    `CONFIG_ESP_WIFI_TX_BA_WIN` (6) reviewed and left alone -- the Kconfig help
    says not to move it outside an iperf/shieldbox test.
  - **Files.** `components/svc_http/src/svc_http.c` (`errno.h` + `lwip/sockets.h`
    includes, `httpd_sock_nodelay()` with its two call sites,
    `config.keep_alive_enable = true`), `components/svc_http/CMakeLists.txt`
    (`lwip` added to `REQUIRES` -- what `lwip/sockets.h` needs, and a REQUIRES
    change, so the root `CMakeLists.txt` mtime must be bumped),
    `sdkconfig.defaults` (the SPIRAM line and the three LWIP lines, each with a
    dated rationale), `docs/STATUS.md` (this bullet), `docs/bringup.md` (the
    EAGAIN and throughput paragraphs). **Gate**: the same curl + `heapmon`
    capture as the baseline, with `heap` on the console for the internal / DMA
    figures before and after. That run happened -- the next bullet is its
    result.
- **Phase E result (2026-12-27, rig, STA `192.168.68.108`) -- stall fixed.**
  With the four lines mirrored into the persisted configs, both envs rebuilt and
  `single_mcu_rig_test` flashed: `GET /` (94 763 B raw) **0.195 s, ~498 KB/s**
  (was ~53 s at 506 B/s) and `GET /debug/bw?n=24681` **0.130 s, ~197 KB/s** (was
  6.72 s at 3.6 KB/s). The browser load is instant, which is
  `keep_alive_enable = true` (one connection for the page and its `/api/*`
  fetches) plus `TCP_NODELAY` on the bulk senders. **Phase E is permanent, not a
  diagnostic:** `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y` and the LWIP buffer
  tuning (`TCP_SND_BUF_DEFAULT` / `TCP_WND_DEFAULT` 23040, `TCP_RECVMBOX_SIZE`
  18) stay, and are the proven fix for the ESP32-S3 WiFi TX starvation the
  baseline showed -- the driver failing to allocate its dynamic TX buffers
  (`wifi:alloc eb len=752 type=4 fail`) out of internal DMA RAM. The four changes
  landed together, so the credit is not split: the SPIRAM line is the one the
  baseline's allocation failure predicts, and it is the first line to revert if
  throughput ever regresses. No further tuning (TX buffer count,
  `SPIRAM_MALLOC_RESERVE_INTERNAL`, chunking) was needed or done.
- **Phase E build steps (human; a `sdkconfig.*` edit is not a Cline edit) --
  done 2026-12-27.** (1) **Mirror the four lines into every persisted config**, because
  the persisted file wins over `sdkconfig.defaults`: in `sdkconfig.single_mcu`,
  `sdkconfig.single_mcu_rig` and `sdkconfig.single_mcu_rig_test` (whichever
  exist) replace
  `# CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP is not set` ->
  `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`,
  `CONFIG_LWIP_TCP_SND_BUF_DEFAULT=11520` -> `=23040`,
  `CONFIG_LWIP_TCP_WND_DEFAULT=11520` -> `=23040`,
  `CONFIG_LWIP_TCP_RECVMBOX_SIZE=10` -> `=18`. **Do not delete the persisted rig
  configs to force a regeneration**: they are the only place
  `CONFIG_AUDIO_TEST_ENABLE=y` lives, and deleting them costs the bench console
  (`heapmon`, `heap`). (2) Bump the root `CMakeLists.txt` mtime -- the `lwip`
  entry is a component `REQUIRES` change and PlatformIO does not reconfigure on
  one. (3) `pio run -e single_mcu` and `pio run -e single_mcu_rig_test`; an
  sdkconfig change recompiles everything that includes `sdkconfig.h`, so expect
  a full rebuild (4-8 min). (4) Reflash the rig with `single_mcu_rig_test`,
  repeat the diagnostic protocol, and compare against the baseline above -- the
  numbers came back as the "Phase E result" bullet records, and no further
  tuning (TX buffer count, `SPIRAM_MALLOC_RESERVE_INTERNAL`, chunking) was
  needed. (5) **Cleanup on the same branch (done):** the `req` / `html` bench
  lines are now behind `HTTP_TRACE_ENABLED` (see the gate note in the `req`
  bullet), so the production image is quiet again; that is a
  `components/svc_http` source change only -- no sdkconfig change, no mirroring,
  and the CI step "Production image must not carry the throughput trace strings"
  is the proof.


### Prayer face refinements: budget-sized pill, "<Prayer> Now", one Fajr minute, zawal time on the arc (2026-12-27, branch `feat/ui-prayer-face-refinements`)

Four refinements to the LVGL prayer face. **One file of code:**
`components/ui_lvgl/src/ui_prayer_face.c` (plus
`docs/prayer-times-model.md` §2 / §2.2 and this document). No pin, Kconfig,
`sdkconfig.defaults`, `REQUIRES` or engine/service change, so no
`CONFIGURATION_RULES.md` checklist, no CMake reconfigure and no full rebuild.
**Built and seen on the rig 2026-12-28** for items 2, 3 and 4; item 1's
geometry was rebuilt after that run and is **not yet on the glass** (see
"Rig result" and "Item 1 fix" below). The human owns the terminal.

- **1. The status pill is budget-sized and grows leftward.** The pill's right
  edge is pinned `FACE_SENS_GAP` (6 px) before the speaker glyph by the flex
  END group, so the only thing a wider pill moves is its LEFT edge. The
  sentence slot is now sized to the row's BUDGET instead of to the widest
  sentence:
  `budget = 458 - chips(85 + 69) - speaker(18) - lamp(12) - 4 gaps(24) - FACE_ROW_RESERVE(6) - pill_fixed(75)`
  = **169 px**, with
  `pill_fixed = 2 borders + 2 x 8 pad + 51 badge slot + 6 badge->sentence gap`
  = 75. Result: status slot **146 -> 169**, pill **221 -> 244 x 21**, worst
  row **429 -> 452 of 458 px** (row spare 6 px + the 6 px pill gap = 12 px
  between the chips and the pill in the worst case). The pill's x is
  **172..415** with the lamp dot shown and **190..433** without it, row-local
  (absolute, +11: 183..426 / 201..444) -- **~23 px further left** than before,
  which is also the air the sentence gains on its right. The slot is never
  SMALLER than the widest sentence (fixed slots are not clipped to make
  room): if the budget cannot hold it, a new `ESP_LOGW`
  (`sensor row: sentence slot short by ...`) fires and the slot keeps the
  sentence's own width. `FACE_ROW_RESERVE 6` is new. The init log is
  extended: `sensor row slots: badge slot %d, status slot %d (widest sentence
  %d, headroom %d, budget %d) -> pill %d x %d in a %d px row; worst row %d of
  %d px (chips %d+%d, pill %d, speaker %d, lamp %d); pill x %d..%d
  (speaker+lamp shown) / %d..%d (speaker shown, lamp hidden), pill-to-speaker
  gap %d` (renamed from `sensor row plan:` on 2026-12-28 -- that name now
  belongs to the computed-vs-measured geometry line, see the follow-up fix
  below; its pill x figures are predictions for the widest group, the
  laid-out truth is logged per state).
- **2. "<Prayer> Now" for the last 60 s before the adhan.** The countdown
  branch of `face_status_compute()` now triggers at `st->seconds <= 60` (was
  `< 60`) and prints `"#F5B041 <Prayer># #F8FAFC Now#"` -- capital N (was
  `now`), badge still `NEXT`, pill still the countdown gold. The new sentence
  is listed in `face_pill_measure()`'s `statuses[]` (six strings now) so the
  slot is measured against every sentence the machine can emit. Deviation
  11's header text is updated. **Display only:** `svc_scheduler.c`'s
  `adapt_times()` consumes the same snapshot fields the cards print, so the
  adhan trigger instant does not move.
- **3. One Fajr minute on the glass (Sehri end = the Fajr card).** The footer
  printed `sehri_end_sec` (the engine's floor of astronomical Fajr, the
  safe-side #133 rule) while the Fajr card printed `fajr_sec` (ceil +
  `adhan_offset_min[Fajr]`, or an uploaded timetable's Fajr), so the glass read
  e.g. `Sehri end 6:22 AM` beside a `6:23` Fajr card. Option 3A, owner's
  ruling: `face_apply_times()` now writes the footer's Sehri end from
  `s_times.fajr_sec`; the footer keeps `hhmm12` (AM/PM) for both meals.
  **Face-only** -- the engine, `svc_prayer_engine_service`, `/api/prayers` and
  `/storage/timetable.json` keep the floor, and the floor assertion in
  `prayer_host_tests/test_wrapper.cpp:24-27` is untouched. Recorded as
  **deviation 12** in the file header and as `docs/prayer-times-model.md`
  §2.2 (with the §2 Ramadan row and the "Why Sehri ends at astronomical Fajr"
  paragraph pointing at it). The one-shot log flag `s_iftar_logged` is renamed
  `s_meals_logged`; the iftar line is unchanged and a second line is added:
  `sehri footer: fajr_sec=%lu ("%s", the Fajr card's adhan minute)
  sehri_end_sec=%lu =fajr| (engine floor, safe side -- not on the glass)`.
- **4. The zawal band's opening time on the solar arc.** The snapshot carries
  no bare transit, only `zawal_start_sec` (deviation 5), and that is what the
  caption prints (`face_format_hhmm12`, e.g. `12:04 PM`) in
  `FACE_COLOR_MAGENTA` -- the band's own colour -- centred under the band on
  the tick-caption row (local y 54..64, absolute 76..86: 3 px below the band,
  2 px above the clock row). `face_arc_zawal_label_plan()` decides once per
  snapshot inside `face_arc_prepare()` and logs once: `arc zawal label: "<t>"
  centred x=%d (box %d..%d), band x=%d..%d (w=%d), %d px off the band centre
  to clear the tick captions`, or `ESP_LOGW ... no free gap fits ... the
  header caption carries the time instead`.
  - **Nudge = free-interval clamp, not a pixel search.** The blockers are the
    four tick captions and the TWILIGHT label; their boxes are the same
    arithmetic the draw callback paints, now shared as
    `face_arc_caption_cx()`. The TWILIGHT boxes are derived from the SUNRISE
    and SUNSET ticks (the sun is only below the horizon at or outside them)
    rather than from `now`, so the plan is stable for the whole snapshot
    instead of shifting when twilight begins -- it over-blocks at most 56 px
    beside a tick, the safe direction. Each blocker is expanded by
    `FACE_ARC_LABEL_GAP` (4 px), sorted, and the label goes into the free
    interval nearest the band centre. **Fallback:** if no interval can hold
    it, the under-arc caption is skipped and the permanent header caption
    becomes `ZAWAL <time> • NO PRAYER`.
  - The band's x span is now one helper, `face_arc_band_span()`, used by both
    the draw callback and the plan, so the caption's centre and the rectangle
    cannot disagree. Deviations 4 and 5 in the file header are updated.
- **Rig result (2026-12-28, photo).** Items **2, 3 and 4 are correct on the
  glass and are not touched again**: `Sehri end 6:24 AM` equals the Fajr card
  `6:24`, the zawal caption `11:52 AM` renders under the band clear of
  `SUNRISE` / `SUNSET`, and the countdown's last 60 s read `Maghrib Now` with
  the badge still `NEXT`. Item **1 failed**: the pill did move ~23 px left,
  but exactly those 23 px were clipped -- the left border cap was missing and
  `NEXT` was cut on its left.
- **Item 1 fix: the right-hand group's width is computed, never
  content-sized (2026-12-28, same branch, NOT YET BUILT).** Root cause
  (LVGL 8.3.11): `calc_content_width()` (`lv_obj_pos.c:1065`) sizes a
  `LV_SIZE_CONTENT` container from its children's **laid-out coords**
  (`child->coords.x2 - obj->coords.x1 + 1`), not from their style widths.
  With the group right-aligned and flex END, every visible child's right edge
  sits on the row's right edge, so that expression returns the group's
  CURRENT width -- a self-consistent fixpoint. The group therefore stayed at
  245 px (the 221 px pill plus the gap and speaker slot it was first measured
  with) while its children needed 244 + 6 + 18 = 268; flex END started them
  at 245 - 268 = **-23**, and LVGL clips children to the parent, so the pill's
  left 23 px (1 px border + 8 px pad + the first 14 px of the 51 px badge
  slot) were drawn outside the group's clip box. The 458 px row was never the
  constraint; the group's own box was.
  - `face_sens_group_size()` sets the width explicitly:
    `s_pill_w + (speaker shown ? 6 + 18 : 0) + (lamp shown ? 6 + 12 : 0)`,
    re-applies `LV_ALIGN_RIGHT_MID`, adds `LV_OBJ_FLAG_OVERFLOW_VISIBLE` (belt
    and braces only -- the box itself has to be right for hit-testing and for
    any future child) and calls `lv_obj_update_layout(s_sens_row)` before the
    coordinates are read back. `s_sens_right` is created with `s_pill_w` (the
    both-indicators-hidden width), not `LV_SIZE_CONTENT`.
  - The speaker label gets **one fixed slot** (`s_spk_w`, the wider of its two
    glyphs, from `face_pill_measure()`; CLIP, centred), so the group's width
    is a number this file can compute before the label exists and mute/unmute
    cannot slide the pill.
  - Every show/hide of a sensor-row member goes through
    `face_sens_visibility(obj, show, why)`, which toggles the flag and re-runs
    the sizing in the same step; `face_update_chip()` (the speaker and both
    sensor chips) and `face_update_lamp()` use it, so no call site can forget,
    and the build calls `face_sens_group_size("build")` once after the
    indicators are created. A poll that changes nothing logs nothing.
  - **Logs (computed vs measured, so this bug class cannot hide again):** the
    measure-time line is renamed `sensor row slots: ...` (same numbers), and
    every sizing emits `sensor row plan (<why>): group computed x=%d w=%d,
    measured x=%d w=%d; pill computed x=%d w=%d, measured x=%d w=%d; clip %d
    (must be 0); speaker %d, lamp %d` with an `ESP_LOGW` when any measured
    value differs from its computed one or when `clip > 0`. `<why>` is
    `build`, `speaker`, `lamp`, `temp chip`, `hum chip`.
  - **Expected on the rig** (chips hidden, lamp hidden). At build, both
    indicators hidden: `group computed x=214 w=244, measured x=214 w=244; pill
    computed x=214 w=244, measured x=214 w=244; clip 0; speaker 0, lamp 0`.
    Once `update_indicators()` shows the speaker: `group computed x=190
    w=268, measured x=190 w=268; pill computed x=190 w=244, measured x=190
    w=244; clip 0; speaker 1, lamp 0` -- absolute (+11): group 201..468, pill
    **201..444**, speaker 451..468 (18 px). With the lamp dot too: group w 286
    x 172 (absolute 183..468), pill 183..426, speaker 433..450, lamp
    457..468. Worst-case row geometry unchanged: **452 of 458 px**, chips ->
    pill gap 12 px.
  - Unchanged: pill **244 x 21**, status slot **169**, `FACE_ROW_RESERVE 6`.
  - **Still to verify on the glass:** the pill's left border cap and the full
    `NEXT` glyph, with the sentence unclipped; and no `ESP_LOGW` geometry line
    in the boot log.

### Boot chime: the 3-beep sequence is gone, the tone plays at half the configured volume (2026-12-28)

> Branch note: implemented in the `feat/ui-prayer-face-refinements` working
> tree on 2026-12-28. It is a separate scope from the prayer-face work and
> belongs on its own branch before a PR (`fix/boot-chime-volume`).

- **What a boot sounds like now** (rig only, `CONFIG_AUDIO_TEST_ENABLE`): one
  440 Hz / 1 s tone at **half the configured `adhan_volume`**, then the volume
  is put straight back. The three 880 Hz / 200 ms beeps and the 500 ms pause
  before them are **deleted**: `audio_test_play_beep_sequence()` (body),
  its declaration in `audio_test.h`, and the `main.c` call plus the
  `vTaskDelay(pdMS_TO_TICKS(500))` that separated it from the tone.
- **The bracket is in `app_main()`, not in `audio_test`.** `audio_test` is a
  bench harness and must not require an application service (the rejected
  alternative added `svc_config` to its `REQUIRES`); `main.c` is the
  composition root, already `REQUIRES svc_config` and already has `hil` in
  `PRIV_REQUIRES`, so the only new line at the top of the file is
  `#include "audio_api.h"`. **No component `CMakeLists.txt` changed**, so no
  CMake reconfigure is needed.
- **Reference level = `svc_config`'s `adhan_volume`** (the number the operator
  set; the same value `svc_audio` samples at step 6b of every playback). It is
  deliberately **not** the HAL's bring-up level (80 % on the rig's ES8311,
  `ES8311_VOL_INIT_PCT`; 100 % on the V4 MAX98357A): that one is per-board and
  has **no getter** (`HAL_Audio_SetVolume()` is write-only, `hal_audio.h`), so
  "half of what is playing now" is not a fact the code can read.
  `chime = level / 2`, integer: 80 -> 40 (the prompted example), 70 (the
  fresh-install default) -> 35, 1 -> 0, 0 -> 0. At `adhan_volume` 0 the chime
  is silent (0 % is the codec's mute on the rig) and the restore puts 0 back.
- **The codec curve is linear in dB** (0 % = -50 dB, 100 % = 0 dB + the
  `hw_gain` term), so half the percentage sits ~25 dB below the configured
  level -- much quieter than "half as loud". That is what a percentage halving
  means on this codec. `AUDIO_TEST_AMPLITUDE` (8000, ~25 % FS) and the 5 ms
  fade in/out are unchanged, so the tone still starts and stops without a pop.
- **Restore is unconditional** and every return is checked: it runs after
  `audio_test_play_tone()` whether the tone returned `ESP_OK` or not (a failed
  `audio_play_pcm()` must not leave the output at the chime level). A refused
  down-step is an `ESP_LOGW`; a refused restore is an `ESP_LOGE` naming the
  level the output was left at. Belt-and-braces for the adhan: `svc_audio`
  calls `audio_set_volume(cfg.adhan_volume)` at every playback, so an adhan
  can never inherit the chime level.
- **Ordering:** the bracket sits inside the `audio_test_init()` success branch
  because `audio_test_init()` -> `audio_output_start()` -> `HAL_Audio_Init()`
  is what opens the ES8311 (vendor stack + `esp_codec_dev_open()`) and arms
  80 %; a `set_volume` before that is refused (`HAL_ERR_DEV`, `hal_audio.h`).
  On the V4 MAX98357A `audio_set_volume()` is state only and `audio_test.c` is
  not compiled there (`CONFIG_AUDIO_TEST_ENABLE` is n), so the V4 image has no
  boot audio at all.
- **`svc_config_get()` failure** (cannot happen this late -- boot step 3 vs
  step 15): `ESP_LOGW`, the tone plays at the HAL's bring-up level, nothing is
  invented and nothing is restored.
- **Adhan path untouched:** `svc_audio.*`, `svc_scheduler`, `svc_config`,
  `hil/src/audio_api.c` and `chronolink_hal/src/hal_audio_*.c` carry no edit.
- **Docs in the same change:** `audio_test.h` (`audio_test_play_tone()`'s doc
  now names the boot chime, the bracket and the fade; the beep declaration is
  replaced by a removal note), `docs/boot.md` (the bench-harness bullet),
  `docs/hal.md` (`audio_set_volume()`'s "`svc_audio` is the only caller" was no
  longer true -- `main.c` is a second caller on `CONFIG_AUDIO_TEST_ENABLE`
  builds), `docs/hil.md` (the `audio_api.h` row: "sampled once per playback"
  now names the chime bracket as its one exception), and the 2026-12-24
  console bullet in this file (amended).
- **Expected rig log** (default `adhan_volume` 70): `main: Boot chime: volume
  70 % -> 35 % (half the configured adhan_volume)` -> `ES8311 volume 35 % ->
  esp_codec_dev_set_out_vol(35)` -> `AUDIO_TEST: PLAYING TEST TONE` (440 Hz,
  1000 ms) -> `Tone complete` -> `ES8311 volume 70 % ->
  esp_codec_dev_set_out_vol(70)` -> `main: Boot chime: volume restored to
  70 %` -> `main: Chime played successfully`. No `PLAYING BEEP SEQUENCE`, no
  `Beep n/3`. The REPL prompt arrives ~1.7 s earlier
  (3 x (200 + 300) ms + 500 ms gone).
- **Verification:** not built and not on glass at the time of writing (the
  human owns the terminal). `single_mcu_rig` recompiles `main.c` +
  `audio_test.c` only; `single_mcu` is unaffected (gate OFF). Glass check: one
  short quiet tone at boot, then `play_adhan` at the normal level.

### Test Harness (v1)

`test_harness/` provides time-injection testing for the prayer pipeline.
See `test_harness/README.md` for usage. Catalog of scenarios in
`test_harness/TEST_CATALOG.md` (live document, enforced by
`run_all.py --check-catalog`).

Pre-push check: `.\test_harness\pre_push_check.ps1` (~3 min, no hardware wait).

- **Mock NTP server (`mock_ntp_server.py`):** serves a fake clock over UDP:123.
  The fake clock is anchored at the device's **first request**, so the board
  always boots at the scenario's `start_utc` regardless of boot-time jitter
  (at 600x a 2.5 s boot spread moved the landing point by 26 fake minutes).
  Accelerating the mock does **not** speed the device up -- the device's own
  clock runs at 1x -- so prayer-fire scenarios run at `speed = 1.0` and their
  deadlines are real seconds.
- **Scenario runner (`scenario_runner.py`):** boot banner + board IP from the
  serial log, then two boots: the first gives DHCP and the `/debug/ntp` write
  of slot 0, the second is the one that counts -- `svc_time` refuses a manual
  sync within 60 s of the previous one (`sync skipped (manual)`), so a device
  whose slot 0 still points at `time.google.com` (clean flash, factory reset)
  would keep *real* time and never reach the scenario's start. Slot 0 is
  persisted, so the second boot's automatic sync lands on the mock and the
  device genuinely boots at `start_utc`. Boot 1's sync line is discarded; boot
  2's is fed to the assertion engine (late, so it cannot satisfy a `sync`
  expectation early), and the assertion clock starts from the epoch the mock
  actually served, not from `start_utc`. Every exit path that got as far as
  the `/debug/ntp` write then restores slot 0 to `time.google.com` via
  `restore_ntp_host()` (single shot, 12 s timeout), so a test session no
  longer leaves the board syncing from the PC. Since PR #161 the same request
  also puts the board's own latitude/longitude/method back: before seeding, the
  runner snapshots them through the unauthenticated `GET /api/config`
  (`DeviceController.get_config()`) and passes the values to
  `restore_ntp_host(config=...)`, so the seed no longer permanently overwrites
  a real mosque configuration. A board whose snapshot reports `location_valid`
  false is skipped with a logged notice instead of being handed a `0,0`
  location -- the seeded values stay in place, which is the smaller change.
- **Reference scenario (`scenarios/01_single_prayer_fire.py`):** boots at
  11:49:30, asserts exactly one `Dhuhr adhan due` at 11:50:00 and zero Fajr
  fires. The `sync` assertion is anchored to the mock's known UTC
  (`NTP sync ok (network): UTC 2026-10-31 11:49:\d{2}`), not the bare
  `NTP sync ok` prefix, so a device still running on real time cannot satisfy
  it. Verified on hardware 2026-10-31 (three consecutive PASSes, identical
  landing point and fire epoch, ~70 s wall clock).

---

## `svc_time` (implemented in PR 5b-2)

Code: `components/svc_time` (public header `svc_time.h`, source
`svc_time.c`); event payload `time_event_payload_t` in
`components/event_bus/include/time_events.h`.

Shape of the implementation: one worker task (`svc_time`, 4 KiB stack,
priority `tskIDLE_PRIORITY + 3`, core 0) drains a 4-deep mailbox that
`event_bus_subscribe()` bound to `EVENT_NETWORK_CONNECTED` and wakes once a
second otherwise; an `esp_timer` drives the NTP backoff retry; readers use
`svc_time_get_*()` under a mutex. A temporary 5 s serial status print stays
until the panel is verified on real hardware; PR 6 added the display-side
frame log alongside it rather than removing it.

The design decisions below are the contract:

- **RTC stores UTC.** The DS3231SN register is written with UTC and
  read as UTC. It is never written with a DST-adjusted or local-time
  value -- the register would then be meaningless without out-of-band
  metadata, and a device that missed a DST transition while offline
  (brownout, no network, powered off across the change) would have no
  way to recover. Linux (`timedatectl set-local-rtc 0`), Android
  (system clock is UTC; zone applied at display) and ESP-IDF's own
  SNTP example all use this model. See `hal_rtc.h` for the same note
  at the driver level.

- **DST applied at read time, in `svc_time`, via the POSIX TZ mechanism.**
  On zone change or boot, `svc_time` calls
  `setenv("TZ", "<posix_tz>", 1)` followed by `tzset()`, then uses
  `localtime_r()` on the UTC time for display. The C library's (picolibc
  on this target) TZ handling applies the DST rule automatically; no
  "midnight transition handler" code is required. A timer at the next
  transition instant may be registered purely to trigger a UI redraw --
  it does not perform any correction itself.

- **Zones come from a small POSIX TZ string table**, not a bundled IANA
  tzdata. The dropdown covers ~5-6 zones with their TZ strings hardcoded
  in `svc_time`. For zones outside the dropdown, the web-config side
  resolves a pasted Olson ID (`Europe/London`) to a POSIX TZ string and
  pushes that; the device never parses IANA tzdata.

- **NTP is the only sync source.** It provides UTC; `svc_time` writes
  UTC to the RTC and re-derives local on the display path.

#### Phase 3 Additions (Implemented — branch `feat/time-state-machine`)

The following state machine logic (documented in `Architecture.md` §4.1) is now implemented. Each item is described below as it behaves.

*Implementation Note: The logic below is subject to continuous improvement. If a better sequence is found, update `Architecture.md` first. Per `.clinerules`, this work must be done on a dedicated branch (e.g., `feat/time-state-machine`), not directly on `main`.*

1. **Hourly ESP32 Clock Correction (From RTC, no Wi-Fi):** `svc_time_worker` runs an RTC-vs-system drift check once per clock hour, guarded by `s_last_hourly_correction_key = yyyymmddhh`. If the drift exceeds 1 second, `settimeofday()` snaps the system clock to the RTC. The trigger is "first tick of each clock hour", not an exact-`XX:00:00` match, so a delayed tick still fires exactly once. If the RTC read fails or returns an invalid timestamp, the check is skipped silently (logged at DEBUG).
2. **23:00 One-Shot NTP Sync (corrects RTC, requires Wi-Fi):** `svc_time_worker` fires one NTP sync when the local clock first reaches 23:00, guarded by `s_last_daily_sync_date = yyyymmdd`. The sync runs in a dedicated `daily_sync_task` so the 1 Hz worker tick continues during the up-to-10 s NTP block. If Wi-Fi is offline, the sync is skipped (no retry). If the sync fails, no backoff is scheduled — the next attempt is tomorrow at 23:00. Wi-Fi state comes from `EVENT_NETWORK_CONNECTED` / `EVENT_NETWORK_DISCONNECTED`, so `svc_time` does not call `svc_network` directly (Constitution §10).
3. **00:01 Prayer Delay:** `svc_prayer_engine_service` sets `s_date_changed_pending` on the first tick of 00:00 and recalculates on the first tick where the local clock is past 00:00. This gives the system one minute of settling time after the date rollover. A DST / UTC-offset change (also published by `svc_time` as `EVENT_TIME_DATE_CHANGED`) is distinguished from a date change by comparing the cache's `tz_offset_minutes` field — a pure offset change recalculates immediately, no delay. `EVENT_TIME_UPDATE` (successful NTP sync) also recalculates immediately and clears any pending deferral.
4. **Sync Telemetry & NVS Storage:** every successful NTP sync persists its UTC epoch to NVS namespace `time`, key `last_sync_utc`. On boot, the value is read back. `svc_time_get_last_sync_time(time_t *out)` returns it (or `ESP_ERR_NOT_FOUND` if never synced). A future `svc_http` can use this to warn the user if the clock has not synced in a long time.
5. **RTC Trust Policy (PR 5.5b):** `svc_time` reads the RTC even if the oscillator-stop flag (OSF) is set. `svc_time_snapshot_t.rtc_untrusted` is true if OSF is set OR the RTC year is strictly less than the firmware build year (parsed from the `__DATE__` compile-time macro). The UI displays `--:--` and a warning banner after 60 seconds if untrusted. Prayer times are not published while untrusted.

#### NTP servers, retry and TZ storage (design agreed 2026-10-14)

Three NTP slots live in NVS namespace `time`:

| Slot | NVS key | Built-in default |
|---|---|---|
| 0 | `ntp_server_0` | `time.google.com` |
| 1 | `ntp_server_1` | `time.cloudflare.com` |
| 2 | `ntp_server_2` | `0.uk.pool.ntp.org` |

- **Per-slot semantics:** an absent key falls back to the built-in
  default for that slot; a present-but-empty value skips the slot; any
  other value is used as the user's hostname. To run a single custom
  server, set slot 0 and leave slots 1 and 2 empty.
- **Requires `CONFIG_LWIP_SNTP_MAX_SERVERS=3`.** Set in
  `sdkconfig.defaults` by PR 5b-2 (it was LwIP's default, `1`).
  `svc_time` clamps to whatever the build has and logs a warning, so a
  stale `sdkconfig.single_mcu` costs slots rather than a failed sync.
  Changing `sdkconfig.defaults` does not take effect until
  `sdkconfig.single_mcu` (and ideally `.pio/build/single_mcu`) is
  deleted before the rebuild.
- **Retry on NTP failure:** backoff 1 min -> 5 min -> 15 min -> 1 h cap,
  driven by the service's only `esp_timer`. A new
  `EVENT_NETWORK_CONNECTED` cancels the pending backoff and resyncs
  immediately; a successful sync earlier than 60 s ago is skipped, so a
  reconnect storm does not re-run NTP. Periodic resync is left to IDF's
  built-in 1 h cycle (`CONFIG_LWIP_SNTP_UPDATE_DELAY`); no second timer
  is added for it.
- **Timezone storage:** NVS key `tz` in namespace `time`, holding a POSIX
  TZ string; default `GMT0BST,M3.5.0/1,M10.5.0` (UK, DST-aware) with a
  warning log when the key is absent.
  POSIX TZ strings only. There are two writers: `POST /api/config/preset`,
  which applies `svc_config_preset_timezone()` for the chosen city (UK
  `GMT0BST,...`, `PKT-5`, `MYT-8`, `AST-3`, `EST5EDT,...`), and
  `POST /api/config`'s `timezone` key — the free-form path behind the web UI's
  "Timezone (POSIX String)" box — which calls
  `svc_time_set_timezone_posix()` directly
  and checks only that the string is non-empty and shorter than
  `SVC_TIME_TZ_MAX` (picolibc is the parser). There is no IANA-to-POSIX
  translation and no `ntp_region` key.
- **1 Hz tick (PR 5c):** the worker wakes every second and refreshes the
  snapshot -- from the RTC when one answers, otherwise from the libc clock
  once NTP has stepped it -- so `svc_time_get_*()` advances instead of
  returning the value captured at sync time. The default TZ is the UK POSIX
  string `GMT0BST,M3.5.0/1,M10.5.0` (GMT/BST with automatic DST), which
  matches the Horsham factory-default location. It can be changed either by a
  city preset (`POST /api/config/preset` applies
  `svc_config_preset_timezone()`) or by the free-form **Timezone (POSIX
  String)** field in the web UI's Location tab (`POST /api/config` key
  `timezone`, applied through `svc_time_set_timezone_posix()`).
- **RTC Trust & Invalid UX (PR 5.5b):** The snapshot gains `rtc_untrusted`.
  The UI shows a "Starting..." splash on boot, then `--:--` if the RTC is
  untrusted (OSF set or year < build year). A two-line warning banner
  appears after 60 seconds. Prayer times are blocked from publishing while
  untrusted. `DM_MAX_TEXT_LEN` bumped from 16 to 32 in display_manager.h
  to accommodate the banner text.
- **Known IDF limitation (IDFGH-18398):** on a timeout SNTP may retry the
  same server instead of advancing to the next index, so the three-slot
  fallback is **best-effort, not a guarantee**. Live in the code: the sync
  path hands the servers over in slot order and does not work around it.

The `hal_rtc.h` timezone contract comment records the same decision at
the HAL boundary, so a future contributor editing the driver cannot
add local-time or DST logic there without contradicting a written
contract.

---

## `svc_network`

Code: `components/svc_network` (public header `svc_network.h`, source
`svc_network.c`). Station-first, and it never gives up: reads `ssid` / `pass`
from the NVS namespace `wifi`, connects, and retries with a 1 s -> 30 s
exponential backoff (#131 R1 -- a disconnect never drops straight to AP mode).
Since PR #157 the retry is bounded for a *configured* device: 24 consecutive
failures of any reason (the value set by PR #158) raise the provisioning AP
instead of retrying forever. A
missing or empty SSID takes the same provisioning AP from boot. Publishes `EVENT_NETWORK_STARTING`,
`EVENT_NETWORK_CONNECTED` (on `IP_EVENT_STA_GOT_IP`, not on
`WIFI_EVENT_STA_CONNECTED`), `EVENT_NETWORK_DISCONNECTED` and
`EVENT_NETWORK_ERROR` with an `SVC_NETWORK_STAGE_*` stage.

Public API: `svc_network_start()`, `svc_network_stop()`,
`svc_network_is_connected()`, `svc_network_is_ap_mode()`,
`svc_network_get_ip_str()`, `svc_network_set_credentials()`, plus the unified
provisioning-AP accessors listed below (`svc_network_get_ap_ssid()`,
`svc_network_get_ap_passphrase()`, `svc_network_touch_provisioning_idle_timeout()`).

### WiFi provisioning mode (CR #2 recovery path + CR #4 unified AP + Setup-AP timeout parity; code complete 2026-11-22, hardware verification open)

Full design: `docs/sessions/cr2-wifi-lockout-design.md`. Architecture summary:
`docs/Architecture.md` section 4.3. Boot-time behaviour and the power-cycle
escape hatch: `docs/boot.md`.

| Constant | Value | Meaning |
|---|---|---|
| `SVC_NETWORK_AUTH_FAIL_THRESHOLD` | 5 | consecutive auth-class disconnects (202/15/204/2/205; 205 added in PR #159) that raise the recovery AP |
| `SVC_NETWORK_UNREACHABLE_FAIL_THRESHOLD` | 24 | consecutive disconnects of **any** reason that raise the recovery AP (slow path from PR #157; the value is 24 since PR #158) |
| `SVC_NETWORK_RECOVERY_IDLE_WINDOW_US` | 15 min | exit after 15 min with no exempted HTTP request (Setup **and** Recovery AP) |
| `SVC_NETWORK_RECOVERY_ABSOLUTE_CAP_US` | 30 min | hard exit regardless of activity (Setup **and** Recovery AP) |
| `SVC_NETWORK_COOLDOWN_US` | 10 min | after an AP exit, failures are not counted; for a Setup AP exit it is also the re-entry delay |

- Slow path (PR #157): `s_consecutive_fail` counts disconnects of **any** reason
  under the same `recovery_guards_active()` guard, so a configured clock whose AP
  is off, out of range, or answering `200`/`201` reaches the recovery AP after
  24 failures (~10 min at the capped backoff) instead of retrying forever.
  `200`/`201` are the only non-auth reasons still expected to drive this path:
  `205 CONNECTION_FAIL` is auth-class, because it means the AP was seen and
  rejected the association or handshake (the wrong-password signature on routers
  that do not answer `15`/`202`/`204`).
  Both triggers call `arm_recovery_entry()`, which sets `s_recovery_active`
  before arming the 250 ms one-shot and rolls both flags back if the arm fails.
- An empty SSID in NVS is treated as unconfigured (provisioning AP); an empty
  password with a non-empty SSID is still a valid open network.
- Cold-boot bring-up failure (`bringup_ap_driver()`, `start_ap_mode()` leaving
  `s_ap_mode` false, or the STA `set_mode` / `set_config` / `start` sequence)
  arms the bring-up retry ladder before `svc_network_start()` returns
  `ESP_FAIL`. The failure path leaves `s_started` set so the retry worker's
  `stop()` can `esp_wifi_deinit()` before `start()` runs again.
- Timeout parity (Setup + Recovery AP): both entry paths arm the same
  `SVC_NETWORK_RECOVERY_*` one-shot through `arm_ap_timeout()` -- 15 min with no
  exempted HTTP request (the renamed
  `svc_network_touch_provisioning_idle_timeout()` restarts the window for
  either AP) or 30 min from entry, whichever comes first.
  `recovery_timeout_cb()` then spawns the shared exit worker, which resolves the
  two modes differently. A Recovery exit calls `svc_network_start()` (STA with
  the possibly corrected credentials) and arms the 10 min cooldown. A Setup exit
  with **still no credentials stored** calls `esp_restart()` instead of cycling
  the link in place (2026-12-26 crash fix: the `stop()` -> re-entry `start()`
  round trip ran the full `esp_wifi_stop()` / `esp_wifi_deinit()` /
  `esp_wifi_init()` sequence every cycle and a few cycles in the driver's
  event-buffer allocation failed -- `alloc eb len=752 type=4 fail` -- before the
  WiFi task dereferenced the NULL, `LoadProhibited`; a clean boot lands back on
  the unchanged first-boot setup AP with a fresh passphrase). A Setup exit whose
  credentials WERE stored during the session (the portal's `/api/wifi`) does
  **not** call `start()`: the empty-SSID branch would raise the AP again on the
  spot, i.e. a 1 s entry/exit loop. It snapshots `s_setup_mode` before `stop()`,
  sets `s_setup_cooldown_active` (which freezes both failure counters) and arms
  `s_setup_reentry_timer` for `SVC_NETWORK_COOLDOWN_US`; that timer's worker
  clears the flag and calls `svc_network_stop()` + `svc_network_start()`, which
  takes the STA branch with the stored credentials. So an unconfigured device
  shows the setup screen for at most 15 min idle / 30 min absolute and then
  either reboots back into it (no credentials) or hands over to STA (credentials
  stored). It is a timer rather than "let STA fail until the
  24-strike slow path" because an empty SSID cannot associate: the only STA
  outcomes are a config rejection or a `NO_AP_FOUND` storm, and neither is a
  predictable countdown. `svc_network_start()` checks the same flag in its
  empty-SSID branch, so a stray start during the cooldown defers to the timer
  instead of bouncing the AP.
- Provisioning AP (CR #4): one identity for both entry paths, so nothing over
  the air distinguishes an unconfigured boot from a lockout -- SSID
  `ChronoLink-<MAC4>` (last two STA MAC bytes, 15 chars), WPA2-PSK on channel 1,
  up to 4 clients, 16-char uppercase-hex passphrase from the hardware RNG,
  regenerated on every entry, never persisted and never logged -- except behind
  the bench-only `CHRONOLINK_DEBUG_PRINT_TOKEN` build flag (see next bullet).
  `start_ap_mode()` generates the identity itself (`generate_ap_identity()`),
  under `s_ap_identity_lock`, for both `AP_MODE_SETUP` and `AP_MODE_RECOVERY`,
  and the designated initialiser's default auth mode is `WIFI_AUTH_WPA2_PSK`.
- Bench aid: with `-DCHRONOLINK_DEBUG_PRINT_TOKEN=1` (set in
  `platformio.local.ini` for `env:single_mcu_debug`, git-ignored; the same
  pattern `svc_http.c` uses for the API token) `start_ap_mode()` logs
  ` AP passphrase (bench debug): <pass>` right after the SSID line, because a
  bench board has no panel to show the provisioning screen. With the flag
  undefined the line and its format string are removed by the preprocessor.
- Entry and exit are in place -- `svc_network_stop()` then
  `start_ap_mode()` with recovery set, and the reverse on exit -- so nothing
  reboots and `svc_time` never stops.
- `svc_http`'s static `provisioning_exempt()` waives the token for the
  commissioning endpoints -- `/api/wifi`, `/api/config`, `/api/timetable` and
  `/api/reboot` -- only while the provisioning AP is up. On those paths a
  non-GET request (`POST`, `DELETE`) must also carry
  `Content-Type: application/json`, which an HTML `<form>` cannot produce, so
  form-based CSRF stays blocked; GET is exempt from that requirement because a
  GET must be side-effect free and no browser attaches a content-type to one.
  The token is still accepted on every exempt path. Every write outside that
  list keeps the token (`/api/ota`, `/api/factory-reset`,
  `/api/config/preset`, `/api/timetable/regenerate`), the last two because
  `uri_path_equals()` matches a full path and not its sub-paths.
- Auth model as it stands: **reads are open, writes require auth.** No GET
  handler calls `require_auth()` at all, so `/`, `/api/config`, `/api/timetable`,
  `/api/prayers` and `/debug/ntp` answer without the token in every mode, not
  only in AP mode. The method guard in `provisioning_exempt()` is therefore
  defensive only: it stops a future GET handler on one of the four exempt paths
  from inheriting a content-type requirement that would lock a browser out of
  reading.
- `ui_producer` draws one provisioning screen (SSID + passphrase) for both
  entry paths, keyed on `svc_network_is_ap_mode()` alone.
- OOBE captive portal (2026-12-26): while the AP is up, `captive_dns.c`
  (private to this component) answers every A query on UDP/53 with the AP's
  own IPv4 address, and `svc_http` 302-redirects the OS probe URIs and any
  other unmatched GET to `http://192.168.4.1/` -- so a phone raises its
  "Sign in to network" sheet instead of showing "Connected, no internet".
  Started in `start_ap_mode()` (both entry paths), stopped in
  `svc_network_stop()`; inert while the device is a station. Hardware
  verification **PENDING** -- see the OOBE captive-portal entry under
  "Implemented".
- Provisioning accessors: `svc_network_is_ap_mode()`,
  `svc_network_get_ap_ssid()`, `svc_network_get_ap_passphrase()`
  (`ESP_ERR_INVALID_ARG` for a too-small buffer, `ESP_ERR_INVALID_STATE` when
  no AP is up or the identity is not ready -- both fail closed rather than
  truncating), and `svc_network_touch_provisioning_idle_timeout()` (called by
  `svc_http` on each exempted request; writes a timestamp only, and only while
  a provisioning AP -- Setup or Recovery, both of which now carry an idle
  timer -- is up).
- The security invariants are recorded in `docs/Architecture.md` section 4.3.
  CR #4 inverted the old invariant 1: the exemption now keys on
  `is_ap_mode()`, which is only sound because **every** provisioning AP is
  WPA2-PSK. Never revert an AP to `WIFI_AUTH_OPEN` without reverting the
  exemption in the same change.

---

## `svc_touch` (implemented; orientation measured on the rig, edge table pending)

Code: `components/svc_touch` (public header `svc_touch.h`, source
`svc_touch.c`); event id `EVENT_TOUCH_INPUT = 7` in `event_bus.h`, payload
`touch_event_payload_t` in `svc_touch.h`. Consumes the HIL only
(`touch_api.h`) plus `svc_config` for the panel orientation: no HAL header, no
ESP-IDF driver header, no I2C call.

Shape: `svc_touch_init()` calls `hil_touch_init()` once (blocks ~310 ms for
the FT6336U reset -- 10 ms low + 300 ms settle -- plus up to three probes)
and returns `ESP_ERR_NOT_FOUND` when the controller never ACKs.
`svc_touch_start()` creates one task (`touch`, 4 KB stack,
`tskIDLE_PRIORITY + 2`, core 0) that polls every 20 ms with
`vTaskDelayUntil()`. `main.c` calls both last, after `svc_scheduler_start()`
and before the OTA mark-valid. A missing panel is non-fatal: one warning, no
task, the clock is unaffected. No mailbox and no subscription -- the service
only publishes.

**Edge detection (the part that matters).** The controller clears TD_STATUS
on the read after the finger leaves, so `hil_touch_read()` reports
`HIL_TOUCH_EVENT_NONE` (0) for a lift, not `HIL_TOUCH_EVENT_UP`. A naive
forwarder therefore never emits a release and every tap looks like a press
that never ends. The task keeps `s_last_state`, `s_last_x`, `s_last_y` and
applies:

| Sample | Condition | Published |
|---|---|---|
| `DOWN` | previous state `NONE` | `DOWN` at the sample coordinates |
| `DOWN` | previous state `DOWN` / `MOVE` | nothing -- the controller repeats the code while the finger rests |
| `MOVE` | previous state `DOWN` / `MOVE`, x or y changed | `MOVE` |
| `MOVE` | previous state `NONE` (press sample missed) | `DOWN`, so a consumer never sees a drag without a press |
| `MOVE` | coordinates unchanged | nothing |
| `UP` (rare) | previous state not `NONE` | `UP` at the sample coordinates, then the state is normalised to `NONE` |
| `NONE` | previous state `DOWN` / `MOVE` | synthetic `UP` at `s_last_x` / `s_last_y` (the HIL zeroes x/y on a `NONE` report) |
| `NONE` | previous state `NONE` | nothing |

Normalising a genuine `UP` to `NONE` is what keeps the pair matched: without
it the `NONE` report that follows would emit a second `UP`.

A **failed** `hil_touch_read()` (`false`: bus-mutex timeout or no ACK) is not
a sample. Neither the state nor the last coordinates are touched, so a bus
hiccup cannot manufacture a release or a re-press. Failures are counted and
logged once per 100 (~2 s), with a recovery line when reads come back.

Known limitations (design decisions, not bugs):

- **Coordinates are display-space, not raw panel coordinates.** Each sample is
  rotated by `touch_rotation` (0..3 quarter turns clockwise), mirrored by
  `touch_mirror_x` / `touch_mirror_y` in the rotated frame, then clamped to the
  output frame; the published frame is 320x480 at rotation 0/180 and 480x320 at
  90/270, derived from `HIL_TOUCH_MAX_X/Y` only (no `HAL_GFX`, no
  `display_manager`). Defaults (rotation 0, no mirror) are the identity mapping.
  The values live in `svc_config`, so they persist in NVS, are on `GET`/`POST
  /api/config`, are settable from the portal's Touch Panel card (Device tab,
  front-end only), and are re-read once a second -- a write applies within ~1 s
  with no reboot. Because the rotation decides the frame size, changing it while a
  finger is down can move that press's `UP` into the new frame: harmless for a
  tap, worth knowing for a drag. **The fitted module is measured** (2026-12-26,
  `docs/hardware.md` 5.1): the panel's own frame is 320x480 portrait
  (`HIL_TOUCH_MAX_X/Y` = 319/479) and the ES3C40P rig's installed combination is
  **rotation 1, no mirror** -- `(479 - raw_y, raw_x)` into the 480x320 display
  frame. V4, whose display keeps the panel's portrait axes, wants rotation 0.
- **No gestures.** Tap / click / long-press classification is consumer-side;
  the service publishes edges only.
- **Publish policy.** `event_bus_publish()` never blocks: on a full 32-slot
  kernel queue it evicts the oldest entry. A moving finger can emit up to
  50 `MOVE` events/s. Its only consumer today is `ui_producer`, which registers
  an **8-deep** queue for `EVENT_TOUCH_INPUT` and drains it once per 250 ms poll;
  `event_bus_dispatch()` drops the **newest** copy rather than blocking when that
  queue is full, so a long drag can cost the UI a tap that arrives while the
  queue is still full (bounded by one poll, 250 ms) but never the bus or this
  task's 20 ms deadline. If a consumer ever needs every MOVE sample, throttling
  belongs here, in this service, not in the consumer.
- **Polled, not interrupt-driven.** `HAL_TOUCH_IsInterruptAsserted()` exists
  but the HIL does not expose it, so INT (GPIO5) is unused for now. At 50 Hz
  the cost is one 5-byte burst per 20 ms and the latency is at most 20 ms.
- **No calibration** -- a capacitive panel needs none, and nothing in this
  component survives a reboot. The one piece of state it honours, the
  orientation, is persisted by `svc_config` (`touch_rotation`, `touch_mirror_x`,
  `touch_mirror_y`), not here.

Hardware verification pending: the coordinate frame, which `touch_rotation` /
mirror combination the fitted module needs, whether a real `UP` event ever
arrives in practice (the table handles both cases), and the `MOVE` rate under
load.

---

## Ownership and verification matrix

One row per component at this commit. **Built** = compiled into the
`single_mcu` image (and started from `app_main()` / `core_os_init()` where it
has a start function). **Hardware** = what has actually been exercised on the
board, not what the code intends. This table is the fast answer to "who owns
this, and is it proven?"

| Layer | Component / driver | Built | Hardware verification |
|---|---|---|---|
| 0 | `partitions.csv` (root) | yes (build input) | OTA slot selection exercised by an upload |
| 1 | PDL: `pdl_pins.h` (dispatcher) + `pdl_pins_<board>.h`, `pdl_board_esp32.c` | yes | verified — boot pin dump, SD_MODE driven at board init (GPIO8 no longer is). V4 pin map verified; the ES3C40P rig map builds with golden asserts but is **pending** on real rig hardware |
| 2 | `chronolink_hal` — RTC DS3231SN | yes | verified — read/write, OSF, write-verify |
| 2 | `chronolink_hal` — I2C / SPI / GPIO | yes | verified — mutex-guarded bus, one shared bus |
| 2 | `chronolink_hal` — display router + ST7796S | yes | backend runs; **panel not wired** on the V4 board (RDDID all-zero, non-fatal); on the ES3C40P rig the init sequence was fixed 2026-12-16 (CSCON unlock) and the display frame is resolved to 480x320 landscape from the board header the same day — full-glass fill and the face criteria **passed the second bench pass** on 2026-12-16 (upright at the rig row `0xE8`; bringup.md). Fill payload bytes, the fill cache, clip rects and the rect blit (one address window per rectangle, native RGB565 on the wire) are host-tested (`gfx_font_host_tests`, built with `-DBOARD_V4` so the display frame stays the panel-native 320x480 there); the `hal_gfx` router-failure counters (run length / last error / lifetime) are host-tested too, including the presence gate that keeps a backend without the rect op on the row path without ticking them, and the has-drawn bit that gates recovery (`HAL_GFX_EverDrawn()`) |
| 2 | `chronolink_hal` — SHT4x / BME280 / VEML7700 | yes | probe unverified on the final board; lux scale may be ~16x low (known issue 1). `sensor_get_light()` is read by `svc_led` in AUTO (1 Hz, window only) and by `svc_backlight` in AUTO (0.2 Hz) |
| 2 | `chronolink_hal` — audio MAX98357A | yes | verified — adhan playback, amp shutdown between adhans |
| 2 | `chronolink_hal` — WS2812B (RMT) | yes | **pending** — `VIH` level shift (`hardware.md` §4) |
| 2 | `chronolink_hal` — touch FT6336U | yes | **partly** — coordinate frame measured 2026-12-26 (panel's own 320x480 portrait, clamp 319/479, `docs/hardware.md` 5.1); pending: real `UP`, `MOVE` rate, INT pull-up |
| 2 | `chronolink_hal` — backlight LEDC | yes | **pending** — PWM path is now driven by `svc_backlight` at boot and from `POST /api/config`; 5 kHz whine and the curve below 10 % unverified (`bringup.md` Stage 1 item 7) |
| 2 | `chronolink_driver_sdk` | yes | one custom display driver; private HAL headers (known deviation) |
| 3 | `hil` | yes | thin adapters over the HAL; inherits every row above |
| 4 | `core_os` | yes | verified — `state_manager` queue, `core0/core1` tasks, event-driven frame pump (blocking receive, 1 s bounded wake). `core_os_init()` / `core_os_start()` return `esp_err_t`: queue failure `ESP_ERR_NO_MEM` (fatal, pre-bus), heartbeat timer create/start degraded to `ESP_LOGW` + `ESP_OK`, task-create failure `ESP_FAIL` with the task named. All four tasks subscribe themselves to the IDF task watchdog from inside their loops and `core_os_start()` ends by reconfiguring it (5 s, `trigger_panic = true`, fed only at each task's work-completion point, both dispatchers bounded at 1 s) — **arming and the trip itself are unverified on hardware** (bench item; see "Task watchdog on the kernel tasks"). Called by `boot_manager` only |
| 4 | `event_bus` | yes | verified — dispatch task, **16** subscriber slots (was 8; 12 rules live since the touch menu added `ui_lvgl`'s `EVENT_TOUCH_INPUT` on 2026-12-26, 11 since Phase 2b, see the event-bus bullet above), evict-oldest on full. `event_bus_subscribe()` fails only on a NULL queue or a full table, both boot-time impossibilities asserted in `event_bus.h` (budget 12 + 4 headroom, `_Static_assert`); no caller escalates a `false` — see "Event-bus subscribe failure policy" |
| 5 | `svc_network` | yes | verified — STA, setup AP, recovery AP, cooldowns. OOBE captive DNS hijack (`captive_dns.c`, AP mode only): built, **pending** on hardware |
| 5 | `svc_time` | yes | verified — RTC + NTP + POSIX TZ + 1 Hz tick + date-change event |
| 5 | `svc_config` | yes | verified — NVS schema, city presets, `led_*` night-lamp keys (incl. `led_palette[4]`, `led_cycle_period_s`), `touch_rotation` / `touch_mirror_x` / `touch_mirror_y` |
| 5 | `svc_prayer_engine` | yes | verified — host tests, +/-30 s vs AlAdhan |
| 5 | `svc_prayer_engine_service` | yes | verified — three-tier snapshot, byte-identical log check |
| 5 | `svc_timetable` | yes | verified — generate, parse, upload, regenerate |
| 5 | `svc_scheduler` | yes | verified — host tests + device 1 Hz matching |
| 5 | `svc_http` | yes | verified — REST, web UI, OTA upload, factory reset, auth. OOBE captive-portal probe redirects + AP-mode 404 catch-all: built, **pending** on hardware (sheet auto-open, no `httpd_sock_err: error in send : 11` on the 24 681 B gzip / 94 763 B raw setup page) |
| 5 | `svc_audio` | yes | verified — decode + I2S playback; since 2026-12-22 it calls `audio_set_volume()` and the ceiling + in-place scaling live in `chronolink_hal`, and since 2026-12-24 the scale rides on `audio_play_pcm()` (the `apply_volume` verb and `audio_apply_volume()` were deleted — and a backend that cannot attenuate refuses the write instead of playing unattenuated — host-tested, `hal_audio_host_tests`, 138 checks), and the amplifier-before-clocks order is `audio_output_start()` / `audio_output_stop()` in the same driver (host-tested order); audible level at 100 / 50 / 0 % **pending bench** |
| 5 | `svc_touch` | yes | **partly** — `touch_rotation` / mirror measured on the rig 2026-12-26 (rotation 1, no mirror); pending: the post-swap tap check and the edge table on glass |
| 5 | `svc_led` | yes | **pending** — Phase 1 + Phase 2 + Phase 3 (editable palette/period) logic and task built; strip output unverified, see the night-lamp section below |
| 5 | `svc_backlight` | yes | **pending** — applies the persisted level at boot and from `POST /api/config`, and drives the panel from the VEML7700 in AUTO mode; curve / ramp / deadband / handover are host-tested (`svc_backlight_host_tests`, 48 checks), but dimming has not yet been observed on the panel (`bringup.md` Stage 1 item 7) |
| 5 | `state_manager` | yes | reducer queue only; no device I/O |
| 5 | `remote_bridge` | yes | **unused** — `protocol_framing.{h,c}` only, no task and no caller |
| 6 | `display_manager` | yes | verified frame dispatch; frames write into the void while no panel is wired. Panel re-init after 8 consecutive router failures (1 s -> 30 s backoff ladder, generation counter), now gated on `HAL_GFX_EverDrawn()` so a backend that has never drawn is refused with one `W` line instead of an endless re-init cycle; a re-init that succeeds is one shot per successful-draw epoch (the re-init's own clear is backend-internal, so only a subsequent routed draw re-arms recovery). Counters and the has-drawn bit host-tested, the guard itself host-untested (see the 2026-12-07 section), path exercisable on the bench with `-DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT=1` (an absent panel produces **no** router errors, so unplugging it cannot trigger recovery), **hardware result PENDING BENCH** |
| 6 | `ui_producer` | yes | verified — clock face, `--:--`, setup-AP and warning screens. Slice-1 lamp badge + Slice-2c control page (corner SET button, six hit-tested buttons): **pending** (needs the touch panel and the strip) |
| 6 | `ui_lvgl` | **rig only** (`PDL_UI_BACKEND_LVGL`); an empty translation unit in `single_mcu` | **verified on the rig 2026-12-18** (P1 gate): LVGL 8.3.x path — task at 10 ms / 1 tick on core 1, two 38,400 B internal+DMA draw strips, 1 ms tick, bench label on glass, stack high-water 5528 B free of 8192, 5-minute watch with no reset; rig image 1,467,489 B flash / 94,572 B RAM. V4 links none of it (LVGL is compiled for V4 but no archive member is extracted — the V4 gate's hard invariant, `nm` empty for `\blv_|dm_refuse|ui_prayer_face|ui_face_`). **P2a prayer-face skeleton added on branch `feat/lvgl-prayer-ui`** (`ui_prayer_face.c`: navy panel, clock from `svc_time`, status line, five card stubs; `update_prayers()` still stubbed, `ESP_ERR_NOT_SUPPORTED`) — **V4 build verified, gate re-baselined to 1,324,249 B flash / 61,004 B RAM (clean `single_mcu`; historical measurement — since 2026-12-19 the gate is a band centred 1,324,249 / 61,020 plus the hard `nm` invariant), no LVGL symbol and no `dm_refuse` symbol linked**; the face itself is **not yet seen on glass** and no `single_mcu_rig` image size is recorded for it. **P2b (same branch): the face is fed** — `EVENT_PRAYER_TIMES_UPDATED` -> FreeRTOS queue -> core 1 (gives `ui_lvgl` the 11th subscriber rule; budget 11, headroom 5, capacity 16), clock + Gregorian/Hijri dates, the solar state machine (windows, last-30-min countdown, zawal guard, gold active / cyan next card), sensor chips hidden without a valid reading (the rig fits no sensor: `PDL_HAS_SENSOR_*` all 0) — **not yet seen on glass; measured since: 2b V4 1,322,593 / 61,036 (rig 1,566,225 / 95,084), 2c-1 V4 1,324,249 / 61,020 (rig 1,585,233 / 95,244) — see the Phase 2b / 2c-1 blocks and the 2026-12-19 reformed gate**. `CONFIG_LV_FONT_MONTSERRAT_16/20/40=y` sits in `sdkconfig.defaults` (16 added 2026-12-19 for the jamat row) and in the persisted configs (V4 matches defaults — no drift); **2c-1 shipped scope is AdhanView — IqamahView, the NVS/console face selection and the on-glass Qaza rejection are implemented but deferred, not glass-verified (`docs/DEFERRED_WORK.md` C6)**. **Touch menu (`ui_menu.c`, 2026-12-26): built, not yet on glass** — long-press or a top-right corner tap opens the overlay (backlight, adhan volume, adhan mode, night lamp OFF/MANUAL/AUTO, Test adhan, Device info with IP + firmware + the API-token QR), 10 s auto-dismiss, overlay at 240/255 opacity, hit test strict (a tap on the background runs nothing) and one `touch DOWN (x,y) -> <name>` log per press; it is `ui_lvgl`'s 12th subscriber rule (`EVENT_TOUCH_INPUT`; budget 12, headroom 4, capacity 16) |
| 6 | `display_faces` | yes | **pending** — face 0 (parchment) host-tested with the full `tools/face1.html` config contract (185 checks, both orientations, gates one at a time, current-interval highlight — Fajr ends at sunrise, Isha at Islamic midnight — `+1d` marker, adaptive readout, four proven negative controls); legibility at brightness extremes, dial arc, pill row / footer / micro captions and SET overlay contrast on glass (bringup stage 1) |
| 6 | `font_engine`, `font` | yes | 8x8 mono verified; RGB565 scaled path runs with a placeholder face (TTF pending). Geometry and the tint path host-tested (`gfx_font_host_tests`; 97 checks today, 61 when these numbers were taken; the tint table is proven bit-identical to the per-pixel blend it replaced at `dst_w == g->w` *and* at a scaled size, and across two calls with different pairs) |
| — | `boot_manager` | yes | verified — NVS, FATFS, factory reset, kernel hand-off. Checks `core_os_init()` and `core_os_start()`; on either failing it logs stage + subsystem + `esp_err_to_name()`, publishes `BOOT_STATUS_FAIL` only when the bus is up (i.e. only for a start failure), returns -1, and publishes no `OK` / `HANDOFF` / `READY` for the failed stage. `app_main()` then starts no service, never marks the image valid, and calls `esp_ota_mark_app_invalid_rollback_and_reboot()` (checked; halts only when it returns, i.e. no candidate) |
| — | `audio_test` | **no** (`CONFIG_AUDIO_TEST_ENABLE` off) | dev/test only, not shipped |
| — | `chmorgan/esp-libhelix-mp3` (managed) | yes, via `svc_audio` | verified inside playback |
| — | `lvgl/lvgl` (managed) | fetched and compiled for both envs, linked only into the rig | **verified** — compiled **and archived** for `single_mcu` too, but not linked: nothing is referenced from the V4 image (`nm firmware.elf` has no `lv_*`, the map has no `.text.lv_*` / `.rodata.lv_*` and no `liblvgl__lvgl.a(` member extraction). Linked and running on the rig since 2026-12-18 (P1 rig gate) |

"Pending" rows are the hardware bring-up list: each one is a property of the
panel/module that no amount of code reading can settle.

---

## Night lamp (`svc_led` Phase 1 + Phase 2 + Phase 3 implemented)

`components/svc_led` automates the WS2812B strip. The hardware path below it
(`hal_ws2812b.c` over RMT, `led_api.h`) is unchanged and correct; the service is
the only *steady-state* caller of `hil_nightlamp_*`. The one other caller is
`app_main()` on the fatal no-rollback-candidate path (A4, 2026-12-09), which
latches solid red and halts — it cannot collide with `svc_led`, because no
service is started on that path.

What ships in Phase 1 ([night-lamp-design.md](night-lamp-design.md)):

- Modes **OFF / MANUAL / AUTO**; **OFF is the factory default**, so a freshly
  flashed board transmits no frame at all.
- **MANUAL** = on inside the configured window (`led_manual_on_min` /
  `led_manual_off_min`, default **20:00–07:00** local), lux ignored.
- **AUTO** window = **Maghrib -> sunrise** from the adhan-tier snapshot
  (`adhan_sec[PRAYER_MAGHRIB]` equivalent: `maghrib_sec`, and `sunrise_sec`),
  with an **18:00–06:00** fallback when no trusted snapshot exists; recomputed on
  `EVENT_PRAYER_TIMES_UPDATED` and `EVENT_TIME_DATE_CHANGED`. Every comparison is
  on UTC epochs — there is no `(hour, minute)` test anywhere.
- Anti-flap: **on below 10 lux, off above 20 lux**, each sustained for **5 s** of
  contiguous samples, with the 10..20 lux band holding the current state. A
  failed `sensor_get_light()` holds the state too — never "dark".
- **One low-priority task** (`tskIDLE_PRIORITY + 1`, 3 KB, core 0) does sampling,
  decisions, the palette step and output: 1 Hz loop inside an open AUTO window,
  30 s otherwise, 50 ms during a fade, and the queue timeout is shortened to the
  next palette step while the cycle runs. It samples lux itself; it adds **no
  second I2C poller** and no `EVENT_SENSOR_UPDATE` publisher (the event still has
  none — see the known issue below).
- Output: 10-step / 50 ms fade in both directions, `hil_nightlamp_set_color()` on
  the way up and `hil_nightlamp_off()` + `hil_nightlamp_deinit()` once black, so
  an off lamp holds no RMT channel. A change of at most 2 LSB per channel (every
  palette step) is written as a single frame instead of fading.

What Phase 2 adds:

- **Palette cycle** (`led_cycle_enable`): a closed loop over **four** colours —
  factory `0x2A1200` amber, `0x2A0800` ember, `0x22050A` rose, `0x0E0A22` indigo,
  all four user-editable since 2026-11-30 — the last lerping back to the first,
  **256 steps per segment = 1024 steps**, and a loop period of **300–86400 s**
  (`led_cycle_period_s`, default 3600 s), so a step is due every
  **period / 1024** ms (`cycle_step_ms()`: 3516 ms at the default, 293 ms at the
  300 s floor). Integer `lerp_rgb()` per channel; phase is an index advanced
  against a monotonic anchor (late ticks consume the steps that came due in one
  division), never persisted, restarted at entry 1 on every ON and on any palette
  or period change. Cycling happens **only while the lamp is lit**; with the
  cycle off the strip shows `led_color`.
- **Brightness** (`led_brightness`, 0–100 %, default 100): a linear per-channel
  scale applied inside `active_color()`, i.e. to `led_color`, to every palette
  entry and therefore to both ends of every fade. 100 % is a no-op; 0 % is a dark
  lamp (fades to black, channel released) while the mode stays as configured.
  Gamma is **not** applied.
- Config keys: `led_mode`, `led_color` (default `0x280F00` = 40,15,0 warm amber),
  `led_brightness`, `led_manual_on_min`, `led_manual_off_min`,
  `led_cycle_enable`, `led_palette[4]` and `led_cycle_period_s`.
- Setters `svc_led_set_mode()`, `svc_led_set_color()`,
  `svc_led_set_brightness()`, `svc_led_set_cycle_enable()`,
  `svc_led_set_palette_entry()` and `svc_led_set_cycle_period_s()` write through
  `svc_config` (one source of truth) and wake the task; `svc_led_get_state()`
  reports mode, brightness, cycle phase/palette colour, the loop period and the
  derived step interval, and the window. The
  service publishes **no events**.

**Panel control, Slice 1 + Slice 2c (2026-11-29 / 2026-12-02).** `ui_producer`
consumes `EVENT_TOUCH_INPUT` and owns two pages, still as one producer and one
task: the clock face (16-column lamp badge + a corner SET button) and a CONTROL
page with six hit-tested buttons — lamp mode, lamp brightness -/+, lamp cycle,
backlight AUTO and BACK. Every value shown comes from `svc_led_get_state()` /
`svc_backlight_get_*()` and every write goes through the `svc_led_set_*()` /
`svc_backlight_set_auto()` setters, so the panel and the browser converge on the
same config and there is no second copy of the state in the UI. Details, the
button-rectangle table and the hit-test rules (display space, half-open rects,
first hit wins, 300 ms debounce) are in `night-lamp-design.md` §3.1.

**Web control (implemented 2026-11-29, cycle palette 2026-11-30).** The eight
`led_*` keys are part of the existing `GET`/`POST /api/config` payload — no new
endpoint — and the Device tab of `www/index.html` has a "Night Lamp" card for
them. Mode/colour/brightness/cycle/palette/period go through the
`svc_led_set_*()` setters (the same ones the panel tap calls); the MANUAL window
goes through `svc_config_set_led_manual_window()`. Reads stay unauthenticated, the
POST uses the existing `X-Chronolink-Auth` token. Detail: the summary paragraph at
the top of this file.

Not implemented: a palette longer than four entries, gamma correction, per-LED
effects, and strip hardware verification. Panel Slice 1 (lamp badge) and Slice
2c (the on-device control page) are both in the tree, as are 2a — `svc_touch`
publishes display-space coordinates — and 2b — the portal's Touch Panel card;
see the sections above.

---

## Stubbed or placeholder (must not be relied on)

| Item | State |
|---|---|
| MAX7219 display backend | returns `HAL_ERR_DEV`, draws nothing; Kconfig-gated behind `ALLOW_STUB_BACKENDS` |
| Remote display backend | returns `HAL_ERR_DEV`, sends nothing; Kconfig-gated behind `ALLOW_STUB_BACKENDS` |
| `HAL_Audio_ApplyVolume` **on the ES3C40P rig** | **retired 2026-12-24**, rewritten on the vendor stack **2026-12-26**: the rig selects `PDL_AUDIO_BACKEND_ES8311` (`hal_audio_es8311.c`, see the two audio entries above) and `PDL_AUDIO_BACKEND_NONE` / `hal_audio_none.c` are gone. The codec is espressif/esp_codec_dev's ES8311 driver; on the rig `HAL_Audio_SetVolume()` is a **real** hardware volume (`esp_codec_dev_set_out_vol(pct)` + `set_out_mute` at 0 %; Init arms 80 % = the reference-proven level, 100 % = the vendor's hw_gain 5.0 V / 3.3 V term, `0x32` = `0xC6`, PROVISIONAL), it needs the output open, `HAL_Audio_Play()` passes the mono samples through untouched, and `HAL_Audio_ApplyVolume()` is the honest `HAL_ERR_DEV` "no software scaling step here". On the shipped V4 PCB both are real (ceiling Q15 **19074** from the 12 dB strap). `hal_audio_host_tests`, **295 checks** (was 224); bench confirmation of the first sound is still pending |
| `display_set_brightness` | always returns `false` |
| `audio_play_mp3` (HIL) | always returns `false` — the HIL has no decoder. Adhan playback goes through `svc_audio` + libhelix-mp3 + `audio_play_pcm()`; this stub stays so no caller believes the HIL decodes files |
| ST7796S `write_text` | not implemented in backend. (The backend correctly declines text; the font layer is the sanctioned path for both panel families, mono for 1-bit panels and RGB565 for colour panels.) |
| Theme registry | does not exist — colours are per-backend constants; the web config **does** exist (`GET /`, `GET`/`POST /api/config`, PR 4.3 onward, extended by PR 5.1b and by the lamp keys in 2026-11-29). (The prayer scheduler landed in PR 5.6 -- see above) |
| SD card | pin defined, no driver |
| Boot manifest, `hw_profile.json`, signature checks | not implemented |
| OTA update service | only partition logging |

---

## Known issues (code)

Verify each against hardware or datasheet before fixing.

1. **VEML7700 lux scale** may be about 16× too low for the default
   gain / integration config. Verify against the datasheet.
2. **I2C frequency** setting is ignored (driver defaults to 400 kHz,
   Kconfig says 100 kHz). Cause located by the 2026-12-08 Kconfig audit:
   `PDL_I2C_FREQ_HZ` is derived in `pdl_pins.h`, `board_pins.h` and
   `pin_config.h` but consumed by nothing, because `hal_i2c_esp32.c:46-47`
   defines its own `HAL_I2C_FREQ_HZ 400000` and `:114` uses that. The one-line
   wiring (`#define HAL_I2C_FREQ_HZ PDL_I2C_FREQ_HZ`) is written out in the
   Kconfig audit section under "Implemented". It is not applied because it
   changes the bus speed for the RTC, all three sensors and the touch panel,
   which needs a bench run and an owner decision.
3. **I2C fallback pins are gone (resolved).** `HAL_I2C_Init()` used to substitute
   GPIO 18/17 when both `BOARD_I2C_*` and `PDL_PIN_I2C_*` resolved to
   invalid GPIOs. It now reads SDA/SCL from `pdl_pins.h` only and, when
   either pin is invalid (`-1`, or outside `0..GPIO_NUM_MAX-1`), logs
   with `ESP_LOGE`, marks the bus disabled and returns `HAL_ERR_INIT`.
   `HAL_Init()` treats that as non-fatal: the clock boots, `HAL_RTC_Init()`
   and `HAL_Sensors_Init()` are skipped, and time comes from NTP.
4. **Backlight pad ownership (resolved).** `pdl_board_init()` used to drive GPIO8
   high as a plain output so the boot screen was lit with no backlight driver
   involved, and `HAL_Backlight_Init()` then took the pad over at duty 0 — a
   dark-panel trap for any caller that initialised without setting a level.
   Since 2026-12-01 the PDL does not touch GPIO8 at all and `svc_backlight_start()`
   is the single owner: it initialises the channel and applies the persisted
   `backlight_percent` before returning. The remaining exposure is the few
   milliseconds of undriven pad between reset and that call, which is documented
   rather than papered over (`bringup.md` Stage 1 item 7).
5. **ST7796S backend** bypasses the `HAL_SPI` mutex and manages DC
   itself.
6. **Sensors:** failed probe is permanent; `HAL_Sensors_Init` always
   returns OK; SHT4x CRC not checked.
7. **I2C** uses the legacy driver with deprecation checks
    suppressed, and lazy init is not under the lock. No bus recovery.
8. **Audio:** stop/abort is cooperative only -- `HAL_Audio_Stop()` sets a
    flag that `HAL_Audio_Play()` polls between 1024-sample chunks (~23 ms
    at 44.1 kHz) -- and nothing calls it yet (the `stop` vtable slot was removed
    2026-12-23; the mechanism has no trigger: DEFERRED_WORK A7). `Play()` has no
    lock against `Stop()`/`Deinit()` on another task.
9. **Display router:** custom SDK driver unreachable when a built-in
    backend is selected; mock replaces rather than adds; lock has no
    timeout.
10. **HAL failure policy:** a display or SPI init failure aborts the
    whole boot. Consider degrading instead (the clock should keep
    time).
11. **Build hygiene:** `IDF_PATH` include hacks in the HAL CMake,
    global `-I` in `platformio.ini`, coredump off.
12. **main/Kconfig.projbuild `CONFIG_BOARD_AUDIO_*` entries were dead
    (CLOSED 2026-12-14).** BOARD_AUDIO_I2S_BCLK, BOARD_AUDIO_I2S_WS,
    BOARD_AUDIO_I2S_DOUT, and BOARD_AUDIO_SD_MODE were not read by any driver
    (the HAL audio driver reads pins from the board header, `PDL_PIN_I2S_*`).
    Deleted together with the whole `main/Kconfig.projbuild` file, which had
    nothing else left in it after the `BOARD_LCD_*` removal; see "ES3C40P rig
    pin map + board capabilities folded into the board headers".

13. **NTP needs `CONFIG_LWIP_SNTP_MAX_SERVERS=3`.** `svc_time` configures
    three servers (`time`/`ntp_server_0..2`); LwIP's SNTP keeps only
    `CONFIG_LWIP_SNTP_MAX_SERVERS` of them (default `1`) and drops the
    rest. Added to `sdkconfig.defaults` by PR 5b-2, but a stale
    `sdkconfig.single_mcu` silently keeps `1`; `svc_time` logs the clamp.
14. **The `svc_time` tick relies on picolibc's `time()` / `localtime_r`**
    (via the HRT systimer). DS3231SN drift is not corrected during a boot
    unless NTP resyncs; the RTC is re-read every tick when present. A
    resync that IDF runs on its own 1 h cycle
    (`CONFIG_LWIP_SNTP_UPDATE_DELAY`) steps the system clock without
    updating the RTC, so the snapshot follows the RTC and does not see it;
    subscribe to `NETIF_SNTP_TIME_SYNC` or prefer `time()` if that matters.
15. **HIL function names are unprefixed** (`rtc_*`, `i2c_*`, `spi_*`,
    `gpio_*`, `display_*`, `audio_*`, `sensor_*`) and can collide with
    IDF internal symbols when first called. `rtc_init` collided with
    `esp_hw_support`'s `rtc_init` in PR 5b-2 and was renamed to
    `hil_rtc_init`. Rename the others with a `hil_` prefix when they are
    first called.
16. **`DM_MAX_TEXT_LEN` was 8, which left no room for a NUL** on an 8-char
    string -- `"HH:MM:SS"` is exactly 8 -- so `font_engine_draw_text()`
    walked past the end of `arg.text.text` into the union and the next
    command. Latent, not theoretical: no caller of
    `display_manager_submit_frame()` existed until PR 6. Fixed in PR 6:
    the macro was bumped to 16. **Bumped again to 32 in PR 5.5b** to
    accommodate the time-invalid banner text. Termination is still
    guaranteed (`dm_cmd_draw_text()` caps the copy at `DM_MAX_TEXT_LEN - 1`
    and always writes the NUL).
17. **`display_manager/README.md` was stale** -- it claimed a lock-free
    queue and "8 slots x 512 bytes"; the code has
    `DM_FRAME_QUEUE_DEPTH` 3 slots of `sizeof(dm_frame_t)`. Corrected in
    PR 6. (It also had a submit mutex at the time; that is gone again as of
    `feat/dm-event-driven-pump` -- the queue is already thread-safe and there
    is one producer, so the lock bought nothing. The README now says so, and
    says why, which is the difference from the original wrong claim.)
18. **S1 ❌ WON'T FIX** -- `parse_file_at()`
    (`components/svc_timetable/src/svc_timetable.c:222`) uses an
    unbounded `strstr(buf, "\"days\"")` to find the day array. It is
    theoretically fragile (a `"days"` literal inside an earlier value
    could match first) but has no demonstrated real-world failure path:
    a wrong match makes the bracket lookup fail and returns
    `ESP_ERR_INVALID_RESPONSE`, rejecting the upload. No code change.
19. **ST7796S Kconfig menu — misdiagnosed, then wired (closed 2026-12-06).**
    Filed as "the menu is dead: nothing reads
    `CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM`, `_SPI_CLOCK_MHZ`, `_DMA_CHUNK_KB`,
    `_WIDTH`, `_HEIGHT`". That was wrong:
    `components/chronolink_hal/CMakeLists.txt` passes all five to the driver as
    private `-D` defines (`ST7796S_DMA_CHUNK_BYTES=8192`, ...) whenever the
    ST7796S backend is selected, so a menuconfig change does reach the driver
    after a reconfigure. The real gaps were the reverse: in that build the
    driver's own `#ifndef` literals were dead code, no build without that CMake
    (the host suite compiles the source directly) had any route from the Kconfig
    symbol to the driver at all, and nothing checked that a value arrived.
    Since 2026-12-06 `hal_display_st7796s.c` and `hal_display_st7796s.h` derive
    the same macros from `CONFIG_*` in `sdkconfig.h` (the `-D` is defined first
    and still wins; the literal is the last fallback), the driver
    `_Static_assert`s `ST7796S_DMA_CHUNK_BYTES <= HAL_SPI_MAX_TRANSFER_SZ`, and
    `gfx_font_host_tests` links a second copy of the driver built with
    `CONFIG_..._DMA_CHUNK_KB=4` and asserts the chunk it allocates, its store
    count and the `st7796s_fill_scratch()` clamp all move with it — the control
    that unwires the symbol fails exactly that check and nothing else. The
    `-D` route itself is not exercised by the host suite (there is no CMake
    there); it computes the same numbers from the same symbols. Defaults are
    unchanged (SPI2_HOST, 20 MHz, 8 KB, 320x480), so a default build is
    byte-identical, and raising the clock to 40 MHz is a bench step
    (`docs/bringup.md` Stage 1, "Optional: raising the SPI clock to 40 MHz"),
    not a code change.

    **Update 2026-12-08 (Kconfig audit):** the `-D` route described above is
    gone. `target_compile_definitions` was deleted from the HAL
    `CMakeLists.txt`, so the source derivation is now the single route and the
    `-D`-wins-first layer no longer masks it. The equivalence was measured
    (`-E -dM` with and without the five `-D`s, plus a clean compile of the
    driver without them) rather than assumed — see the Kconfig audit section
    under "Implemented".

**Resolved**

- **Event bus had no consumer** (found 2026-10-11, fixed 2026-10-14 by
  PR 5a). Every `event_bus_publish()` landed in the 32-slot kernel event
  queue with no reader, so the queue filled in ~32 s and the
  evict-oldest path in `event_bus_publish()` discarded entries --
  typically the 1 Hz `EVENT_BOOT_HEALTH`. Observed on hardware as a
  climbing drop count (400+ drops in 7 minutes). The kernel-owned
  `event_dispatch_task`, created first in `core_os_start()`, now drains
  the queue; subscriber fan-out followed in PR 5b-1 and 5b-2.

- **`svc_time` served a frozen snapshot** (found 2026-10-14, fixed by PR 5c,
  together with the "default TZ is UTC" gap). The snapshot was captured once
  per sync and re-printed unchanged until the next event; the worker now
  ticks it at 1 Hz (RTC when present, otherwise the libc clock after an NTP
  sync), and the default TZ is the UK POSIX string instead of `GMT0`.

- **`svc_time` published spurious `EVENT_TIME_DATE_CHANGED` at |offset| ≥ 10 h.**
  The offset detector used a ±14 h window, flipping between two values twice
  a day for eastern Australia, New Zealand, Hawaii, etc. Fixed: the offset is
  normalised modulo 24 h, so it is constant per real offset and still changes
  by 3600 s on a DST step.

- **Jafaria Isha could land before Maghrib at ~60°N.** The high-latitude
  clamp measured the Isha portion from `sunset`, but Jafari `maghrib` is the
  4° angle which comes later. Fixed: measured from `maghrib`.

- **WiFi credentials were silently truncated.** `strncpy(..., sizeof(field)-1)`
  cut a 32-char SSID to 31 and a 64-char hex PSK to 63. Fixed: `memcpy` of
  `strnlen(..., sizeof(field))`, which copies the full field when full and
  leaves shorter values NUL-terminated (`wcfg` is memset first). NVS
  encryption remains a separate hardening item.

- **`HAL_GPIO_Init`** still configures GPIO2 as an output (leftover
   example). Mask-versus-index handling in `hal_gpio_safe.c` is
   ambiguous, and `GPIO_PIN_COUNT` 48 rejects GPIO48.
    - *Status: Resolved in code (Doc updated during HIL OTA verification).*

- **DST Rollover Verified on Hardware (Oct 25, 2026):** The POSIX TZ string (`GMT0BST,M3.5.0/1,M10.5.0`) correctly triggered the clock to fall back from `01:59:59` (BST) to `01:00:00` (GMT). The prayer engine correctly pre-calculated for the offset change at midnight, preventing any mid-day time jumps. OTA rollback was also verified on hardware.

- **Scheduler marker could regress on dropped rearm (CR #6, 2026-11-15):** the "too late" branch in `scheduler_evaluate()` set `last_fired_epoch[p] = epoch` unconditionally. If a config change moved a prayer earlier and then back within 2 minutes, and BOTH `EVENT_PRAYER_TIMES_UPDATED` events were dropped (bus full), the marker could regress and the prayer could double-fire on the next legitimate fire. Fixed: the marker only ever advances. Regression test in `test_scheduler::test_marker_never_regresses`.

- **Failed RTC write could revert NTP time (CR #5, 2026-11-15):** if `hil_rtc_set_time()` reported success but the write did not land (I2C glitch, partial BCD write, misbehaving RTC), `tick_snapshot()` would then prefer the stale RTC over the fresh NTP snapshot within one second, silently reverting the clock. The hourly RTC correction would then push the system clock back too. Fixed: the RTC write is now verified by reading it back; a `s_rtc_write_failed` file-scope flag is set on any write that does not read back correctly, and both `tick_snapshot()` and `run_hourly_rtc_correction()` skip RTC while it is set. Cleared only on a verified successful write. `rtc_roughly_equal()` tolerates 1 s drift to allow for the second boundary rolling during write+readback. Since PR #160 (2026-11-22) the comparison converts both readings to UTC epoch seconds with `utc_to_epoch()` instead of comparing fields, so a write that started at 10:59:59 and read back as 11:00:00 compares equal, as does a rollover of the minute, hour, day or year during write+readback (the earlier field-by-field check did not), and an invalid date fails closed. Note: the flag's declaration comment says "Guarded by `s_state_lock`"; writers (in `do_ntp_sync`) and the `tick_snapshot` reader are under the lock, but the `run_hourly_rtc_correction` read is not. On Xtensa single-byte access is atomic, so the race is benign (worst case: one hour-key check reads the pre-sync value). Flagged for a future comment correction or wrap-in-lock fix.

- **Silent missed adhan on a full event bus (CR #1, 2026-11-17):**
  `svc_scheduler.c` recorded the prayer as fired (inside
  `scheduler_evaluate()`) before `event_bus_publish()`, and that function
  returned void. If the 32-slot bus was full, the evict-oldest path could
  discard the `EVENT_PRAYER_TIME_REACHED` and there was no retry -- the
  adhan silently never played. Fixed: `event_bus_publish_checked()` returns
  `bool` (existing `event_bus_publish()` is now a `(void)` wrapper, so all
  other callers are unchanged). `scheduler_tick()` snapshots
  `last_fired_epoch[]` and `pending_isha_epoch` before `scheduler_evaluate()`
  and, on a failed publish, rolls back the affected marker so the next 1 Hz
  tick retries. A failed pending Isha also has `pending_isha_epoch`
  restored, since `scheduler_evaluate()` had already consumed it. Bounded
  by `SCHEDULER_MAX_LATENESS_S` (120 s); beyond that the prayer is missed,
  as with any stall. Compile-verified only (the path fires only when the bus
  fills); `scheduler_logic.c` and its host tests are unchanged.

- **Dead `src/` scaffold deleted (CR S2, 2026-11-18):** the repo-root
  `src/` tree held unused placeholders (`src/app/*`, `src/svc/*`) plus a
  stray `void app_main() {}`. It was never built: `platformio.ini` sets
  `src_dir = main`, nothing registers `src/` as a component, there is no
  `src/` entry in `.pio/build/single_mcu/build.ninja`, and
  `EXTRA_COMPONENT_DIRS` is empty -- so `src/CMakeLists.txt` and its
  `src/*.*` glob were never evaluated. The `src/svc/svc_scheduler.c`
  deletion in PR 5.6 removed one file from the same dead tree; this
  removes the rest.

- **Safe mode runs a heartbeat with no dispatcher (CR S3, 2026-11-18):**
  documented as **unreachable dead code; no firmware change required**.
  Nothing sets `BOOT_FLAG_SAFE_MODE`: `main.c` passes 0,
  `read_pending_boot_request()` can only return
  `BOOT_FLAG_FACTORY_RESET`, and `app_main()` starts every service
  regardless. If the path were ever entered, `core_os_init()` has already
  started the 1 Hz `EVENT_BOOT_HEALTH` timer before the safe-mode check
  and `core_os_start()` returns (now `ESP_OK` -- a deliberate skip, not a
  failure, as of 2026-12-07) before `event_dispatch_task` exists, so
  the 32-slot bus fills and evicts oldest (the CR #1 class); `core1_task`
  is also skipped, so submitted frames never render. Wiring it up is a
  separate design item -- if done, start the dispatcher before the
  safe-mode early return.

- **`hours_to_sec_common()` returned 0 (= midnight) for NaN (CR S4,
  2026-11-18):** the helper converted a NaN hour to `0`, which reads as a
  legitimate 00:00:00 -- a failed high-latitude computation would have
  been displayed as midnight rather than "unavailable". Fixed: NaN now
  returns `UINT32_MAX`, the sentinel `asr_yellow_sec` already used and
  which the jamat tier treats as DISABLED (`svc_http` emits JSON `null`).
  **V6 re-verdict: still unreachable.** All 11 call sites receive a
  `PrayerTimes::calculate()` result that passed the validity gate
  (`PrayerTimes.cpp:415-418`; otherwise `ESP_ERR_INVALID_STATE` at
  `svc_prayer_engine.cpp:145-147`), so fajr/sunrise/dhuhr/asr/maghrib/
  isha are never NaN; `sunset` is covered by the polar bail at
  `PrayerTimes.cpp:264`; `zawal` is pure transit arithmetic and
  `midnight` (lines 385-391) is built only from sunset/sunrise/fajr,
  all non-NaN; `asr_yellowing` was already sentinel-mapped explicitly at
  `svc_prayer_engine.cpp:156-158`. No field besides `asr_yellow_sec` can
  therefore carry the sentinel, and the only unchecked arithmetic in
  `jamat_calculator.c` (`ADHAN_PLUS`, line 54) takes an anchor derived
  from the NaN-gated fields, so it cannot wrap. No caller guard added.
  Compile-verified only: the helper is `static` and no public-API input
  produces NaN, so a host test would require exporting it -- not done.

- **`event_init_payload()` skipped `type` on an empty payload (CR S5,
  2026-11-18):** the early return ran before `evt->type = type`, so a
  caller passing `payload = NULL` / `payload_len = 0` published an event
  whose type was whatever the stack held. Fixed: the `evt == NULL` guard
  stays first, `type` is assigned next, and only a real payload is
  copied; the payload region is zeroed before the copy so bytes beyond
  `payload_len` are not stale stack contents forwarded to subscribers.
  No current caller passes NULL/0 (`boot_manager` x2, `core_os` and
  `svc_scheduler` each pass a full struct; `svc_network` sets the type
  itself and its workaround comment was updated), so this is
  latent-bug hardening. Build-verified only -- adding FreeRTOS stub
  headers to `prayer_host_tests` for a `static inline` in a header was
  judged not worth it.

- **`EVENT_SENSOR_UPDATE` (id 2) has no publisher (found 2026-11-29, closed by
  design 2026-11-29).** The enumerator has existed in `event_bus.h` since the bus
  was written, and the HIL exposes `sensor_get_light()`, but nothing under
  `components/` or `main/` publishes the event. `svc_led` (Phase 1) resolved this
  the way [night-lamp-design.md](night-lamp-design.md) §5.1 allows: its single
  low-priority task calls `sensor_get_light()` itself at 1 Hz inside the AUTO
  window. So `sensor_get_light()` now has exactly one caller, the event is still
  unpublished **by design**, and the one-poller rule holds. If a dedicated sensor
  service appears later, it publishes `EVENT_SENSOR_UPDATE` and `svc_led`
  subscribes — the decision code already takes a lux value and a timestamp, not
  an event.

- **`SD_CS` (IO9) floating pin (Removed 2026-11-23):** Schematic
  verification confirmed that R8 (10K pull-up to +3V3) holds the line high
  by default. The previous "Known issues" entry was incorrect and has been
  removed.

---

## Known issues (architecture)

See [Architecture.md](Architecture.md) §5.

Additional issues:

- Split pin sources: `pdl_pins.h`, two Kconfig files, unused
  `config/pins.example.json`.
- `docs/partitions.csv` was out of sync with root until the
  2026-10-04 docs pass; must stay identical.

---

## Open decisions (need an owner)

Work that was consciously **postponed** -- with the reason, the evidence and what
unblocks it -- is registered in [DEFERRED_WORK.md](DEFERRED_WORK.md). This
section keeps only decisions that are still open here; an item marked **CLOSED**
is kept for traceability and deliberately keeps its number so cross-references
stay stable.

1. **Module variant — CLOSED 2026-12-12 (kept for traceability).** The V4 PCB
   carries exactly one module, ESP32-S3-WROOM-1-N16R8 (LCSC C2913202): 16 MB
   flash + 8 MB octal PSRAM (`docs/hardware.md` §1). There is no other part and
   no second variant to test against -- the N16R8 **is** the production part.
   PSRAM stayed **off** as a deliberate deferral until 2026-12-17, when LVGL
   migration Phase 0 enabled it through `sdkconfig.defaults`
   (`docs/hardware.md` §1.1, `docs/LVGL_MIGRATION_PLAN.md`, the "LVGL Migration
   Program" section above); that supersedes the off state, not the module
   choice. The fitted octal PSRAM reserves IO33-IO37 permanently
   (`docs/hardware.md` §1.2), so the old
   "usable only on a no-PSRAM part" note is gone. The "one image on both"
   constraint that used to sit here was a **platform** question -- V4 vs the
   ES3C40P rig -- not a BOM one. Nothing here needs an owner.
2. **Pin source of truth — CLOSED 2026-12-14 (kept for traceability).** Fixed
   board facts live in the per-board headers (`pdl_pins_v4.h`,
   `pdl_pins_es3c40p.h`) selected by the `pdl_pins.h` dispatcher from the
   PlatformIO `-D BOARD_*` flag; the Kconfig pin entries were deleted
   (`docs/boards.md`, `docs/CONFIGURATION_RULES.md` section 3). Nothing here
   needs an owner.
3. **Service access to display:** allow services to use the display
   HAL directly, or add a HIL graphics adapter?
4. **Degradation policy:** which devices are mandatory vs optional?
5. **Schematic check of pins:** the retired `pinout.csv` showed likely
   errors (UART0 on IO36/37, JTAG TMS/TDO swapped, backlight mismatch).
   It listed SD_MODE on IO1, which matched the pre-final revision (R15
   fitted, R21 DNP) but is superseded by the final PCB: SD_MODE is IO2
   there and IO1 drives the WS2812B night lamp. Regenerate from the
   final schematic; the board headers (`pdl_pins_v4.h` / `pdl_pins_es3c40p.h`,
   reached through `pdl_pins.h`) are the reference.
6. **Console primary port — CLOSED 2026-12-12 (kept for traceability).**
   `sdkconfig.defaults` now selects `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` as
   the **primary** console, and all three persisted configs
   (`sdkconfig.single_mcu`, `..._debug`, `..._test`) carry it: primary
   USB-Serial-JTAG, `# CONFIG_ESP_CONSOLE_UART_DEFAULT is not set`,
   `CONFIG_ESP_CONSOLE_UART_NUM=-1`, `CONFIG_ESP_CONSOLE_ROM_SERIAL_PORT_NUM=4`
   (verified 2026-12-12). On the V4 PCB and on the ES3C40P rig that path is
   native USB (IO19/20 -- USB-C J1's D+/D- through U1; TRM 4.1 / 4.5), so ROM,
   bootloader and app output all reach the populated connector; UART0
   (IO43/44) exists only on **J2, which is DNI**. `main/main.c` now fails the
   build when the primary console is anything else, so a stale persisted
   `sdkconfig` cannot ship a silent image. Bench note: `docs/bringup.md` §0.1
   and §1.

---

## Planned boot work (not started)

### Factory partition: not planned (decision 2026-10-11)

The 16 MB flash is fully allocated: two 4 MB OTA slots (`app0` / `app1`),
NVS, `otadata`, `phy_init`, and ~7.9 MB FATFS at `/storage`. Adding a
`factory` partition would require shrinking the OTA slots (reducing the
maximum OTA image size) or `/storage`, and no concrete failure mode has
been identified that justifies the cost.

This matches Espressif's own guidance: the `factory` partition is
optional in an OTA project. Two OTA slots and `otadata` are sufficient.

**Recovery model:**

| Failure mode | Recovery |
|---|---|
| Healthy device, new firmware available | OTA update into the inactive slot |
| OTA wrote a bad image | App rollback reverts to the previous slot (see `docs/boot.md` §2) |
| Both slots unbootable (e.g. power loss mid-OTA) | USB reflash — accepted limitation; USB is exposed |
| User wants to start over | Data reset: `BOOT_FLAG_FACTORY_RESET` wipes NVS + `/storage`, reboots |

**Terminology — four distinct mechanisms, four different names.** Do not
use "factory reset" as a catch-all; it means different things to different
readers.

| Name | What it does | Status |
|---|---|---|
| `BOOT_FLAG_FACTORY_RESET` → `do_factory_reset()` | Wipe NVS + erase `/storage` partition (reformatted on next boot), reboot. **Not an image reset.** | Exists in `boot_manager.c`; producers: caller-supplied flag, `POST /api/factory-reset` (PR 4.5). #129 (R3): erase via `esp_partition_erase_range()` so a cleanly-mountable FS is still wiped |
| `factory` partition | Known-good golden image slot | Not present, **not planned** |
| `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` | Auto-revert a bad OTA to the previous slot | **Enabled** (PR 4.6, extended 2026-11-15); `main.c` calls `esp_ota_mark_app_valid_cancel_rollback()` at the end of `app_main()`, after all services start (#129 R2). **(CR #3, 2026-11-15)** Gated on `svc_http_start()`: if it fails, `esp_ota_mark_app_invalid_rollback_and_reboot()` runs instead, since a firmware with no HTTP server has no recovery path |
| USB reflash | Manual recovery via `esptool.py` | Always available |

### Other planned boot work

- **Full factory reset:** current data reset wipes NVS + `/storage` only.
  Does not touch `otadata`, does not force a firmware revert, does not
  clear `phy_init`. Tracked as three separate future PRs.
- **Boot manifest** (hardware-profile hash, signature checks) and
  `hw_profile.json`. Not implemented.
- **Safe-mode trigger and policy** beyond "skip service tasks".
- **Boot-failure events** before the event bus exists. Today a failed
  `core_os_init()` is logged only (no bus to publish on), and a failed
  `core_os_start()` publishes `BOOT_STATUS_FAIL` on a bus whose dispatcher may
  be the very task that failed to start.
- **No-rollback-candidate behaviour** — the rollback itself is in place
  (`esp_ota_mark_app_invalid_rollback_and_reboot()` on a failed
  `boot_manager_init()`, return value checked). **Decided and implemented
  2026-12-09 (A4): halt forever *and* show it.** Before the delay loop,
  `app_main()` drives the whole WS2812B strip solid red through the HIL
  (`hil_nightlamp_init()` + `hil_nightlamp_set_color(255, 0, 0)`,
  `main/main.c`), so an enclosed unit is distinguishable from a dead power
  supply. Bounded restart was rejected — it would need a persisted attempt
  counter inside the boot path. Both HIL returns are checked; a failed init is
  logged and the halt proceeds. No `#ifdef` gate: no WS2812B Kconfig symbol
  exists and the HIL answers "no lamp pin" at runtime. Hardware verification
  pending — [DEFERRED_WORK.md](DEFERRED_WORK.md) A4.

---

## Web / config work (in progress)

The design intent is that all user configuration goes through a web UI.

- **`svc_http` (PR 4.1):** HTTP server on port 80 with JSON REST APIs.
- **AP Setup Mode (PR 4.2; #131 removed fallback; PR #157 empty-SSID):** If no WiFi credentials are saved **or the saved SSID is empty**, `svc_network` drops into Access Point mode (`ChronoLink-<MAC4>`, WPA2-PSK, IP `192.168.4.1`). An empty SSID can never associate, so it is treated as unconfigured rather than fed to the STA ladder; an empty password with a non-empty SSID stays a valid open network. `ui_producer` displays these setup instructions on the screen instead of the clock. **(CR #2, implemented — hardware verification checklist in the design doc is still open; see `docs/sessions/cr2-wifi-lockout-design.md`; CR #4 unified both APs into one)** The same provisioning AP is also entered after `SVC_NETWORK_AUTH_FAIL_THRESHOLD` (5) consecutive auth-class disconnects (reason 2/15/202/204/205) with no guard active, **or after `SVC_NETWORK_UNREACHABLE_FAIL_THRESHOLD` (24) consecutive disconnects of any reason** (PR #157 slow path, so a router that is off or out of range also ends in a reachable AP). Implemented in `svc_network`: the state machine, the four workers (entry, exit, bring-up retry, setup re-entry), the five timers (entry trigger, idle/absolute timeout, bring-up retry, cooldown, setup re-entry), the bring-up retry ladder, and the accessors `svc_network_is_ap_mode()`, `svc_network_get_ap_ssid()`, `svc_network_get_ap_passphrase()`, `svc_network_touch_provisioning_idle_timeout()`. **httpd exemption implemented (step 2, widened by CR #4):** `svc_http.c` has a static `provisioning_exempt()`, called first from `require_auth()`. While the provisioning AP is up it lets `/api/wifi`, `/api/config`, `/api/timetable` and `/api/reboot` through without the `X-Chronolink-Auth` token; on those paths a non-GET request must also carry a `Content-Type` of `application/json` (strict, case-sensitive; a `<form>` cannot produce it, so form-based CSRF stays blocked), and an exempt request then touches the provisioning idle timer (either AP). GET is exempt from the content-type requirement because a GET must be side-effect free and no browser attaches one. **Reads are open, writes require auth:** no GET handler calls `require_auth()` at all, so `/`, `/api/config`, `/api/timetable`, `/api/prayers` and `/debug/ntp` answer without the token in every mode, not only in AP mode — the method guard in `provisioning_exempt()` is defensive only. Every write outside that list — `/api/ota`, `/api/factory-reset`, `/api/config/preset`, `/api/timetable/regenerate` — still requires the token (the two sub-paths are not covered: `uri_path_equals()` matches a full path only), and no AP mode means no exemption at all. **Timing (both APs, Setup-AP timeout parity):** every provisioning AP exits after 15 min idle / 30 min absolute, whichever comes first, and an exempted HTTP request restarts the idle window. A recovery exit returns to STA with the (possibly corrected) credentials and then observes a 10 min cooldown during which failures are not counted; a setup exit instead holds the link down for the same 10 min with both failure counters frozen, then re-enters the setup AP deterministically from `s_setup_reentry_timer()`, so an unconfigured clock cycles screen -> 10 min down -> screen instead of staying in setup mode until a power cycle. **Provisioning screen (step 3, unified by CR #4):** `ui_producer` has a single `svc_network_is_ap_mode()` branch — there is no second predicate any more, because both entry paths share one identity. It draws a 9-command screen (clear, then `WiFi Provisioning Mode`, `Connect to:` + SSID, `Password:` + passphrase, `Open Browser:` + `192.168.4.1`, `Auto-exits when idle`). The identity is re-read every 250 ms through `svc_network_get_ap_ssid()` / `svc_network_get_ap_passphrase()` and folded into the draw key `AP_<ssid>_<8 hex digits>` (since B8, 2026-12-09, into `s_panel_hash` instead, with no key string and no retained buffer), where the digits are an FNV-1a hash of the passphrase: the draw key recorded *that* the credential rotated without retaining it, and since B8 that hash IS the panel state, so no retained buffer holds the passphrase at all and a rotation on re-entry still forces a redraw; a failed getter — AP mode ended between the predicate and the read — skips the frame rather than drawing stale or partial strings, and the state is only recorded after a successful submit. Leaving AP mode re-runs the full clear-and-redraw path, so none of the AP lines survive under the clock. The passphrase is still never logged and never exposed over HTTP (the single exception is the bench-only `CHRONOLINK_DEBUG_PRINT_TOKEN` build flag described above, which is absent from shipped images), and no API token has to be shown on the panel any more: the exemption covers every commissioning endpoint, so nothing now remains between a lockout and a working setup session. **OOBE captive portal (2026-12-26):** the AP now also carries the phone's captive-portal handshake (UDP/53 DNS hijack in `svc_network`'s `captive_dns.c` + 302 redirects for the OS probe URIs and any other unmatched GET in `svc_http`, both gated on `svc_network_is_ap_mode()`), so joining the AP raises the phone's "Sign in to network" sheet and the setup page opens without a typed URL -- **hardware verification PENDING**, see the OOBE captive-portal entry under "Implemented".
- **Web UI (PR 4.3, extended PR 5.1b):** Embedded HTML portal (`components/svc_http/www/index.html`) served at `GET /`. Provides forms for WiFi, Location, Calculation Method, live Prayer Times (`GET /api/prayers`), and a Factory Reset button. Includes reboot (`POST /api/reboot`) and factory-reset (`POST /api/factory-reset`) endpoints. **PR 5.1b additions:** editable jamat configuration — adhan safety margins per prayer, seasonal jamat table (5 prayers × winter/summer anchor + offset + rounding), season transition dates, and — since 2026-11-22 — a **Quick Setup: Select Your City** dropdown at the top of the card (`#quick-setup-city`) that fills latitude, longitude, method, high-lat rule, madhab and Hijri options client-side and then calls `POST /api/config/preset`, which also applies that city's POSIX timezone. Presets never touch jamat or adhan margins, so mosque times are still entered and saved separately. Full prayer-times configuration is now settable from the browser without
recompiling. The Prayer Timetable card asks the operator to save the
configuration **before** uploading a custom calendar and states that any
settings saved after an upload apply to the uploaded timetable (the fields
the file omits are filled on read); *Regenerate* / *Delete File* remain the
controls that replace or remove an upload. **Night Lamp card (2026-11-29,
extended 2026-11-30, Device tab):** `#led_mode` (0 OFF / 1 MANUAL / 2 AUTO),
`#led_color` (`type="color"`, posted as the 0xRRGGBB integer `POST /api/config`
expects), `#led_brightness` (0–100 slider with a live `#led_brightness_val`
readout), `#led_cycle_enable` (checkbox), `#led_pal0`..`#led_pal3` (four colour
pickers, posted as the `led_palette` array in loop order),
`#led_cycle_period` (number, 300–86400 s, posted as `led_cycle_period_s`) and
`#led_manual_on` / `#led_manual_off` (`type="time"`, converted to minutes since
local midnight). The manual block is shown only in MANUAL
(`toggleLedManual()`) and the palette/period block only while the cycle is
checked (`toggleLedCycle()`); both are hidden, never disabled, so their values are
still posted and survive a switch back and forth. All eight keys ride the one
`saveConfig()` payload — there is no lamp-specific endpoint — and the client
refuses black (`#000000`, and in any palette slot), an empty or equal on/off pair
and a period outside 300–86400 s with a toast instead of provoking a
`400 partial_apply`.

**Touch Panel card (2026-12-01, Device tab, front-end only):** `#touch_rotation`
(four-option select, posted as the 0..3 quarter-turn integer), `#touch_mirror_x`
and `#touch_mirror_y` (checkboxes, posted as JSON booleans). It exposes keys the
device already carried — the entry at the top of this file — so nothing changed
on the device side, and `svc_touch` re-reads the orientation once a second, so a
save applies in ~1 s with no reboot. The card is the tuning UI for the on-glass
measurement: tap a corner, adjust until the published point matches the finger.
`index_html.c` was regenerated with `scripts/embed_html.py` (page grew to
76 441 B at that point). This is the web half of panel-UI Slice **2b**; the
on-device control page (Slice **2c**, positioned buttons) is in the tree since
2026-12-02 — see the Slice 2c paragraph at the top of this file.

**Screen Brightness card (2026-12-01, Device tab; titled *Display Backlight*
until the 2026-12-02 copy pass):** `#backlight_percent`, a
0–100 range slider with a live `#backlight_percent_val` readout, posted as the
integer key `backlight_percent` inside the one `saveConfig()` payload. The
device applies it through `svc_backlight_set_percent()` — PWM write first, NVS
persist second — so the panel dims **inside** the request: no `/api/backlight`
endpoint, no reboot, and the level is restored at the next boot.
`loadConfig()` fills the slider from `GET /api/config` and falls back to 100
when the key is missing, so a browser talking to an older image can never blank
the panel on its next save. 0 % is accepted, and the helper text says so in plain
words ("0% turns the screen off completely — the clock keeps running, the screen
is just dark."); unlike the lamp card, which refuses black,
there is no client-side guard, because a dark screen at night is a legitimate
setting. `index_html.c` was regenerated again with `scripts/embed_html.py`
(page was 79 527 B at that point).

The same card carries the **Auto** switch (also 2026-12-01): a
`#auto_brightness` checkbox with `onchange="toggleBacklightAuto()"`, posted as
the JSON bool `auto_brightness` **before** `backlight_percent` in the same
payload. `toggleBacklightAuto()` disables — never hides or removes — the slider
while it is ticked, and swaps the helper text for the AUTO explanation, so
`saveConfig()` still reads the stored manual level. `loadConfig()` fills the box
from `GET /api/config`, defaulting to unticked when the key is missing (the
behaviour of every earlier image). Page size after the AUTO card edit was
**82 532 B**; the 2026-12-02 copy pass below took it to **81 844 B**.

**Layperson copy pass (2026-12-02, text only, no device code):** the three
Device-tab cards a fitter actually touches were rewritten for a non-technical
reader, and this is now the house style for new cards. **Display Backlight is
now titled Screen Brightness**; its 5 kHz / 10-bit PWM explanation was replaced
by what the setting does for the reader plus a pointer to Night Lamp for the
coloured glow, the Auto helper describes the behaviour ("checks the room light
every few seconds and eases the screen brighter or dimmer … never dims below a
soft minimum") instead of the VEML7700, the 5 s sample and the 5 %/s ramp, the
slider is labelled "Screen brightness" and its helper keeps the one fact that
matters at the bottom of the range (0 % is a dark screen, not a stopped clock)
plus the persistence promise. **Night Lamp:** the WS2812B sentence became "the
coloured light that glows behind the clock", with **Off** / **Manual** /
**Auto** still bolded and the three modes described by what they do, and the
intro's closing sentence became "The main settings are also on the clock's own
settings screen."; the two mode option labels lost their engineering shorthand
("Manual — on inside the window" → "Manual — on during your set hours";
"Auto — Maghrib to sunrise, dark only" → "Auto — on from Maghrib to sunrise,
only while the room is dark") and the note under the select dropped
`18:00–06:00` / "not yet synchronised" for "Until the clock has the correct
time, Auto uses 6:00 pm to 6:00 am."; the colour helper no longer explains that
black is rejected (the client guard is untouched), the brightness helper no
longer explains the linear per-channel scale, the cycle checkbox reads "Slowly
fade through my four colours", the palette helper drops the black-slot warning,
and the period helper drops both
the 300–86400 s range and the 1024-step timing in favour of "3600 = one hour.
Bigger number = slower, calmer fades." **Touch Panel:** the intro is one
sentence about taps landing in the wrong place, the rotation helper says "Turns
the touch a quarter turn at a time." without the published 480x320 / 320x480
frames, `Mirror X` / `Mirror Y` are now bare checkbox labels each followed by
its own `.helper` paragraph ("Flips left ↔ right", "Flips top ↕ bottom") instead
of an inline "Mirror X &mdash; flip …" label, and the tune note is a single
instruction (the mirror-after-rotation order and the input-only note are gone
from the page). Nothing else moved: no id, no `name`, no class `saveConfig()` or
the toggles read, no JS function and no endpoint changed, and the client-side
guards still fire with the same toasts (the lamp still refuses black, a black
palette slot and a period outside 300–86400 s; the screen still accepts 0 %), so
the copy explains less while the behaviour is identical. The dropped numbers are
documented in `docs/hardware.md` §4 / §5 / §6 (with §4.1 / §5.1 / §6.1 for the
firmware path) and `docs/night-lamp-design.md`, and `hardware.md` now says
explicitly that the page must not restate them. `index_html.c` regenerated with
`scripts/embed_html.py`: **81 844 B**, byte-identical to `www/index.html`
(checked by decoding the array back and comparing against the file).

**Tabbed layout (Phase 1 of the web UI refactor):** the portal is five tabs —
Network, Security, Location, Prayer, Device — picked by `data-tab` on
`.tab-btn` buttons and matching `.tab-panel` wrappers that group the thirteen
cards. The default tab is Location. Inactive panels are hidden with
`.tab-panel { display: none }` / `.tab-panel.active`; the nodes are **never**
removed from the DOM, because `saveConfig()` dereferences every form id with no
null checks. Switching is done by `showTab()` / `initTabs()` in `index.html`,
which match on `data-tab` — no button on the page carries an id, and cards are
selected by class, never by tag name (twelve are `div`, one is `section`). A
`position:fixed` `.sticky-save-bar` (z-index 10) sits outside every panel and
carries **Save All Configuration** (`saveConfig()`; posts the whole form as one
payload from whichever tab is open) and **Reset to Saved**
(`resetToSaved()` — a wrapper that calls `loadConfig()`, which re-reads
`GET /api/config` and re-runs `toggleCustomAngles()` for the method dropdown,
then reports the outcome from the returned promise — `.then()` → "Reverted to
saved settings", `.catch()` → "Could not reload saved settings"). The wrapper
exists because `loadConfig()` must stay silent, since the init block calls it
on every page load, and its return value is what makes an honest toast
possible. The Reset
button is styled by the `.btn-reset` class rather than an inline `background`,
so the stylesheet's `:hover` rule applies. `body` carries
`padding-bottom: 80px` so the last cards are not
covered. Panels, tab bar and save bar are constrained to `max-width: 720px`
and centred. `#toast` sits at `bottom: 90px` — static rule **and** both
`@keyframes fadein/fadeout` endpoints, so the slide settles above the bar
instead of dipping behind it. It keeps `z-index: 1` and therefore still
renders under the bar, which is now harmless because the two no longer
overlap.

**POSIX timezone field (Location tab):** the free-form escape hatch for a city
the Quick Setup table does not cover. `#custom_tz_string` is pre-filled from
`GET /api/config`'s `timezone` key — the live string owned by `svc_time`
(NVS `time`/`tz`), read through `svc_time_get_timezone_posix_copy()` — and
mirrored in the `#current_tz_display` readout. `saveConfig()` posts it under
the same key **only when the box is non-empty**, after a client-side charset
check (letters, digits, `< > + - : , . /`) and the 63-char cap
(`SVC_TIME_TZ_MAX - 1`): those two catch the common mistakes, though a
syntactically valid but wrong zone is still possible. The box is labelled
"Timezone (POSIX String)" — not "Custom", because `applyQuickSetup()` is a
second writer — and sits directly after the Latitude/Longitude row, before
Calculation Method: the third field group in the card, framed by `#eee` rules
top and bottom so it reads as one unit. `applyQuickSetup()` writes the chosen
preset's zone into the box in the **same pass** as lat/lon/method (optimistic,
so the form is never half-applied: with the write only on success, a 403 — no
API token stored — left the coordinates showing the new city while the box
still held the old zone, and the next Save posted that old zone), and
re-asserts it after the device confirms. Only the post-success re-assert also
updates `#current_tz_display`, because that readout claims the *active* zone,
which is untrue until `POST /api/config/preset` has run. Both writes are
programmatic and fire no `input` event, so the city dropdown is not cleared by
them. A blank box sends no key at all, and the server treats present-but-empty
as invalid (`rejected timezone` → 400 `partial_apply`).

Known limitation: the server stores and applies any non-empty string it is
given — there is no POSIX syntax validation, because `svc_time` owns the value
and picolibc is the parser — so an API client that bypasses the UI can still
install a malformed zone (it will usually fall back to UTC silently).

**Accessible colour palette (Phase 1b):** every foreground/background pair in
the portal now meets WCAG 2.1 AA measured with the real sRGB relative-luminance
formula — 4.5:1 for normal text, 3:1 for the 1.2em-bold card headings and for
non-text borders. The changes that got it there:

- the global `button` rule carries `-webkit-appearance: none; appearance: none;
  font-family: inherit`. The first two strip the native iOS/Android button
  chrome (grey gradient, inner shadow, platform rounding) that made the same
  page render differently on a phone than on a desktop; the third stops iOS
  substituting the system button font for the body's Arial.
- `.tab-btn` declares its own `color` — `#555` on `#eee` (6.43:1). Without it
  the global `button { color: #fff }` wins and inactive tabs read white-on-grey.
  `.tab-btn.active` is `#117a65` with white text (5.26:1) and must stay the last
  of the three tab rules: `:hover` and `.active` have equal specificity (0,2,0),
  so a hovered active tab would otherwise turn grey.
- button backgrounds were darkened just enough to clear 4.5:1 while keeping
  their hue: `.btn-wifi` `#e67e22`→`#b1611a` (2.85→4.57), its `:hover`
  `#d35400`→`#c85000` (4.17→4.56), Upload & Flash `#2980b9`→`#287cb3`
  (4.30→4.54), `.btn-reset` `#7f8c8d`→`#6d7879` (3.48→4.55) and its `:hover`
  `#6c7a7b`→`#697677` (4.46→4.71).
- secondary text: `#token_status` default `#888`→`#767676` (3.54→4.54),
  `#tt_meta` `#999`→`#666` (2.85→5.74), and the five astro `<small>` values in
  `.prayer-times` `#888`→`#666` — those sit on the `#ecf0f1` row background,
  where `#888` was 3.09:1 and `#767676` would still only reach 3.96:1, so `#666`
  (5.00:1) is the first stop that passes. The Quick Setup label moved to the
  same `#117a65` token as the rest of the teal (3.04→4.87 on `#eafaf1`).
- card borders are uniform: `.card` carries `border: 1px solid #e0e0e0` and
  the four per-card coloured borders are gone (Setup Authentication was
  `#16a085`, Prayer Timetable `#8e44ad`, Factory Reset `#c0392b`, Firmware
  Update `#2980b9`). `#e0e0e0` on white is 1.32:1, below the 3:1 of WCAG
  1.4.11, but that criterion governs control boundaries and state indicators;
  this border is decorative grouping (and a card is never a control), and the
  cards stay distinguishable by their shadow, radius and white-on-`#f4f7f6`
  fill. Each card's `<h2>` keeps its hue as the only per-card accent.

Known remaining shortfall, deliberately not changed: the input/select/file
borders and the sticky save bar's top edge are `#ccc` on white (1.61:1). Text
contrast is unaffected; WCAG 1.4.11 would want 3:1 for control boundaries
(`#767676` would satisfy it), but that repaints every input, so it is a
separate visual decision.

**Adhan audio:** the "Adhan Audio" card carries `#adhan_audio_mode` (0 Off /
1 Full / 2 Short) and `#adhan_audio_volume` (0-100, range slider with a live
`#adhan_audio_volume_val` readout). Both travel in the same `POST /api/config`
payload as every other field and are validated server-side (`adhan_mode`
0…`SVC_CONFIG_ADHAN_MODE_COUNT-1`, `adhan_volume` 0…100). They are the two
fields `svc_audio` samples at every playback, so a change is heard on the next
adhan with no reboot. The element ids are deliberately distinct from the
safety-margin fields (`adhan_off_*`) that sit in the card above.

**Hijri calendar:** the config card carries a Hijri method dropdown
(`hijri_calc_method`: Umm al-Qura KSA / Kuwaiti tabular) and a
Hijri offset dropdown (`hijri_offset_days`: -3 to +3 days), so a mosque's
announced Ramadan start can be matched from the browser.
- **Factory-reset trigger (PR 4.5):** `POST /api/factory-reset` writes a one-shot flag to NVS namespace `boot_req` (key `flag`) and reboots. `boot_manager_init()` reads and clears that flag immediately after `init_nvs()` and runs the existing `do_factory_reset()` (NVS erase + /storage partition
  erase + reboot; #129 R3 erases the raw partition so a cleanly-mountable
  FS is still wiped). The caller-supplied `BOOT_FLAG_FACTORY_RESET` parameter path is kept for devices with unreadable NVS.
- **Firmware update over HTTP (PR 4.7):** `POST /api/ota` accepts a raw firmware image (`application/octet-stream`), requires the `X-OTA-Token` header, streams it in 4 KB chunks to the inactive OTA slot, and reboots into it on success. Compile-time gate: `#error` if `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is not set. Failure at any stage calls `esp_ota_abort()` and leaves the running image untouched.
- **Multi-language display (planned):** the numeric panel format
  (`18/05/1447`) is language-agnostic and does not require non-English
  month bitmaps. Multi-language support (EN/AR/UR) will add a
  `svc_config.ui_language` field, a `POST /api/config` field, and a web
  UI language selector; the web UI switches languages via browser-side
  locale-aware formatting of the existing `hijri.month` numeric. Panel
  display stays numeric in every language. Design contract documented in
  `prayer-times-model.md` §10.1 (format specification) and §11
  (out-of-scope table).

---

## Planned HAL work (not started)

- Health / diagnostics registry with a callback the kernel turns into
  events.
- Runtime device presence API.
- Finer status codes.
- SPI device-handle API with DC handling; move the ST7796S onto it.
- Ambient-light auto-dim (VEML7700) — **done** (`svc_backlight` AUTO mode,
  2026-12-01; see the AUTO entry above). The backlight PWM itself
  (`hal_backlight.c`, LEDC 5 kHz / 10-bit on GPIO8) and the persisted manual level
  (`backlight_percent`) predate it. Still missing **on top of** that policy: the
  `brightness_mode` presets, fades, and the LCD night schedule.
- Button / input HAL (for future input beyond the web UI).
- RTC extras (weekday, temperature).
- Audio stop / mute / streaming.
- SD driver.
- Reset-reason and heap info.
- Move to the new I2C driver with bus recovery.
- Host-side tests with an I2C mock.

---

## Planned power management (not started)

- **Dynamic Frequency Scaling (DFS).** The CPU is **pinned at 240 MHz**
  (`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y` and
  `CONFIG_ESP32S3_DEFAULT_CPU_FREQ_240=y` in `sdkconfig.defaults`, since
  2026-11-29 for bring-up) and `CONFIG_PM_ENABLE` is not set, so no image
  scales frequency at all: the CPU runs at 240 MHz and APB at 80 MHz from reset
  to reset. The plan -- enabling `CONFIG_PM_ENABLE`, calling
  `esp_pm_configure()` with a min/max window (**80..240 MHz** first, so the
  ceiling matches today's fixed frequency), and a new `svc_power` component that
  owns the PM locks (max frequency for audio decode/playback and full-panel UI
  redraws, released when idle) -- is recorded in [ROADMAP.md](ROADMAP.md),
  Phase 9 ("Power Management - Dynamic Frequency Scaling (Planned)").
  **Prerequisite recorded there:** the timing-sensitive
  peripherals must be re-clocked onto frequency-invariant sources before DFS is
  enabled -- WS2812B RMT from `RMT_CLK_SRC_DEFAULT` (APB) to
  `RMT_CLK_SRC_XTAL`, and the I2S source pinned explicitly (already
  `PLL_F160M`, so it is safe, but it must not drift back to APB). The LEDC
  backlight PWM is APB-derived today (`LEDC_AUTO_CLK`), which only shifts its
  frequency with APB. No code exists: no `components/svc_power`, no
  `esp_pm_*` call anywhere in the tree.
- **Light sleep / tickless idle** is a separate decision layered on top of DFS,
  not implied by it (`CONFIG_FREERTOS_HZ=100`, 1 Hz `svc_scheduler` poll).
