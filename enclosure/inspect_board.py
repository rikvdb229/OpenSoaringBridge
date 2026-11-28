"""Dump the board STEP: overall bbox, PCB thickness, and per-solid bboxes.

Usage: python inspect_board.py ../EDA/OpenSoaringBridge_V3.2_2026-10-29.step
"""
import sys

from build123d import import_step

asm = import_step(sys.argv[1])
bb = asm.bounding_box()
print(f"assembly bbox  X {bb.min.X:8.2f}..{bb.max.X:8.2f}  Y {bb.min.Y:8.2f}..{bb.max.Y:8.2f}  Z {bb.min.Z:8.2f}..{bb.max.Z:8.2f}")

nodes = list(asm.children) if asm.children else [asm]
print(f"{len(nodes)} top-level children")
rows = []
for n in nodes:
    b = n.bounding_box()
    rows.append((n.label or "?", b))
for label, b in sorted(rows, key=lambda r: r[0]):
    print(f"{label[:28]:28s} X {b.min.X:7.2f}..{b.max.X:7.2f}  Y {b.min.Y:7.2f}..{b.max.Y:7.2f}  Z {b.min.Z:6.2f}..{b.max.Z:6.2f}")
