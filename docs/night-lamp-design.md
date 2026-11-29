# Night lamp automation — design

**Status:** design agreed 2026-11-29. **No code exists.** There is no
`components/svc_led`, nothing subscribes to `EVENT_SENSOR_UPDATE`, and the
strip is only ever driven by a future caller of the HIL. This document is the
agreement the implementation PR is written against; it is not a description of
shipped behaviour.

**Authority rule:** the tree wins over this document. If code and doc
disagree, fix the doc in the same change (`.clinerules`).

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

- It subscribes to `EVENT_SENSOR_UPDATE` (lux), `EVENT_PRAYER_TIMES_UPDATED`
  and `EVENT_TIME_DATE_CHANGED` (window recompute).
- It publishes **nothing per fade step**. At most one
  `EVENT_LED_STATE_CHANGED` on a mode or on/off transition, and even that is
  optional and deferred until a consumer wants it: a 1 Hz fade would otherwise
  be 86 400 events a day on a 32-slot queue.

---

## 3. Modes

Three modes, stored in config as one enum (`0 = OFF`, `1 = MANUAL`, `2 = AUTO`):

| Mode | Lamp is on when | User controls |
|---|---|---|
| **OFF** | never | nothing; the strip is driven black and the RMT channel released |
| **MANUAL** | always, until the user switches it off | colour; the mode is the on/off switch |
| **AUTO** | the active window is open **and** the lux decision says dark | colour only; window and thresholds are not user-tunable in v1 |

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

### 5.1 Reuse `EVENT_SENSOR_UPDATE` — no new I2C poller

`svc_led` adds **no second I2C poller** and never touches I2C itself: the sensor
path stays the HIL sensor registry on the shared 400 kHz bus, and the only reader
is the one `svc_led` task.

**Recorded gap (verified in the tree, 2026-11-29):** nothing publishes
`EVENT_SENSOR_UPDATE` today. The only occurrences of the name under
`components/` and `main/` are the enum entry in `event_bus.h` (id 2) and the HIL
function `sensor_get_light()`; no service samples the VEML7700. So "reuse the
existing event" requires its publisher to land with `svc_led`, and the agreed
shape is:

- **One low-priority task owns both halves.** The single `svc_led` task samples
  lux through the HIL at its tick and feeds the decision directly. One task, one
  I2C read per tick, no event round trip, no second polling stack.
- If a dedicated sensor service appears first, `svc_led` subscribes to its
  `EVENT_SENSOR_UPDATE` and §5 applies unchanged — the decision code is identical
  either way, because it takes a lux value and a timestamp, not an event.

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

- **Window open** (AUTO, dark window): the loop is `vTaskDelayUntil` at **1 s**.
  Every tick reads one lux sample; every 30th tick (`s_tick % 30 == 0`) also
  re-evaluates the window and refreshes the prayer snapshot if it is stale.
- **Window closed** (or mode is OFF/MANUAL): the loop blocks on its event queue
  with a **30 s** timeout instead of spinning at 1 Hz. Nothing is sampled, and
  the 30 s wake is only there to notice the window opening and to re-check a
  fallback window boundary.
- **Any mode change or `EVENT_PRAYER_TIMES_UPDATED` / `EVENT_TIME_DATE_CHANGED`**
  wakes the queue immediately, so the response is not tied to either cadence.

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
(hard-coded, e.g. 500 ms from black to the colour, ~10 steps at 50 ms) rather
than a hard cut, because a WS2812B jump from black to a bright colour is visually
harsh at night. Nothing beyond the colour is user-configurable in Phase 1.

The colour is applied **only when it changes** (plus one re-apply after the RMT
channel is claimed, since `hil_nightlamp_init()` does not drive the strip), so a
static lamp costs zero frames.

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

## 8. Configuration keys (proposed; land with the code)

Stored in `svc_config`'s NVS namespace, added by the `svc_led` PR:

| Key | Type | Range | Default |
|---|---|---|---|
| `led_mode` | `uint8_t` | 0 OFF, 1 MANUAL, 2 AUTO | **0 (OFF)** |
| `led_color` | `uint32_t` | `0xRRGGBB` | warm white `0x3A2A18` (low level; the strip is bright) |
| `led_cycle_enable` | `uint8_t` | 0/1 | 0 (Phase 1 behaviour) |

Validation follows the `svc_http` rule already in force: numeric fields are
range-checked **before** any integer cast, and an out-of-range mode is rejected
rather than clamped into a different mode.

Out of scope in v1: threshold/dwell overrides in the UI, window override,
per-LED patterns, brightness as a separate scaler (brightness is the colour's own
level), gamma/colour correction.

---

## 9. Failure modes

| Failure | Behaviour |
|---|---|
| VEML7700 missing, or `sensor_get_light()` returns `false` | "No decision": hold the current lamp state and log once per N reads. **Never** interpret a failed read as darkness |
| Prayer snapshot stale / RTC untrusted | Fall back to the 18:00–06:00 window (§4, rule 2); log the transition once |
| `hil_nightlamp_init()` fails (no RMT channel) | `svc_led` starts, stays dark, logs the error and retries on the next tick that would light the lamp. Non-fatal to every other service, like `svc_touch` |
| Config read fails / NVS empty | Factory default: OFF, warm white, no cycle |
| Frame takes longer than the tick | `hil_nightlamp_set_color()` is blocking with a bounded worst case; the next `vTaskDelayUntil` returns immediately and the cadence recovers |
| Two writers (web + panel) at the same instant | Last config write wins; the service re-reads on the wake and applies one colour. No partial colour is possible: the HIL takes a whole `0xRRGGBB` and the frame buffer is static |

---

## 10. Verification checklist (for the implementation PR)

1. **OFF at factory default**: strip dark after boot, no frames transmitted
   (`HAL_WS2812B_Init()` never called).
2. **MANUAL**: colour applies within one tick; changing it in the web UI updates
   the strip without a reboot.
3. **AUTO with a real snapshot**: on after Maghrib, off after sunrise — verified
   against the log, not against the wall clock.
4. **AUTO with the fallback window**: RTC untrusted -> 18:00–06:00 behaviour and
   exactly one log line per transition.
5. **Hysteresis**: cover and uncover the sensor by hand; no toggling faster than
   the 5 s dwell, and no toggle while the reading stays inside 10..20 lux.
6. **Dwell**: a 2 s shadow must not switch the lamp on.
7. **02:00 mid-window reboot**: lamp returns at the last colour (Phase 1); the
   cycle restarts at palette entry 1 (Phase 2).
8. **CPU**: `vTaskGetRunTimeStats()` (or an idle-hook counter) over 60 s of
   Phase 2 at 1 step/s stays inside the 0.05 % budget of §7.3.
9. **Channel release**: the RMT channel is freed when the lamp goes off and the
   strip stays black after release (latched frame, not a floating data line).

---

## 11. Explicitly out of scope

- **Per-LED effects** (chasing, along-strip gradients). The HIL sets one colour
  for the whole strip; per-LED frames need an `led_api.h` change first.
- **Adhan indication** (flashing at prayer time). Needs a rule for what happens
  when AUTO has already switched the lamp on.
- **ESP32-side PWM dimming**: a WS2812B has no global brightness, so brightness
  is the colour level.
- **The LCD backlight** (`hal_backlight.c`). Two different lights, two policies;
  VEML7700 auto-dim of the *panel* is tracked in `STATUS.md` "Planned HAL work".
- **DFS interaction beyond §7.3**: the RMT driver takes `ESP_PM_CPU_FREQ_MAX`
  around a non-DMA transfer, and the channel divider comes from APB **at init** —
  which is why `ROADMAP.md` Phase 9 requires the WS2812B clock source to move to
  XTAL before frequency scaling is enabled.

