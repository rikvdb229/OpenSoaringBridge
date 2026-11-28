"""Split the EasyEDA board STEP into one BREP per part (board_cache/<ref>.brep).

Re-parsing the 45 MB assembly STEP takes minutes; the BREPs load in seconds.
Usage: python cache_board.py ../EDA/OpenSoaringBridge_V3.2_<date>.step
"""
import sys
from pathlib import Path

from build123d import export_brep, import_step

out = Path(__file__).parent / "board_cache"
out.mkdir(exist_ok=True)
asm = import_step(sys.argv[1])
for old in out.glob("*.brep"):
    old.unlink()  # a part dropped from the board must not linger in the interference check
for n in asm.children:
    ref = (n.label or "").split("~")[0]
    bb = n.bounding_box()
    if not ref or bb.size.X == 0:
        continue  # empty copper/silk placeholders
    export_brep(n, str(out / f"{ref}.brep"))
    print("cached", ref)
