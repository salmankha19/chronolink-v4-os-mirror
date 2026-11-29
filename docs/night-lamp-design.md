# Night lamp automation — design

**Status:** **Phase 1 implemented** (2026-11-29) in `components/svc_led`. OFF /
MANUAL / AUTO, one user colour, the MANUAL window, the Maghrib->sunrise window
with the 18:00-06:00 fallback, lux hysteresis plus dwell, and the 500 ms fade
are live and built; hardware verification of the strip itself is still pending
(`docs/STATUS.md`). **Phase 2** (the slow multi-colour cycle) is **not**
written: `led_cycle_enable` is persisted and read by nothing.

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
| HIL | `led_api.h`: `hil_nightlamp_init`, `_deinit`, `_set_color(r,g,b)`, `_off`; `0xRRGGBB` converted to wire order **G,R,B**; whole strip (`HIL_NIGHTLAMP_LED_COUNT`, default 8) at one colour |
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
| 5 | **`svc_led`** (new) | The lamp state machine: OFF / MANUAL / AUTO, the fade engine, the setter entry points, the single automation task |
| 5 | `svc_config` | Persistence only: user colour, mode and any window override live in NVS through the config schema and its accessors. Storage + accessors, no policy |
| 6 | `ui_producer`, `svc_http` + `www/` | The user-facing selection UX: the settings screen (and the web form) that writes mode/colour through `svc_config` |

Layer numbering note, so nobody has to guess: `docs/Architecture.md` §1 lists
`svc_config` under **layer 5 (Services)**, not layer 6. The split that matters
is the direction, not the number — `svc_config` stores, `svc_led` acts, layer 6
presents. The UI never calls `svc_led`'s setters directly; it writes config and
`svc_led` picks the change up on its own read, so a web write and a panel write
take the same path.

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

Either way the constraint holds: **at most one task polls the VEML7700 and it is
low priority**, so it can never delay the RTC or the scheduler on the bus.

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

Everything the task does is bounded: one I2C read (a few hundred microseconds),
integer lerp arithmetic, or one `hil_nightlamp_set_color()` that blocks for one
frame (240 us of bit stream plus the 300 us latch for 8 LEDs). The only cadence
that is not 1 Hz or 30 s is a **fade in progress**, which drives the loop at
50 ms until the fade completes (10 steps for the ~500 ms on/off fade in §7.1)
and then drops back.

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
lit is faded in from the current colour, not jumped to.

### 7.2 Phase 2 — slow multi-colour cycle

A repeatable cycle over a small ordered palette (`n` colours, `n >= 2`), each
pair connected by a linear interpolation. Agreed parameters:

| Parameter | Value | Rationale |
|---|---|---|
| Cycle length | **~1 h** per full palette loop | Slow ambient transition, not a party effect |
| Step interval | **30 s** (one step per window tick) | 120 steps per palette segment at 3 colours: ~2 % per channel per step, invisible at this rate |
| Interpolation | `lerp` per channel in 8-bit space, integer math | Matches the HIL's 8-bit GRB; no gamma table in v1 (recorded cosmetic limitation) |
| Task | the **same** `svc_led` task | No second task, no timer: the step is one branch in the existing tick |
| Restart | cycle position is **not** persisted | A reboot restarts at the first palette entry; a clock that reboots at 03:00 should not resume mid-hue anyway |

### 7.3 Load rationale — RMT does the work

The fade is cheap because the ESP32-S3's RMT peripheral generates the entire
WS2812B waveform in hardware: the task hands over a 24-byte GRB buffer (8 LEDs)
plus the latch symbol and then **blocks** in `rmt_tx_wait_all_done()` while the
peripheral shifts it out. No bit-banging, no busy-wait, no per-bit GPIO toggles.

Per frame for 8 LEDs at 800 kHz: `8 × 24 × 1.25 us ≈ 240 us` of bit stream plus
the `300 us` latch `≈ 0.54 ms` of *elapsed* time, of which the CPU is idle for
almost all of it.

| Cadence | Frames/hour | CPU (upper bound: blocking time counted as CPU) |
|---|---|---|
| Phase 2, one step per 30 s | 120 | ~0.065 s/hour ≈ **0.002 %** |
| Phase 2 at 1 step/s (worst case) | 3600 | ~1.9 s/hour ≈ **0.05 %** |
| Phase 1, static colour | 0 | 0 % |

The cost is dominated by *decisions*, not by LED output — which is why this
design spends its effort on when to publish a frame rather than on making the
frame cheap. The `~0.05 % CPU` figure from the agreement is the 1 Hz worst case,
which Phase 2 does not even use.

---

## 8. Configuration keys (landed with Phase 1)

Stored in `svc_config`'s NVS namespace (`config`), added by the `svc_led` PR:

| Key | Type | Range | Default |
|---|---|---|---|
| `led_mode` | `uint8_t` | 0 OFF, 1 MANUAL, 2 AUTO | **0 (OFF)** |
| `led_color` | `uint32_t` | `0x000001`..`0xFFFFFF` | warm amber `0x280F00` (40,15,0; the strip is bright) |
| `led_manual_on_min` | `uint16_t` | 0..1439 minutes since local midnight | **1200 (20:00)** |
| `led_manual_off_min` | `uint16_t` | 0..1439, different from `on` | **420 (07:00)** |
| `led_cycle_enable` | `uint8_t` | 0/1 | 0 (Phase 1 behaviour, read by nothing yet) |

Validation follows the `svc_http` rule already in force: numeric fields are
range-checked **before** any integer cast, and an out-of-range value is rejected
rather than clamped into a different setting. The same checks run again on load,
so a hand-edited NVS image cannot produce a mode, a colour or a window the API
would have refused. `led_color` = 0 is invalid because black is what `led_mode`
OFF means; equal manual endpoints are invalid because the window would be either
empty or 24 h.

These keys are **separate** from `night_lamp_enable`, which is the LCD night mode
(warm fill + low backlight) and has nothing to do with the WS2812B strip.

Deferred out of v1: threshold/dwell overrides in the UI, per-LED patterns, a
user-set 0–100 % brightness level applied as an RGB scale (Phase 2/3, see §11),
gamma/colour correction.

---

## 9. Failure modes

| Failure | Behaviour |
|---|---|
| VEML7700 missing, or `sensor_get_light()` returns `false` | "No decision": hold the current lamp state and log once per N reads. **Never** interpret a failed read as darkness |
| Prayer snapshot stale / RTC untrusted | Fall back to the 18:00–06:00 window (§4, rule 2); log the transition once |
| `hil_nightlamp_init()` fails (no RMT channel) | `svc_led` starts, stays dark, logs the error and retries on the next tick that would light the lamp. Non-fatal to every other service, like `svc_touch` |
| Config read fails / NVS empty | Factory default: OFF, warm amber `0x280F00`, defaults for the manual window, no cycle. `svc_led` logs once and keeps its own defaults until a read succeeds |
| No trusted clock at all (`svc_time_get_epoch()` fails) | No window can be computed, so nothing lights: the lamp stays dark and one warning is logged per transition into that state |
| Frame takes longer than the tick | `hil_nightlamp_set_color()` is blocking with a bounded worst case (~0.5 ms for 8 LEDs); the next mailbox wait sees the elapsed time and returns immediately, so the cadence recovers |
| The lux reading is valid but the sensor is wrong (e.g. the ~16x scale issue in `STATUS.md`) | Not detectable here: the thresholds are absolute lux values, so a mis-scaled sensor shifts the effective light level. Recorded as a hardware-verification item, not a code guard |
| Two writers (web + panel) at the same instant | Last config write wins; the service re-reads on the wake and applies one colour. No partial colour is possible: the HIL takes a whole `0xRRGGBB` and the frame buffer is static |

---

## 10. Verification checklist

Phase 1 status as of 2026-11-29: every item below is **code-complete and built**
(`pio run -e single_mcu`: SUCCESS). The strip items are **pending hardware** --
no amount of code reading settles them, exactly as with `svc_touch`. Phase 2
items are marked N/A.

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
7. **02:00 mid-window reboot** (code-complete, pending hardware): the mode and the
   colour are re-read from NVS, so the lamp returns at the last colour (Phase 1);
   the cycle restarts at palette entry 1 (Phase 2, N/A).
8. **CPU** (N/A in Phase 1): the budget of §7.3 is a Phase 2 measurement; a static
   colour transmits zero frames.
9. **Channel release** (code-complete, pending hardware): the lamp fades to black,
   `hil_nightlamp_off()` latches it, then the RMT channel is freed -- and the strip
   stays black after release (latched frame, not a floating data line).

---

## 11. Explicitly out of scope

- **Per-LED effects** (chasing, along-strip gradients). The HIL sets one colour
  for the whole strip; per-LED frames need an `led_api.h` change first.
- **Adhan indication** (flashing at prayer time). Needs a rule for what happens
  when AUTO has already switched the lamp on.
- **Brightness / dimming level.** A user-set 0–100 % level, applied in `svc_led`
  as an RGB scale before the frame is sent and persisted in `svc_config` like
  `led_color`. Deferred to **Phase 2/3**: in Phase 1 brightness is the colour's
  own level (see below), and a separate scaler changes the §7 colour math, the §8
  key list and the fade endpoints, so it is a design change, not a knob.
- **ESP32-side PWM dimming**: a WS2812B has no global brightness, so brightness
  is the colour level (or, once implemented, the RGB scale above). No PWM
  peripheral is involved either way.
- **The LCD backlight** (`hal_backlight.c`). Two different lights, two policies;
  VEML7700 auto-dim of the *panel* is tracked in `STATUS.md` "Planned HAL work".
- **DFS interaction beyond §7.3**: the RMT driver takes `ESP_PM_CPU_FREQ_MAX`
  around a non-DMA transfer, and the channel divider comes from APB **at init** —
  which is why `ROADMAP.md` Phase 9 requires the WS2812B clock source to move to
  XTAL before frequency scaling is enabled.

