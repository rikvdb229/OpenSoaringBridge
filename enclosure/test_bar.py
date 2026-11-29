"""Layer-strength test: two fins standing on a foot, to compare filaments by hand.

Each fin is as thick as the box walls (2 mm) and prints standing up, so its layers lie
across it like those of the walls and the lid pillars. Print one plate in each filament,
with the same settings (bambu_plates.py test_bar, or test_bar --sunlu). Mark the fins with
a pen. Hold the foot in pliers or a vice and push the top of the fin sideways until it
breaks. A fin that bends far before it snaps has good layer bonding; one that snaps
straight off at a layer, with a clean flat break, is the weak one.

Run: python test_bar.py -> out/test_bar.3mf
"""
from pathlib import Path

from build123d import Align, Box, Location, Mesher

OUT = Path(__file__).parent / "out"
FIN_T, FIN_W, FIN_H = 2.0, 12.0, 30.0       # thickness as the walls
FOOT = (20.0, 12.0, 3.0)
GAP = 8.0                                   # between the two pieces, room for the brim


def piece():
    a = (Align.CENTER, Align.CENTER, Align.MIN)
    foot = Box(*FOOT, align=a)
    fin = Box(FIN_T, FIN_W, FIN_H + 0.1, align=a).moved(Location((0, 0, FOOT[2] - 0.1)))
    return foot + fin


if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    mesher = Mesher()
    for i in (0, 1):
        mesher.add_shape(piece().moved(Location((i * (FOOT[0] + GAP), 0, 0))),
                         part_number=f"bar_{i + 1}")
    mesher.write(str(OUT / "test_bar.3mf"))
    print(OUT / "test_bar.3mf")
