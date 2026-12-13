# Night lamp automation — design

**Status:** **Phase 1, Phase 2 and Phase 3 (web control) implemented** in
`components/svc_led`. OFF / MANUAL / AUTO, one user colour, the MANUAL window,
the Maghrib->sunrise window with the 18:00-06:00 fallback, lux hysteresis plus
dwell, and the 500 ms fade are live and built. **Phase 2** adds the slow
multi-colour palette cycle (`led_cycle_enable`) and the 0-100 % brightness scale
(`led_brightness`); both are written and built and are driven by the same task.
**Phase 3 (2026-11-30)** makes the cycle itself editable: four persisted palette
colours (`led_palette[]`) and the loop period (`led_cycle_period_s`), with the
step interval derived from the period. Hardware verification of the strip itself
is still pending (`docs/STATUS.md`).

What is missing is user-facing, not behavioural, and it is now there:
the **web UI for mode/colour/brightness/cycle/palette/period landed on
2026-11-29/30** (Phase 3): the eight keys below are part of the existing
`GET`/`POST /api/config` payload and the portal has a "Night Lamp" card for them
(§8.1). **Slice 1 of the panel UI landed on 2026-11-29** (§3.1): a fixed-width
badge on the clock face reports the mode and whether the lamp is lit. Slice 2 is
split (§3.1) and is now **complete**: **2a** (display-space touch coordinates) and
**2b** (the portal's Touch Panel card) landed on 2026-12-01, and **2c** (the
on-device control page) landed on 2026-12-02 — the face's corner SET button opens
a CONTROL page whose buttons drive the lamp and the panel, replacing Slice 1's
whole-screen tap. Still open: a palette longer than four entries, gamma
correction, and per-LED effects (§11).

This document remains the agreement the code is written against, with the two
implementation decisions recorded inline (MANUAL is a window, §3; the default
colour is `0x280F00`, §8). Where the tree and this document disagree, the tree
wins and the document is corrected in the same change (`.clinerules`).

**Companion docs:** `docs/hardware.md` §4 (WS2812B wiring and the HAL/HIL that
already exist), `docs/hil.md` (`led_api.h`), `docs/Architecture.md` §1
(layers), `docs/STATUS.md` (built vs planned).

---

## 1. What already exists (do not rebuild it)

The light itself is done and is not part of this design:

| Piece | State |
|---|---|
| Wiring | `PDL_PIN_WS2812B_DIN` = **GPIO1** through R26 (100 R). `pdl_board_init()` leaves the pad undriven, so the strip stays dark until the first frame |
| HAL | `hal_ws2812b.c`: one RMT TX channel on first use, `rmt_bytes_encoder` for GRB, `rmt_copy_encoder` for the 300 us latch, 20 MHz resolution (divider 4 from the 80 MHz APB), channel mutex, static internal-RAM frame buffer, blocking on `rmt_tx_wait_all_done()` |
| HIL | `led_api.h`: `hil_nightlamp_init`, `_deinit`, `_set_color(r,g,b)`, `_off`; `0xRRGGBB` converted to wire order **G,R,B**; whole strip (`HIL_NIGHTLAMP_LED_COUNT`, default 1 -- the single fitted LED1) at one colour |
| Unverified on hardware | WS2812B `VIH` ~0.7·VDD against 3.3 V logic (`docs/hardware.md` §4) |

Consequences the service inherits: the frame buffer is **static**, so only one
frame can be in flight; `_set_color()` blocks for the frame, so it must never be
called from an ISR or a high-priority task; the colour is **latched** by the
strip, so releasing the RMT channel does not change what is lit.

---

## 2. Layering and ownership

| Layer | Owner | Responsibility |
|---|---|---|
| 2 / 3 | `chronolink_hal`, `hil` | RMT waveform, GRB conversion, latch. Already built |
| 5 | **`svc_led`** (new) | The lamp state machine: OFF / MANUAL / AUTO, the fade engine, the palette cycle, the brightness scale, the setter entry points, the single automation task |
| 5 | `svc_config` | Persistence only: user colour, brightness, mode, the cycle switch and any window override live in NVS through the config schema and its accessors. Storage + accessors, no policy |
| 6 | `ui_producer`, `svc_http` + `www/` | The user-facing selection UX: the settings screen and the web form. Both write through `svc_led`'s setters (`svc_led_set_mode/_color/_brightness/_cycle_enable/_palette_entry/_cycle_period_s`), which persist via `svc_config`; the manual window has no `svc_led` setter and is written with `svc_config_set_led_manual_window()` |

Layer numbering note, so nobody has to guess: `docs/Architecture.md` §1 lists
`svc_config` under **layer 5 (Services)**, not layer 6. The split that matters
is the direction, not the number — `svc_config` stores, `svc_led` acts, layer 6
presents.

**Corrected 2026-11-29 (was: "the UI never calls `svc_led`'s setters").** The
shipped setters are the config path: `svc_led_set_mode()` / `_set_color()` /
`_set_brightness()` / `_set_cycle_enable()` each write through `svc_config` and
then wake the task (see `svc_led.h`). Calling one of them from layer 6 and
writing `svc_config` directly therefore land in the same place — there is still
one source of truth, and a web write and a panel write still converge. The
panel's CONTROL page (Slice 2c) calls `svc_led_set_mode()`, `_set_brightness()`,
`_set_cycle_enable()` and `svc_backlight_set_auto()` — the same setters the web
form uses; the web form additionally uses `_set_color()`,
`_set_palette_entry()`, `_set_cycle_period_s()` and
`svc_config_set_led_manual_window()` for the window. What must never happen is a
second copy of the state in the UI: layer 6 reads `svc_led_get_state()` /
`svc_backlight_get_*()` (panel) or `GET /api/config` (browser), never a cached
mode of its own.

`svc_led` is a **consumer**, never a publisher of frames:

- It subscribes to `EVENT_PRAYER_TIMES_UPDATED` and `EVENT_TIME_DATE_CHANGED`
  (window recompute) and samples lux itself -- see §5.1, which records why there
  is no `EVENT_SENSOR_UPDATE` subscription.
- It publishes **nothing**, not even on a mode or on/off transition: a 1 Hz fade
  would otherwise be 86 400 events a day on a 32-slot queue, and no consumer
  needs the lamp state yet. `svc_led_get_state()` is the read path for the
  layer-6 UI when it lands.

---

## 3. Modes

Three modes, stored in config as one enum (`0 = OFF`, `1 = MANUAL`, `2 = AUTO`):

| Mode | Lamp is on when | User controls |
|---|---|---|
| **OFF** | never | nothing; the strip is faded to black and the RMT channel released |
| **MANUAL** | the configured manual window is open (**default 20:00–07:00 local**) | colour and the window; lux is ignored |
| **AUTO** | the active window is open **and** the lux decision says dark | colour only; window and thresholds are not user-tunable in v1 |

**Implementation decision (2026-11-29).** MANUAL was drafted as "always on until
the user switches it off". The shipped service gives it a **configured window**
instead (`led_manual_on_min` / `led_manual_off_min`, default 20:00–07:00), so a
user can leave the lamp on the schedule they want without the device having to
decide anything about lux. That keeps MANUAL deterministic on a board with no
working light sensor, and it makes the mode useful as a fallback when AUTO's
lux reading is unavailable. A window that never closes is still expressible by
setting both endpoints minutes apart.

AUTO is the default once a colour has been chosen; **OFF is the factory
default** — a freshly flashed board must not light up on its own at 02:00.

### 3.1 Layer-6 control — Slice 1 (2026-11-29) and Slice 2c (2026-12-02)

`ui_producer` owns the panel's two pages, still as one producer with one task and
still on the render-on-change path. The clock **face** carries the lamp badge and
a small corner **SET** button; a tap inside the SET zone opens the **CONTROL**
page, and a tap anywhere else on the face does nothing. CONTROL holds the lamp
and panel buttons, each labelled with the value it acts on. Slice 1's provisional
whole-screen tap (which cycled the mode from anywhere on the face) was **removed**
by Slice 2c — it made every accidental touch a mode change, and it had no room
left once the face needed a way into a settings page.

**Slice 1 — the badge (2026-11-29).** A 15-character `"LAMP <MODE> <ON|OFF>"`
label, padded to **16 columns**, drawn as one `DM_CMD_DRAW_TEXT_SCALED` (font 1,
h = 18) at `y = 16`, centred at the top of the face. The padded string is folded
into the render-on-change state — the clock's draw key when this landed, the
panel-state hash since B8 (2026-12-09, `refactor/ui-producer-state-hash`) — so a
mode change **or** a `commanded_on` flip (AUTO switching the lamp on at Maghrib)
forces a redraw with no event involved.

| Piece | As implemented |
|---|---|
| Input | `ui_producer` creates an 8-deep queue, registers it with `event_bus_subscribe(q, EVENT_TOUCH_INPUT)` in `ui_producer_start()`, and drains it non-blocking once per 250 ms poll |
| Accepted edge | `HIL_TOUCH_EVENT_DOWN` only. `svc_touch` emits exactly one DOWN per press, so a held finger still acts once, and the response is immediate instead of waiting for the synthetic UP |
| Debounce | 300 ms minimum between accepted taps (`UI_TAP_DEBOUNCE_MS`). Two taps inside that window are one gesture; it also absorbs the DOWN/UP/DOWN contact bounce |
| Feedback | the 16-column badge above; it is a command in the clock frame, not a second producer |
| Guard rails | taps are ignored while the provisioning AP screen owns the panel (the drain sits after that branch), and the queue is flushed with `xQueueReset()` when the panel returns, so provisioning taps are never replayed |

Why fixed width: the scaled-glyph path paints its whole rect including the
background, so a shorter string over a longer one would leave the tail of the old
text visible. 16 columns covers the longest label (`LAMP MANUAL OFF`, 15 chars)
and sits above the clock, clear of the bottom red banner. The badge is a command
in the existing clock frame — same producer, same task, no second producer.

Known limit of Slice 1 as it stood: the badge is part of the clock frame, so it
appeared with the first frame that had a **valid** time snapshot — before that the
panel showed the splash, and (at the time) a tap still changed the mode with no
on-screen confirmation. Slice 2c removed the tap from the face and made the
control page independent of the clock, so the only part that remains is the badge
arriving with the first valid frame, which is the badge's own precondition.

**Slice 2 (split into 2a / 2b / 2c):** the panel half of the settings UX — all
three parts are in the tree.

- **2a — display-space coordinates (implemented 2026-12-01).** `svc_touch`
  publishes points in the **display** frame, not the panel's own axes: it applies
  `svc_config`'s `touch_rotation` (0..3 quarter turns clockwise), then
  `touch_mirror_x` / `touch_mirror_y`, then a clamp, re-read once a second. With
  rotation 90 or 270 the published frame is 320x480, i.e. the portrait display
  frame a button rect is expressed in; rotation 0 or 180 keeps the panel's
  480x320 frame, so a rect drawn in portrait would not line up. Picking the
  correct combination for the fitted module is still a hardware measurement
  (`docs/hardware.md` §5).
- **2b — web Touch Panel card (implemented 2026-12-01, front-end only).** The
  Device tab of `www/index.html` has a Touch Panel card: a four-option
  rotation select and the two mirror checkboxes, filled by `loadConfig()` and
  posted by the one `saveConfig()` payload like every other field. Nothing
  changed on the device side beyond the page bytes — `GET`/`POST /api/config`
  already carried the three keys (`svc_config_set_touch_rotation/_mirror_x/
  _mirror_y`), and `svc_touch` re-reads them once a second, so a save applies in
  about a second with no reboot. This card is the tuning UI for 2a: tap a
  corner, adjust until the published point matches the finger.
- **2c — on-device control page (implemented 2026-12-02).** `ui_producer` gained
  a second page. The face keeps the badge and adds a small outlined **SET**
  button in the top-left corner — the only strip no other element claims: the
  badge is centred at the top (x = 64..256 at 320 px) and the red time-invalid
  banner owns the bottom 60 px. CONTROL is a five-row page:

  | Row | Button | Rect at 320x480 | Action |
  |---|---|---|---|
  | 0 | `MODE <MODE> <ON\|OFF>` | x 8..312, y 48..126 | `svc_led_set_mode((mode + 1) % SVC_LED_MODE_COUNT)` — OFF → MANUAL → AUTO |
  | 1 | `BRI- <n>%` | x 8..156, y 134..212 | `svc_led_set_brightness(n - 10)`, floored at 0 |
  | 1 | `BRI+ <n>%` | x 164..312, y 134..212 | `svc_led_set_brightness(n + 10)`, capped at 100 |
  | 2 | `CYCLE LAMP <ON\|OFF>` | x 8..312, y 220..298 | `svc_led_set_cycle_enable(!cycle_enable)` |
  | 3 | `BL <AUTO\|MAN> <n>%` | x 8..312, y 306..384 | `svc_backlight_set_auto(!svc_backlight_get_auto())` |
  | 4 | `BACK` | x 8..312, y 392..470 | back to the clock face |

  The face's own hit-test rectangle is the SET zone, `x = 4..54`, `y = 4..34`
  (`UI_SET_X/Y/W/H`), fixed so the clock layout never has to move.

  Geometry is one table: `control_layout(W, H, out[6])` derives every rect from
  the live display size (`head = clamp(H/12, 16, 40)`, then five equal rows with
  an 8 px margin and 8 px gaps), so 320x480 gives rows at y = 48/134/220/306/392
  with h = 78 and 480x320 gives y = 34/91/148/205/262 with h = 49. The renderer
  and the tap handler call the same function, so the picture and the tap targets
  cannot disagree.

  Hit-test rules: **display space** (the frame `svc_touch` publishes after
  `touch_rotation` / `touch_mirror_*`, and the frame `HAL_GFX` draws in); a
  **half-open** rectangle (`x >= r.x && x < r.x + r.w`, same for y) so two
  buttons that share an edge can never both claim a point; the face tests its
  single SET rect and **taps outside it do nothing** (the Slice-1 whole-screen
  cycle is gone); CONTROL tests the six rects in order and takes the **first**
  hit, so one tap is one action; only `HIL_TOUCH_EVENT_DOWN` counts, with the
  300 ms debounce unchanged.

  Read/write paths: every label is filled from `svc_led_get_state()` /
  `svc_backlight_get_auto()` / `svc_backlight_get_percent()`, and every action
  goes through the `svc_led_set_*()` / `svc_backlight_set_auto()` setter — the
  same calls the web form makes, so there is still one source of truth. A lamp
  button whose snapshot is unavailable (`svc_led` not started yet, or the
  snapshot lock timed out) is dropped rather than guessed; BACK and the
  backlight toggle do not need the lamp at all.

  Render-on-change is extended, not bypassed: the panel records a state (which
  screen owns the glass) and a 32-bit hash of that screen's own inputs — a
  `FACE_...` / `CTL_...` draw-key prefix when this landed, a `ui_state_t` since
  B8 (2026-12-09) — so a page switch always forces a `DM_CMD_CLEAR` plus a
  full repaint, and the CONTROL key is the six padded labels — so a tap, an
  `svc_led` decision (AUTO lighting the lamp at Maghrib) and an `svc_backlight`
  AUTO ramp all reach the panel through the one producer. Labels are padded to
  fixed column counts (15 / 9 / 9 / 14 / 12 / 4) for the same reason as the
  badge: the scaled-glyph blit paints its whole rect including background, and
  the space glyph is 8 px wide in the shipped placeholder font, so the pad
  really does erase the previous value. Frame budget: face 1 clear + 3 + 2 + 3 =
  9 commands, control page 1 clear + 1 title + 6 rects + 6 labels = 14, both
  under `DM_MAX_CMDS_PER_FRAME` 16.

  The control page does **not** need the clock: it is drawn even while the time
  is still invalid (the face path skips frames until the snapshot is valid), so
  the lamp is reachable from the first second after boot. Colour, palette and
  the manual window stay web-only (§8.1) — three colour pickers and two time
  boxes do not fit a 320 px page, and the colour is a set-once decision rather
  than something to step from the panel.

---

## 4. AUTO window: Maghrib -> sunrise

The active window is **today's Maghrib to tomorrow's sunrise**, both taken from
the adhan-tier snapshot of `svc_prayer_engine_service_get_times()` —
`adhan_sec[PRAYER_MAGHRIB]` and `sunrise_sec`. No astronomy is recomputed here
and `svc_led` never calls `svc_prayer_engine`: the service already publishes
finished values, and `docs/prayer-times-model.md` is the domain source of truth.

Rules:

1. **Recompute on `EVENT_PRAYER_TIMES_UPDATED`** (new day, config change, NTP
   correction) **and on `EVENT_TIME_DATE_CHANGED`** (midnight / DST). The
   window is cached as two local epoch instants; there is no `(hour, minute)`
   comparison anywhere, for the same reason `svc_scheduler` matches on epoch
   only — a repeated local hour must not double-toggle and an NTP step must not
   skip a window.
2. **Fallback when no trusted snapshot exists** (RTC untrusted, prayer service
   has not published yet, snapshot stale): the window is **18:00–06:00 local**.
   The fallback is a safety net, not a mode: it is chosen by "no data", is
   logged once when it engages and once when real times replace it, and does
   not depend on the lux reading.
3. **Crossing midnight is normal.** Maghrib is after sunset and sunrise is the
   next morning, so the window is one interval that wraps 00:00. The test is
   `now >= start || now < end`, never `start <= now < end`.
4. **AUTO never overrides MANUAL or OFF.** A user switch takes effect at the
   next tick, mid-window or not.

---

## 5. Lux decision: hysteresis plus dwell (anti-flap)

The lamp turns on when it is dark and off when it is light, with enough
separation that a passing cloud or a headlight cannot strobe it.

| Transition | Condition | Dwell |
|---|---|---|
| Lamp **ON** (window open) | lux **< 10** | sustained **>= 5 s** |
| Lamp **OFF** | lux **> 20** | sustained **>= 5 s** |
| anything else | 10 <= lux <= 20, or dwell not met | no change; the current state holds |

Why both mechanisms: a single threshold chatters on a sloping dusk; a band alone
still toggles when a lamp switching on drops the reading from 40 to 8 lux in one
sample, because the *next* sample can be back above 20. Requiring the candidate
to hold for 5 s of **contiguous** samples, with any in-band sample resetting the
timer, removes both.

Implementation shape inside `svc_led`:

```text
on lux sample:
    if mode != AUTO or window closed:  reset dwell, return
    if lux < 10:   candidate = ON
    elif lux > 20: candidate = OFF
    else:          reset dwell, return          /* band: hold current state */
    if candidate != s_dwell_candidate: s_dwell_candidate = candidate; s_dwell_since = now
    if (now - s_dwell_since) >= 5 s and s_lamp_on != (candidate == ON): apply(candidate)
```

### 5.1 Own the sample — no second I2C poller, no event publisher

`svc_led` adds **no second I2C poller** and never touches I2C itself: it calls
`sensor_get_light()` (HIL -> `HAL_Sensors_Read()` -> the VEML7700 driver) and the
HAL takes the shared-bus mutex around the transfer. The only reader of the
VEML7700 above the HAL is the one `svc_led` task.

**As implemented (2026-11-29):** nothing publishes `EVENT_SENSOR_UPDATE`, and
this PR did not add a publisher. The verified gap was: the only occurrences of
the name under `components/` and `main/` are the enum entry in `event_bus.h`
(id 2) and the HIL function `sensor_get_light()`. So "reuse the existing event"
was resolved the way this section already allowed:

- **One low-priority task owns both halves.** The single `svc_led` task samples
  lux through the HIL on its own tick and feeds the decision directly. One task,
  one I2C read per second, no event round trip, no second polling stack.
- If a dedicated sensor service appears later, `svc_led` subscribes to its
  `EVENT_SENSOR_UPDATE` and §5 applies unchanged — the decision code takes a lux
  value and a timestamp, not an event.

Either way the constraint holds: **every task that polls the VEML7700 is low
priority**, so it can never delay the RTC or the scheduler on the bus. Since
2026-12-01 there are **two** such pollers, and both go through
`HAL_Sensors_Read()`, which serialises on the shared-I2C mutex: this service's
task (1 Hz, and only while its window is open) and `svc_backlight`'s task
(0.2 Hz, and only while `auto_brightness` is on). The earlier "at most one
poller" rule was a proxy for that mutual exclusion, not a goal in itself — what
matters is that neither poller is above idle+1 and that neither can hold the bus
while sleeping.

**Sampling requirement.** ">= 5 s sustained" only means something if samples
arrive faster than 5 s. The v1 cadence is the **30 s window tick** for the state
machine, with the lux read itself at **<= 1 Hz while the window is open** (one
read per second is enough; the VEML7700 integration time is a few hundred ms).
A publisher slower than 5 s degrades the dwell to "one sample" — that is a
requirement on the publisher, not a bug to find later.

---

## 6. Task and timing model

| Property | Value | Rationale |
|---|---|---|
| Tasks | **one**, `svc_led` | The lamp needs no concurrency: one task owns sampling, decisions and output, so there is nothing to lock |
| Priority | **low** (`tskIDLE_PRIORITY + 1`) | Nothing waits on a lamp; it must never compete with `svc_time`, `svc_scheduler`, audio or touch |
| Stack | 3 KB | No parsing, no float formatting; a fade step is integer math plus one HIL call |
| Core | 0 | With the other schedulers; the UI work is on core 1 |
| Window tick | **30 s** | Window open/closed, prayer-snapshot refresh and a plain "is anything to do" pass |
| Lux cadence | **1 Hz** while the AUTO window is open, 0 Hz outside it | Required for the 5 s dwell (§5.1); reading a sensor all day for nothing is waste |
| Palette step | **3516 ms** while the cycle is on **and** the lamp is lit | `period / (n x 256)` (§7.2). One frame per step; the task sleeps until the step is due rather than polling |
| Wake on input | event queue | Mode changes and prayer-updated events arrive through `event_bus_subscribe()`, so a user switch does not wait for the next tick |

How those three cadences coexist in one task, without a second task:

- **Window open** (AUTO, dark window): the task waits on its event queue with a
  **1 s** timeout. Every wake reads one lux sample; every 30th pass also
  re-evaluates the window and refreshes the prayer snapshot. (The wait is a
  mailbox timeout rather than `vTaskDelayUntil`, so an event never has to wait
  out the interval.)
- **Window closed** (or mode is OFF/MANUAL): the queue timeout is **30 s**
  instead of 1 s, so nothing is sampled and the loop does not spin. The 30 s
  wake is only there to notice the window opening and to re-check a fallback
  boundary; when the opening is closer than 30 s the timeout is shortened to the
  remaining time, so the lamp comes on at Maghrib rather than up to 30 s later.
- **Any mode change or `EVENT_PRAYER_TIMES_UPDATED` / `EVENT_TIME_DATE_CHANGED`**
  wakes the queue immediately, so the response is not tied to either cadence.
  A config write from the web UI or the panel publishes no event, so it is
  picked up by the **1 Hz config re-read** inside the tick: sub-second, and never
  the 30 s path.

So "30 s window tick" is the *slow* path; the 1 Hz sample rate exists only while
the lamp is actually deciding, which is a few hours per night.

**Four cadences, one task (Phase 2).** The palette step is due every 3516 ms
(§7.2), so `next_wait_ms()` takes the **smallest applicable bound** between the
queue timeout and the remaining time to the next step:

- In an open AUTO window the 1 s lux cadence is already shorter, so the cycle is
  simply evaluated on those ticks — no extra wake.
- On the slow path (MANUAL, or AUTO with the window closed) the 30 s timeout is
  shortened to the remaining step time, so the colour advances on schedule
  instead of once per 30 s window tick.
- A `cycle_advance()` that sees several steps overdue advances by the number of
  steps that came due **in one division** (§7.2), so a long sleep costs one pass,
  not a burst of frames.
- The cycle is not advanced at all when the lamp is off or the switch is off, so
  an off lamp still costs zero frames and no RMT channel.

Everything the task does is bounded: one I2C read (a few hundred microseconds),
integer lerp arithmetic, or one `hil_nightlamp_set_color()` that blocks for one
frame (30 us of bit stream plus the 300 us latch for the one fitted LED --
`HIL_NIGHTLAMP_LED_COUNT` = 1, the constant; `hardware.md` §4). The
only cadence that is not 1 Hz, 30 s or 3516 ms is a **fade in progress**, which
drives the loop at 50 ms until the fade completes (10 steps for the ~500 ms
on/off fade) and then drops back.

---

## 7. Colour model

### 7.1 Phase 1 — one user colour

The user picks one colour (a single `0xRRGGBB`, the HIL's native input). The
lamp is either at that colour or at black. On/off uses a **short fade**
(hard-coded: 10 steps x 50 ms, ~500 ms, in **both** directions) rather than a
hard cut, because a WS2812B jump from black to a bright colour -- or to black --
is visually harsh at night. Nothing beyond the colour is user-configurable in
Phase 1.

**Default colour: `0x280F00` (40, 15, 0), a dim warm amber.** It replaced the
drafted `0x3A2A18` for the same reason: the strip has no global brightness
control, so the colour's own level *is* the brightness, and a bedroom lamp at
02:00 must be barely lit. `0x000000` is rejected by
`svc_config_set_led_color()`: black means OFF, which is a mode, not a colour.

The colour is applied **only when it changes** (plus one re-apply from black
after the RMT channel is claimed, since `hil_nightlamp_init()` does not drive the
strip), so a static lamp costs zero frames. A colour change while the lamp is
lit is faded in from the current colour, not jumped to. A change of at most
**2 LSB per channel** is written as a single frame instead of a 10-step fade,
because that small a step is invisible — this is what makes a palette step cost
one frame (§7.2 / §7.3).

**Brightness (Phase 2).** `led_brightness` is a 0–100 % level, default **100**.
`svc_led` applies it as a linear per-channel scale, `ch * level / 100` with
per-channel rounding, inside `active_color()`:

```text
active_color() = scale( cycle ? palette[step] : led_color , led_brightness )
target         = commanded_on ? active_color() : 0
```

Because the scale happens where the *target* is computed, it applies to the
colour, to every palette entry, and therefore to **both ends of every fade** by
construction: `hil_nightlamp_set_color()` never sees an unscaled value. 100 %
returns the input untouched, so `led_color` and the palette entries stay the
reference look. 0 % is a legitimately dark lamp — the target is black, so the
strip fades to black and the RMT channel is released — while mode OFF remains
the way to say "no lamp". The scale is **linear, not gamma corrected** (§11).

### 7.2 Phase 2 — slow multi-colour cycle (implemented; Phase 3 makes it editable)

A closed loop over a small ordered palette, each pair connected by a linear
interpolation. **As built (2026-11-29):** four dim night colours, 256
interpolation steps per segment and a fixed 3600 s period, stepped by the
existing `svc_led` task. **Phase 3 (2026-11-30)** makes the four colours and the
loop period user settings (`led_palette[]`, `led_cycle_period_s`); the palette
**count** stays fixed at four, because it is the geometry of the loop rather than
a preference.

| Entry | Factory value | Look |
|---|---|---|
| 1 | `0x2A1200` (42, 18, 0) | warm amber |
| 2 | `0x2A0800` (42, 8, 0) | deep ember |
| 3 | `0x22050A` (34, 5, 10) | muted rose |
| 4 | `0x0E0A22` (14, 10, 34) | dim indigo |

| Parameter | Value | Rationale |
|---|---|---|
| Palette count | **4, fixed** (`SVC_CONFIG_LED_PALETTE_COUNT`) | The interpolator, the phase arithmetic and the step interval are all built on 4 x 256. Editing the count would change the shape of the loop, so it is not a key |
| Cycle length | **`led_cycle_period_s`**, 300..86400 s, default **3600 s** | Slow ambient transition, not a party effect. 300 s is the floor that still reads as a fade (293 ms per step); a day is the point where the loop is indistinguishable from a static colour |
| Segments | **4**, entry 4 lerps back to entry 1 | The loop closes, so there is no jump at the wrap |
| Steps per segment | **256** → **1024 steps per loop** | One step is at most one 8-bit LSB per channel, i.e. invisible |
| Step interval | **derived**: `period / (n x 256)`, rounded to the nearest ms | 3600000 / 1024 = 3515.625 ms → **3516 ms** at the default; 300 s → 293 ms; 86400 s → 84375 ms. Recomputed from the config, never stored; the nearest millisecond costs 0.01 % over a 3600 s loop |
| Interpolation | `lerp_rgb()` per channel, 8-bit integer | Matches the HIL's 8-bit GRB; no gamma table (§11) |
| Frames per step | **one** | A ≤2 LSB change is written directly (`color_close()`), not faded; ten frames per step would be a 10x cost for an invisible difference |
| Task | the **same** `svc_led` task | No second task, no timer, no extra I2C poller: one branch in the existing tick |
| Restart | phase is **not** persisted | A reboot — or any ON — starts at palette entry 1; a clock that reboots at 03:00 should not resume mid-hue. A palette or period **change** also restarts at entry 1: the index the loop is on maps to colours that no longer exist |

How the step is driven, without a busy loop:

```text
next_wait_ms():  wait = min(applicable cadence, s_cycle_next_ms - now_ms())
led_tick():      cycle_advance(mono)
                   if (!led_cycle_enable || !commanded_on) return false
                   if ((int32_t)(mono - next) < 0)        return false   // wrap-safe
                   late = mono - next
                   step_ms   = period / 1024          // derived from config
                   if (late > period_ms) { restart(mono); return true; }  // > 1 loop behind
                   due  = 1 + late / step_ms                             // one division
                   step = (step + due) % 1024
                   next += due * step_ms                                 // re-anchored
                 target = active_color()     // palette[step] -> lerp -> brightness scale
```

The phase and the cadence are both derived, never stored: the phase is an index
advanced against an anchor (`s_cycle_next_ms`), and the anchor advances by the
step interval recomputed from `led_cycle_period_s` — a tick that arrives late
consumes the steps that came due in one division, so a 30 s sleep, an event wake
or a stalled task can neither spin the loop nor leave the colours permanently
offset. A stall longer than a whole loop resyncs to entry 1 rather than counting
an unbounded number of phases.

**Only while the lamp is lit.** `cycle_advance()` returns immediately unless the
switch is on *and* the lamp is commanded on, so an off lamp transmits no frames
and keeps no RMT channel. `led_color` is ignored while the cycle runs; switching
the cycle off returns the lamp to `led_color` immediately (as a fade, because
that change is far larger than 2 LSB).

The palette and the period were compile-time in Phase 2. They are **keys now**
(§8): four colours and a loop period, both edited from the web form (§8.1),
validated in `svc_config` on write *and* on load, and re-read by `svc_led` every
tick — so a change applies without a reboot, and the setter only has to persist
and wake the task. The count stays four: it is the geometry above, not a setting.

### 7.3 Load rationale — RMT does the work

The fade is cheap because the ESP32-S3's RMT peripheral generates the entire
WS2812B waveform in hardware: the task hands over a 3-byte GRB buffer (one LED)
plus the latch symbol and then **blocks** in `rmt_tx_wait_all_done()` while the
peripheral shifts it out. No bit-banging, no busy-wait, no per-bit GPIO toggles.

Per frame for the one fitted LED at 800 kHz: `24 × 1.25 us = 30 us` of bit
stream plus the `300 us` latch `≈ 0.33 ms` of *elapsed* time, of which the CPU
is idle for almost all of it.

| Cadence | Frames/hour | CPU (upper bound: blocking time counted as CPU) |
|---|---|---|
| Phase 2, one step per 3516 ms (as built) | 1024 | ~0.34 s/hour ≈ **0.009 %** |
| Phase 2 at 1 step/s (worst case, not used) | 3600 | ~1.2 s/hour ≈ **0.033 %** |
| Phase 1, static colour | 0 | 0 % |

The cost is dominated by *decisions*, not by LED output — which is why this
design spends its effort on when to publish a frame rather than on making the
frame cheap. The `~0.033 % CPU` figure from the agreement is the 1 Hz worst case,
which the shipped cycle does not use: one step every 3516 ms is **one frame per
step** (the ≤2 LSB rule in §7.1), not the ten a fade would take, so the real
figure is 1024 frames/hour. A fade (on/off, colour, brightness) is 10 frames over
500 ms and happens a handful of times per night.

---

## 8. Configuration keys (Phase 1 + Phase 2 + Phase 3)

Stored in `svc_config`'s NVS namespace (`config`), added by the `svc_led` PRs:

| Key | Type | Range | Default |
|---|---|---|---|
| `led_mode` | `uint8_t` | 0 OFF, 1 MANUAL, 2 AUTO | **0 (OFF)** |
| `led_color` | `uint32_t` | `0x000001`..`0xFFFFFF` | warm amber `0x280F00` (40,15,0; the strip is bright) |
| `led_brightness` | `uint8_t` | 0..100 percent, applied as a linear RGB scale | **100** (no scaling) |
| `led_manual_on_min` | `uint16_t` | 0..1439 minutes since local midnight | **1200 (20:00)** |
| `led_manual_off_min` | `uint16_t` | 0..1439, different from `on` | **420 (07:00)** |
| `led_cycle_enable` | `uint8_t` | 0/1 | 0 (one colour; 1 = palette cycle) |
| `led_palette[0..3]` | `uint32_t` × **4** | `0x000001`..`0xFFFFFF` each | `0x2A1200`, `0x2A0800`, `0x22050A`, `0x0E0A22` (§7.2) |
| `led_cycle_period_s` | `uint32_t` | 300..86400 s per full loop | **3600** (1 h → 3516 ms per step) |

Validation follows the `svc_http` rule already in force: numeric fields are
range-checked **before** any integer cast, and an out-of-range value is rejected
rather than clamped into a different setting. The same checks run again on load,
so a hand-edited NVS image cannot produce a mode, a colour, a brightness, a
window, a black palette entry or a zero-length loop that the API would have
refused. `led_color` = 0 is invalid because black is what `led_mode` OFF means;
equal manual endpoints are invalid because the window would be either empty or
24 h; `led_brightness` > 100 is rejected (0 is legal and physically means a dark
lamp); a palette entry of 0 is rejected for the same reason as `led_color` — it
would blank a whole segment of the loop.

The palette count is **not** a key, and the array is always exactly four entries:
`svc_led` interpolates four segments of 256 steps, so the count is the geometry of
the loop (§7.2), not a preference. `led_palette` changes are rejected as a whole
when the array length is wrong, rather than partially applied.

These keys are **separate** from `night_lamp_enable`, which is the LCD night mode
(warm fill + low backlight) and has nothing to do with the WS2812B strip.

### 8.1 Web control (Phase 3, implemented 2026-11-29)

The keys are reachable from the existing portal. There is **no lamp-specific
endpoint** and no second source of truth: `GET`/`POST /api/config` grew eight keys
and everything else is the mechanism already in place.

| JSON key | `GET /api/config` | `POST /api/config` applies via | Validation |
|---|---|---|---|
| `led_mode` | `0` / `1` / `2` | `svc_led_set_mode()` | integral 0..`SVC_CONFIG_LED_MODE_COUNT-1` |
| `led_color` | `0xRRGGBB` integer | `svc_led_set_color(r,g,b)` (the integer is split in `svc_http`) | integral 1..0xFFFFFF; 0 rejected |
| `led_brightness` | `0`..`100` | `svc_led_set_brightness()` | integral 0..100 |
| `led_cycle_enable` | JSON `true`/`false` | `svc_led_set_cycle_enable()` | must be a JSON bool |
| `led_manual_on_min` | minutes | `svc_config_set_led_manual_window(on, off)` | integral 0..1439 |
| `led_manual_off_min` | minutes | same call (the pair is only ever written together) | integral 0..1439, different from `on` |
| `led_palette` | array of **4** `0xRRGGBB` integers, loop order | `svc_led_set_palette_entry(i,r,g,b)` per entry | array of exactly `SVC_CONFIG_LED_PALETTE_COUNT`; each integral 1..0xFFFFFF |
| `led_cycle_period_s` | seconds per full loop | `svc_led_set_cycle_period_s()` | integral 300..86400 |

Notes that are easy to get wrong later:

- **The four `svc_led` setters, not the `svc_config` setters,** are used for
  mode/colour/brightness/cycle/palette/period: they are what the panel tap calls,
  so a browser write and a panel write take byte-identical paths, and they wake the
  task, so a change is sub-second rather than "by the next 1 Hz config re-read".
- **The window is applied before those setters** on purpose. `svc_config_set_led_manual_window()`
  does not wake `svc_led`; the wake that the following setters cause is what makes
  the task re-read the config, so the window must already be stored when that wake
  happens. Reversed, the task could read the old window and then sleep up to
  `LED_WINDOW_TICK_MS` (30 s).
- **A lone `led_manual_*` key is tolerated:** the missing half is taken from the
  stored config so the pair stays coherent. If the snapshot cannot be read and
  only one half arrived, the request is rejected rather than guessed.
- **`led_color` is a JSON number, not `"#rrggbb"`.** The colour picker converts in
  `www/index.html` (`rgbToHexCss()` / `hexCssToRgb()`); the device only ever sees
  the integer, which is also what it returns. `led_palette` follows the same rule:
  four integers in loop order, so entry N's picker is `#led_pal<N-1>` in the DOM.
- **The palette block and the manual window are both revealed by their control**
  (`toggleLedCycle()` / `toggleLedManual()`) and only hidden, never disabled: the
  inputs stay in the DOM and are still posted, so toggling the checkbox off and on
  never loses the four colours or the period. The client refuses a black palette
  entry and a period outside 300..86400 s with a toast, for the same reason it
  refuses a black `led_color`: one clear message instead of a `400 partial_apply`
  that leaves the rest of the payload applied.
- **A palette or period change restarts the phase at entry 1** in `svc_led`, not in
  the setter: the service re-reads the config on its wake, sees the difference and
  re-anchors, so every writer (web, panel, a future API) gets the same behaviour
  and there is no second copy of the palette in the HTTP layer.
- **Auth is unchanged:** the GET is open in every mode, the POST needs
  `X-Chronolink-Auth: Bearer <token>` exactly like the rest of that payload (or
  the provisioning-AP exemption). A rejected field yields the existing
  `400 {"error":"partial_apply",...}`, since fields are applied as they parse.
- The manual-window inputs are hidden with `display:none` unless the mode is
  MANUAL, but they stay in the DOM and are still posted, so switching modes never
  drops the configured window.
- `components/svc_http/src/index_html.c` is generated: after editing
  `www/index.html` it must be regenerated with `scripts/embed_html.py`, or the
  device keeps serving the old page.

Deferred out of v1: threshold/dwell overrides in the UI, per-LED patterns,
gamma/colour correction, and the panel's positioned buttons (§3.1, §11).

---

## 9. Failure modes

| Failure | Behaviour |
|---|---|
| VEML7700 missing, or `sensor_get_light()` returns `false` | "No decision": hold the current lamp state and log once per N reads. **Never** interpret a failed read as darkness |
| Prayer snapshot stale / RTC untrusted | Fall back to the 18:00–06:00 window (§4, rule 2); log the transition once |
| `hil_nightlamp_init()` fails (no RMT channel) | `svc_led` starts, stays dark, logs the error and retries on the next tick that would light the lamp. Non-fatal to every other service, like `svc_touch` |
| Config read fails / NVS empty | Factory default: OFF, warm amber `0x280F00`, brightness 100 %, defaults for the manual window, cycle off, the factory four-colour palette and a 3600 s loop. `svc_led` logs once and keeps its own defaults until a read succeeds; a single corrupt palette entry falls back to its factory colour, the other three are kept |
| No trusted clock at all (`svc_time_get_epoch()` fails) | No window can be computed, so nothing lights: the lamp stays dark and one warning is logged per transition into that state |
| Frame takes longer than the tick | `hil_nightlamp_set_color()` is blocking with a bounded worst case (~0.33 ms for the one fitted LED); the next mailbox wait sees the elapsed time and returns immediately, so the cadence recovers |
| The lux reading is valid but the sensor is wrong (e.g. the ~16x scale issue in `STATUS.md`) | Not detectable here: the thresholds are absolute lux values, so a mis-scaled sensor shifts the effective light level. Recorded as a hardware-verification item, not a code guard |
| Two writers (web + panel) at the same instant | Last config write wins; the service re-reads on the wake and applies one colour. No partial colour is possible: the HIL takes a whole `0xRRGGBB` and the frame buffer is static |

---

## 10. Verification checklist

Phase 1, Phase 2 and Phase 3 (web control, editable palette/period) status as of
2026-11-30: every item below is **code-complete and built**
(`pio run -e single_mcu`: SUCCESS). The strip items are **pending hardware** -- no
amount of code reading settles them, exactly as with `svc_touch`.

1. **OFF at factory default** (code-complete, pending hardware): strip dark after
   boot, no frames transmitted -- `hil_nightlamp_init()` is only called from the
   fade path, and mode OFF never reaches it.
2. **MANUAL** (code-complete, pending hardware): colour applies within one tick
   (1 Hz config re-read, and `svc_led_set_mode()`/`svc_led_set_color()` wake the
   task immediately); a web/panel change updates the strip without a reboot.
3. **AUTO with a real snapshot** (code-complete, pending hardware): on after
   Maghrib, off after sunrise -- verified against the log, not the wall clock.
4. **AUTO with the fallback window** (code-complete, pending hardware): no
   trusted snapshot -> 18:00-06:00 behaviour, exactly one log line per transition.
5. **Hysteresis** (code-complete, pending hardware): cover and uncover the sensor
   by hand; no toggling faster than the 5 s dwell, and no toggle while the reading
   stays inside 10..20 lux.
6. **Dwell** (code-complete, pending hardware): a 2 s shadow must not switch the
   lamp on.
7. **02:00 mid-window reboot** (code-complete, pending hardware): mode, colour,
   brightness and the cycle switch are re-read from NVS, so the lamp returns at
   the same look; with the cycle on it restarts at palette entry 1 rather than
   resuming mid-hue (position is not persisted, §7.2).
8. **CPU** (code-complete, measured on target once the strip is verified): the
   cycle transmits 1024 frames/hour (one per 3516 ms step, §7.3, ≈0.009 % of one
   core at the upper bound); a static colour transmits zero.
9. **Channel release** (code-complete, pending hardware): the lamp fades to black,
   `hil_nightlamp_off()` latches it, then the RMT channel is freed -- and the strip
   stays black after release (latched frame, not a floating data line).
10. **Brightness** (code-complete, pending hardware): at 50 % the latched frame is
    half of `led_color` per channel; at 0 % the lamp fades to black and the channel
    is released while `led_mode` stays MANUAL/AUTO, and 100 % restores the colour.
11. **Palette cycle** (code-complete, pending hardware): with `led_cycle_enable`
    on and the lamp lit, the colour advances one step every ~3.5 s and closes the
    4-colour loop in ~1 h; no visible stepping and no frame burst after a stall
    (log the step index, not the wall clock, to check the phase).
12. **Panel control, Slice 1** (code-complete, pending hardware — needs both the
    touch panel and the strip): the badge reports `LAMP <MODE> <ON|OFF>` and
    follows `commanded_on` without a tap when AUTO switches the lamp at Maghrib;
    no ghost of a longer label remains after `LAMP MANUAL OFF` -> `LAMP AUTO ON`.
    (The whole-screen tap this item used to cover is gone — see item 16.)
13. **Web control** (code-complete, browser-testable without the strip): a save
    from the Night Lamp card changes `led_mode`/`led_color`/`led_brightness`/
    `led_cycle_enable`/the window/palette/period and `GET /api/config` returns the
    new values after a page reload; the mode select and the badge on the panel
    agree (the service log prints `mode OFF -> MANUAL` on the wake); a POST without
    the token is 403; `led_color: 0`, `led_mode: 3`, `led_brightness: 101`, an
    equal on/off pair, a `led_palette` of the wrong length, a palette entry of `0`
    and `led_cycle_period_s: 299` each come back as `400 partial_apply` with that
    field unchanged; the manual inputs appear only in MANUAL and the palette/period
    block only while the cycle is checked, and both keep their values across a
    switch back and forth. With the strip attached, the same checks are observable
    as colour/brightness changes.
14. **Editable cycle** (code-complete, pending hardware): setting the palette to
    four new colours and the period to 300 s makes the strip step visibly every
    ~0.3 s and complete the loop in 5 min; the service log prints
    `cycle period 3600 s -> 300 s (step 3516 ms -> 293 ms)` and
    `palette[n] #...... -> #......` on the wake, and the phase restarts at entry 1
    instead of jumping to an arbitrary colour.
15. **Touch Panel card** (code-complete, browser-testable without a panel yet):
    the Device tab shows one rotation select (four options) and two mirror
    checkboxes; a page reload shows the values the device returns; a save posts
    `touch_rotation` (integer 0..3) and `touch_mirror_x` / `touch_mirror_y` (JSON
    booleans) in the one `/api/config` payload, and `GET /api/config` returns
    them unchanged after the reload. On a board with the panel fitted, the
    published coordinates follow the mapping table in `STATUS.md` (a
    `touch_rotation` of 1 or 3 publishes a 320x480 frame, 0 or 2 keeps 480x320)
    and a change applies within ~1 s with no reboot. The card is **front-end
    only**: no device-side behaviour changed with it.
16. **Panel control page, Slice 2c** (code-complete, pending hardware — needs the
    touch panel, and the strip for the lamp halves): tapping the face's corner
    SET button opens the CONTROL page and BACK returns to the clock; a tap on the
    clock outside the SET zone changes **nothing** (the Slice-1 whole-screen tap
    is gone); each CONTROL row does exactly one thing per tap —
    `MODE` cycles OFF -> MANUAL -> AUTO -> OFF, `BRI-`/`BRI+` step the lamp
    brightness by 10 % and stop at 0 / 100, `CYCLE LAMP` flips
    `led_cycle_enable`, `BL` flips `backlight_percent`'s owner to and from AUTO —
    and the label of the row changes with it; two taps 100 ms apart act once
    (300 ms debounce); a drag (DOWN, MOVE, UP) is one action; a tap while the
    provisioning screen is up does nothing and is not replayed on the way out;
    no ghost of a previous value survives (`MODE MANUAL OFF` -> `MODE AUTO   ON `);
    the page is drawn before the clock is valid, and the backlight percent follows
    an AUTO ramp while the page is open. Cross-check the log lines
    (`tap (x,y): lamp mode 1 -> 2`, `... brightness 100 -> 90 %`,
    `... backlight auto -> on`) against `GET /api/config` — both writers must
    agree.

---

## 11. Explicitly out of scope

- **Per-LED effects** (chasing, along-strip gradients). The HIL sets one colour
  for the whole strip; per-LED frames need an `led_api.h` change first.
- **Adhan indication** (flashing at prayer time). Needs a rule for what happens
  when AUTO has already switched the lamp on.
- **Gamma / colour correction.** Brightness is a linear per-channel scale, so a
  50 % step does not look like half the light to the eye and a dim palette entry
  can band. Recorded as a cosmetic limitation, not a bug.
- **A palette larger than four entries.** The colours and the loop period are
  user-editable as of Phase 3 (§8), but the *count* is fixed: `svc_led`
  interpolates 4 segments of 256 steps and derives the step interval from that
  product, so a variable-length palette would change the geometry of the loop and
  the cadence with it. Growing it needs a new agreement, not a new key.
- **Panel colour/palette/window editing.** Panel Slice 2c (§3.1, in the tree
  since 2026-12-02) covers mode, brightness ±10 %, the cycle switch, the panel
  backlight mode and BACK. Colour, the four palette entries and the manual window
  stay on the web form (Phase 3, §8.1): eight colour/time controls do not fit a
  320 px page, and they are set-once decisions rather than things to step through
  on the device. Panel Slice 1's whole-screen tap was **removed** when 2c landed.
- **ESP32-side PWM dimming**: a WS2812B has no global brightness register, so
  brightness is the RGB scale above. No PWM peripheral is involved either way.
- **The LCD backlight** (`hal_backlight.c`). Two different lights, two policies:
  the strip is the lamp above, the panel is `svc_backlight`, which since
  2026-12-01 also owns the VEML7700 auto-dim of the *panel*
  (`auto_brightness`, measured by its own task). The two consumers of the sensor
  are independent — the panel dimming does not gate the lamp, and vice versa.
- **DFS interaction beyond §7.3**: the RMT driver takes `ESP_PM_CPU_FREQ_MAX`
  around a non-DMA transfer, and the channel divider comes from APB **at init** —
  which is why `ROADMAP.md` Phase 9 requires the WS2812B clock source to move to
  XTAL before frequency scaling is enabled.

