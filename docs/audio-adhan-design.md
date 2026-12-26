# `svc_audio` — Adhan Playback Service (v1 design, rev 6)

**Status:** implemented (rev 6). Rev 3 folded the tree back into the document
after the `svc_audio` v1 PR: payload count corrected to two structs / three
events, sample-rate rejection, stereo downmix, the sample-counted SHORT cap,
the open → init → first-decode ordering, and the HIL (not HAL) call path.
Anything still marked *pending build* is a measurement, not a decision.

**Rev 5 — amplifier power control, three-resource discipline.** The hardware
question of rev 4 is answered: **R15 (10 kR) is fitted on the SD_MODE node to
GND, R21 is DNP, and a dedicated ESP32-S3 GPIO drives the MAX98357A SD_MODE
pin through R27 (56K 1%)** (IO1 on the pre-final revision, **IO2 on the final
PCB** — IO1 is the WS2812B night lamp there). The divider R27 : (R15 ||
internal R_PD ~100k) puts 0.46V typ on the pin, the guaranteed (L/2 + R/2)
summed-mono window, so GPIO2 high is "summed mono", not "left" and not a
channel select. The firmware now controls the amplifier: `pdl_board_init()` holds that
GPIO low for a silent boot,
`HAL_Audio_AmpSetEnabled()` (inside the driver's output pair since rev 7; the HIL wrapper `audio_amp_set_enabled()` had zero callers and is gone since 2026-12-23) releases shutdown
per playback with the >= 10 ms tON guard, and `svc_audio` releases it on every
exit path — so a playback owned **three** resources (decoder, amplifier, I2S;
since rev 7 the amplifier is part of the output pair, see the rev-7 note above),
each released iff it was acquired (§4.5, §3.2 class 3a'). Idle current drops
from 340-400 uA standby to 0.6 uA shutdown, and a silent adhan can no longer be
caused by an amplifier that was never turned on without an `EVENT_AUDIO_ERROR`
saying so.
**Rev 6 — the software volume moved into the HAL (AMEND-1 applied).** The
ceiling is no longer one constant inside `svc_audio`: it is derived per board
from `PDL_AUDIO_GAIN_DB` (the schematic fact that also describes the SD_MODE
strap) in `hal_audio_max98357a.c`, and the sample arithmetic moved with it.
`HAL_Audio_SetVolume(0..100)` stores a Q15 multiplier below that ceiling
(state only, valid before or after `HAL_Audio_Init()`),
`HAL_Audio_ApplyVolume(pcm, samples)` scales a mono buffer **in place** (the
caller's buffer is the only storage, so the resident-RAM figures do not move),
and the HIL pass-through is `audio_set_volume()` / `audio_apply_volume()`
*(rev 10: `audio_apply_volume()` is deleted — `HAL_Audio_Play()` applies the
multiplier itself; see rev 10 below)*.
`svc_audio` keeps the H3 sampling point — one read at playback start — and
holds no Q15 constant and no per-sample multiply. A board with no amplifier
strap (the ES3C40P rig, `PDL_PIN_AUDIO_SD_MODE = -1`) has no gain to derive a
ceiling from, so both entry points stay honest `HAL_ERR_DEV` stubs and the PCM
passes through untouched *(rev 10: `HAL_Audio_Play()` now refuses instead of
writing the untouched buffer — see the rev 10 entry below)*. Host-tested in
`hal_audio_host_tests/` (138 checks; 120 at rev 6).
**Rev 7 — the output bring-up/teardown ORDER moved into the driver
(2026-12-22).** `HAL_Audio_OutputStart()` (amplifier enable, blocking through
the tON guard, then `HAL_Audio_Init()`) and `HAL_Audio_OutputStop()`
(`amp_release()`, then `HAL_Audio_Deinit()`) now own the sequence below: the
amplifier is enabled and tON (7-7.5 ms, datasheet EC table) waited out so it is
fully out of shutdown before the first sample — otherwise the adhan's attack is
truncated — and it is switched off before the clocks stop. That order is our
(conservative) choice, not a hard datasheet sequencing rule: at our BCLK
(1.4112 MHz) the datasheet's click-and-pop section says clock/SD_MODE
sequencing does not affect click-and-pop, and "clocks must not precede enable"
belongs to the 256 kHz BCLK mode, which this build does not use. HIL: `audio_output_start()` /
`audio_output_stop()`. `svc_audio` calls that pair only — where the older rev-5
text below still says `audio_amp_set_enabled(true)` then `audio_init()`, read
the pair. A playback now owns two resources in `svc_audio` (decoder, output);
the amplifier is part of the output pair and is unwound inside the driver when
`Init` fails. The old classes 3a' and 3a are one path (`HAL_INIT`, `partial = 0`,
decoder freed, no stop). A board with no `SD_MODE` (the ES3C40P rig) FAILS the
start (`HAL_ERR_DEV`, logged) without touching I2S: such a board has no audio
output path this backend can drive — `PDL_PIN_AUDIO_SD_MODE` is the sentinel
`< 0`, the ES8311 codec it carries has no driver here and its MCLK is not in the
pin table — so the adhan is skipped with `EVENT_AUDIO_ERROR` (HAL_INIT) exactly
as before this PR. The backend is now chosen per board by the board header's
`PDL_AUDIO_BACKEND_*` (`pdl_pins_v4.h`: `PDL_AUDIO_BACKEND_MAX98357A`;
`pdl_pins_es3c40p.h`: `PDL_AUDIO_BACKEND_NONE`), and `hal_audio_get_ops()`
hands out that backend's const table (`hal_audio_none.c` answers every verb
with `HAL_ERR_DEV`, so the rig fails the start); `svc_audio` gets no board
`#if`. Host order checks added (109 total at rev 8; 96 at rev 7).
**Rev 8 — the I2S plumbing split out of the chip driver (2026-12-23, pure
move).** The channel, the 1024-sample chunking, the 1000 ms write timeout, the
stop flag and the disable-before-delete teardown moved from
`hal_audio_max98357a.c` into the board-agnostic
`chronolink_hal/{include/hal_audio_i2s.h,src/hal_audio_i2s.c}`; the chip driver
keeps the SD_MODE gate, the tON guard, the ceiling and the bring-up/teardown
order. `svc_audio`, the decoder and every `HAL_Audio_*` symbol are unchanged, so
the steps below still describe the same call sequence. `mclk_pin` joined
`hal_audio_i2s_cfg_t` in the same rev: "no MCLK" is a chip fact, so the
MAX98357A driver passes `I2S_GPIO_UNUSED` and an ES8311 will pass GPIO4; the
host suite pins it (109 checks at rev 8, 120 at rev 9b, 133 at rev 10, 138
once the refusal was covered on a valid buffer).
**Rev 9 — audio ops vtable and per-board backend selector (2026-12-23, branch
`feat/audio-ops-vtable`).** The HAL audio verbs are a const table
(`hal_audio_ops_t` in `hal_audio.h`: name / output_start / output_stop / play /
set_volume / apply_volume -- rev 10 removed `apply_volume`, so the table is
four verbs today) chosen at compile time by the board header's
`PDL_AUDIO_BACKEND_*` (exactly one per board; `hal_audio_selector.c` `#error`s
otherwise) and handed out by `hal_audio_get_ops()`. `audio_api.c` calls
`hal_audio_get_ops()->verb()` directly, so **every step below describes the same
call sequence**. `HAL_Audio_Init()`, `_Deinit()` and `_AmpSetEnabled()` are not
verbs and stay public HAL functions.
`hal_audio_max98357a.c` is V4-only hardware and its whole file is behind
`#if defined(PDL_AUDIO_BACKEND_MAX98357A)`. The ES3C40P rig selects
`PDL_AUDIO_BACKEND_NONE` (`hal_audio_none.c`), so the rev-7 "board with no
output path" is now that backend's honest `HAL_ERR_DEV` (one WARN on
`output_start()`): still no board `#if` in `svc_audio`, still
`EVENT_AUDIO_ERROR` (HAL_INIT) and a skipped adhan. Host suite retargeted.

**Rev 9b — two dead things removed from the same branch (2026-12-23).** (1) The
HIL wrappers `audio_init()`, `audio_deinit()` and `audio_amp_set_enabled()` had
**zero callers** in the tree (`svc_audio` uses the output pair), so they were
deleted from `audio_api.c`/`.h`, and the three `HAL_ERR_DEV` stubs in
`hal_audio_none.c` that existed only to link those wrappers went with them --
the NONE backend now exports the table and nothing else. (2) The `stop` verb was
removed from `hal_audio_ops_t` and from both tables: nothing called it. With the
verb gone, `hal_audio_i2s_request_stop()`'s only remaining caller is
`HAL_Audio_Stop()`, which nothing calls either -- the cooperative abort path has
no trigger. It is kept, not deleted, and registered as
[DEFERRED_WORK.md](DEFERRED_WORK.md) A7. Host suite **120 checks** (138 at
rev 10): the two
deleted tests are `test_none_hal_entry_points_are_honest_stubs` (5) and the
`stop` assertions inside `test_none_backend_verbs_are_honest_failures` (1) and
`test_v4_selector_dispatches_to_the_driver` (1); nothing was added.

**Rev 10 — the software volume folded into `play()` (2026-12-24, branch
`refactor/audio-volume-into-play`).** The `apply_volume` verb left
`hal_audio_ops_t` and `audio_apply_volume()` left the HIL, so the table is
**four** verbs (`name` / `output_start` / `output_stop` / `play` /
`set_volume` — the struct's members, `name` included). Why: the per-frame
multiply is the MAX98357A's implementation detail, because that part has no
digital volume control at all. An ES8311 has a real DAC volume register and
needs no per-frame step, so a mandatory verb would force that driver — and
every future one — to implement something it does not do. `play(pcm, samples)`
now means "get these samples to the speaker at the configured volume": its
buffer argument is **mutable and consumed**, a software-scaling backend scales
in place before the write, a hardware-volume backend leaves the samples
untouched. `HAL_Audio_ApplyVolume()` stays a public HAL function, math
unchanged, because `HAL_Audio_Play()` is defined in terms of it and the host
suite measures the multiply directly; it is simply not a slot. `svc_audio`'s
buffer loop is now downmix -> SHORT cap -> `audio_play_pcm()` (the separate
apply call, and the `vol_warned` note that went with it, are gone). Host suite
**127 checks** at that point: `test_play_applies_the_stored_volume()` (9 checks)
asserts the in-place scale, that the buffer is consumed, that the **scaled**
samples are what crossed the I2S seam double (it copies the first 8 samples it
was handed, so the scale-before-write order is observable), that the byte count
is unchanged, and that 0 % reaches the seam as silence. Count: 120 + 9 new,
minus the NONE backend's `apply_volume` check and the selector's fifth-verb
pointer assertion = **127**. `svc_audio.c` still holds no Q15 constant and
scales no sample itself — that invariant is unchanged, only the boundary it is
enforced at moved one call down.

**Rev 10, same day — `play()` refuses instead of falling back (127 -> 133
checks, 138 after the second half).** With the scale inside `play()` (or a hardware register) there is no
longer any path that "skips volume and plays anyway": if the volume step fails,
`HAL_Audio_Play()` returns that status and **writes nothing**. That is not
defensive style, it is the rail: 0 dBFS into the strapped 12 dB gain sits 4.7 dB
above the -4.7 dBFS ceiling, demanding ~7.4 W against the 2.5 W rail limit
(2.5 W x 10^0.47 = 7.38 W; §3.1), so an un-attenuated buffer is a damaged
speaker, not a graceful degradation. Consequences: (a) a MAX98357A build whose
SD_MODE is not under firmware control now emits **no** audio (it used to play
unattenuated), which is the honest reading of "this firmware cannot set the
level"; (b) `audio_play_pcm()` returning false covers that case too, so
`svc_audio` reports `EVENT_AUDIO_ERROR` through the existing write-failure
branch — no new error class, no new stage; (c) no shipped board changes: V4 has
`SD_MODE = GPIO2` and the ES3C40P rig already fails in `audio_output_start()`
before a sample is decoded. New test `test_play_refuses_when_the_volume_step_fails()`
(6 checks): the apply is failed at runtime with a NULL buffer (the same early
return the no-strap build takes), `play()` returns `HAL_ERR_DEV`, the seam saw
**zero bytes and zero samples**, and a control play on the same open channel
then succeeds and writes 8 bytes — proving the refusal came from the volume
step, not from a dead output. 127 + 6 = **133 checks**.

**Rev 10, second half — the refusal on a VALID buffer.** `HAL_Audio_Play()`
does not test `pcm` itself: it hands it to `HAL_Audio_ApplyVolume()`, whose
argument guard returns `HAL_ERR_DEV` for `pcm == NULL`. So on the shipped
12 dB / 15 dB builds the test above reaches Play's refusal branch through that
guard, not through a missing volume path. The other arm — a MAX98357A board
whose SD_MODE is not under firmware control, where the volume block is compiled
out and the apply fails for ANY buffer — needed a build nothing else compiled:
`hal_audio_host_tests/driver_v4_nosd.c` + `stubs/nosd/nosd_override.h` (real V4
header and its golden asserts first, then `PDL_PIN_AUDIO_SD_MODE = -1`, the same
shape as the 15 dB override). New `test_play_refuses_a_valid_buffer_without_a_
volume_path()` (5 checks): `set_volume(60)` is `HAL_ERR_DEV` (the proof the
override landed), `play()` on a valid buffer is `HAL_ERR_DEV`, the buffer comes
back **byte-identical** (never a half-applied scale), the seam saw **zero
bytes**, and the I2S/GPIO call log is empty. That copy shares
`hal_audio_i2s.c`'s single channel with the V4 object, so it is never
initialised (its Init/Deinit are not exported at all) and the empty call log is
what proves the shared channel was not entered. 133 + 5 = **138 checks**.


**Rev 4 (architect amendment v3) — decoder swap, no API change.** The decoder
is `chmorgan/esp-libhelix-mp3` ^1.0.3 (fixed-point Helix), fetched by the ESP
component manager, NOT a vendored header. Reason: minimp3's core is
floating-point (its own README says so; `MINIMP3_FLOAT_OUTPUT` only changes the
output type), Xtensa has no SSE/NEON so it runs scalar float, Espressif's
ESP32-S3 speed guide states float is always slower than integer even with the
S3's single-precision FPU, and this board is pinned at 240 MHz. minimp3 also puts
~16.3 KB of scratch (`mp3dec_scratch_t`) on the CALLER's stack, which forced a
24 KB task stack; libhelix keeps all of its state in the heap, so the stack is
now 6 KB. libhelix's own known failure mode — reporting zero output samples in
a loop on damaged input — is bounded in §3.3. Rev 4 also adds the volume
ceiling (AMEND-1, §3.1), the pre-deinit silence flush (AMEND-2, §4.5), the
hardware notes in §7 and the `GET /debug/audio` test hook (§8).
**Date:** 2026-11-22 (rev 2), 2026-11-25 (rev 3), 2026-11-25 (rev 4), rev 5, 2026-12-22 (rev 6). **Author:** lead architect
(review dispositions incorporated).
**Authority rule:** the tree wins over this document. If code and doc disagree, fix the doc in the same change (`.clinerules`).
**Companion docs:** `docs/boot.md` (insertion point / rollback), `docs/Architecture.md` (task & event model), `docs/prayer-times-model.md` (adhan timing source).

## 0. Accepted dispositions

### 0.1 Round 1

| # | Item | Disposition |
|---|---|---|
| D1 | Event band | **Retracted** the 112–127 claim. `event_bus.h` reserves **96–111** for prayer/audio; **112+** is `svc_http`/`svc_ota`. Audio events at **98/99/100**. |
| D2 | Sample rate | **Retracted** 22.05 kHz. HAL fixed at 44.1 kHz; compression solves storage. **Bitrate is the constraint, not sample rate.** No resampling. |
| D3 | SHORT mode | `SVC_AUDIO_SHORT_DURATION_S = 10`; truncation of the same `/storage/adhan.mp3`. |
| D4 | `audio_stop()` in HIL | **Not added in v1.** Defer to jamat-alert PR. HAL `s_stop_requested` stays for that wrapper; no HAL change now. |
| D5 | Upload size cap | **Deferred** to upload-endpoint PR; scope note §1.3. |
| D6 | Insertion point | After `svc_http_start()` success, before `svc_scheduler_init()`; rationale §4.3. |
| D7 | Invariants | Two headline invariants, own section §5. |
| D8 | `sizeof(mp3dec_t)` | ~25 KB was recollection and wrong. The minimp3 numbers (~6.7 KB `mp3dec_t`, ~16.3 KB `mp3dec_scratch_t` on the **caller's stack**) were read from that vendored header — which rev 4 replaced (AM5). The decoder is now libhelix, whose state is allocated inside `MP3InitDecoder()`, so §7 logs a heap delta rather than a `sizeof`; still *pending build*. |

### 0.2 Round 2 (folded)

| # | Item | Where landed |
|---|---|---|
| B1 | `event_bus.h` edit in scope; three new enumerators; §9 exception; §2 collision wording | §1.1, §2, §9 r2 |
| B2 | Three failure classes; init-failure ≠ deinit; mid-playback abort+deinit | §3.2, §4.5 |
| H1 | Payload shapes + `_Static_assert`; **size corrected 12→16 B**; `partial` flag added | §2.1 |
| H2 | `svc_audio_start()` return semantics; non-fatal | §4.3 |
| H3 | Volume sampled once at playback start | §3.1 |
| H4 | `svc_config.h` comment-only rewrite in scope | §1.1, §9 r3 |
| M1 | SHORT "at most 10 s, or whole if shorter" | §3.1 |
| M2 | Subscribe via `event_bus_subscribe`, own queue, filter `PRAYER_KIND_ADHAN` | §1.1, §3.1, §4.1, §9 r9 |
| M3 | Corrupt-at-first-frame → stage=DECODE | §3.2 |
| V+ | Four verification items | §8 |

### 0.3 Round 3 — architect amendment v3 (rev 4)

| # | Item | Where landed |
|---|---|---|
| AM1 | Software volume ceiling: one Q15 multiplier per playback, integer math only; 100 is the ceiling, **not** digital full scale | §3.1, `AUDIO_VOLUME_MAX_Q15` — **Rev 6: applied.** Moved out of `svc_audio.c` into `hal_audio_max98357a.c` and derived from `PDL_AUDIO_GAIN_DB`: 12 dB strap -> Q15 **19074** (-4.7 dBFS), 15 dB strap -> **13503** (-7.7 dBFS). The rev-4 figure (0.70 = Q15 22938, -3.1 dBFS) is superseded |
| AM2 | Pre-deinit silence flush: >= 2 full HAL DMA chunks of digital zeros through `audio_play_pcm()` before the teardown (`audio_deinit()` when this was written; `audio_output_stop()` since rev 7, the HIL wrapper gone since 2026-12-23) (MAX98357A click mitigation) | §4.5, `silence_flush()` |
| AM3 | Read-and-report only: which I2S slot mono PCM occupies. **Reported: LEFT slot only** — **corrected: wrong-target read** (the `I2S_STD_SLOT_LEFT` ternary is the ESP32/ESP32-S2 branch of `i2s_std.h`; ESP32-S3 falls to `#else`, `slot_mask = I2S_STD_SLOT_BOTH`, and `i2s_hal.c` copy-mono duplicates the sample into **both** slots). Satisfies "left or both". No code change | §4.1, §7 |
| AM4 | Hardware notes: no I2S clock removal while BCLK runs, MAX98357A tON 7-7.5 ms, BCLK-stop standby, bench vs production module, click/pop KCP -66/-72 dBV and its sequencing-independence, standby vs shutdown idle current, R15/R21 strap statement | §7.1 (a)–(f). **Rev 5: applied.** R15/R21 statement confirmed against the schematic; SD_MODE gating implemented (§4.5 three resources, §7.1 e) |
| AM5 | Decoder swap minimp3 -> libhelix (fixed-point). Failure table extended (decoder alloc, rate, bounded recovery) | §1.1, §3.2, §3.3, §6, §7 |
| AM6 | Bounded recovery: <= 8 consecutive non-productive decodes and <= 64 KB scanned without a frame, then class 2c | §3.3 |
| AM7 | Test hook `GET /debug/audio?prayer=<id>` under `CHRONOLINK_TEST_HOOKS` | §8, `svc_http.c` |

## 1. Scope and storage contract

### 1.1 In scope (v1)
- Play `/storage/adhan.mp3` on `EVENT_PRAYER_TIME_REACHED` (97) **filtered to `prayer_time_event_t.kind == PRAYER_KIND_ADHAN`**, honouring `adhan_mode` ∈ {OFF, FULL, SHORT} and `adhan_volume`, both read **live** from `svc_config` at playback time.
- Single `svc_audio` task owns I2S for the whole playback (§4, §5-I2); subscribes via `event_bus_subscribe()` to its **own** queue (§4.1).
- Consume/emit events only within 96–111 (§2); duplicate adhan events **log + drop** before any stop decision (§4.2).
- **Header edit 1 — `components/event_bus/include/event_bus.h`:** add `EVENT_AUDIO_STARTED = 98`, `EVENT_AUDIO_COMPLETED = 99`, `EVENT_AUDIO_ERROR = 100` (the header stopped at `EVENT_PRAYER_TIME_REACHED = 97`), plus **two** payload structs covering the **three** events — `audio_play_payload_t` (16 B, shared by 98 and 99) and `audio_error_payload_t` (8 B, 100) — each with its `_Static_assert`s (§2.1). *Rev 3:* the earlier "three payload structs" was wrong; there are three events and two shapes.
- **Header edit 2 — `components/svc_config/include/svc_config.h`:** comment-only rewrite of the `adhan_volume` header comment (§9 r3); no behaviour change.
- **Decoder dependency — `chmorgan/esp-libhelix-mp3` ^1.0.3:** declared in
  `components/svc_audio/idf_component.yml`, fetched into `managed_components/`
  by the ESP component manager (git-ignored; `dependencies.lock` is committed).
  Fixed-point Helix, heap-resident state (§3.3). No vendored decoder source in
  this repository.
- **Boot change — `chronolink_hal/src/hal_init.c`:** `HAL_Init()` no longer calls `audio_init()` (the HIL wrapper is gone since 2026-12-23; `HAL_Audio_Init()` is reached through the output pair). I2S comes up at the first playback and goes down again afterwards (§4.1, §5-I2); `docs/boot.md` is updated in the same PR.
- **Task-stack note (rev 4):** nothing large is on the task stack any more. libhelix keeps its decoder state in the heap and the PCM / mono / compressed buffers are in the resident decode context, so the stack is **6 KB**, not 24 KB. §7 asks for a measured high-water; trim it only against that number.

### 1.2 Out of scope (v1) — follow-ups
- Timetable-upload endpoint for audio assets (and its size cap, §1.3).
- Per-prayer files (Fajr differs) and per-prayer short assets.
- `audio_stop()` HIL wrapper and adhan↔jamat pre-emption (jamat-alert PR).

### 1.3 Scope note (verbatim)
> When the upload endpoint lands (follow-up), it must enforce **≤1.9 MB per file** (3 min at 64 kbps + margin), **reject stereo at parse time**, and **reject sample rates ≠ 44.1 kHz**. Until then, the asset is deployed via the harness or by manual file copy.

**How the asset gets there today (rev 3):** there is no `data/` staging
directory in the repo and no audio upload endpoint, so the working options are

1. `pio run -e single_mcu -t uploadfs` from a `data/` directory you create
   containing `adhan.mp3` (and, if you want to keep it, the current
   `/storage/timetable.json` — `uploadfs` writes the whole FATFS image);
2. a temporary bench harness that copies the file over the existing HTTP
   plumbing.

Until the file exists, the service is silent by design: class 1 logs
`/storage/adhan.mp3 is absent or unreadable -- adhan skipped` and emits no
event.


### 1.4 Format & budget arithmetic
- Asset: MP3, **44.1 kHz, mono, ~64 kbps**. Path `/storage/adhan.mp3`.
- `storage` = `0x7e0000` = 8,257,536 B ≈ **7.875 MiB**.
- Five 3-minute files at 64 kbps mono = 5 × 180 s × 8,000 B/s = **7,200,000 B (7.2 MB)** → **~1.0 MiB headroom** for the timetable. Fits; no resampling (D2).
- v1 ships **one** asset; the 5-file figure is the future per-prayer budget.

## 2. Event-band allocation (corrected)

| Value | Enumerator | Owner | Status |
|---|---|---|---|
| 96–111 | reserved prayer/audio | `event_bus.h` | band |
| 96 | `EVENT_PRAYER_TIMES_UPDATED` | prayer | existing |
| 97 | `EVENT_PRAYER_TIME_REACHED` | prayer | existing (consumed by `svc_audio`) |
| 98 | `EVENT_AUDIO_STARTED` | `svc_audio` | **new in this PR** |
| 99 | `EVENT_AUDIO_COMPLETED` | `svc_audio` | **new in this PR** |
| 100 | `EVENT_AUDIO_ERROR` | `svc_audio` | **new in this PR** |
| 112+ | `svc_http` / `svc_ota` | — | **must not be used by `svc_audio`** |

**Collision rule (B1):** 98/99/100 must not collide with any existing enumerator; check the header at edit time. (96 is already taken by `EVENT_PRAYER_TIMES_UPDATED`; the earlier "do not reuse 96" phrasing is withdrawn as confusing.)

### 2.1 Payloads (H1)

The payload lives in `event_t.data`, a `uint8_t[sizeof(boot_event_payload_u)]`
(32 B). The header's existing assert style is:

```c
_Static_assert(sizeof(((event_t*)0)->data) >= sizeof(boot_event_payload_u),
               "event_t.data too small for boot_event_payload_u");
```

The audio payloads follow that pattern exactly (same field access expression,
same message shape) and additionally pin the exact sizes:

```c
/* 98 STARTED / 99 COMPLETED -- identical shape, 16 B (NOT 12 B: int64_t
   forces 8-byte alignment). */
typedef struct {
    uint8_t prayer_id;
    uint8_t mode;            /* 1=FULL, 2=SHORT (0=OFF never starts) */
    uint8_t _reserved[6];    /* explicit pad: 2 + 6 = 8, then i64 at offset 8 */
    int64_t scheduled_epoch; /* original scheduler epoch, for correlation
                                with prayer_time_event_t */
} audio_play_payload_t;      /* sizeof == 16 */

/* 100 ERROR -- 8 B. `partial` carries B2's partial-playback indicator. */
typedef struct {
    uint8_t prayer_id;
    uint8_t stage;   /* 0=OPEN,1=READ,2=DECODE,3=HAL_INIT,4=HAL_WRITE
                        (SVC_AUDIO_STAGE_* in svc_audio.h) */
    uint8_t partial; /* 1 iff >= 1 PCM buffer was written before the failure */
    uint8_t _reserved;
    int32_t err;     /* SVC_AUDIO_ERR_* / HAL status, see svc_audio.h */
} audio_error_payload_t;     /* sizeof == 8 */
```

**Two structs, three events** — rev 3 correction: 98 and 99 are identical
shapes and share `audio_play_payload_t`; only 100 is distinct. Four
`_Static_assert`s: `<= sizeof(event_t.data)` for each struct (the header's
own pattern) and `== 16` / `== 8` for the exact sizes.

`stage=OPEN` is defined for parity but **never emitted in v1**: open-time failures are class 1 (log+skip, no event, §3.2).

`err` carries `SVC_AUDIO_ERR_*` (negative, `svc_audio.h`) because the HIL
audio adapter returns `bool`: the granular HAL status is visible only in the
HAL/HIL log line.

## 3. Playback contract, modes, and failure classes

### 3.1 Modes, sampling, and channel handling

- Trigger: `EVENT_PRAYER_TIME_REACHED` with `kind == PRAYER_KIND_ADHAN` only; other kinds are logged and dropped (M2).
- OFF → no playback, no I2S init. FULL → whole file.
- **SHORT (M1):** plays **at most `SVC_AUDIO_SHORT_DURATION_S` (10 s)** of the asset, or the whole asset if shorter. For a 10-second asset, SHORT and FULL are indistinguishable. Rationale: the enum's "~5–10 s sample" is ambiguous; truncation gives one asset, one path, one future cap. 5 s is not recognisable; 15 s exceeds the band. A mosque wanting a dedicated short clip replaces `adhan.mp3`; the mode distinction then becomes cosmetic — accepted degradation. Per-prayer short content is v2.
  - **Rev 3 — how the cap is counted:** in **decoded samples**, i.e.
    `played >= SVC_AUDIO_SAMPLE_RATE_HZ * SVC_AUDIO_SHORT_DURATION_S`
    (441 000 mono samples), never in wall-clock time, so a slow decode still
    yields exactly 10 s of audio. The last buffer is truncated to land on the
    cap. **Reaching the cap is a normal completion** (`EVENT_AUDIO_COMPLETED`),
    never an error.
- **Volume (H3):** sampled **once at playback start**; changes made during playback take effect at the **next** playback. Do not re-read volume inside the decode loop (would add a race for no benefit). Scaling is done in software on the int16 samples because the MAX98357A has no digital gain.
  - **Rev 4 — ceiling (AMEND-1):** volume 100 was **0.70** of full scale (~-3.1 dBFS, Q15 22938) and volume 0 muted, because 0 dBFS plus the board's analog gain would clip. Superseded by rev 6; kept as the record of what shipped before it.
  - **Rev 6 — the ceiling is per board and lives in the HAL (applied 2026-12-22).** The multiplier is derived from the fitted gain (`PDL_AUDIO_GAIN_DB` in `pdl_pins_v4.h` — the same fact that selects the JP1 strap) against the rail limit (10.0 dBV at the speaker; MAX98357A 0 dBFS = 2.1 dBV, plus 0.6 dB top of the EC-table gain window):

    | strap (`PDL_AUDIO_GAIN_DB`) | worst-case 0 dBFS into the speaker | ceiling | Q15 (`floor`, never `round`) |
    |---|---|---|---|
    | 12 dB (V4 shipped, JP1 1-2) | 14.7 dBV — 4.7 dB over the rail limit | -4.7 dBFS | **19074** |
    | 15 dB (JP1 2-3) | 17.7 dBV | -7.7 dBFS | **13503** |

    A strap with no row fails to build (`#error` in `hal_audio_max98357a.c`), so the ceiling cannot drift from the fitted resistor. `floor()` because the limit is hard: the rounding error falls on the quiet side. `AUDIO_VOLUME_MAX_Q15` is that ceiling, so volume 100 is **not** digital full scale.
  - **Where the arithmetic lives (rev 6):** `HAL_Audio_SetVolume(percent)` clamps to 100 and stores `percent x AUDIO_VOLUME_MAX_Q15 / 100`; it is state only (no I2S call, valid before or after `HAL_Audio_Init()`) and `HAL_Audio_Init()` re-arms it to the ceiling so a playback never inherits the previous one's level. `HAL_Audio_ApplyVolume(pcm, samples)` scales **in place** — the caller's buffer is the only storage, so no buffer is added anywhere — as `((int32_t)sample * q15 + 16384) >> 15`. The `+16384` makes a sample and its negation differ by at most one count, and since the multiplier is always < 32768 no sample can leave `int16_t` range: no clamp and no branch per sample. HIL: `audio_set_volume()` / `audio_apply_volume()`. `svc_audio` calls the setter once per playback (step 6b of §4.1) and scales nothing itself; it holds no Q15 constant. *(Rev 10: the separate applier call is gone too — `HAL_Audio_Play()` calls `HAL_Audio_ApplyVolume()` on every buffer it writes, so `audio_play_pcm()` is the one call per decoded buffer.)*
  - **No volume path on a board with no amplifier (rev 6):** the ES3C40P rig has `PDL_PIN_AUDIO_SD_MODE = -1`, no strap and therefore no ceiling. `HAL_Audio_SetVolume()` and `HAL_Audio_ApplyVolume()` both return `HAL_ERR_DEV` there (the honest-stub rule), the PCM buffer stays byte-identical, and `svc_audio` logs one DEBUG note per playback and plays unattenuated — a capability fact, not a fault. *(Rev 10: the rig selects `PDL_AUDIO_BACKEND_NONE`, whose `play()` is `HAL_ERR_DEV` as well, so nothing is written at all — and since rev 10's second half, `play()` refuses whenever the volume step fails, so "no volume path" never means "play it anyway".)* **(Rev 11, 2026-12-24: the rig no longer has "no volume path". `PDL_AUDIO_BACKEND_ES8311` replaced `PDL_AUDIO_BACKEND_NONE` — `hal_audio_es8311.c` gives the rig a REAL hardware volume: `HAL_Audio_SetVolume()` writes DAC register `0x32` over I2C (0 % = the `0x31` mute bits, 1..100 % = `floor(pct * 183 / 100)`, 100 % = the PROVISIONAL -4.0 dB ceiling `0xB7`, floored not rounded) and `HAL_Audio_Play()` passes the samples through untouched. The rev-6/rev-10 sentences above describe the historical builds; `hal_audio_none.c` is deleted. The V4 MAX98357A path in §3.1 is unchanged.)**
  - **Host coverage:** `hal_audio_host_tests/` (**295 checks**, was 224) builds the real driver three times — shipped 12 dB, 15 dB, and SD_MODE strapped to -1, each through a force-included override of the one board fact — plus the rig's real `hal_audio_es8311.c` and one selector object, and checks the ceiling, the Init re-arm, the percent mapping (0 % exactly zero, monotone, 100 % = the ceiling, > 100 clamped), the in-place multiply against `floor(x * g / 32768 + 0.5)` on edges and 3000 random samples, negative symmetry, guard samples around the batch, the null / zero-length arguments, (rev 7) the output order: `OutputStart` enables the amplifier before `i2s_channel_enable()`, `OutputStop` disables it before `i2s_del_channel()`, (rev 9) the selector: `hal_audio_get_ops()` is non-NULL, named `MAX98357A`, its entries are the public `HAL_Audio_*` symbols and a table call agrees with a direct one, and (rev 10) `test_play_applies_the_stored_volume()`: `HAL_Audio_Play()` scales the buffer in place, consumes it, and the **scaled** samples (not the input) are what the I2S seam double was handed — 0 % arrives there as silence — plus `test_play_refuses_when_the_volume_step_fails()`: a failed volume step returns its status with zero bytes at the seam, while a control play on the same channel succeeds, plus `test_play_refuses_a_valid_buffer_without_a_volume_path()` on the SD_MODE-strapped build: `set_volume()` and `play()` on a valid buffer are `HAL_ERR_DEV`, the buffer is byte-identical and the I2S/GPIO seam saw no call at all. (Rev 11 replaced the NONE-backend checks with the ES8311 set: an I2C seam capturing the register writes, the chip-id probe first and its refusal, the derived register table `0x01-0x08` + `0x09` = `0x0C` + `0x34` DRC_EN = 0 + `0x32` = `0xB7`, the percent -> register mapping, play-through-untouched, the stop order and an idle stop that touches nothing. **Rev 12 (2026-12-26) supersedes the register-table half of rev 11:** the rig's ES8311 backend now runs the vendor `espressif/esp_codec_dev` stack on its own MONO-slot channel, so the suite fakes the vendor API (`esp_codec_dev_open` / `_write` / `set_out_vol` / `set_out_mute` / `_close`) instead of asserting codec register values — the I2C seam still covers the chip-id probe (`0xFD`/`0xFE`) and its refusal before ANY vendor call, and the volume checks are now the vendor percentages (0 % = the vendor mute call, 100 % = the vendor ceiling, > 100 clamped).)
- **Stereo (rev 3):** a stereo stream is **downmixed to mono by averaging L/R**
  before scaling, because the I2S channel is mono. Upload-time stereo
  rejection (§1.3) belongs to the deferred endpoint PR; until then a stereo
  asset must play, not fail.
- `adhan_mode` read live per playback (§5-I1). If `svc_config_get()` itself
  fails, the request is logged and skipped with **no event**: playing at an
  unknown volume is worse than silence.
- **Where `EVENT_AUDIO_STARTED` is published (rev 3):** after
  `audio_output_start()` succeeds (`audio_init()` at rev 5, the HIL wrapper
  removed 2026-12-23) and the first chunk has been decoded, formatted and
  validated — immediately **before** the first `audio_play_pcm()` call. It is
  *not* published at open time, so a corrupt file never announces a playback
  that does not happen.


### 3.2 Failure classes (B2, M3) — three classes, each handled distinctly

Ordering matters for this table (rev 7): **fopen -> `MP3InitDecoder()` ->
`audio_output_start()` -> first decode** (§4.1). Two resources are acquired by
`svc_audio` (decoder, output), each released only if it was acquired; the
amplifier is inside the output pair and is unwound by the driver itself when
`HAL_Audio_Init()` fails. Class 1 happens before anything is acquired (so there
is nothing to release and no event); a decoder-allocation failure happens
before anything else (so there is no output to stop); 3a'/3a are one path now:
the start failed, the driver already released the amplifier, the decoder is
freed and there is no stop; classes 2x happen after the start succeeded (so the
stop is mandatory).

| # | Condition | stage | partial | Event | Cleanup |
|---|---|---|---|---|---|
| 1 | File missing / unreadable **at open** | — | — | **none** (log + skip; a mosque with no adhan configured is not a fault) | none: no I2S, no decoder, no buffers acquired |
| 1b | `MP3InitDecoder()` returns **NULL** (libhelix allocates its own state) | DECODE | 0 | `EVENT_AUDIO_ERROR` + abort | **no deinit** (I2S is not initialised yet); nothing else held |
| 2a | Opens, but there is **no sync frame** in the first 64 KB (zero-byte / non-MP3) (M3) | DECODE | 0 | `EVENT_AUDIO_ERROR` + abort | deinit + free decoder (init succeeded) |
| 2a' | Decode-**buffer** allocation fails (first playback only; the buffers are then resident) | DECODE | 0 | `EVENT_AUDIO_ERROR` + abort | **no deinit** (buffers are allocated before `audio_init()`, so I2S is still down) |
| 2a'' | **First decoded frame reports `samprate != 44100`** (rev 3) | DECODE | 0 | `EVENT_AUDIO_ERROR` + abort | deinit + free decoder. **No resampling** (D2) |
| 2b | `fread()` fails / returns 0 **before the end of the asset** (`ferror()` set, FATFS / wear-leveling) | READ | 1 | `EVENT_AUDIO_ERROR` + abort | deinit |
| 2c | **Bounded recovery exhausted** (8 consecutive non-productive decodes, or 64 KB scanned without a frame), a hard `MP3Decode()` error that does not resync, or a `samprate != 44100` frame mid-stream | DECODE | 1 | `EVENT_AUDIO_ERROR` + abort | deinit + free decoder |
| 3a' / 3a | **`audio_output_start()` returns false** (rev 7; formerly two rows — SD_MODE could not be driven, or `HAL_Audio_Init()` failed). A board with **no** SD_MODE (the ES3C40P rig) is the third cause: no audio output path this backend can drive, so the start fails `HAL_ERR_DEV` and I2S is never touched (since rev 9 that board selects `PDL_AUDIO_BACKEND_NONE`, whose `output_start()` is the honest stub in `hal_audio_none.c`) | HAL_INIT | 0 | `EVENT_AUDIO_ERROR`, skip playback, remain idle | **NO stop** (the output never started; the driver already released the amplifier on an init failure); the decoder WAS acquired, so `MP3FreeDecoder()` runs |
| 3b | `audio_play_pcm()` returns false (I2S write timeout / DMA stall) | HAL_WRITE | 1 if a buffer had already been written, else 0 | `EVENT_AUDIO_ERROR` + abort | deinit + free decoder |

Rules that survive refactoring:
- **`audio_output_stop()` is called if and only if `audio_output_start()` succeeded** (rev 7), and always on the `svc_audio` task before returning to idle (§4.5, §5-I2). The tempting bug — deinit on a *failed* init — is explicitly forbidden, and `HAL_Audio_OutputStart()` upholds it: it unwinds the amplifier itself instead of leaving it on for a stop that must not run.
- **The amplifier is disabled if and only if this playback enabled it** (rev 5). Inside the driver: `amp_release()` disables iff it enabled (`s_amp_enabled`). Every class 2x / 3b path runs silence flush -> `audio_output_stop()` (amp off, then the clocks) -> free decoder; the failed start frees the decoder only.
- Class 2 and 3b: **no retry, no second file, no user toast.** Log ERROR, publish, abort, deinit, idle.
- Class 1 emits no event; classes 2/3 always emit `EVENT_AUDIO_ERROR` with the stage/partial above.
- **`partial` (exact meaning, rev 3):** `1` if and only if **at least one PCM
  buffer was successfully written to the I2S channel** before the failure,
  otherwise `0`. A failure on the very first `audio_play_pcm()` therefore
  reports `partial = 0` even though `EVENT_AUDIO_STARTED` was already
  published. This is the only definition; the table's `1`s are the normal
  cases, not an exception to it.
- **`fread()` refinement (rev 3):** a regular file ends with `fread() == 0`
  and `feof()` set — that is a normal completion, not class 2b. Class 2b is
  `ferror()` (or a short read that the FATFS layer reports as an error). The
  original "fread() returns 0 mid-playback" wording could not distinguish the
  two, and treating every EOF as an error would fail every adhan.


### 3.3 Decoder (rev 4 — libhelix, fixed point)

**Dependency:** `chmorgan/esp-libhelix-mp3` ^1.0.3, declared in
`components/svc_audio/idf_component.yml` and fulfilled by the ESP component
manager into `managed_components/` (git-ignored; `dependencies.lock` is
committed so the resolution is reproducible). The packaging is Apache-2.0; the
decoder sources it wraps (upstream `libhelix-mp3`, under `pub/` and `real/`)
carry RPSL 1.0 / RCSL 1.0 headers, portions Copyright (c) 1995-2002
RealNetworks. Nothing is relicensed and nothing is vendored here — both licence
facts are recorded for review before ship.

**Real API** (read from the component's `pub/mp3dec.h`, not from memory):

```c
#define MAINBUF_SIZE 1940   /* 511 B reservoir + 1428 slots, rounded to 1940 */
#define MAX_NGRAN    2      /* granules per frame                            */
#define MAX_NCHAN    2      /* channels                                      */
#define MAX_NSAMP    576    /* samples per channel, per granule              */

typedef void *HMP3Decoder;  /* opaque; state is inside, on the heap */

HMP3Decoder MP3InitDecoder(void);
void        MP3FreeDecoder(HMP3Decoder hMP3Decoder);
int         MP3Decode(HMP3Decoder hMP3Decoder, unsigned char **inbuf,
                      int *bytesLeft, short *outbuf, int useSize);
void        MP3GetLastFrameInfo(HMP3Decoder hMP3Decoder, MP3FrameInfo *info);
int         MP3FindSyncWord(unsigned char *buf, int nBytes);

enum {                          /* raw return values of MP3Decode() */
    ERR_MP3_NONE                 =     0,
    ERR_MP3_INDATA_UNDERFLOW     =    -1,
    ERR_MP3_MAINDATA_UNDERFLOW   =    -2,
    ERR_MP3_FREE_BITRATE_SYNC    =    -3,
    ERR_MP3_OUT_OF_MEMORY        =    -4,
    ERR_MP3_NULL_POINTER         =    -5,
    ERR_MP3_INVALID_FRAMEHEADER  =    -6,
    ERR_MP3_INVALID_SIDEINFO     =    -7,
    ERR_MP3_INVALID_SCALEFACT    =    -8,
    ERR_MP3_INVALID_HUFFCODES    =    -9,
    ERR_MP3_INVALID_DEQUANTIZE   =   -10,
    ERR_MP3_INVALID_IMDCT        =   -11,
    ERR_MP3_INVALID_SUBBAND      =   -12,
    ERR_UNKNOWN                  = -9999,
};
```

`MP3Decode()` consumes input by advancing `*inbuf` and decrementing
`*bytesLeft` — the frame length is `avail - *bytesLeft` afterwards. `useSize = 0`
tells it the output buffer is the full `MAX_NSAMP * MAX_NGRAN * MAX_NCHAN`
shorts (2304 shorts / 4608 B). `MP3FrameInfo` reports `bitrate`, `nChans`,
`samprate`, `bitsPerSample`, `outputSamps` (interleaved total), `layer`,
`version`.

**Non-const, `int` counts (rev 4 correction).** Those are the **pinned 1.0.3**
signatures. Upstream master has since changed them to `const unsigned char **`
and `size_t *`, and the two forms are *not* interchangeable — passing one where
the other is declared is an incompatible-pointer error under this project's
`-Werror`. Consequence for `svc_audio.c`: the read buffer is `uint8_t *` (never
`const`), the byte counter is `int` (never `size_t`), `MP3FindSyncWord()` also
takes a non-const buffer, and a `_Static_assert` pins the read chunk inside
`int` range. Copy the signature from the **fetched** header, never from memory
or from upstream master.

**Decode seam:** every libhelix symbol in `svc_audio.c` lives in three static
helpers — `dec_open()` (`MP3InitDecoder`), `dec_frame()` (`MP3FindSyncWord` +
`MP3Decode` + `MP3GetLastFrameInfo`, one frame) and `dec_close()`
(`MP3FreeDecoder`). No public API, HAL or HIL change.

**Buffers (all heap):**

| Item | Value | Where it lives |
|---|---|---|
| Compressed read buffer | 8192 B | resident decode context |
| `AUDIO_MIN_DECODE_BYTES` | `MAINBUF_SIZE` = 1940 B | must be queued before a decode, unless the file has ended |
| PCM output | 2304 shorts = 4608 B | resident decode context |
| Mono downmix | 1152 shorts = 2304 B | resident decode context |
| Decoder state | allocated inside `MP3InitDecoder()`, logged as a heap delta | per playback, freed with `MP3FreeDecoder()` |

Nothing large is on the task stack, which is why it is **6 KB** (§7 asks for a
measured high-water). The decoder object is created per playback, so no bit
reservoir, free-format bitrate or Huffman state survives into the next adhan;
the buffers stay resident so a 15 KB malloc/free cycle never runs at adhan time.

**Chunked reading:** `memmove` the unconsumed residual (which libhelix reports
by advancing the pointer) to the front of the buffer and top it up with
`fread()`, keeping at least `AUDIO_MIN_DECODE_BYTES` available before each
`MP3Decode()` call. Near EOF the rule is relaxed so a complete final frame still
plays; a tail that is not a complete frame is logged and ignored, not an error.

**Sync / ID3 recovery:** `MP3FindSyncWord()` runs before every decode, per the
component README. ID3 data routinely contains `0xFF 0xFB`; a false sync there
makes `MP3Decode()` return an error rather than the frame, so the loop skips to
the next real sync word and retries instead of treating the tag as end of stream
or as a fatal error. With no sync in the window, all but the last 3 bytes are
discarded (a sync word can straddle the read boundary).

**Underflow is not failure:** `ERR_MP3_INDATA_UNDERFLOW`,
`ERR_MP3_MAINDATA_UNDERFLOW` (normal while the bit reservoir fills over the
first frames) and `ERR_MP3_FREE_BITRATE_SYNC` all mean "supply more data".

**Bounded recovery (mandatory, AM6).** libhelix is known to report zero decoded
samples indefinitely on damaged input, which would hang the audio task. Two
counters, either of which aborts as class 2c: **8 consecutive non-productive
decode attempts** (nothing consumed) and **64 KB scanned without producing a
frame**. A successful frame resets both. A byte-skip that makes progress resets
the stall counter but keeps counting against the byte budget, so an ID3 tag is
skipped while a stream that never yields a frame still terminates -- but only
up to that budget: a tag **larger than 64 KB** (an embedded cover image is the
usual cause) is class 2c, not skipped. The fix is on the asset (re-save it
without large embedded art) until a follow-up parses the `ID3` header and
`fseek()`s past it (§10).

**Instrumentation:** free heap before/after `MP3InitDecoder()` (the delta is
the decoder's real cost), per-frame decode time via `esp_timer_get_time()` with
mean and max logged at the end of playback, and the stack high-water after each
playback. Budget: 44100 / 1152 = ~38.3 frames/s, so ~26 ms is available per
frame.

## 4. Task & lifecycle model

### 4.1 Single owner, subscription, lazy I2S

One `svc_audio` task (`"svc_audio"`, 6 KB stack, `tskIDLE_PRIORITY + 3`, core
0). It subscribes with `event_bus_subscribe(q, EVENT_PRAYER_TIME_REACHED)` to a
queue **it owns** (length 4); it never drains the kernel queue (M2).

**Exact ordering per request (rev 4 — §3.2's failure table depends on it):**

1. `svc_config_get()` -> `adhan_mode` (live) + `adhan_volume` (sampled once).
   OFF, or an unusable snapshot, returns here: **no I2S, no event**.
2. `fopen("/storage/adhan.mp3")` — class 1 on failure: nothing acquired, no
   event.
3. Resident decode buffers (first adhan only), then `MP3InitDecoder()` —
   classes 2a' / 1b. Nothing I2S-related has happened, so a failure here needs
   no deinit.
4. **`audio_output_start()` (rev 7; rev 5 wrote this as `audio_amp_set_enabled(true)`
   then `audio_init()`)** — amplifier out of shutdown, and only then the I2S
   clocks. SD_MODE is GPIO2 on the final PCB, driven THROUGH R27 (56K 1%) into
   R15 (10 kR) to GND on the amp side of R27 (R21 DNP): GPIO2 high = 0.46V typ
   = (L/2 + R/2) summed mono, low = shutdown. The enable blocks for the
   >= 10 ms tON guard, so the amplifier is fully out of shutdown before the
   first sample — which is why the order lives in `HAL_Audio_OutputStart()`, not
   here.
   Class **3a' / 3a** on failure: no output was started (the driver already
   released the amplifier), so there is nothing to stop; the decoder is freed.
   Since rev 9 the ES3C40P rig selects `PDL_AUDIO_BACKEND_NONE`
   (`hal_audio_none.c`), so the start fails there on that backend's honest stub
   with I2S untouched and no amplifier owned by firmware.
5. **Volume (rev 6 — step 6b in `svc_audio.c`):** `audio_set_volume(volume)` is
   called once, right after the output is up and before the first decode. A
   `false` return is **not** a failure class: it means this board has no
   amplifier strap to derive a ceiling from (the ES3C40P rig), so the samples
   pass through untouched and the only trace is a DEBUG line.
6. First decode and the `samprate == 44100` check: classes 2a / 2a''. From this
   point `audio_output_stop()` and the decoder free are mandatory on every exit.
7. `EVENT_AUDIO_STARTED`, then the decode/write loop.
8. Silence flush, then `audio_output_stop()` (amplifier into shutdown, then
   the channel down -- `audio_deinit()` when rev 5 was written) on this task,
   then `MP3FreeDecoder()`, then `fclose()`.
9. `EVENT_AUDIO_COMPLETED` on a normal end (an error path published
   `EVENT_AUDIO_ERROR` at the failing step, before this shutdown sequence).

**Boot change (rev 3):** `HAL_Init()` used to call `HAL_Audio_Init()`, which
left an enabled I2S channel idle for the whole uptime — exactly what this
invariant forbids. That call is removed from
`chronolink_hal/src/hal_init.c`, so `"MAX98357A I2S ready"` now appears at the
first adhan and `"deinitialized"` after it. Nothing else in the boot path
depended on audio being up; `docs/boot.md` is updated in the same PR.

**Call path (rev 3, extended rev 5, rev 6, rev 7 and rev 10):** the service calls
`audio_output_start()`, `audio_set_volume()` (once per playback),
`audio_play_pcm()` (per decoded buffer — the volume rides on this call since
rev 10; there is no separate apply step) and
`audio_output_stop()` from the HIL adapter
(`components/hil/audio_api.c`), not `HAL_Audio_*` directly, per
`docs/Architecture.md` §2 rule 2 and `.clinerules`
("services use HIL, not HAL"). The HIL is a `bool`-returning pass-through, so
no I2S knowledge leaks above layer 3 and the ownership property is unchanged:
`audio_api.c` is the only HAL-level init/deinit caller in a shipping build
(the `CONFIG_AUDIO_TEST_ENABLE`-gated dev harness calls the HAL directly, and
that option is off in `sdkconfig.single_mcu`). The earlier wording here named
`HAL_Audio_Init()`/`HAL_Audio_Deinit()` for the service side; the tree says
HIL, and the tree wins. **Rev 6** took the same route for volume: the
multiplier and the per-sample multiply (`AUDIO_VOLUME_MAX_Q15`,
`HAL_Audio_ApplyVolume()`) live in `hal_audio_max98357a.c`, reached through
`audio_set_volume()` / `audio_apply_volume()`; `svc_audio` holds no Q15
constant and scales no sample. *(Rev 10 folded that per-frame multiply into
`HAL_Audio_Play()`: `audio_apply_volume()` and the `apply_volume` verb are
gone, `audio_play_pcm()` carries the volume — and refuses to write when the
volume step fails, rather than emitting the samples unscaled.)*

**I2S slot report (AM3 — read-and-report; wrong-target read corrected, no code
change).** `HAL_Audio_Init()` configures the channel with
`I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
I2S_SLOT_MODE_MONO)`, and `slot_mask` is never written explicitly in
`hal_audio_max98357a.c`. The rev-5 report quoted that macro's ternary
(`I2S_SLOT_MODE_MONO ? I2S_STD_SLOT_LEFT : I2S_STD_SLOT_BOTH`) and concluded
"**LEFT slot only**". **That ternary is the ESP32 / ESP32-S2 branch.** The
header is target-guarded: `esp_driver_i2s/include/driver/i2s_std.h` has
`#if CONFIG_IDF_TARGET_ESP32` (line 25), `#elif CONFIG_IDF_TARGET_ESP32S2`
(line 81) and `#else` (line 134); ESP32-S3 takes the `#else` arm, whose
`slot_mask` is `I2S_STD_SLOT_BOTH` (line 144). The driver then takes the
copy-mono path — `esp_hal_i2s/i2s_hal.c:164`
`bool is_copy_mono = slot_cfg->slot_mode == I2S_SLOT_MODE_MONO &&
slot_cfg->std.slot_mask == I2S_STD_SLOT_BOTH;`, line 165
`i2s_ll_tx_enable_mono_mode(hal->dev, is_copy_mono);` — and on S3
(`esp_hal_i2s/esp32s3/include/hal/i2s_ll.h`, `i2s_ll_tx_enable_mono_mode`) that
sets `hw->tx_conf.tx_mono = mono_ena; hw->tx_conf.tx_chan_equal = mono_ena;`
("MONO in software means two channel share same data"). **The S3 TX peripheral
therefore DUPLICATES the mono sample into both slots.** This was a wrong-target
read of the IDF header, not a behaviour change: no firmware line moved, and
"left slot or both" was always the requirement, so the build stays compliant.
`svc_audio` writes one 16-bit sample per frame (`svc_audio.c:631-636`,
`audio_play_pcm(dst, n_samples)` at 662); the duplication is the peripheral's.

Two consequences: (1) both slots carry the same sample, so the amplifier's
summed mode reproduces it at **full level** — the ~6 dB loss recorded in rev 5
does not exist as built; (2) the amplifier mode is **(L/2 + R/2)**, selected
for B0 < V(SD_MODE) < B1 (datasheet Table 5); SD_MODE high is not the summed
mode at all — V > B2 is LEFT. The root cause of that earlier misreading is
Figure 19's asterisk: "high" there means high **through RLARGE**, which is
exactly what R27/R15 produce at 0.46V typ.

### 4.2 Duplicate events

A second adhan request while playback is active is **logged and dropped**
before any stop decision. No pre-emption in v1.

**Mechanism (rev 3):** the task is blocked inside the playback for the whole
adhan, so it cannot observe a duplicate while it is busy. The kernel dispatcher
keeps forwarding copies into the owned queue (length 4) instead. Deterministic
handling: **after playback ends and deinit completes**, the task drains its own
queue non-blocking and logs + drops every accumulated request, then resumes the
blocking wait. A queued stale adhan is therefore **never** played (playing one
would start a second adhan minutes late). Draining happens after every handled
event, which is the same thing at idle and is the only time it matters.

### 4.3 Insertion point, rollback rationale, and return semantics (H2)
Start `svc_audio` **after `svc_http_start()` on its success path, before `svc_scheduler_init()`** — so the first `EVENT_PRAYER_TIME_REACHED` of the day already has a subscriber.
> `svc_http_start()` failure already triggers rollback-reboot (CR #3 fix in `main.c`), so the failure path never reaches `svc_audio_start()`. `svc_audio` therefore needs no rollback-gate logic of its own.

**Return contract:** `svc_audio_start()` returns `ESP_OK` on successful task creation. Missing file, missing config, and decoder-allocation failure are handled at **playback** time (§3.2) and do **not** fail start. The service is **non-fatal**: if `svc_audio_start()` returns error, `main.c` logs and continues, exactly as for `svc_scheduler_start()`. The rollback gate exists only for services whose absence breaks recovery (CR #3's `http_err` check); `svc_audio` is not one of them.

### 4.4 Factory reset during playback
Factory reset reboots the device, resetting the I2S peripheral. No explicit stop required (D4).

### 4.5 I2S lifecycle discipline (B2)
Deinit runs **only** when a prior init succeeded, on the `svc_audio` task, before returning to idle — and only after the open → init → first-decode ordering of §4.1 has placed the failure in the right class. On init failure (3a) the service publishes `EVENT_AUDIO_ERROR` and stays idle **without** deinit. This is the concrete guard against the well-meaning "deinit on failed init" bug.

The ordering is what makes the rule checkable: 3a (and 3a', rev 5) are the only
return paths that have not passed the output start (`audio_init()` at rev 5;
`audio_output_start()` since rev 7, the HIL wrapper removed 2026-12-23), and they are the only ones
that skip deinit. Every path after step 5 of §4.1 deinits exactly once, on that
task, before the next `xQueueReceive()`.

**Three pairs, two of them inside one driver call (rev 7).** Each resource is
acquired per playback and released if and only if it was acquired, on the
`svc_audio` task, before idle:

| Resource | Acquire | Release | Failure that skips the release |
|---|---|---|---|
| decoder | `MP3InitDecoder()` non-NULL | `MP3FreeDecoder()` | allocation failure — nothing acquired |
| amplifier | `HAL_Audio_AmpSetEnabled(true)` inside `audio_output_start()` | `amp_release()` inside `audio_output_stop()` | start failed — unwound by the driver, not leaked |
| I2S | `HAL_Audio_Init()` inside `audio_output_start()` | `HAL_Audio_Deinit()` inside `audio_output_stop()` | start failed — init never ran, no stop |

The service holds one pair for the output (`audio_output_start()` /
`audio_output_stop()`) and one for the decoder; the amplifier's own pair lives
inside the driver, which is why a failed start frees the decoder only and needs
no stop, and why a decoder-allocation failure frees nothing and never turns the
amplifier on. The amplifier is still its own resource because SD_MODE is GPIO2
(final PCB,
driven through R27 56K 1% into R15 10 kR to GND on the amp side of R27, R21
DNP; high = 0.46V typ = (L/2 + R/2) summed mono, low = shutdown): leaving it
enabled burns 340-400 uA standby instead of 0.6 uA,
and a live output stage would mask an I2S fault behind silence that "looks
fine". The HAL keeps the matching `s_amp_enabled` flag and its `Deinit()`
releases the amplifier iff it enabled it, so the invariant survives a caller
that never uses the amp API.

**Silence flush before deinit (AMEND-2).** Before the teardown (`audio_deinit()` at rev 5, the HIL wrapper removed 2026-12-23; `audio_output_stop()` since rev 7),
`silence_flush()` writes at least two full HAL DMA chunks of digital zeros
(`AUDIO_SILENCE_CHUNK` = 1024 samples, `AUDIO_SILENCE_CHUNKS` = 2, i.e. >= 2048
samples) through `audio_play_pcm()`. The MAX98357A datasheet recommends ramping
SDIN to zero before power-down; this is the v1 click/pop mitigation, and it is
also why the deinit-order hazard in §7 is tolerable (the amplifier's own
suppression is sequencing-independent — §7.1 f). A failed flush write is
logged and does not stop the shutdown.

**Then the amplifier, then the clocks (rev 5; owned by the driver since rev 7).**
The shutdown order is silence flush -> `audio_output_stop()` (SD_MODE low, then
the channel down -- `audio_deinit()` when rev 5 was written). Driving SD_MODE low
while the clocks are still running and SDIN is already zero is the datasheet's
ramp-down order, and it is what actually silences the device now that SD_MODE is
under firmware control: 0.6 uA shutdown instead of 340-400 uA standby. A failed
disable is logged, not swallowed: the HAL keeps `s_amp_enabled` set and its own
`HAL_Audio_Deinit()` retries the release on the next line.

### 4.6 Manual (bench) trigger -- `svc_audio_play_asset()`

A second entrance into the same playback body exists for bench work:
`esp_err_t svc_audio_play_asset(const char *path)` (`svc_audio.h`). It is the
**trigger seam only** -- the caller names the asset -- so it does **not**
introduce per-prayer asset selection (§1.2 still blocks that) and the scheduler
path keeps playing `/storage/adhan.mp3` alone. When per-prayer files land, the
prayer-id -> path resolution belongs in `handle_event()`, the one place that
still holds both a prayer id and an asset path.

- **One body, two callers.** The sequence of §4.1 lives in
  `playback_run(const playback_request_t *)` (`asset_path`, `prayer_id`,
  `scheduled_epoch`, `manual`), reached through `play_asset()`, which owns the
  `s_playing` flag and clears it on **every** early return. `handle_event()`
  (scheduler) and `audio_task()` (bench) both call it, so the two cannot drift.
- **Posting, not playing.** The API copies the path into a one-slot
  `s_manual_queue`; `audio_task()` drains it and runs the playback **on that
  task**, so §5-I2 is not weakened by the new entrance: the caller's task never
  decodes and never touches I2S. The task's wait on `s_queue` is bounded for
  this reason only (`AUDIO_IDLE_POLL_MS` = 100 ms, 10 wakeups/s at idle, none
  during a playback); `s_queue` still carries `event_t` items from
  `event_bus_subscribe()` and nothing else.
- **Refusals.** `ESP_ERR_INVALID_ARG` for a NULL or empty path, and for one
  longer than `SVC_AUDIO_PATH_MAX` - 1 (refused, never truncated -- a truncated
  path is a different file). `ESP_ERR_INVALID_STATE` while a playback is
  active, while a request is already queued, or before `svc_audio_start()`: the
  playback in flight is left alone, because v1 has no pre-emption (§1.2, §4.2).
  `ESP_OK` means **queued**, not played -- the events and the log lines report
  the outcome.
- **`adhan_mode` OFF does not silence a manual trigger** (`manual` = true): OFF
  is a scheduling policy and is also what a fresh `svc_config` starts with, so
  honouring it would make the bench command a no-op out of the box. The
  configured `adhan_volume` is still used and the run is FULL. A manual playback
  publishes `EVENT_AUDIO_STARTED` / `_COMPLETED` (or `_ERROR`) with
  `prayer_id = SVC_AUDIO_PRAYER_MANUAL` (0xFF) and `scheduled_epoch = 0`; a
  missing asset is still class 1 (log + skip, no event). The log lines name it
  `Manual` through `prayer_name()`.
- **Who uses it:** `audio_test`'s console commands `play_adhan` and `play_fajr`
  (`CONFIG_AUDIO_TEST_ENABLE` builds only), with the bench literals
  `/storage/adhan.mp3` and `/storage/fajr.mp3`. Those literals are replaced by
  `svc_audio`'s own constants when per-prayer selection lands.

## 5. Invariants that must survive refactoring
## 5. Invariants that must survive refactoring

**I1 — `adhan_mode` is read on every playback, from live `svc_config`, never cached at service start.**
A mosque flipping OFF→FULL mid-day must hear the next adhan. Same "read fresh" family as `adhan_volume`, but the failure mode differs (silent vs too-loud), so it is stated separately and must not be merged into a cached snapshot.

**I2 — I2S is initialised lazily on `svc_audio`'s own task at the moment playback is requested, and deinitialised on that same task after `audio_play_pcm()` returns. No other task may drive the audio lifecycle.**
This makes the Play-vs-Stop/Deinit race unreachable. It must not be "simplified" by hoisting init into `svc_audio_start()` or into `HAL_Init()`.
*Wording reconciliation (confirmed correct in round 2):* the earlier "init inside `svc_audio_start()` only when playback is requested" phrasing is withdrawn as self-contradictory; I2 as written here is the authoritative intent.
*Rev 3:* the calls themselves go through the HIL audio adapter (§4.1 "Call
path"), so "may call `HAL_Audio_Init()`" is satisfied by exactly one non-dev
caller (`components/hil/audio_api.c`, via the backend's `output_start()` since
rev 9) reached from this task.


## 6. Rejected alternatives

| Alternative | Why rejected |
|---|---|
| 22.05 kHz asset + resample to 44.1 | Storage already solved by compression; adds interface + interpolation + artifacts for unneeded margin (D2). |
| Dedicated short asset | Two assets/paths/caps; truncation simpler; cosmetic degradation acceptable (§3.1). |
| `audio_stop()` in HIL now | Dead code; defer to jamat-alert PR (D4). |
| Upload size cap in v1 | Endpoint absent; note added (§1.3, D5). |
| Hoist I2S init to service start | Reopens the race I2 closes (§5). |
| Cache `adhan_mode`/`adhan_volume` at start | Stale config; violates I1 and the volume sibling rule. |
| Deinit on failed init | Nothing to deinit; explicitly forbidden (§3.2 3a, §4.5). |
| Real-time volume re-read in decode loop | Adds a race for no benefit; volume sampled once (H3). |
| Keep `HAL_Audio_Init()` inside `HAL_Init()` (rev 3) | It was there, and it left an enabled I2S channel idle for the whole uptime — the exact state I2 forbids, with the deinit race reachable from any task. Removed from `chronolink_hal/src/hal_init.c`. |
| `svc_audio` calling `HAL_Audio_*` directly (rev 3) | Violates `docs/Architecture.md` §2 rule 2 and `.clinerules` ("services use HIL, not HAL"); the HIL adapter already exists. The service calls `audio_init` / `audio_play_pcm` / `audio_deinit`. |
| Resample a non-44.1 kHz asset (rev 3) | D2 already rejects resampling; a wrong-rate asset is a decode failure (2a''/2c) with a clear log instead of silent pitch shift. |
| `minimp3` (rev 3, replaced in rev 4) | Float core, no Xtensa SIMD, and ~16.3 KB of caller-stack scratch that forced a 24 KB task stack. Replaced by the fixed-point `chmorgan/esp-libhelix-mp3` (§3.3). |
| `minimp3_ex.h` / `mp3dec_ex_read()` (rev 3) | The `ex` layer brings file handling and a second buffer model into a component that only needs frame-at-a-time decoding; 8 KB of manual chunk bookkeeping is smaller and keeps all allocation visible in `svc_audio`. |

## 7. Memory & task budget (verification, not estimate)

**Status: pending build — to be filled after flash.** Nothing in this section
is a measurement yet; the numbers below are what the code *asks for*, not what
the device reported.

| Item | Asked for by the code | Measured on hardware |
|---|---|---|
| Decoder state (allocated inside `MP3InitDecoder()`) | heap delta, logged as `decoder opened: free heap A -> B (delta N bytes)` — replaces the old `sizeof(mp3dec_t)` row, because libhelix's state is opaque | *pending build — to be filled after flash* |
| Decode buffers (`audio_decode_ctx_t`) | 8192 B read + 4608 B PCM + 2304 B mono = **15104 B**, logged as `decode buffers: ... free heap A -> B` on the first adhan | *pending build — to be filled after flash* |
| Task stack | **6144 B** requested; no decoder scratch on this stack (design AMEND-5) | *pending build — to be filled after flash* — read `stack high-water: N bytes free of 6144` after the first playback and trim only if it shows real headroom |
| Per-frame decode cost | mean and max logged at the end of every playback (`mean N us, max N us`); the real-time budget is 44100 / 1152 = ~38.3 frames/s, i.e. **~26000 us per frame** | *pending build — to be filled after flash* |
| Free heap at playback start | logged as `free_heap=` on every `%s adhan:` line | *pending build — to be filled after flash*; the ~130 KB target is confirmed or refuted here |

Fill this table from the serial log of the first successful adhan, not from a
recollection, then delete this paragraph.

### 7.1 Hardware notes (AM4)

**(a) Shutdown order — do not remove LRCLK while BCLK is present.** A
preference rule at our clock rate (see (f)), kept as the conservative order.
The HAL's
`HAL_Audio_Deinit()` disables and deletes the I2S channel, which stops both
clocks together. Since rev 5 the order is: silence flush (§4.5) so SDIN is
already zero, then `audio_output_stop()` puts the amplifier in shutdown
(`amp_release()` -> SD_MODE low) while the clocks are still running, then the
channel delete — the order `HAL_Audio_OutputStop()` enforces since rev 7. The
architect amendment also cites 100 K pull-downs **R24/R25 on I2S_BCLK /
I2S_LRCK** — those designators do not appear anywhere in this repository, so
treat them as **unverified** until checked against the schematic. What the tree
documents (`components/chronolink_hal/include/pdl_pins.h`, `pdl_pins_v4.h`) is
GPIO2 driving SD_MODE through R27 (56K 1%), with **R15 (10 kR) on the SD_MODE
node to GND, on the amplifier side of R27** (R21 DNP): GPIO2 high = 0.46V typ
= (L/2 + R/2) summed mono, GPIO2 low = shutdown, which is why shutdown is the
power-on default when GPIO2 is not driven. SD_MODE gating — deferred to the
jamat-alert PR in rev 4 — is implemented in rev 5.

**(b) MAX98357A tON is 7–7.5 ms (datasheet EC table).** SD_MODE gating
therefore waits **at least 10 ms** after releasing shutdown before the first
sample: before that the amplifier is not fully out of shutdown and the adhan's
attack is truncated. Implemented as
`HAL_AUDIO_AMP_TON_GUARD_MS` inside `HAL_Audio_AmpSetEnabled(true)`, i.e. the
wait happens before any channel exists and is paid once per playback (the call
is idempotent, so `HAL_Audio_Init()`'s internal enable does not add a second
wait). Since rev 7 the sequence that applies it is `HAL_Audio_OutputStart()` —
amplifier enable, then `HAL_Audio_Init()` — so no caller can put a sample in
front of an amplifier that is still waking up. The wait is our choice, not a
hard datasheet sequencing rule: at our BCLK (1.4112 MHz) the datasheet's
click-and-pop section says clock/SD_MODE sequencing does not affect
click-and-pop, and "clocks must not precede enable" belongs to the 256 kHz BCLK
mode, which this build does not use.

**(c) BCLK stop puts the amp into automatic standby** with high-Z outputs, so
there is no idle hiss by construction — a property of the lazy init/deinit
design, not an accident. Rev 5 goes one step further: after the silence flush
`svc_audio` drives SD_MODE low, so the idle state is **shutdown (0.6 uA)**
rather than standby (340–400 uA). The amplifier's state is therefore explicit
in firmware, not dependent on the clock-stop behaviour, and the two mechanisms
reinforce each other instead of one substituting for the other.

**(d) Module.** The V4 PCB carries exactly one module, **ESP32-S3-WROOM-1-N16R8**
(LCSC C2913202, 16 MB flash + 8 MB octal PSRAM); there is no second variant.
PSRAM was off when this design was written (deliberate deferral,
`docs/hardware.md` §1.1); since 2026-12-17 LVGL migration Phase 0 enables the
heap in `sdkconfig.defaults` (`docs/LVGL_MIGRATION_PLAN.md`). The audio path
still stays in internal RAM -- where it already is -- because `MALLOC_CAP_DMA`
is never served from PSRAM and moving it would be a phase of its own with a
bench run (`docs/hardware.md` §1.1).

**(e) SD_MODE strap — RESOLVED in rev 5: the amplifier is under firmware
control.** AMEND-4 was right: **R15 (10 kR) is fitted on the SD_MODE node to
GND, R21 is DNP, and an ESP32-S3 GPIO drives the MAX98357A SD_MODE pin through
R27 (56K 1%)** — R27 : (R15 || internal R_PD ~100k) puts 0.46V typ on the pin
for GPIO2 high, the (L/2 + R/2) summed-mono window; GPIO2 low is shutdown. R15
sits on the amplifier side of R27 — on the GPIO side the node would be held
only by R_PD and 3.3V x 100/(56+100) = 2.12V is the left-channel strap. The
rev-4 tree (JP2 1-2 bridged, R21 0R to +3V3, `PDL_PIN_AUDIO_SD_MODE = -1`)
described an earlier
board revision and has been corrected in every pin source in the same change:
`pdl_pins.h` (now `2`), `pdl_board_esp32.c` (GPIO2 configured as an output and
driven LOW in `pdl_board_init()`), `hal_audio_max98357a.c`, `hal_audio.h`,
`audio_api.h`, `audio_test.*`, `main/Kconfig.projbuild`, `docs/hal.md`,
`docs/hardware.md` and `docs/STATUS.md`.

**Pin number superseded by the final PCB.** Rev 5 recorded SD_MODE on IO1.
The final V4 PCB moved it to **IO2**; IO1 now drives the WS2812B night lamp
(`PDL_PIN_WS2812B_DIN`, series R26 100 R), and IO3/IO5 are the FT6336U touch
reset/interrupt (`PDL_PIN_TOUCH_RST` / `PDL_PIN_TOUCH_INT`). The electrical
story — R15 pull-down on the amp side of R27, R21 DNP, firmware gating,
>= 10 ms tON guard — is unchanged; only the GPIO number moved, and
`pdl_pins.h` is the reference.

Consequences, now implemented rather than planned:

- `pdl_board_init()` drives GPIO2 LOW, so the amplifier is in shutdown (0.6 uA,
  high-Z outputs) from the first firmware instruction: a boot cannot click, and
  a silent boot no longer depends on R15 alone.
- `HAL_Audio_AmpSetEnabled()` is the only writer of the pin after board init.
  `HAL_Audio_Init()` enables the amplifier implicitly (an I2S channel with the
  amplifier in shutdown is silence), and `HAL_Audio_Deinit()` releases it if and
  only if this driver enabled it — on both of its exit paths, including the idle
  one, so a failed init cannot leave the amplifier running.
- The >= 10 ms tON guard lives inside the enable call (see b), so no sample
  reaches the amplifier before it is fully out of shutdown: the adhan's attack
  is intact.
- The remaining failure mode is reported, not silent: if the GPIO cannot be
  driven, `HAL_Audio_AmpSetEnabled()` returns `HAL_ERR_DEV`,
  `HAL_Audio_OutputStart()` fails the start, `svc_audio` publishes
  `EVENT_AUDIO_ERROR` (stage=HAL_INIT, class 3a'/3a) and skips the playback
  rather than playing into a shutdown amplifier. A silent adhan with a clean log
  can no longer be mistaken for a decoder fault. Since rev 9 the ES3C40P rig
  selects `PDL_AUDIO_BACKEND_NONE`, so the start fails there on that backend's
  honest stub with I2S untouched and the adhan is skipped.

**Level consequence (corrected — conditional).** GPIO2 high through the R27/R15
divider puts 0.46V typ on SD_MODE, which is the amplifier's **(L/2 + R/2)**
summed mode (datasheet Table 5; R21 DNP) — not "SD_MODE high = (L+R)/2", which
was a misreading of Figure 19's asterisk ("high" = high **through RLARGE**).
As built the S3 TX peripheral duplicates the mono sample into **both** slots
(AM3, §4.1), so the output is at full level and there is **no** 6 dB loss today.
**Conditional:** if `slot_mask` is ever set explicitly to a single slot, summed
mode then costs 6 dB (one half of the sum would be empty) and the §3.1 ceiling
would have to be recomputed. It does not apply to the current build.

**(f) Click/pop figures (AM4).** The MAX98357A's own click/pop suppression is
quoted at **KCP -66 dBV** and **-72 dBV** for the two shutdown cases, and it is
**sequencing-independent**: the figure holds whether the clocks stop together or
the data stream stops first. That is why (a)'s "never remove LRCLK while BCLK is
present" is a preference rule rather than a corruption risk, and why the AMEND-2
silence flush (§4.5) is belt-and-braces on top of the amplifier's own suppression
rather than the only mitigation. *The KCP figures are as cited in AM4; they have
not been re-verified against the datasheet in this repository.*

## 8. Verification checklist

Build:
- [ ] Decoder heap delta and decode-buffer size measured and written into §7.
- [ ] Per-frame decode mean/max written into §7 (budget ~26000 us/frame).
- [ ] libhelix resolves through `idf_component.yml` and `dependencies.lock` records the 1.0.3 line.
- [ ] The vendored decoder directory is gone: `git ls-files components` lists no
      `minimp3` directory (git history keeps it).
- [ ] `svc_audio` task stack high-water recorded.
- [ ] Enumerators 98/99/100 present, no collision; nothing in 112+ used by `svc_audio`.
- [ ] **Payload size check:** `_Static_assert(sizeof(payload) <= sizeof(event_t.data))` for **each of the two** audio payloads, plus the exact-size asserts (`== 16`, `== 8`); build passes. (Rev 3: two structs, three events — the earlier "three audio payloads" counted events.)
- [ ] **Two-payload check (rev 3):** `audio_play_payload_t` is shared by `EVENT_AUDIO_STARTED` and `EVENT_AUDIO_COMPLETED`; no third struct exists.
- [ ] `HAL_Init()` logs no `MAX98357A I2S ready` at boot; the line appears at the first adhan.
- [ ] `make -C hal_audio_host_tests test` -> **295 checks, 0 failures** (the real driver compiled three times: shipped 12 dB, 15 dB and SD_MODE strapped to -1, plus the rig's `hal_audio_es8311.c` against a stubbed `espressif/esp_codec_dev` and one V4 selector object; includes the rev-7 output-order checks, the rev-8 helper boundary: V4 `MCLK = I2S_GPIO_UNUSED`, `din` unused, and a direct `hal_audio_i2s_start()` with `mclk_pin = 4` seen as 4, the rev-9 selector-dispatch checks, the rev-10 `play()`-applies-the-volume checks against the seam double's copy of the written samples, and the rev-10 `play()`-refuses-when-the-volume-step-fails checks: error status, zero bytes at the seam, plus the same refusal on a VALID buffer in the SD_MODE-strapped build); CI job `hal-audio-host-tests`.

Hardware:
- [ ] **SD_MODE (GPIO2) level checked FIRST (§7.1 e):** with the device idle
      after boot, GPIO2 reads **low** (amplifier in shutdown, 0.6 uA). During a
      playback it must read **high**: the log shows `SD_MODE GPIO2 high --
      amplifier enabled (waited 10 ms for tON)` before `MAX98357A I2S ready`.
- [ ] **Amplifier back in shutdown afterwards:** the log shows `SD_MODE GPIO2
      low -- amplifier in shutdown` and GPIO2 is 0 V once the playback ends.
- [ ] **tON guard honoured:** the first PCM reaches the amplifier no sooner than
      ~10 ms after GPIO2 goes high (scope SD_MODE + SDIN; the enable call
      blocks for the guard, so no sample can reach the amp inside it and the
      adhan's attack is intact).
- [ ] **No boot click:** power-cycle with the volume up — no pop at reset, with
      or without the SD card inserted.
- [ ] OFF→FULL mid-day: next adhan heard (I1).
- [ ] Volume change mid-day applied at next playback; **no** mid-playback effect (H3).
- [ ] **Volume 100 % is the ceiling, not digital full scale (rev 6):** the log shows `software volume 100 % -> Q15 19074 of ceiling 19074` on the shipped V4 board and the adhan is audible with no clipping. 50 % logs Q15 **9537** and is audibly about 6 dB quieter; 0 % is digital silence (the playback still completes normally).
- [ ] **Clamp above 100 (rev 6):** a stored `adhan_volume` of 255 logs `software volume 100 % -> Q15 19074 of ceiling 19074` -- clamped, never louder.
- [ ] **Rig, no amplifier strap (rev 6; superseded by rev 7; NONE backend since rev 9):** the ES3C40P rig selects `PDL_AUDIO_BACKEND_NONE`, so its `hal_audio_none.c` stubs log one `W` on `output_start()` and return `HAL_ERR_DEV` everywhere else; `audio_output_start()` therefore fails and the adhan is skipped with `EVENT_AUDIO_ERROR` (HAL_INIT), so the rig never reaches step 6b and `audio_set_volume()` logs no volume line at all.
- [ ] SHORT ≤10 s; shorter asset plays whole; 10 s asset SHORT==FULL (M1).
- [ ] Duplicate adhan: log + drop, no stop, no second playback.
- [ ] Mono stream is audible and the I2S slot occupancy matches AM3 as corrected (§4.1: S3 TX duplicates mono into both slots).
- [ ] Silence flush: the last 2048+ samples before deinit are zeros; no click/pop at power-down.
- [ ] `GET /debug/audio?prayer=0` (test env only) starts an adhan without waiting for a prayer time; `prayer=5` and a non-numeric value return 400.
- [ ] Production ELF contains no `debug/audio` string (`strings firmware.elf | findstr debug/audio`).
- [ ] Factory reset during playback: clean reboot, I2S reset, no hang.
- [ ] No idle I2S between playbacks (lazy init/deinit).
- [ ] `svc_http_start()` failure reboots before `svc_audio_start()`.
- [ ] Non-ADHAN `prayer_time_event_t.kind` does not trigger playback (M2).
- [ ] Stereo asset: downmixed to mono and plays (rev 3, §3.1).
- [ ] 48 kHz asset (or any rate ≠ 44.1 kHz): `EVENT_AUDIO_ERROR` with stage=DECODE, partial=0, no resampling, no I2S left initialised (rev 3, §3.2 2a'').
- [ ] `adhan_mode` OFF: no `MAX98357A I2S ready` line at all — the device is never touched.

Forced-failure paths (test hooks / stubs). Trigger them on demand with
`GET /debug/audio?prayer=<0..4>` in an `[env:single_mcu_test]` build — it
publishes a synthetic `EVENT_PRAYER_TIME_REACHED` with
`kind = PRAYER_KIND_ADHAN` (unauthenticated on purpose, closed LAN, absent from
the production image). Nothing else can fire that event on demand: svc_scheduler
gates it to once per prayer per day.
- [ ] **Init-failure:** stub `HAL_Audio_Init()` → `HAL_ERR_DEV`; confirm `EVENT_AUDIO_ERROR` (stage=HAL_INIT, partial=0), **no deinit**, the amplifier shut down again (`SD_MODE GPIO2 low` in the log), service idle.
- [ ] **Amp-failure (3a'):** stub `HAL_Audio_AmpSetEnabled()` → `HAL_ERR_DEV`; confirm `EVENT_AUDIO_ERROR` (stage=HAL_INIT, partial=0), no I2S channel created, decoder freed, service idle.
- [ ] **File-corrupt:** replace `adhan.mp3` with a text file; confirm `EVENT_AUDIO_ERROR` (stage=DECODE, partial=0), no crash, no I2S left initialised.
- [ ] **File-absent (class 1):** remove `adhan.mp3`; confirm a WARN in the log and **no event at all** (`EVENT_AUDIO_ERROR` count unchanged), no I2S init.
- [ ] **Non-fatal start:** force `xTaskCreate` → `pdFAIL` via test hook; confirm boot continues, no rollback gate, clock still runs.

## 9. Line-by-line implementation review rules
1. Read `event_bus.h`, the HIL audio header (`components/hil/include/audio_api.h` — `audio_output_start`, `audio_play_pcm`, `audio_output_stop`, `audio_set_volume`; `audio_init`/`audio_deinit`/`audio_amp_set_enabled` no longer exist, `audio_apply_volume` is gone as of rev 10 because `play()` carries the volume, and `s_stop_requested` lives in the HAL with no trigger -- DEFERRED_WORK A7), and the `svc_config` getters **before** writing code; the tree is authority. *Rev 3:* `audio_play_pcm()` is a HIL function, not a HAL one — the original rule pointed at the wrong header, which is how the HAL/HIL confusion in §4.1 started.
2. **No `audio_stop()`; no resampling interface.** *Rev 5 lifts the rev-4 "no HAL change" rule for one specific reason:* SD_MODE is under firmware control, so the amplifier needs an API (`HAL_Audio_AmpSetEnabled`, HIL `audio_amp_set_enabled`) and the driver needs an `s_amp_enabled` flag. Nothing else in the HAL changed — no resampling, no volume control, no stop hook. (Rev 6 does add the software volume pair; see below.) Permitted edits: `event_bus.h` gains three enumerators at 98/99/100 plus **two** payload structs and four `_Static_assert`s (B1), `svc_config.h` comment-only (H4), `hal_init.c` loses the eager `HAL_Audio_Init()` call (§4.1 rev 3), the decoder is the managed component `chmorgan/esp-libhelix-mp3` (§3.3, nothing
vendored), and the gated `GET /debug/audio` hook is added in `svc_http.c`. Rev 5
adds: `hal_audio.h` + `hal_audio_max98357a.c` (amp setter, tON guard,
`amp_release`), `audio_api.h` + `audio_api.c` (HIL pass-through), `pdl_pins.h`
(pin `-1` -> `1`, `2` on the final PCB), `pdl_board_esp32.c` (GPIO2 output,
driven LOW at board init,
pin validated and dumped), `main/Kconfig.projbuild` (legacy duplicate corrected)
and the matching docs. **Rev 6** adds: `hal_audio.h` + `hal_audio_max98357a.c`
(`HAL_Audio_SetVolume`, `HAL_Audio_ApplyVolume`, `AUDIO_VOLUME_MAX_Q15` derived
from `PDL_AUDIO_GAIN_DB` with an `#error` for a strap that has no row),
`audio_api.h` + `audio_api.c` (HIL `audio_set_volume` / `audio_apply_volume` --
the latter deleted again at rev 10),
`svc_audio.c` (its own scaling removed, step 6b sets the volume once per
playback), `svc_config.h` comment-only (the `adhan_volume` comment still
described the old HAL stub), the new `hal_audio_host_tests/` suite and the
matching docs. No other HAL surface moved: still no resampling and no stop hook.
3. `svc_config.h`'s `adhan_volume` header comment rewritten from "future HW only" to "software PCM scaling in `svc_audio`; 0=muted, 100=unity"; getter/setter semantics (0..100, clamped) unchanged (H4). *Rev 6:* the comment now points at the HAL (0 = muted, 100 = the board's ceiling) — the getter/setter semantics are still unchanged. *Rev 10:* it says the ceiling is applied by `HAL_Audio_Play()` to each buffer it writes (`HAL_Audio_ApplyVolume()` is the arithmetic underneath, not a verb and not a HIL call); the getters/setters are still untouched.
4. `adhan_mode` and `adhan_volume` fetched via live getters inside the playback path, not at start (I1); volume sampled once at playback start (H3). Concretely: one `svc_config_get()` snapshot per playback, read after the event arrives.
5. The audio init/deinit lifecycle is driven **only** from `svc_audio`'s task, bracketing the `audio_play_pcm()` loop (I2), and since rev 5 the amplifier enable/disable is too. In the tree, the HAL-level functions live behind `components/hil/audio_api.c`; nothing else in a shipping build calls them (the `CONFIG_AUDIO_TEST_ENABLE` dev harness is the one gated exception). Deinit only if init succeeded (§4.5); amp disable only if the amp enable succeeded.
6. Failure handling matches §3.2 exactly: class 1 no event; class 2/3 `EVENT_AUDIO_ERROR` with stage/partial; no retry/second file/toast.
7. Duplicate-event handling is log+drop *before* any stop logic, and a stale queued adhan is never played (§4.2).
8. Insertion per §4.3; no rollback-gate code in `svc_audio`; non-fatal start contract honoured.
9. Subscribe via `event_bus_subscribe` to the owned queue; filter `kind == PRAYER_KIND_ADHAN`; never drain the kernel queue (M2).
10. SHORT is a duration cap on the single asset, counted in decoded samples; no second file path.
11. Payload structs and `_Static_assert`s match the header's existing pattern (`sizeof(((event_t*)0)->data)`), sizes are pinned at 16 B / 8 B, and the field names are re-checked against `event_bus.h` at edit time.
12. Any doc/code disagreement fixed in the same change.

## 10. Open items / follow-ups
- Upload endpoint + §1.3 cap (follow-up PR) — it must reject stereo and non-44.1 kHz at parse time, which is now also enforced at playback time (§3.2).
- **Per-prayer asset selection (Fajr -> `/storage/fajr.mp3`) is still open
  (§1.2).** The bench trigger `svc_audio_play_asset()` (§4.6) names the file
  from outside, so it decided nothing about the mapping: when the mapping
  lands it belongs in `handle_event()`, and the two bench literals in
  `components/audio_test/src/audio_test.c` are replaced by `svc_audio`'s
  constants.
- **ID3v2 tag larger than 64 KB** (embedded cover art): aborts as class 2c
  because it exceeds the AM6 scan budget (§3.3). Documented, not fixed: the
  operator re-saves the asset without the image. A follow-up may parse the
  `ID3` header at open and `fseek()` past it before decoding starts.
- ~~**R15/R21 SD_MODE discrepancy (§7.1 e).**~~ **Closed in rev 5:** AMEND-4 was
  correct (R15 fitted on the SD_MODE node, R21 DNP, a GPIO drives SD_MODE through
  R27 56K 1%; GPIO2 high = 0.46V typ = (L/2 + R/2) summed mono, low = shutdown).
  `PDL_PIN_AUDIO_SD_MODE` is `2` on the final PCB (`1` on the pre-final
  revision), the board init drives GPIO2 low, and the HAL drives it per playback
  with the `>= 10 ms`
  release-to-clock guard. Every pin source and doc was corrected; nothing
  outstanding.
- `audio_stop()` HIL wrapper + adhan↔jamat pre-emption (jamat-alert PR). The HAL
  side (`HAL_Audio_Stop()` -> `hal_audio_i2s_request_stop()`) is already there
  but unreachable: nothing calls it, and the `stop` vtable slot was removed
  2026-12-23 -- see [DEFERRED_WORK.md](DEFERRED_WORK.md) A7 (the abort
  mechanism gets a real caller here, or it is removed).
- Fill §7 from the first flash: decoder heap delta, decode-buffer size, stack
  high-water, per-frame decode mean/max, free heap at playback start. Trim the
  task stack only against a measured number.
- **Licence review before ship:** `chmorgan/esp-libhelix-mp3` packaging is
  Apache-2.0, the decoder sources it wraps are RPSL 1.0 / RCSL 1.0
  (RealNetworks). Recorded in §3.3 and in `idf_component.yml`; needs a human
  decision.
- ~~SD_MODE gating for the jamat-alert PR~~ **Done in rev 5:**
  `PDL_PIN_AUDIO_SD_MODE` is `2` (GPIO2 on the final PCB), board init holds the
  pin low, `HAL_Audio_AmpSetEnabled()` gates playback with the >= 10 ms tON
  guard, and `svc_audio` owns the third resource pair.
  Remaining idea: expose the amplifier state on the future `GET /api/audio`
  health surface so a stuck-high SD_MODE is visible without a meter.
- Unverified hardware claim: R24/R25 100 K pull-downs on I2S_BCLK/I2S_LRCK are
  cited by the amendment but appear nowhere in the tree — check the schematic.
- Consider a `svc_audio` health surface for `svc_http` (`GET /api/audio`) once `EVENT_AUDIO_ERROR` has a consumer.
