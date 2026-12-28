# Prayer Times Model

The authoritative description of how prayer times, adhan times, and
jamat times are modelled, computed, and exposed in ChronoLink V4 OS.

**Status:** design complete (2026-10-25); implemented in PR 5.1a
(`svc_config`, `svc_prayer_engine_service`, `svc_http`, web UI).
Where this document and the code disagree, the code wins — fix the document.

**Related documents:** [Architecture.md](Architecture.md) §4 (runtime
model), [STATUS.md](STATUS.md) (implementation status),
[CHRONOLINK_CONSTITUTION.md](CHRONOLINK_CONSTITUTION.md) (layer rules).

---

## 1. Scope

Covers:

- the five time concepts (astronomical, adhan, jamat, auxiliary, Ramadan)
- the seasonal jamat model (anchors, offsets, rounding)
- the season split (two fixed dates)
- city presets (nine cities; Horsham, UK is the factory default)
- tomorrow's jamat (for change-notification)
- the layer responsibilities and the published API shape
- the pre-5.1a migration path

Does **not** cover:

- the astronomical algorithm itself — see
  `components/svc_prayer_engine/include/prayertimes/PrayerTimes.hpp` and
  `src/prayertimes/PrayerTimes.cpp`
- UI layout decisions (ticker vs colour vs note)
- (Nothing. All planned calculation methods and custom angles are implemented.)

---

## 2. The five time concepts

Every prayer instant exists in one of five forms. Each form has a single
owner and a single published field.

| Concept | Definition | Computed by | Published as |
|---|---|---|---|
| **Astronomical** | Astronomical calculation (sun angle / declination / equation of time) + longitude correction + timezone offset, expressed as local civil time. **No user-configurable offsets.** | `PrayerTimesCalculator::calculate()` in the engine | `astronomical_*_sec` |
| **Adhan** | Astronomical + `adhan_offset_min[]` (safety margin). What the mosque actually calls. | `svc_prayer_engine_service` | `fajr_sec`, `dhuhr_sec`, etc. |
| **Jamat** | Adhan (or sunrise, or Islamic midnight) + seasonal offset + per-prayer rounding. What the mosque prays together. | `svc_prayer_engine_service` | `jamat_sec[]` |
| **Auxiliary** | Astronomical events, not prayers: sunrise, sunset, Islamic midnight, zawal start, asr yellowing. **No adhan_offset.** | Engine → passthrough | `sunrise_sec`, `sunset_sec`, `midnight_sec`, `zawal_start_sec`, `asr_yellow_sec` |
| **Ramadan** | Endpoints of fasting windows: Sehri ends at astronomical Fajr; Iftar at astronomical sunset. **No adhan_offset.** | Engine → aliased | `sehri_end_sec`, `iftar_sec` (the LVGL prayer face prints `fajr_sec` for its Sehri end — §2.2) |

Why astronomical is separate from adhan: the prayer instants from the
astronomy and the times the mosque calls the adhan may differ (safety
margin, tradition, avoidance of disputes). Showing both lets the user
verify the calculation independently of the offset configuration. The
web UI displays adhan as primary and astronomical as a secondary "astro"
annotation.

Why Sehri ends at astronomical Fajr, not at adhan: if a mosque calls
Fajr adhan 5 minutes after the astronomical Fajr for safety, Sehri still
ends at the true Fajr — the fast begins at the astronomy, not at the call
to prayer. Same for Iftar: it breaks at sunset, not at the Jafaria
maghrib angle (which is 15+ minutes later in summer).

**On the glass** the LVGL prayer face prints `fajr_sec` (the adhan tier)
for its Sehri end so the footer and the Fajr card show one minute — a
display exception only; see §2.2.

### 2.1 Minute rounding (PR 5.4, refined by #133)

`hours_to_sec_common()` in `svc_prayer_engine.cpp` converts the engine's
decimal hours to seconds. As of PR #133 the rounding is direction-aware,
via two thin wrappers (`hours_to_sec_start` / `hours_to_sec_end`):

- **Start-of-window fields** (`fajr_sec`, `dhuhr_sec`, `sunset_sec`,
  `asr_sec`, `maghrib_sec`, `isha_sec`) round **up** (ceiling). The
  fired moment is never before the astronomical instant, which is the
  safe side for anything that triggers an action (adhan, iftar).
- **End-of-window fields** (`sunrise_sec`, `asr_yellow_sec`,
  `zawal_sec`, `midnight_sec`, `sehri_end_sec`) round **down** (floor).
  The window closes at or before the astronomical boundary, which is
  the safe side for anything that ends a permissible period (sehri,
  zawal, asr-yellow end).

Rationale: getting a start-of-window field one minute late is safe
(you start slightly after the astronomical instant). Getting an
end-of-window field one minute late is unsafe (you end slightly after
the boundary). PR 5.4 ceiled every field; #133 recognised that ceil is
only the safe direction for start-of-window, and split the helper so
end-of-window uses floor.

All published `*_sec` fields remain minute-aligned (multiples of 60)
after the split, with two documented exceptions:

- `asr_yellow_sec` may hold `UINT32_MAX` (the "sun never reached 5°"
  sentinel), which is not a multiple of 60.
- `isha_sec` / `midnight_sec` are clamped at 172799 (2 days − 1 s) as a
  safety net; that clamp value is not a multiple of 60 either, though it
  is unreachable in normal operation.

`sehri_end_sec` (see `svc_prayer_times_t` in
`components/svc_prayer_engine/include/svc_prayer_engine.h`) is the floor
of the same astronomical Fajr that `fajr_sec` ceils — distinct values so
`svc_prayer_engine_service` can pass the ceil to the adhan tier and the
floor to the Ramadan endpoint.

**Isha past local midnight (PR #124).** If a day's Isha computes past
local 24:00 (far-north latitude, or Umm al-Qura / Moonsighting rules
in summer), its epoch is preserved across the date rollover: on a true
date change `svc_scheduler.c` stashes the epoch into
`scheduler_state_t.pending_isha_epoch` before clearing state, and the
next `scheduler_evaluate()` fires it once at its real instant (or marks
it missed if more than 120 s stale). A same-date re-fetch — a config
change, not a rollover — does not stash: the live path would
double-fire once state re-armed.

The sub-minute astronomical accuracy described in `STATUS.md` is
unchanged; only the published resolution is whole minutes.

### 2.2 One Fajr minute on the glass (owner's ruling, 2026-12-27)

The snapshot publishes both fields — `fajr_sec` (adhan tier: ceil of the
astronomical Fajr plus `adhan_offset_min[Fajr]`, or an uploaded
timetable's Fajr) and `sehri_end_sec` (floor of the same astronomical
Fajr) — and the fasting rule above stands for everything that **acts** on
the data:

- `GET /api/prayers` `ramadan.sehri_end_sec`, the year timetable the
  device generates (`/storage/timetable.json`), and the scheduler keep
  the **floor**.
- The **prayer face** (LVGL, `components/ui_lvgl/src/ui_prayer_face.c`) is
  the one exception: its footer "Sehri end" prints `s_times.fajr_sec`, the
  same minute as the Fajr card. Rationale: on the glass the footer read
  e.g. `Sehri end 6:22 AM` beside a `6:23` Fajr card, which reads as a bug
  to the person in front of the clock. Deviation 12 in that file's header
  records the exception, and its `sehri footer:` log line prints both
  fields so a bench log shows the choice and the gap.
- This is a **display** ruling only. No engine, service, API or timetable
  field changed; the floor assertion in `prayer_host_tests/test_wrapper.cpp`
  is untouched. Reversing it means reverting deviation 12 in
  `ui_prayer_face.c` and this subsection together.

---

## 3. Jamat model

Jamat is the most variable concept across mosques. The model exposes three
knobs, each per prayer:

### 3.1 Anchor (per prayer, per season)

How the jamat time is derived from a base time:

| Anchor | Formula | Validation |
|---|---|---|
| `SVC_CONFIG_JAMAT_DISABLED` | (no jamat this season) | any prayer |
| `SVC_CONFIG_JAMAT_ADHAN_PLUS` | jamat = adhan + `offset_min` | any prayer |
| `SVC_CONFIG_JAMAT_SUNRISE_MINUS` | jamat = sunrise − `offset_min` | **Fajr only** |
| `SVC_CONFIG_JAMAT_MIDNIGHT_MINUS` | jamat = midnight − `offset_min` | **Isha only** |

The sunrise/midnight anchors exist because some mosques set the
congregation time backwards from a hard astronomical boundary rather
than forwards from the adhan. UK Fajr is the canonical example: the
mosque sets jamat 45 minutes before sunrise, so winter jamat might be
07:15 while summer Fajr adhan is 03:45 (jamat disabled entirely).

`SUNRISE_MINUS` uses the **astronomical sunrise**, not the adhan-derived
one — a 5-minute safety margin on Fajr adhan moves the adhan, not the
sunrise anchor. If the user wants jamat to also move with the safety
margin, they increase `offset_min`.

### 3.2 Offset (per prayer, per season)

`offset_min` is a `uint16_t`, 0..1440. Meaning depends on the anchor:

- `ADHAN_PLUS`: minutes **after** adhan
- `SUNRISE_MINUS`: minutes **before** sunrise
- `MIDNIGHT_MINUS`: minutes **before** Islamic midnight

A mosque that changes its offset seasonally (UK Dhuhr: +25 in BST, +70
in GMT to keep jamat at ~13:30 year-round) expresses that as two
offsets — one winter, one summer — no DST detection needed.

### 3.3 Rounding (per prayer, shared across seasons)

`round_min` is a `uint8_t`, restricted to `{0, 2, 5, 10, 15, 20, 30}`.
Rounding is **shared between seasons** because it reflects how the
mosque publishes its sign ("Asr jamat is always at :30 or :35"), not
season.

`jamat = round(target, round_min)` where `target` is the anchor-derived
raw value. Rounding is to the nearest N-minute boundary from local
midnight.

- `round_min = 0`: no rounding, exact target
- `round_min = 5`: transitions once every ~5-10 days as the astronomical
  drift crosses a half-step
- `round_min = 30`: only changes when the target crosses :15/:45

**Defaults:** `5` for Fajr, Dhuhr, Asr, Isha; `2` for Maghrib
(iftar-critical, changes almost daily anyway).

The rounding mechanism is what makes jamat "stable" for the user without
storing any state. The transition from 3:45 to 3:50 happens naturally
when the raw target crosses 3:47:30 — the same behaviour a stateful
hysteresis implementation would produce, without any of the persisted
state.

### 3.4 Worked examples

**UK Fajr (winter):** sunrise 08:00, anchor `SUNRISE_MINUS`, offset
45, round 5 → target 07:15 → jamat **07:15**.

**UK Fajr (summer):** sunrise 04:30, anchor `DISABLED` → jamat **none**
(sunrise too early for a congregational Fajr).

**UK Dhuhr (winter):** adhan 12:05 GMT, anchor `ADHAN_PLUS`, offset 70,
round 5 → target 13:15 → jamat **13:15**.

**UK Dhuhr (summer):** adhan 13:05 BST, anchor `ADHAN_PLUS`, offset 25,
round 5 → target 13:30 → jamat **13:30**.

**Pakistan Dhuhr (any season):** adhan varies 12:15–12:45, anchor
`ADHAN_PLUS`, offset 70, round 5 → target 13:25–13:55, jamat lands at
**13:25 or 13:30** most days. The "fixed 13:30" effect emerges from the
offset + rounding combination, without a separate "absolute clock" mode.

**Asr drift illustration:** day 1 Asr adhan 15:30, offset 15, round 5 →
target 15:45 → jamat **15:45**. Day 4 Asr adhan 15:32 → target 15:47 →
jamat **15:45** (still). Day 8 Asr adhan 15:35 → target 15:50 → jamat
**15:50** (changed). The jamat time "sticks" for ~7 days, then steps.

### 3.5 Moonsighting Committee method

The Moonsighting Committee method (Khalid Shaukat, common in the UK and
North America) uses 18° for both Fajr and Isha, but applies a seasonal
adjustment to prevent Fajr from being too early and Isha too late at high
latitudes. The firmware ports the exact `batoulapps/adhan-js` algorithm:
a piecewise-linear interpolation across six year segments, giving a "safe"
boundary of N minutes before sunrise (Fajr) and M minutes after sunset
(Isha). The angle-based value is then clamped to this boundary: if the
angle would put Fajr before the safeFajr bound (or the angle is
unreachable / NaN), safeFajr is used. Symmetric for Isha.

The seasonal table replaces the high-latitude rule's function for this
method: angle NaN → safe bound; angle too early/late → safe bound; angle
within bounds → angle wins.

**Important interaction with High-Latitude Rule:** The AUTO high-latitude
rule runs *first*. At latitudes >48° (like the UK), AUTO resolves to
SEVENTH_OF_THE_NIGHT. In summer (e.g. June at 51°N), the seventh-of-night
bound is *tighter* (closer to sunrise) than the Moonsighting seasonal bound.
Because the seasonal bound only clamps if it is *earlier* than the current
Fajr, the seventh-of-night bound wins in summer.

For exact `adhan-js` / Pillar app parity, the user must explicitly set
**High Latitude Rule = None** in the web UI, allowing the Moonsighting
seasonal table to run unhindered.

---

## 4. Season model

Two fixed dates split the year:

```
summer = [summer_start, winter_start)   // year-wrapping
winter = the complement
```

`svc_config_t.season` holds `summer_start_{month,day}` and
`winter_start_{month,day}`. **UK default:** summer starts March 25,
winter starts October 25.

### 4.1 Why fixed dates, not DST detection

- **Portability.** Non-DST regions (Pakistan, Saudi, Gulf) can't use DST
  anyway. Fixed dates work everywhere.
- **Matches mosque practice.** Mosques typically publish a seasonal
  change notice tied to a round date ("from April 1") or the start of an
  Islamic month, not the exact DST hour.
- **No service coupling.** DST detection would need `svc_time` to expose
  "is DST active", adding a service dependency. Fixed dates keep
  `svc_config` self-contained.
- **Good enough.** The default dates are within a week of DST for the
  UK. Users adjust if their mosque changes on a different date.

If real demand emerges for DST-driven season detection, it can be added
as a fourth `season_mode` value without breaking existing config.

### 4.2 DST independence

The season split and the DST transition are **orthogonal**:

- Season affects **which jamat offset** is applied (winter vs summer).
- DST affects **what local civil time** the astronomical calculation
  maps to (the `tz_offset_minutes` parameter to the engine).

A device whose jamat config says `winter offset 70` will use 70 minutes
from adhan whether that adhan is expressed in GMT or BST — the offset
is relative, not absolute. So on DST transition day, both the adhan and
the jamat shift by an hour, together, exactly as the mosque expects.

---

## 5. Presets

A preset is a **bundle of configuration values** that seeds a fresh
device (or reconfigures an existing one) to a known-good baseline for a
city. Presets live in `svc_config.c` (`k_city_presets[]`), applied via
`svc_config_apply_preset()`, and are mirrored in `www/index.html` so the
Quick Setup dropdown can fill the form without a round trip.

| # | Preset | Location (lat, lon) | TZ (POSIX) | Method | High-lat | Madhab | Hijri |
|---|---|---|---|---|---|---|---|
| 0 | `SVC_CONFIG_PRESET_HORSHAM_UK` (factory default) | 51.062, -0.3273 | `GMT0BST,M3.5.0/1,M10.5.0` | Moonsighting | Auto | Standard | Kuwaiti |
| 1 | `SVC_CONFIG_PRESET_CRAWLEY_UK` | 51.131, -0.1865 | `GMT0BST,M3.5.0/1,M10.5.0` | Moonsighting | Auto | Standard | Kuwaiti |
| 2 | `SVC_CONFIG_PRESET_LONDON_UK` | 51.507, -0.1276 | `GMT0BST,M3.5.0/1,M10.5.0` | MWL | Auto | Standard | Kuwaiti |
| 3 | `SVC_CONFIG_PRESET_LAHORE_PK` | 31.520, 74.3587 | `PKT-5` | Karachi | None | Hanafi | Kuwaiti |
| 4 | `SVC_CONFIG_PRESET_BAHAWALPUR_PK` | 29.395, 71.6833 | `PKT-5` | Karachi | None | Hanafi | Kuwaiti |
| 5 | `SVC_CONFIG_PRESET_PENANG_MY` | 5.4164, 100.3327 | `MYT-8` | Karachi | None | Standard | Kuwaiti |
| 6 | `SVC_CONFIG_PRESET_JEDDAH_SA` | 21.485, 39.1925 | `AST-3` | Umm al-Qura | None | Standard | Umm al-Qura |
| 7 | `SVC_CONFIG_PRESET_TORONTO_CA` | 43.653, -79.3832 | `EST5EDT,M3.2.0,M11.1.0` | ISNA | Auto | Standard | Kuwaiti |
| 8 | `SVC_CONFIG_PRESET_NEW_JERSEY_US` | 40.058, -74.4057 | `EST5EDT,M3.2.0,M11.1.0` | ISNA | Auto | Hanafi | Kuwaiti |

**A preset touches:** `latitude`, `longitude`, `location_valid`, `method`,
`madhab`, `high_lat_rule`, `hijri_calc_method`, `hijri_offset_days`, and
`location_name` **only when it is empty** (a stored mosque name survives a
preset change).

**A preset does not touch:** `jamat[]`, `season`, `adhan_offset_min[]`,
`iqamah_offset_min[]`, `adhan_mode`, `adhan_volume`, `brightness_mode`,
`auto_brightness`, `night_lamp_enable`, `zawal_buffer_min`, or the custom
Fajr/Isha angles. Congregational times are mosque-specific: the installer
sets them after choosing a city, so applying a preset can never silently
overwrite a published timetable.

**Quick Setup in the web UI.** The control at the top of the Prayer Times
card (`#quick-setup-city`) is labelled "Quick Setup: Select Your City" and
lists the same nine cities in the same order as `k_city_presets[]`, so its
value *is* the preset index. Selecting a city fills the form client-side
(latitude, longitude, location name, method, high-latitude rule, madhab,
Hijri options) and then calls `POST /api/config/preset`, so the device
persists the fields and applies that city's POSIX timezone. A rejected
request (missing or wrong API token) leaves the form filled but unsaved, so
the installer can still press Save by hand. The selection itself is not
stored: a preset index is not a config field, so the control
returns to its placeholder when the page reloads, as soon as the installer
edits any field the preset seeds (location name, latitude, longitude, method,
high-latitude rule, madhab, Hijri options), or after a successful Save, and
`/api/config` stays the authoritative source. The name box is rewritten only
when it is empty or still holds another preset's name -- a name the installer
typed is never overwritten.

**Factory default** (`set_defaults()`): the Horsham preset, so an
NVS-erased board boots with `location_valid == true` and produces prayer
times as soon as the RTC is trusted. Jamat anchors are `DISABLED` and
adhan margins are 0 until the installer configures them. The timezone is
`svc_time`'s own default, which is already the UK POSIX string, so the
default location and the default zone agree. `location_name` is empty at
that point, so the preset seeds it too: a fresh board reports
"Horsham, UK" until the installer renames it.

Presets are not templates in the `Method.hpp` sense. `Method` captures
*which algorithm to run* (angles, intervals). A preset captures
*reasonable starting values for a city* across several unrelated
fields. There is no preset registry in the engine — presets are pure
data in `svc_config.c`.

---

## 5.5 Year-calculated timetable (PR 5.5)

The device generates a full-year timetable to `/storage/timetable.json`
once per year (or on any prayer-config change), and looks up each day
from the file instead of calling the engine twice per recalculate. The
primary motivation is **jamat**: the congregational time is a mosque
decision with no universal formula, and a mosque's own published
timetable must be honoured verbatim.

**File format** (both firmware-generated and user-uploaded): final
local-time seconds. No astronomical times, no offsets.

**Firmware-generated file** fills every field (`jamat_included: true`).
**User-uploaded file** may omit any field per day — missing fields are
computed from config on **read**, never on upload. This means a config
change after upload immediately affects the displayed times for missing
fields; there is no silent staleness.

**Regeneration** (firmware files only): file missing, unparseable, year
mismatch, `schema_version` below the current `SVC_TIMETABLE_SCHEMA_VER`,
or `calculation` block ≠ current `svc_config_t` (canonical JSON compare).
User files never auto-regenerate (handoff dec. 7).

**Schema-version regen (PR #135, extended by the Ramadan PR).** The
timetable file carries a `schema_version` at the top level; the current
version is `SVC_TIMETABLE_SCHEMA_VER = 5`.

For **firmware-generated** files, regen is driven by the `calculation`
block comparison described above, not by the version number. The two
mechanisms agree in practice: every schema bump to date has also changed
the `calculation` block (`#133` changed nothing here; the Ramadan PR
added `"rw":[...]`), so `cJSON_Compare` already triggers regen for a v2
firmware file on a current-firmware device. The version bump is not what
makes firmware files regenerate — it is what makes user files warn.

For **user-uploaded** files, the version number is the only signal:
because user files are never auto-regenerated (the mosque's published
times are authoritative — see the deviation policy above), a v2 user
file on a v3 device loads silently with pre-Ramadan (+90 min) Isha
values on Ramadan dates. A one-shot `ESP_LOGW` fires the first time
such a file is loaded, so the operator knows to re-export from current
firmware. The warn is keyed to the loaded schema version, not to file
identity — a v1 → v2 → v1 re-upload cycle warns only on the first v1
load, not on the second.

Version history:
- **v1** — pre-#133. `zawal_start` and `sehri_end` carry the unsafe
  ceil-to-minute rounding (they round the end-of-window boundary up).
- **v2** — post-#133. Safe-side rounding on both `zawal_start` and
  `sehri_end`. Ramadan Isha is still the year-round +90 for UMM_AL_QURA.
- **v3** — post-Ramadan PR. Ramadan Isha is +120 min for UMM_AL_QURA on
  Ramadan dates (user override first, then the confirmed KSA table).

Any file at the current version is trusted verbatim; any file below it
either regenerates (firmware) or warns once (user upload).

**v4 (feat/hijri-offset-days)** — Algorithmic Hijri calendar replaces `ramadan_windows[]`. The `calculation` block in the JSON now holds `"hijri_offset":N` instead of `"rw":[...]`. Firmware files auto-regen; user files warn once on load.
**v5 (feat/hijri-umalqura-option)** — Added `hijri_calc_method` (0=Kuwaiti, 1=Umm al-Qura) to the config, allowing the user to choose the calculation method. The timetable `calculation` block now includes both `"hijri_offset":N` and `"hijri_method":N` (`SVC_TIMETABLE_SCHEMA_VER` is 5), so changing the method correctly triggers a timetable regeneration.

**Tripwire (firmware files only, PR #125)**: every recalculate where a
firmware-generated file supplied today's values compares against a fresh
engine call; a >60 s mismatch logs a warning and serves the fresh value
for that field. Never fires in normal operation (deterministic inputs).

**Deviation policy**: a user-uploaded timetable is honoured verbatim. If
a mosque's prayer time deviates from what the firmware would calculate,
the difference is *not* rejected at upload, and the stored value is *not*
overridden by the fresh calculation. The mosque's published sign is
authoritative. Structural validation still applies to user uploads (JSON
parses, `schema_version` in [0, current], ≥ 1 day present) and jamat-bracket
validation still rejects a jamat earlier than its adhan or at-or-after
the next prayer, but a prayer time that differs from the firmware's
calculation is accepted. If a future release wants a warn-only path, add
it as a distinct PR — do not reintroduce the silent override.

**Year guard**: prayer times are never published when `current_year ∉
[2020, 2100]`.

**Jamat bracket validation**: file jamat < adhan → reject, fall back to
computed. File jamat ≥ next prayer → accept with warn (mosque authority
wins).

**Config-change warning**: if a partial user file is present and the
user saves config, the server returns 409 unless the client sends
`X-Confirm-Timetable-Override: true` (also accepts `yes` or `1`). Any
other value, including an over-length value that triggers
`ESP_ERR_HTTPD_RESULT_TRUNC`, returns 400. The web UI shows a
`confirm()` before that POST and sends `true` on confirmation.

**Web UI wording.** The Prayer Timetable card asks the operator to save the
configuration **before** uploading a file, states that any settings saved
after an upload apply to the uploaded timetable (fields the file omits are
computed on read, per the paragraph above), and repeats the ordering advice
so a custom timetable is preserved. The card deliberately does not expose
internal distinctions (firmware vs. user file, regeneration triggers); those
are recorded here. The text is plain HTML in `www/index.html`; no endpoint
behaviour depends on it.

**Concurrency (PR 4).** All state reads and writes go through a mutex
internal to `svc_timetable`; the public accessors are safe to call from
any task without cooperation from the caller. The three file-replacing
writers — HTTP upload, `POST /api/timetable/regenerate`, and the
background regenerator spawned by `svc_prayer_engine_service` — serialise
on a second writer mutex and use separate temp files
(`/storage/timetable_upload.tmp` for user uploads,
`/storage/timetable_regen.tmp` for firmware regeneration), so an in-flight
upload cannot be overwritten by a concurrently running regenerator (or
vice versa).

Uploads are validated (`svc_timetable_validate`: JSON parses,
`schema_version` is in [0, current], at least one day is present) before the
atomic rename to `/storage/timetable.json`. A rejected upload removes its
temp file and returns 400; the live timetable continues serving unchanged.
Validation runs against a private temporary, so a bad file cannot corrupt
the in-RAM state.

---

## 6. Tomorrow's jamat

`svc_prayer_engine_times_t.jamat_tomorrow_sec[]` publishes tomorrow's
jamat for each prayer, computed with:

- tomorrow's **date** (for the astronomical calculation)
- tomorrow's **season** (winter/summer, from `current_season()`)
- tomorrow's **timezone offset** (from
  `tz_offset_minutes_at_noon(tomorrow)`)

This makes the pair (`jamat_sec[p]`, `jamat_tomorrow_sec[p]`)
**always consistent**: on any day N, tomorrow's value is exactly what
day N+1 will publish as `jamat_sec[p]` when midnight rolls.

Consumers compare the two to detect a change:

```c
if (times.jamat_sec[p] != times.jamat_tomorrow_sec[p]) {
    // UI: show "→ tomorrow HH:MM" or equivalent notification
}
```

The `UINT32_MAX` sentinel in either field means "no jamat for that
prayer / that day" — treat as no-change rather than a transition.

### 6.1 What triggers the notification

The notification is purely **consumer-side**. `svc_prayer_engine_service`
does not fire a separate event. Consumers react to the existing
`EVENT_PRAYER_TIMES_UPDATED` (fires at 00:01 daily, on NTP sync, on
config change) and re-read the snapshot. This keeps the notification
logic in the UI layer where layout decisions belong, and gives future
consumers (LCD ticker, app push notification) a single API to build on.

### 6.2 Not done (deliberately)

- **Multi-day lookahead** (2+ days ahead). Requires N engine calls per
  recalculate. Deferred until the LCD actually wants it.
- **Dedicated event.** `EVENT_PRAYER_TIMES_UPDATED` already carries
  enough to signal; a separate event adds API surface for zero benefit.

---

## 7. Recalculation triggers

`svc_prayer_engine_service_recalculate()` runs on:

| Trigger | Source |
|---|---|
| Boot | `svc_prayer_engine_service_start()` |
| Successful NTP sync | `EVENT_TIME_UPDATE` |
| Date or UTC-offset change | `EVENT_TIME_DATE_CHANGED` (pure date rollover defers to 00:01) |
| Config change via web UI | `post_config_handler()` calls `_recalculate()` |
| Preset applied | `post_preset_handler()` calls `_recalculate()` |
| 60 s self-heal | Worker task timeout (in case an event is dropped) |

Each trigger recomputes the entire snapshot including tomorrow's jamat.
The cache key is (`date_yyyymmdd`, `tz_offset_minutes`); unchanged keys
skip the recalculation unless forced.

---

## 8. Layer responsibilities

| Layer | Owns | Does **not** own |
|---|---|---|
| `PrayerTimes.cpp` (engine) | Astronomical math. Returns local civil time for one date. | User offsets, adhan offsets, jamat, rounding, seasons |
| `svc_prayer_engine_service` | Orchestrates one recalculate: timetable merge, tripwire, adhan offsets and seasonal jamat (delegated to `adhan_calculator` / `jamat_calculator`), publishes snapshot including tomorrow | Astronomical math, config persistence |
| `svc_config` | Stores config, applies presets, persists NVS, validates ranges | Calculation, jamat computation |
| `svc_http` | Serializes snapshot to nested JSON | Any arithmetic |
| Web UI | Formats seconds for display, shows change hints | Any arithmetic (no `+ offset`, no rounding) |

The UI reads **finished values** and applies no math. This is the
consumer contract.

### 8.1 Completed refactor (2026-10-31)

`svc_prayer_engine_service.c` is now the service plus two internal
modules. `src/` is a `PRIV_INCLUDE_DIRS` path, so neither header is part
of the published API; `svc_prayer_engine_service.h` and the snapshot
struct are unchanged.

**`src/adhan_calculator.{c,h}`** (commit `e0d0571`) — the
`svc_prayer_engine_calculate()` call for one date plus the per-prayer
`adhan_offset_min[]` application.

```c
esp_err_t adhan_calculator_run(const svc_config_t *cfg,
                               uint32_t date_yyyymmdd,
                               int16_t tz_offset_minutes,
                               adhan_result_t *out);
```

`adhan_result_t` exposes two tiers: `raw`, the untouched
`svc_prayer_times_t` (fajr, sunrise, dhuhr, asr_yellow, sunset, zawal,
asr, maghrib, isha, midnight, sehri_end), and `adhan_sec[5]`, the
offset-applied values. The result is **pre-merge and pre-tripwire**: the
parent merges the timetable and validates.

**`src/jamat_calculator.{c,h}`** (commit `98c5fc0`) — pure arithmetic:
season selection, anchor selection, offset, rounding. No engine call, no
timetable read, no logging, no state.

```c
uint8_t jamat_calculator_season_for_date(const svc_config_t *cfg,
                                         uint32_t date_yyyymmdd);

void jamat_calculator_run(const svc_config_t *cfg,
                          uint32_t date_yyyymmdd,
                          const adhan_result_t *adhan,
                          uint32_t jamat_sec_out[5]);
```

`date_in_range()`, `round_to_min()` and `compute_jamat()` moved in as
statics, copied literally rather than rewritten. `current_season()` became
`jamat_calculator_season_for_date()`, keyed on the date instead of
`(month, day)`.

**Effective-tier contract.**

`jamat_calculator_run()` takes no timetable argument, and it must not:
jamat anchors are defined against the **effective** adhan tier — after the
timetable merge and after the tripwire — which is exactly what the inline
`compute_jamat()` consumed before the split. The service fills `adhan`
first:

- `adhan->adhan_sec[0..4]` ← `result.fajr_sec` … `result.isha_sec`
- `adhan->raw.sunrise_sec` ← merged sunrise
- `adhan->raw.midnight_sec` ← merged midnight

Handing over raw engine output instead would silently change Fajr and Isha
jamat whenever an uploaded mosque timetable overrides sunrise or midnight,
and no harness scenario gates jamat, so nothing would catch it.

**What stayed in the service.**

- `merge_adhan()` — reads parsed timetable fields; not an input to either
  calculator.
- `merge_jamat()` — reads a parsed timetable jamat, the adhan value and
  the next-prayer bracket, and logs the accept/reject decision. Moving it
  would add three parameters plus a timetable dependency to a module that
  is otherwise pure arithmetic.
- `TT_TRIPWIRE` — a block-scoped macro over the merged result; it must run
  between the merge and the jamat tier.

**Preservation evidence.**

Jamat has no harness assertion, so the split was verified three ways:

1. Hardware boots either side of the change log identical values:
   `j_fajr=21900 j_dhuhr=46800 j_asr=51900 j_maghrib=60240
   j_isha=66000`, `jamat change tomorrow: Fajr 06:05 -> 06:10` and
   `Maghrib 16:44 -> 16:42`.
2. `pre_push_check.ps1` PASS; Dhuhr fired exactly once (77.1 s).
3. A host differential harness replayed the pre-split inline algorithm
   against `jamat_calculator_run()`: 305,489 comparisons — exhaustive
   anchor × anchor × offset × rounding over season edges, leap day and
   year ends, plus randomised configs including year-wrapping seasons,
   invalid anchors and `UINT32_MAX` sentinels — zero mismatches.

Future changes (Moonsighting method, multi-session jamat, Jumu'ah
overrides) touch one module each rather than the monolithic
`recalculate()`.

---

## 9. Configuration schema (post-5.1a)

```c
// svc_config.h additions
typedef struct {
    uint8_t  anchor;       // svc_config_jamat_anchor_t
    uint16_t offset_min;
} jamat_season_cfg_t;

typedef struct {
    jamat_season_cfg_t winter;
    jamat_season_cfg_t summer;
    uint8_t round_min;     // 0, 2, 5, 10, 15, 20, 30
} jamat_per_prayer_cfg_t;

typedef struct {
    uint8_t summer_start_month, summer_start_day;
    uint8_t winter_start_month, winter_start_day;
} season_cfg_t;

// svc_config_t new fields
jamat_per_prayer_cfg_t jamat[SVC_CONFIG_PRAYER_COUNT];
season_cfg_t           season;
```

### 9.1 NVS keys

| Key pattern | Type | Meaning |
|---|---|---|
| `jamat_anc_w_<p>` | u8 | winter anchor for prayer p (0..4) |
| `jamat_anc_s_<p>` | u8 | summer anchor |
| `jamat_off_w_<p>` | u16 | winter offset (minutes) |
| `jamat_off_s_<p>` | u16 | summer offset |
| `jamat_rnd_<p>` | u8 | rounding (must be in valid list) |
| `season_sum_m`, `season_sum_d` | u8 | summer start |
| `season_win_m`, `season_win_d` | u8 | winter start |

### 9.2 Migration from pre-5.1a

Pre-5.1a `iqamah_offset_min[i]` (NVS keys `iqamah_fajr`..) is loaded as:

- `jamat[i].winter.offset_min = jamat[i].summer.offset_min = old value`
- `anchor = ADHAN_PLUS`, `round_min = 5` (Maghrib: 2)
- Season defaults to UK (Mar 25 / Oct 25)

Old NVS keys stay readable for firmware downgrade (never erased by 5.1a).

`svc_config_set_iqamah_offset()` continues to work — it writes the same
offset to both seasons, preserving pre-5.1a behaviour. Removal is a
5.1c follow-up (`refactor(config): drop iqamah mirror`).

---

## 10. Published API

### 10.1 `GET /api/prayers`

Nested three-tier shape plus flat aliases for backward compatibility:

```json
{
  "valid": true,
  "season": 0,
  "astronomical": {
    "fajr_sec": 19920, "dhuhr_sec": 46800, "asr_sec": 57300,
    "maghrib_sec": 63900, "isha_sec": 70800
  },
  "adhan": {
    "fajr_sec": 19920, "dhuhr_sec": 47100, "asr_sec": 58200,
    "maghrib_sec": 64080, "isha_sec": 71700
  },
  "jamat": {
    "today_sec":    [19920, 47100, 58500, 64080, 71700],
    "tomorrow_sec": [20100, 47100, 58500, 64080, 71700]
  },
  "auxiliary": {
    "sunrise_sec": 23400, "sunset_sec": 63900,
    "midnight_sec": 89100, "zawal_start_sec": 46500,
    "asr_yellow_sec": 63000
  },
  "ramadan": { "sehri_end_sec": 19920, "iftar_sec": 63900 },
  "hijri": { "year": 1447, "month": 5, "day": 18, "month_name": "Jumada al-Ula" },

  // flat aliases (pre-5.1a compatibility):
  "fajr_sec": 19920, "dhuhr_sec": 47100, "asr_sec": 58200,
  "maghrib_sec": 64080, "isha_sec": 71700,
  "jamat_sec": [19920, 47100, 58500, 64080, 71700],
  "jamat_tomorrow_sec": [20100, 47100, 58500, 64080, 71700]
}
```

All times are seconds since local midnight of the target date. Sentinel
`null` in any jamat entry means "no jamat" (anchor `DISABLED` or
computation failed for that date).

**Hijri date** (`hijri`): the Islamic calendar date for the target day,
computed from `hijri_offset_days` and `hijri_calc_method` in `svc_config`.
`month_name` is the full English name. The LVGL clock face draws
`<day> <short month> <year> AH` (`17 Jumada I 1448 AH`, the year and "AH" in
gold) from the converted pair it is handed (Phase 2c-3 / 2c-4); when the
service's short name is empty it falls back to the numeric
`d/m/y AH` (`17/6/1448 AH`) and logs once. The web UI uses the full English
form + " AH" (`18 Jumada al-Ula 1447 AH`) from the API's `month_name`. Not
present when `valid` is false. During Ramadan
(`hijri.month == 9`), the entry is the natural Ramadan day counter — the
UI reads `hijri.day` directly. `svc_config_get_hijri_date()` is the public
wrapper; `hijri_calendar.{c,h}` stays private to `svc_config` so the table
and the arithmetic are not duplicated.

**Hijri date boundary:** the `hijri` object maps the *civil Gregorian date*
to Hijri — it advances at local midnight, not at Maghrib. This matches the
convention used by IslamicFinder, Muslim Pro, Google Calendar, and printed
calendar converters. The Islamic theological day begins at Maghrib: the LVGL
clock face (`components/ui_lvgl`) therefore renders a **display-only**
sunset-rolled Hijri line (Phase 2c-4, `fix/solar-panel-polish`) — it converts
the local date and the local date + 1 and swaps between them at the
astronomical `sunset_sec`. The API object and `is_ramadan` are unchanged and
stay on the civil-date mapping; the full sunset-adjusted variant remains the
deferred option in §11.

**Format specification:**

| Consumer | Format | Example | Rationale |
|---|---|---|---|
| Clock face (panel, LVGL) | `<day> <short month> <year> AH` (year and "AH" in gold); numeric `d/m/y AH` when the month names are empty | `17 Jumada I 1448 AH` / `17/6/1448 AH` | Latin digits only, the short English month comes from the service's 16-byte `month_short` field; no non-English month bitmaps needed |
| Web UI | `<day> <full-month-name> <year> AH` | `18 Jumada al-Ula 1447 AH` | Natural for reading; browser font stack shapes Arabic/Urdu correctly |

The two forms derive from the **same three numeric fields** (`hijri_day`,
`hijri_month`, `hijri_year`) — the numeric is canonical, the string is
derivable. When a `ui_language` config field is added (EN/AR/UR), the
panel's numeric format is **invariant** (`18/05/1447` reads the same in
every script and every locale; Latin digits are the international
convention even in Arabic-speaking countries — passports, flight tickets,
bank statements all use them). Only the web UI switches languages, using
the browser's own locale-aware formatting against the `hijri_month`
numeric. The `hijri_month_name` / `hijri_month_name_short` fields in
`svc_prayer_engine_times_t` are the English default views, populated for
the web UI and available as the source for an alternate word-form panel
mode if ever needed (which would require pre-rendered non-English month
bitmaps — a deferred, ~50 KB-per-language concern documented in §11).

### 10.2 `GET /api/config`

Adds `jamat[]` (array of five objects with `winter_anchor`,
`winter_offset`, `summer_anchor`, `summer_offset`, `round_min`) and
`season` object. Existing `iqamah_offsets[]` and `adhan_offsets[]`
remain, backed by the deprecated mirror and the unchanged adhan field.

Adds `hijri_offset_days` (`int8_t`, -3 to +3): the day offset applied to
the algorithmic Gregorian-to-Hijri conversion before `is_ramadan` is
decided, so a mosque's announced Ramadan start can be matched without a
table. `POST /api/config` accepts the same field: absent means "leave the
stored offset alone"; present must be integral in [-3, +3] — a
non-integral or out-of-range value is rejected, nothing is persisted for
that field, and the request returns 400 with `partial_apply` (earlier
fields in the same body are already applied; see the note in
`svc_http.c`). The field is exposed in the web UI (`#hijri_offset`).

Adds `hijri_calc_method` (`uint8_t`, 0 = Kuwaiti tabular, 1 = Umm al-Qura KSA;
default 1, NVS key `hijri_meth`): selects which Hijri calendar `is_ramadan`
uses. `POST /api/config` accepts the same field: absent means "leave the stored
method alone"; present must be integral in [0, 1] — anything else is logged as
`rejected hijri_calc_method`, nothing is persisted for that field, and the
request returns 400 with `partial_apply`. Exposed in the web UI
(`#hijri_method`).

Adds `timezone`: the **live** POSIX TZ string (e.g. `GMT0BST,M3.5.0/1,M10.5.0`),
read through `svc_time_get_timezone_posix_copy()`. It is deliberately **not** a
`svc_config` field and has no NVS key of its own — `svc_time` owns the value
(NVS namespace `time`, key `tz`), so this endpoint only reports it. The key is
omitted when the time service cannot answer (not started, lock timeout), and
the web UI then shows "unavailable" instead of an empty zone that would look
like a valid setting.

`POST /api/config` accepts the same `timezone` key as a pass-through to
`svc_time_set_timezone_posix()`, applied **before** the recalculation at the
end of the handler so the fresh times are expressed in the new zone. Absent
means "leave the stored zone alone". Present must be a non-empty string shorter
than `SVC_TIME_TZ_MAX` (64): anything else — including an empty string — is
logged as `rejected timezone`, nothing is stored for that field, and the
request returns 400 with `partial_apply`. No POSIX syntax validation happens
server-side (picolibc is the parser); the web UI guards its own input.

This is the free-form path for a city that is not in the Quick Setup table
(`#custom_tz_string` plus the `#current_tz_display` readout in the Location
card). A city preset still wins when it runs later, because
`POST /api/config/preset` applies that city's zone.

### 10.3 `POST /api/config/preset`

Body `{"preset": N}` where N is 0..8 (see the table in section 5; 0 is
Horsham, UK, the factory default). Applies the city preset, applies the
preset's POSIX timezone (`svc_config_preset_timezone()` ->
`svc_time_set_timezone_posix()`), triggers immediate recalculation, and
returns `{"status":"ok"}`. A missing, non-integral or out-of-range value
returns 400 `Invalid preset`. The web UI calls this from the Quick Setup
dropdown (`#quick-setup-city`).

The index order is an API contract: appending a city is safe, reordering
or removing one is not. It is not persisted anywhere -- only the resulting
field values are stored in NVS -- so a renumbering survives a reboot
without migration, but breaks clients holding old indices.

---

## 11. Out of scope (documented to prevent re-litigation)

These are acknowledged as useful but deliberately excluded from 5.1a.
Each is straightforward to add later without changing 5.1a's schema
(stated cost refers to extra design, not implementation difficulty):

| Feature | Cost to add later | Notes |
|---|---|---|
| **Jumu'ah override** (Friday Dhuhr different from weekday) | Small | Add `jumuah_cfg` to `jamat_per_prayer_cfg_t`; Dhuhr only; service picks based on `tm_wday == 5` |
| **Multi-session jamat** (1st 13:30, 2nd 14:15) | Medium | `jamat_sec[]` becomes `jamat_sec[][N]`; API changes shape; consumers update |
| **Ramadan-specific overrides** (Isha shifted, Fajr not held) | Small | Add `ramadan_override` to `jamat_per_prayer_cfg_t`; service checks Hijri month |
| **Weekday vs weekend jamat** | Small-medium | Weekday bitmask per prayer per season |
| **Hysteresis** (distinct from rounding) | Small-medium | Needs persistent state; rounding mechanism usually suffices |
| **Multi-day lookahead** (2+ days) | Small | One more `svc_prayer_engine_calculate()` per day; recompute cost grows |
| **Third season** (Ramadan as a season) | Medium | Season becomes array; NVS migration |
| **Non-English text on the physical panel** (Arabic/Urdu month names, UI labels) | Medium (deferred) | Numeric `18/05/1447` is language-agnostic and needs no bitmaps; a word-form panel in Arabic/Urdu needs ~50 KB per language of pre-rendered month bitmaps plus RTL layout. The web UI doesn't need this — the browser shapes correctly. |
| **Sunset-adjusted Hijri date** (Islamic day boundary at Maghrib instead of civil midnight) | Small-medium (partly done) | **Display-only variant: implemented on the LVGL clock face in Phase 2c-4** (`fix/solar-panel-polish`): `lvgl_port.c` converts the local date and the local date + 1 and `ui_prayer_face.c` swaps between the two precomputed strings at the astronomical `sunset_sec` (no `EVENT_PRAYER_TIME_REACHED` dependency, no service change). Full variant still deferred: it also switches `is_ramadan` per-prayer so Isha on the eve of Ramadan uses the +120 interval (~100 lines + test changes on 2 days/year); the API object and `is_ramadan` stay civil-midnight. |

None of these are in 5.1a. Each has an entry here so a future PR can
reference this document rather than re-deriving the model.

---

## 12. PR sequence

| PR | Scope | Status |
|---|---|---|
| **5.1a** | Backend: seasonal jamat, three-tier snapshot, today+tomorrow, `/api/config/preset` | Implemented in PR 5.1a |
| **5.1a.1** | `refactor:` extract `adhan_calculator` + `jamat_calculator` | Implemented 2026-10-31 (`e0d0571`, `98c5fc0`) — see §8.1 |
| **5.1b** | Editable web UI (per-prayer winter/summer columns, season date pickers, preset dropdown) | Implemented in this PR |
| **5.2** | Moonsighting Committee method (port adhan-js seasonal tables) | Implemented in this PR |
| **5.3** | `SVC_PRAYER_METHOD_CUSTOM` with user-editable Fajr/Isha angles | Implemented in this PR |
| **quick-setup** | City presets (nine cities), Horsham factory default, Quick Setup dropdown; presets no longer carry jamat/season | Implemented 2026-11-22 |

---

## 13. Living document policy

This document describes the **model**. When the model changes:

1. Update this document first.
2. Then update the code that implements it.
3. Update `STATUS.md` in the same change.

If a rule below disagrees with the code, the code wins — report the
discrepancy and fix the document. Do not leave the disagreement in
place.

---

*End of document.*