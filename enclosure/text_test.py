"""Text test tile: which font, size and depth reads best on the bed face in ASA, 0.4 mm nozzle.

A flat 2 mm plate, like the lid top. The text is engraved in the underside (the bed face),
so print it as modelled and read it from below.
  * left column (row code first): engraved 0.6 mm, as the lid now
  * right column: engraved 1.0 mm
Each row starts with its own code: letter = font, digit = size in mm.
  A Arial Bold (the enclosure's font until now)   B Arial Black   C Segoe UI Black
  D Impact   E Verdana Bold
Wall text is not tested: it was readable on the first print, and a standing wall made
the tile slower to print than a lid.

Run: python text_test.py -> out/text_test.3mf, out/text_test.step
"""
from pathlib import Path

from build123d import (Align, Box, FontStyle, Mesher, Plane, Text, export_step, extrude,
                       import_step)

OUT = Path(__file__).parent / "out"
FONTS = {"A": ("Arial", FontStyle.BOLD), "B": ("Arial Black", FontStyle.REGULAR),
         "C": ("Segoe UI Black", FontStyle.REGULAR), "D": ("Impact", FontStyle.REGULAR),
         "E": ("Verdana", FontStyle.BOLD)}
SIZES = (3.0, 4.2)
SAMPLE = "GND TX"
T = 2.0                     # plate thickness, as the lid top
COL_W, MARGIN, ROW_GAP = 30.0, 2.0, 1.6
DEPTHS = (0.6, 1.0)         # left column, right column (as read from below)

rows = [(code, size) for code in FONTS for size in SIZES]
pitch = max(SIZES) + ROW_GAP
H = len(rows) * pitch + MARGIN
W = 2 * COL_W + 3 * MARGIN


def sketch(plane, code, size):
    font, style = FONTS[code]
    return plane * Text(f"{code}{size:.0f} {SAMPLE}", font_size=size, font=font, font_style=style,
                        align=(Align.MIN, Align.MIN))


part = Box(W, H, T, align=Align.MIN)                        # Z 0..T, bed face at Z 0
cuts = []
for i, (code, size) in enumerate(rows):
    off = MARGIN + i * pitch
    for col, depth in enumerate(DEPTHS):
        # read from below: text runs toward -X, so the first column starts at the +X edge
        x = W - MARGIN - col * (COL_W + MARGIN)
        bed = Plane(origin=(x, off, 0), x_dir=(-1, 0, 0), z_dir=(0, 0, -1))
        cuts.append(extrude(sketch(bed.offset(0.05), code, size), amount=depth + 0.05, dir=(0, 0, 1)))

v0 = part.volume
for c in cuts:
    part = part - c
assert len(part.solids()) == 1 and 0.8 * v0 < part.volume < v0, (len(part.solids()), v0, part.volume)

if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    step = OUT / "text_test.step"
    export_step(part, str(step))
    mesher = Mesher()
    mesher.add_shape(import_step(str(step)), part_number="text_test")   # round trip heals the booleans
    mesher.write(str(OUT / "text_test.3mf"))
    b = part.bounding_box()
    print(f"tile {b.max.X - b.min.X:.1f} x {b.max.Y - b.min.Y:.1f} x {b.max.Z - b.min.Z:.1f} mm, "
          f"{part.volume / 1000:.1f} cm3, {len(rows)} rows")
