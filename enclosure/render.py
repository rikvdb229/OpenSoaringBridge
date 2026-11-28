"""Shaded PNG previews of out/*.stl (+ the board, from board_cache) for review.

Usage: python render.py   -> out/render_*.png
"""
from pathlib import Path

import numpy as np
import pyvista as pv
from build123d import import_brep

HERE = Path(__file__).parent
OUT = HERE / "out"
BOARD_PARTS = ["Board", "J1", "J2", "P1", "P2", "P3", "USB1", "J_SD1", "SW4", "SW1", "U4", "L1",
               "LED1", "LED2", "U7", "U8", "U3", "H1"]
BOX_CENTER = ((-2.82 + 80.0) / 2, -27.5)


def board_mesh():
    meshes = []
    for r in BOARD_PARTS:
        if not (HERE / "board_cache" / f"{r}.brep").exists():   # not every part has a 3D model in the STEP
            continue
        verts, tris = import_brep(str(HERE / "board_cache" / f"{r}.brep")).tessellate(0.05)
        pts = np.array([(v.X, v.Y, v.Z) for v in verts])
        faces = np.hstack([np.full((len(tris), 1), 3), np.array(tris)]).ravel()
        meshes.append(pv.PolyData(pts, faces))
    return pv.merge(meshes)


def scene(name, items, position, focal=(39, -27.5, 6)):
    p = pv.Plotter(off_screen=True, window_size=(1400, 1000))
    p.set_background("white")
    for mesh, color in items:
        p.add_mesh(mesh, color=color, smooth_shading=False, specular=0.2)
    p.camera_position = [position, focal, (0, 0, 1)]
    p.camera.zoom(1.1)
    p.enable_anti_aliasing("ssaa")
    p.screenshot(str(OUT / f"render_{name}.png"))
    p.close()
    print("wrote", f"render_{name}.png")


if __name__ == "__main__":
    base = pv.read(OUT / "base.stl")
    lid = pv.read(OUT / "lid.stl")
    ear = pv.read(OUT / "ear.stl")
    ear_r = ear.rotate_z(180, point=(*BOX_CENTER, 0))
    board = board_mesh()
    lid_up = lid.translate((0, 0, 35))
    grey, light, pcb, dark = "#9aa0a8", "#d5d8dc", "#2e7d4f", "#5b6470"

    scene("exploded_front", [(base, grey), (board, pcb), (lid_up, light)], (-60, -190, 120), (39, -27.5, 15))
    scene("exploded_back", [(base, grey), (board, pcb), (lid_up, light)], (140, 130, 120), (39, -27.5, 15))
    closed = [(base, grey), (lid, light), (ear, dark), (ear_r, dark)]
    scene("closed_front", closed, (10, -200, 90))
    scene("closed_back", closed, (70, 150, 90))
    scene("closed_left", closed, (-160, -60, 70))
    scene("top", [(base, grey), (lid, light)], (39, -27.6, 220))
    scene("front_face", [(base, grey), (lid, light)], (30, -130, 25), (30, -57, 6))
    scene("back_face", [(base, grey), (lid, light)], (35, 75, 25), (35, 2, 6))
    scene("antenna_face", [(base, grey), (lid, light)], (150, -27.5, 25), (84, -27.5, 6))
    lid_flip = lid.rotate_x(180, point=(39, -27.5, 10))
    scene("lid_inside", [(lid_flip, light)], (39, -100, 160), (39, -27.5, 5))
    scene("base_inside", [(base, grey)], (39, -110, 140), (39, -27.5, -3))
