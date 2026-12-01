"""Bambu Studio projects for the P1S, with the print settings already in them.

Run after enclosure.py (and text_test.py):  python bambu_plates.py [name ...]
Writes out/bambu/<name>.3mf from out/<name>.3mf: P1S 0.4 nozzle, Bambu ASA, smooth PEI
plate, and the process below. Open one in Bambu Studio and slice.

The process is "0.20mm Standard" with the changes in PROCESS. They aim at the text in the
lid top, which prints on the bed (text tile 2026-11-22): a slower first layer and more
elephant-foot compensation keep the letters open and the small islands inside A / D / 4
stuck down; a slower bridge sags less into the engraving.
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
# Smooth PEI ("High Temp Plate" in Bambu Studio) since 2026-11-28: the floor comes out flat and
# glossy, so the unit's WiFi label sticks to it. No glue: the first box (Sunlu ASA, bed 100 °C,
# the brim below, closed door) did not lift anywhere. Wash the plate with dish soap first.
BED_TYPE = "High Temp Plate"
BASE_PROCESS = "0.20mm Standard @BBL X1C"
PROCESS = {
    "wall_loops": "4",                      # 2 mm walls print solid
    "wall_generator": "arachne",            # variable-width walls in thin spots
    "min_feature_size": "15%",              # arachne: keep the islands inside small letters
    "min_bead_width": "60%",
    # Bambu's 0.5. At 0.42 the letters stayed open on the textured plate, but on smooth PEI the
    # first layer (the lid top) showed gaps between its lines: the P1S lowers the nozzle by
    # 0.04 mm for the textured plate only, so lines squish less on the smooth one (2026-11-29).
    "initial_layer_line_width": "0.5",
    # At 0.5 the walls closed, but the infill lines (always 0.5) still left gaps on the
    # three-box print: more flow on the first layer only, for the missing 0.04 mm (2026-11-29).
    "initial_layer_flow_ratio": "1.1",
    "initial_layer_speed": ["30", "30"],    # was 50: small islands stick, corners stay sharp
    "initial_layer_infill_speed": ["60", "60"],     # was 105
    "elefant_foot_compensation": "0.2",     # was 0.15
    "bridge_speed": ["25", "25"],           # was 50: the engraving's ceiling is a bridge
    "brim_type": "outer_only",              # ASA lifts at the corners on either plate
    "brim_width": "5",
    "print_sequence": "by layer",
    "enable_support": "0",
}
PLATES = ("enclosure_plate", "enclosure_plate_x3", "lid_plate", "ears_plate", "test_corner", "text_test", "test_bar")


def flat(kind, name):
    """A system preset with its parents and its "include" templates merged in: the CLI
    resolves neither. (The P1S start, end and layer-change G-code are such templates.)"""
    j = json.loads((PROF / kind / f"{name}.json").read_text(encoding="utf-8"))
    merged = flat(kind, j["inherits"]) if j.get("inherits") else {}
    for inc in j.get("include", []):
        t = json.loads((PROF / kind / f"{inc}.json").read_text(encoding="utf-8"))
        merged.update({k: v for k, v in t.items() if k not in ("name", "instantiation")})
    merged.update({k: v for k, v in j.items() if k != "include"})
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


# Sunlu ASA bonded its layers badly: a 2 mm test fin (test_bar.py) snapped flat at 280 °C
# (2026-11-29). The spool was dried, and Bambu Studio's flow-rate calibration (coarse +5, fine
# -2, at 270 °C on the smooth plate) gave 0.9775 against Bambu ASA's 0.95. Print it from the
# running dryer. "python bambu_plates.py --sunlu [name ...]" makes <name>_sunlu.3mf.
SUNLU = {"nozzle_temperature": ["270"], "nozzle_temperature_initial_layer": ["270"],
         "filament_flow_ratio": ["0.9775"],
         "filament_max_volumetric_speed": ["10"],        # Bambu ASA: 18; slower stays hotter
         "filament_vendor": ["SUNLU"], "filament_settings_id": ["SUNLU ASA"]}

# Dried and calibrated, the fin still snapped flat (2026-12-01). "--warm" keeps the chamber
# and the layers hotter: the rear exhaust fan off (Bambu ASA runs it at 70 % all print), the
# part fan at 0..15 % instead of 10..35 % (bridges keep their 80 %), and 280 °C. Shut the door
# and the top, and let the bed sit at 100 °C for 15 minutes before starting.
WARM = {"activate_air_filtration": ["0"], "during_print_exhaust_fan_speed": ["0"],
        "fan_min_speed": ["0"], "fan_max_speed": ["15"],
        "nozzle_temperature": ["280"], "nozzle_temperature_initial_layer": ["280"]}


def filament_file(sunlu=False, warm=False):
    """The filament preset with its parents merged in. Loaded unmerged (until 2026-11-28) it
    lost everything its parents set: the bed heated to 45 °C, not 100, and the part fan ran
    up to 100 %, not 35."""
    p = flat("filament", FILAMENT.stem)
    p.pop("setting_id", None)
    p.update({"from": "User", "instantiation": "true", "inherits": ""})
    if sunlu:
        p.update(SUNLU, name="SUNLU ASA")
    if warm:
        p.update(WARM, name=p["name"] + " warm")
    f = DEST / (("filament_sunlu_asa" if sunlu else "filament_bambu_asa") + ("_warm" if warm else "") + ".json")
    f.write_text(json.dumps(p, indent=1), encoding="utf-8")
    return f


def machine_file():
    """The printer preset with its parents merged in; unmerged, the bed was 200 x 200 mm and
    100 mm high. It keeps its system name and id, or the process is refused as incompatible."""
    p = flat("machine", MACHINE.stem)
    p["inherits"] = ""
    f = DEST / "machine_p1s_0.4.json"
    f.write_text(json.dumps(p, indent=1), encoding="utf-8")
    return f


def export(name, process, filament, machine, suffix=""):
    src = OUT / f"{name}.3mf"
    if not src.exists():
        print(f"{name}: {src} is missing, skipped")
        return
    args = [str(BAMBU / "bambu-studio.exe"), "--arrange", "1", "--curr-bed-type", BED_TYPE,
            "--load-settings", f"{machine};{process}", "--load-filaments", str(filament),
            "--slice", "0", "--export-3mf", f"{name}{suffix}.3mf", "--outputdir", str(DEST), str(src)]
    r = subprocess.run(args, capture_output=True, text=True)
    res = json.loads((DEST / "result.json").read_text()) if (DEST / "result.json").exists() else {}
    if r.returncode or res.get("return_code"):
        print(f"{name}: FAILED exit {r.returncode} {res.get('error_string', r.stderr[-300:])}")
        return
    for plate in res.get("sliced_plates", []):
        t = sum(plate.get("feature_type_times", {}).values())
        print(f"{name}{suffix}: ok, about {t / 60:.0f} min of printing (heating and calibration not counted)")


if __name__ == "__main__":
    DEST.mkdir(parents=True, exist_ok=True)
    proc = process_file()
    sunlu, warm = "--sunlu" in sys.argv, "--warm" in sys.argv
    fil, mach = filament_file(sunlu, warm), machine_file()
    suffix = ("_sunlu" if sunlu else "") + ("_warm" if warm else "")
    for n in [a for a in sys.argv[1:] if not a.startswith("--")] or PLATES:
        export(n, proc, fil, mach, suffix)
