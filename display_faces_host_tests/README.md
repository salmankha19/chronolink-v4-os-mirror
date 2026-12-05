# display_faces host tests

Run without ESP-IDF:  `make test`   (needs only `gcc` + `g++`; no hardware, no HAL, no NVS)

**Windows / MSYS2:** see `prayer_host_tests/README.md` -- a fresh MSYS2 install
ships `g++` but not `make`. One-time fix:

    D:\tools\msys64\usr\bin\pacman.exe -S --noconfirm make
    $env:PATH = "D:\tools\msys64\usr\bin;$env:PATH"      # per-session, or add to user PATH permanently

CI runs `make -C display_faces_host_tests test` and
`python scripts/gen_face_assets.py --check` (job `display-faces-host-tests` in
`.github/workflows/host-tests.yml`).

## What is tested, and how

The Makefile compiles the **real** component sources --
`components/display_faces/src/display_faces.c`,
`face0_masjidal_parchment.c` and the generated `face_assets.c` -- and links them
against `test_face0.cpp`. This harness holds no copy of the layout: every number
it asserts comes back out of `display_face0_geom()` / `_bake()` / `_tick()`, so a
change to the design is *tested* rather than duplicated. Every check runs even
after a failure; the process then exits non-zero and prints
`FAILED (118 checks, N failure(s))`. On success it prints
`PASSED (118 checks, 0 failure(s))` and exits 0.

There is no `stubs/` directory, and that is the point of the component: a face
only fills `dm_frame_t` descriptors, and `display_manager.h` / `hal_gfx.h` are
header-only for everything a face uses (the `dm_cmd_*` builders and
`HAL_GFX_ColorFromRGB`). Nothing under test includes an ESP-IDF header, so
nothing here has to imitate one.

| phase | checked |
| --- | --- |
| registry | `display_faces_count()`; face 0 is `masjidal_parchment` (the persisted string); face 1 is `classic`; id 200 names as `?` and is *not* implemented; face 1 is not claimed here because `ui_producer` renders it |
| geometry 480x320 | band height, hero at x=10 with 58 % of the free width, every box inside the panel, progress track inside the hero, dial radius clamped, chip right of the hero, five cards in one column without overlap, accents inside their cards, pure function of (W, H) |
| geometry 320x480 | hero spans the full content width and ends above the bottom band, cards below the hero, last card above the band, all accents/chip/dial ring inside the panel |
| geometry refusals | NULL out; width < `DF_MIN_PANEL_W`; height < `DF_MIN_PANEL_H`; 200x200 (the hero column would not fit); a rejected call writes nothing into `*out` (byte-checked) |
| bake | three pages, each within `DM_MAX_CMDS_PER_FRAME` and 48 in total; page 0 = CLEAR of the sheet colour, both band blits on the edges, hero/chip/bar fills, the gold double rule and chip frame, hero filled with the *card* tone; page 1 = 5 cards + 5 accents + 5 frames = exactly 15; page 2 = a label and both times per card (`--:--` when data is NULL), the baked ring matching the geometry, hub r=2; page index past the end, NULL geometry/style/out refused with `*out` untouched; brightness scales the sheet; a 320-wide panel gets the portrait band; a width with no asset gets no blit at all |
| tick | exactly 14 commands with data, 13 without (the documented 16-command budget); the clock field is a fixed 5 columns (`" 7:05"`, `"12:34"`, `"11:59"`) and AM/PM follows the 24 h hour including 12:xx = PM; both date lines uppercased and padded to 16 columns, over-long ones truncated not spilled; the countdown line; the stateless dial (interior cleared to the sheet colour, one line from the centre, at `:30` it points left); the progress fill is `bar.w * 750 / 1000` in the highlight colour; the chip uppercased and padded to 10, an empty weather line painting 10 spaces; five accent bars repainted each tick with the highlight on `next_idx` only; `--:--` / blank AM/PM / `NO DATE` / no hand when the time is unknown; `TIME NOT SET` in the error colour when the RTC is untrusted; NULL args refused with `*out` untouched |
| draw keys | the tick key is stable for identical input and changes with the second, the minute, the weather and the style, but **not** with a printed prayer time; the bake key ignores the clock and changes with an adhan time, a jamat time and the style; a too-small buffer reports 0 rather than a truncated key; NULL style refused |
| generated assets | the 480x10 and 320x10 bands exist, are distinct bitmaps, `h == DF_LATTICE_H`; an ungenerated width returns NULL and zeroes both size out-params; NULL out-params are optional; the first and last rows are gold rules; interior rows use only the band and gold colours, both present; the lattice repeats every 8 px |

The asset checks are the reason `scripts/gen_face_assets.py` is in CI with
`--check`: the band paints its own background, so its two colours are *baked
into the bitmap*. Change `DF_RGB_BAND` / `DF_RGB_BAND_GOLD` without re-running
the generator and the colours in `face_assets.c` silently disagree with the rest
of the face -- the "interior rows use only the band and gold colours" check
fails and tells you to regenerate.

## Driving the frame

`display_face0_bake()` and `display_face0_tick()` are pure: geometry in, a
`dm_frame_t` of `dm_cmd_t` descriptors out, `*out` untouched on any refusal. The
helpers in the test (`text_at`, `count_type`, `nth_type`, `poison_frame`,
`rect_fits`) only read that struct, so what is measured is the command stream
the display manager would actually receive -- including the opaque-blit trick
(each printed line carries its background colour, which is why a tick needs no
clear and no previous-frame state).

Hardware behaviour (legibility at 480x320, the real font metrics, the perceived
palette) is **not** covered here -- see `docs/bringup.md`.
