#!/usr/bin/env python3
"""
gen_face_assets.py

Generate components/display_faces/src/face_assets.c for ChronoLink V4 OS.

The masjidal_parchment face borders the panel with a lattice band (a deep green
strip with a gold diamond lattice). The band is drawn as one icon blit per band
-- one display_manager command instead of dozens of line/rect commands -- so the
pixels have to exist as a flash-resident RGB565 bitmap.

Usage:
    python scripts/gen_face_assets.py [--check]

--check regenerates in memory and compares against the file on disk; it exits
non-zero if they differ, so CI can catch a stale asset.

The two band colours are duplicated from display_faces_internal.h
(DF_RGB_BAND / DF_RGB_BAND_GOLD). They have to be: the generated bitmap paints
its own background, so a colour change must regenerate this file.
"""

import argparse
import sys
from pathlib import Path

# Must match DF_RGB_BAND / DF_RGB_BAND_GOLD in display_faces_internal.h.
BAND_RGB = 0x1F3B2E
GOLD_RGB = 0xC19A3E

BAND_H = 10          # == DF_LATTICE_H
PERIOD = 8           # lattice cell, in pixels
WIDTHS = (480, 320)  # landscape panel width, portrait panel width

OUT_PATH = Path("components/display_faces/src/face_assets.c")

HEADER = """/*
 * face_assets.c
 *
 * GENERATED FILE -- DO NOT EDIT BY HAND.
 * Regenerate with: python scripts/gen_face_assets.py
 *
 * The lattice bands for display face 0 (masjidal_parchment), one bitmap per
 * panel width. display_face_asset_lattice() returns them; the caller registers
 * them with display_manager_register_icon() under DF_ICON_LATTICE_LANDSCAPE /
 * DF_ICON_LATTICE_PORTRAIT, so this component never links display_manager.
 *
 * Pattern: {band} ground, a gold rule along the top and the bottom of the band,
 * and a gold diamond lattice of period {period} px. Sizes: {sizes}.
 */

#include "display_faces.h"

#include <stddef.h>
"""


def rgb565(rgb):
    r = (rgb >> 16) & 0xFF
    g = (rgb >> 8) & 0xFF
    b = rgb & 0xFF
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


BAND = rgb565(BAND_RGB)
GOLD = rgb565(GOLD_RGB)


def band_row(width, y):
    row = []
    for x in range(width):
        if y == 0 or y == BAND_H - 1:
            row.append(GOLD)          # rule along the band edge
        elif (x + y) % PERIOD == 0 or (x - y) % PERIOD == 0:
            row.append(GOLD)          # the two diagonals of the lattice
        else:
            row.append(BAND)
    return row


def emit_array(width):
    values = []
    for y in range(BAND_H):
        values.extend(band_row(width, y))

    lines = []
    for i in range(0, len(values), 8):
        chunk = values[i:i + 8]
        lines.append("    " + " ".join("0x%04X," % v for v in chunk))
    body = "\n".join(lines)
    return ("static const hal_gfx_color_t k_lattice_%d[%d * DF_LATTICE_H] = {\n"
            "%s\n};\n" % (width, width, body))


ACCESSOR = """
const hal_gfx_color_t *display_face_asset_lattice(int16_t panel_w,
                                                  int16_t *out_w,
                                                  int16_t *out_h)
{
    const hal_gfx_color_t *data = NULL;
    int16_t w = 0;

    switch (panel_w) {
@@CASES@@
    default:
        break;
    }

    if (out_w) {
        *out_w = w;
    }
    if (out_h) {
        *out_h = (w != 0) ? (int16_t)DF_LATTICE_H : 0;
    }
    return data;
}
"""


def generate():
    sizes = ", ".join("%dx%d" % (w, BAND_H) for w in WIDTHS)
    parts = [HEADER.format(band="#%06X" % BAND_RGB, period=PERIOD, sizes=sizes)]
    for width in WIDTHS:
        parts.append(emit_array(width))

    cases = []
    for width in WIDTHS:
        cases.append("    case %d:\n        data = k_lattice_%d;\n        w = %d;\n"
                     "        break;" % (width, width, width))
    parts.append(ACCESSOR.replace("@@CASES@@", "\n".join(cases)))
    return "\n".join(parts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="verify the file on disk is up to date")
    args = parser.parse_args()

    text = generate()
    path = Path.cwd() / OUT_PATH

    if args.check:
        if not path.exists():
            print("missing: %s" % OUT_PATH, file=sys.stderr)
            return 1
        if path.read_text() != text:
            print("stale: %s" % OUT_PATH, file=sys.stderr)
            return 1
        print("up to date: %s" % OUT_PATH)
        return 0

    path.write_text(text)
    print("wrote %s (%d bytes)" % (OUT_PATH, len(text)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
