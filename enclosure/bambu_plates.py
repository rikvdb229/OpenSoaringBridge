"""Bambu Studio projects for the P1S, with the print settings already in them.

Run after enclosure.py (and text_test.py):  python bambu_plates.py [name ...]
Writes out/bambu/<name>.3mf from out/<name>.3mf: P1S 0.4 nozzle, Bambu ASA, Textured PEI
plate, and the process below. Open one in Bambu Studio and slice.

The process is "0.20mm Standard" with the changes in PROCESS. They aim at the text in the
lid top, which prints on the bed (text tile 2026-11-22): a narrower and slower first layer
and more elephant-foot compensation keep the letters open and the small islands inside
A / D / 4 stuck down; a slower bridge sags less into the engraving.
"""
import json
import subprocess
import sys
from pathlib import Path

BAMBU = Path(r"C:\Program Files\Bambu Studio")
PROF = BAMBU / "resources" / "profiles" / "BBL"
OUT = Path(__file__).parent / "out"
DEST = OUT / "bambu"
MACHINE = PROF / "machine" / "Bambu Lab P1S 0.4 nozzle.json"
FILAMENT = PROF / "filament" / "Bambu ASA @BBL X1C 0.4 nozzle.json"
BED_TYPE = "Textured PEI Plate"     # the owner's plate; ASA warped on it and on the smooth one
BASE_PROCESS = "0.20mm Standard @BBL X1C"
PROCESS = {
    "wall_loops": "4",                      # 2 mm walls print solid
    "wall_generator": "arachne",            # variable-width walls in thin spots
    "min_feature_size": "15%",              # arachne: keep the islands inside small letters
    "min_bead_width": "60%",
    "initial_layer_line_width": "0.42",     # was 0.5: less squish into the letters
    "initial_layer_speed": ["30", "30"],    # was 50: small islands stick, corners stay sharp
    "initial_layer_infill_speed": ["60", "60"],     # was 105
    "elefant_foot_compensation": "0.2",     # was 0.15
    "bridge_speed": ["25", "25"],           # was 50: the engraving's ceiling is a bridge
    "brim_type": "outer_only",              # ASA lifts at the corners on either plate
    "brim_width": "5",
    "print_sequence": "by layer",
    "enable_support": "0",
}
PLATES = ("enclosure_plate", "lid_plate", "ears_plate", "test_corner", "text_test")


def flat(kind, name):
    """A system preset with its parents merged in: the CLI does not resolve "inherits"."""
    j = json.loads((PROF / kind / f"{name}.json").read_text(encoding="utf-8"))
    merged = flat(kind, j["inherits"]) if j.get("inherits") else {}
    merged.update(j)
    return merged


def process_file():
    p = flat("process", BASE_PROCESS)
    p.pop("setting_id", None)
    p.update({"name": "OSB ASA 0.20", "from": "User", "instantiation": "true", "inherits": "",
              "compatible_printers": ["Bambu Lab P1S 0.4 nozzle"]})
    p.update(PROCESS)
    f = DEST / "process_osb_asa_0.20.json"
    f.write_text(json.dumps(p, indent=1), encoding="utf-8")
    return f


def export(name, process):
    src = OUT / f"{name}.3mf"
    if not src.exists():
        print(f"{name}: {src} is missing, skipped")
        return
    args = [str(BAMBU / "bambu-studio.exe"), "--arrange", "1", "--curr-bed-type", BED_TYPE,
            "--load-settings", f"{MACHINE};{process}", "--load-filaments", str(FILAMENT),
            "--slice", "0", "--export-3mf", f"{name}.3mf", "--outputdir", str(DEST), str(src)]
    r = subprocess.run(args, capture_output=True, text=True)
    res = json.loads((DEST / "result.json").read_text()) if (DEST / "result.json").exists() else {}
    if r.returncode or res.get("return_code"):
        print(f"{name}: FAILED exit {r.returncode} {res.get('error_string', r.stderr[-300:])}")
        return
    for plate in res.get("sliced_plates", []):
        t = sum(plate.get("feature_type_times", {}).values())
        print(f"{name}: ok, about {t / 60:.0f} min of printing (heating and calibration not counted)")


# ---------------------------------------------------------------- fuzzy-skin test box
# From `python enclosure.py --fuzzy` (out/fuzzy/). Fuzzy skin on the outer contour only, fine
# enough to look like the textured plate the lid top and the floor print on. It is switched off
# over the heights in out/fuzzy/fuzzy_ranges.json (the rounded edges, the lid text, the hidden
# lid skirt) with height-range settings, so the fuzz never stops on a flat outside face.
FUZZY_SRC = OUT / "fuzzy" / "enclosure_plate.3mf"
FUZZY_NAME = "enclosure_plate_fuzzy"
FUZZY_PROCESS = {
    "fuzzy_skin": "external",               # "Contour": outer walls, not holes
    "fuzzy_skin_point_distance": "0.35",    # default 0.8 gives the coarse sandpaper look
    "fuzzy_skin_first_layer": "0",
    "enable_arc_fitting": "0",              # arcs fitted through the fuzz would smooth it out
}
LAYER_H = 0.2


def no_fuzz_ranges_xml(project, ranges):
    """Write Metadata/layer_config_ranges.xml into a Bambu project: fuzzy skin off over each
    range. Base and lid are told apart by height (the exported objects carry no names).
    Bambu numbers the objects in this file by their order in the build list, from 1, not by
    their 3MF object id. Range ends are snapped inward to whole layers: a layer that slices
    outside the range (a flat outside face) stays fuzzed."""
    import math
    import re
    import zipfile
    with zipfile.ZipFile(project) as z:
        files = {n: z.read(n) for n in z.namelist()}
    model = files["3D/3dmodel.model"].decode()
    build = re.search(r"<build.*?</build>", model, re.S).group(0)
    items = re.findall(r'<item objectid="\d+".*?transform="(?:[-\d.e]+ ){11}([-\d.e]+)"', build)
    assert len(items) == 2, build
    # the transform's Z is half the part's height: the base is the lower one
    order = sorted(range(2), key=lambda i: float(items[i]))
    xml = ['<?xml version="1.0" encoding="utf-8"?>', "<objects>"]
    for i, part in ((order[0], "base"), (order[1], "lid")):
        xml.append(f' <object id="{i + 1}">')
        height = 2 * float(items[i])
        for z0, z1 in ranges[part]:
            z0 = math.ceil(z0 / LAYER_H - 1e-6) * LAYER_H
            z1 = math.floor(z1 / LAYER_H + 1e-6) * LAYER_H
            if z1 > height - 1e-3:      # the top of a range is open: run past the part's top
                z1 = height + LAYER_H
            xml.append(f'  <range min_z="{z0:.2f}" max_z="{z1:.2f}">')
            xml.append('   <option opt_key="extruder">0</option>')
            xml.append(f'   <option opt_key="layer_height">{LAYER_H}</option>')
            xml.append('   <option opt_key="fuzzy_skin">none</option>')
            xml.append("  </range>")
        xml.append(" </object>")
    xml.append("</objects>")
    files["Metadata/layer_config_ranges.xml"] = "\n".join(xml).encode()
    with zipfile.ZipFile(project, "w", zipfile.ZIP_DEFLATED) as z:
        for n, data in files.items():
            z.writestr(n, data)


def fuzz_report(project):
    """Per object and layer of the sliced project: is the outer wall fuzzed? A fuzzed wall
    is a chain of point-distance steps; a smooth one has a few long moves. Returns
    {object: "z: state -> z: state ..."}, objects named by their top height."""
    import re
    import zipfile
    with zipfile.ZipFile(project) as z:
        gcode = z.read("Metadata/plate_1.gcode").decode()
    # Bambu also calls the outer perimeter of a hole "Outer wall", so judge each layer by its
    # widest outer-wall path only: the outside of the box (or of the lid's skirt).
    paths, z, feat, obj, x, y, cur = {}, None, None, None, None, None, None
    for line in gcode.splitlines():
        if line.startswith("; Z_HEIGHT:"):
            z = round(float(line.split(":")[1]), 2)
        elif line.startswith("; FEATURE:"):
            feat, cur = line.split(":", 1)[1].strip(), None
        elif line.startswith("; start printing object, unique label id:"):
            obj, cur = line.rsplit(":", 1)[1].strip(), None
        elif line.startswith("; stop printing object"):
            obj, cur = None, None
        elif line[:3] in ("G0 ", "G1 ", "G2 ", "G3 "):
            mx, my = re.search(r"X([-\d.]+)", line), re.search(r"Y([-\d.]+)", line)
            nx = float(mx.group(1)) if mx else x
            ny = float(my.group(1)) if my else y
            if (feat == "Outer wall" and " E" in line and (mx or my) and obj
                    and x is not None and z is not None):
                if cur is None:
                    cur = [(x, y)]
                    paths.setdefault(obj, {}).setdefault(z, []).append(cur)
                cur.append((nx, ny))
            elif mx or my:
                cur = None
            x, y = nx, ny
    out = {}
    for obj, layers in paths.items():
        rows, prev = [], None
        for z in sorted(layers):
            def extent(p):
                xs, ys = [q[0] for q in p], [q[1] for q in p]
                return max(xs) - min(xs) + max(ys) - min(ys)
            p = max(layers[z], key=extent)
            if extent(p) < 20:      # only pillar tips (bottom of the lid): no outside face
                continue
            seg = sum(((b[0] - a[0]) ** 2 + (b[1] - a[1]) ** 2) ** 0.5 for a, b in zip(p, p[1:]))
            state = "fuzzy" if seg / (len(p) - 1) < 0.6 else "smooth"
            if state != prev:
                rows.append(f"{z:.2f} {state}")
                prev = state
        out[f"top {max(layers):.1f} mm"] = " -> ".join(rows)
    return out


def export_fuzzy():
    if not FUZZY_SRC.exists():
        print(f"{FUZZY_NAME}: {FUZZY_SRC} is missing (run enclosure.py --fuzzy), skipped")
        return
    spec = json.loads((FUZZY_SRC.parent / "fuzzy_ranges.json").read_text())
    p = json.loads(process_file().read_text(encoding="utf-8"))
    p.update(FUZZY_PROCESS, name="OSB ASA 0.20 fuzzy",
             fuzzy_skin_thickness=str(spec["fuzzy_skin_thickness"]))
    proc = DEST / "process_osb_asa_0.20_fuzzy.json"
    proc.write_text(json.dumps(p, indent=1), encoding="utf-8")
    raw = DEST / f"_{FUZZY_NAME}.3mf"
    # 1. arrange and set printer, filament and process; 2. add the height ranges;
    # 3. slice that project, so the result is checked with the ranges in it.
    args = [str(BAMBU / "bambu-studio.exe"), "--arrange", "1", "--curr-bed-type", BED_TYPE,
            "--load-settings", f"{MACHINE};{proc}", "--load-filaments", str(FILAMENT),
            "--export-3mf", raw.name, "--outputdir", str(DEST), str(FUZZY_SRC)]
    subprocess.run(args, capture_output=True, text=True, check=True)
    no_fuzz_ranges_xml(raw, spec["no_fuzz"])
    args = [str(BAMBU / "bambu-studio.exe"), "--slice", "0", "--export-3mf", f"{FUZZY_NAME}.3mf",
            "--outputdir", str(DEST), str(raw)]
    r = subprocess.run(args, capture_output=True, text=True)
    raw.unlink()
    res = json.loads((DEST / "result.json").read_text())
    if r.returncode or res.get("return_code"):
        print(f"{FUZZY_NAME}: FAILED exit {r.returncode} {res.get('error_string', r.stderr[-300:])}")
        return
    t = sum(res["sliced_plates"][0].get("feature_type_times", {}).values())
    print(f"{FUZZY_NAME}: ok, about {t / 60:.0f} min of printing")
    for obj, rows in fuzz_report(DEST / f"{FUZZY_NAME}.3mf").items():
        print(f"  outer wall, part with {obj}: {rows}")


if __name__ == "__main__":
    DEST.mkdir(parents=True, exist_ok=True)
    proc = process_file()
    for n in sys.argv[1:] or PLATES + (FUZZY_NAME,):
        if n == FUZZY_NAME:
            export_fuzzy()
        else:
            export(n, proc)
