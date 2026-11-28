"""Put a signed firmware build on the web installer page.

    python tools/release/make_flasher.py            # after a signed release build
    python tools/release/make_flasher.py --dry-run  # check only, write nothing

Copies the four images of firmware/build into docs/flasher/firmware/ and writes
docs/flasher/manifest.json for ESP Web Tools. The page is served by GitHub Pages
from docs/, at https://rikvdb229.github.io/OpenSoaringBridge/flasher/.

Refuses to run unless:
- the app image is signed (a signed build leaves open_soaring_bridge-unsigned.bin
  next to it; see firmware/sdkconfig.release), and
- the build is a clean release tag (git describe gives vX.Y.Z, no "-dirty", no
  commits after the tag). Use --allow-untagged for a test page only.

Flash layout (firmware/partitions.csv and the ESP32-S3 bootloader offset):
bootloader 0x0, partition table 0x8000, OTA data 0xF000, app (ota_0) 0x20000.
"""
import argparse, json, os, re, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.join(ROOT, "firmware", "build")
OUT = os.path.join(ROOT, "docs", "flasher")

PARTS = [  # (file in build/, name on the page, offset)
    ("bootloader/bootloader.bin", "bootloader.bin", 0x0),
    ("partition_table/partition-table.bin", "partition-table.bin", 0x8000),
    ("ota_data_initial.bin", "ota_data_initial.bin", 0xF000),
    ("open_soaring_bridge.bin", "open_soaring_bridge.bin", 0x20000),
]


def app_version():
    """The version the build embedded (IDF uses git describe at build time)."""
    with open(os.path.join(BUILD, "project_description.json"), encoding="utf-8") as f:
        return json.load(f)["project_version"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--allow-untagged", action="store_true", help="test pages only")
    a = ap.parse_args()

    for src, _, _ in PARTS:
        if not os.path.exists(os.path.join(BUILD, src)):
            sys.exit("missing firmware/build/%s: build the firmware first" % src)
    if not os.path.exists(os.path.join(BUILD, "open_soaring_bridge-unsigned.bin")):
        sys.exit("the app is not signed: build with firmware/sdkconfig.release (see that file)")

    version = app_version()
    if not re.fullmatch(r"v\d+\.\d+\.\d+", version) and not a.allow_untagged:
        sys.exit("build version %r is not a clean release tag (vX.Y.Z)" % version)

    manifest = {
        "name": "OpenSoaringBridge",
        "version": version,
        "new_install_prompt_erase": True,
        "funding_url": "https://buymeacoffee.com/rikvdb",
        "builds": [{
            "chipFamily": "ESP32-S3",
            "parts": [{"path": "firmware/" + name, "offset": off} for _, name, off in PARTS],
        }],
    }
    print("version", version)
    for src, name, off in PARTS:
        print("  0x%06X  %-24s %8d bytes" % (off, name, os.path.getsize(os.path.join(BUILD, src))))
    if a.dry_run:
        return 0

    fw = os.path.join(OUT, "firmware")
    os.makedirs(fw, exist_ok=True)
    for src, name, _ in PARTS:
        shutil.copyfile(os.path.join(BUILD, src), os.path.join(fw, name))
    with open(os.path.join(OUT, "manifest.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    print("wrote", os.path.relpath(OUT, ROOT))
    return 0


if __name__ == "__main__":
    sys.exit(main())
