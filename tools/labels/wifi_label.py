"""WiFi labels for OpenSoaringBridge units: each unit's WiFi name, its password and a QR code
that joins the network, two labels per unit on HERMA 5076 sheets (A4, 2 x 7 labels of
99.1 x 38.1 mm). One goes on the base's underside (enclosure README, "Labels"), the other
with the unit's papers.

1. Read the units. Switch a unit to PROG and connect it to this PC by USB; the script finds
   it, restarts it and reads its start-up log. Connect the next unit, and so on; several at
   once through a hub work too. Ctrl+C ends. Every unit goes into out/units.csv.
       python wifi_label.py collect [COM17 ...]
   Name the ports if another ESP32 is connected that is not a unit to label.
   A unit without USB at hand (values from the portal's Settings > Wi-Fi page):
       python wifi_label.py add OpenSoaringBridge-8D3A K7RX-9QMH-4TPA
2. Make the sheets: out/labels.pdf, every unit in units.csv, or only those named.
       python wifi_label.py sheet [--start 5] [OpenSoaringBridge-8D3A ...]
   --start is the first free label on a used sheet (1 = top left, row by row).
   Print at 100 % ("actual size", not "fit to page"). Check the alignment once on plain paper
   with --outline, held against a label sheet; shift with --offset X,Y (mm, + = right/down).

The label is wider than the box (87 mm, 63 mm between the ears): its text and QR code stay
in the left 56 mm, and a dashed line at 58 mm shows where to cut the copy for the box: cut,
it is 58 x 38 mm and leaves 2.5 mm of the flat 63 x 58 mm area free on each side.

out/ is not in git: it holds the units' passwords, and this repository is public.
Needs reportlab, and pyserial for "collect": pip install reportlab pyserial
"""
import argparse
import csv
import re
import sys
import time
from pathlib import Path

from reportlab.graphics import renderPDF
from reportlab.graphics.barcode.qr import QrCodeWidget
from reportlab.graphics.shapes import Drawing
from reportlab.lib.pagesizes import A4
from reportlab.lib.units import mm
from reportlab.pdfbase.pdfmetrics import stringWidth
from reportlab.pdfgen import canvas

OUT = Path(__file__).parent / "out"
UNITS = OUT / "units.csv"
# What the firmware logs at every start (app_main.cpp, wifi_ap/ap.cpp)
PASS_RE = re.compile(r"WiFi: this unit's own password is (\S+)")
SSID_RE = re.compile(r"AP up: ssid='([^']*)'")
# ESP-IDF's WiFi driver logs the access point's MAC. The factory network name is made from
# it (wifi_ap::default_ssid): "OpenSoaringBridge-" + its last two bytes. The label carries
# that name, not the current one: a name set in the portal is gone after a reset.
MAC_RE = re.compile(r"softAP \(((?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2})\)")
SSID_BASE = "OpenSoaringBridge"
FACTORY_RE = re.compile(rf"{SSID_BASE}-[0-9A-F]{{4}}")
ESPRESSIF_VID = 0x303A      # the ESP32-S3's own USB serial

# HERMA 5076: A4, 2 columns x 7 rows of 99.1 x 38.1 mm. The margins are the usual ones for
# this size; check them with --outline.
SHEET = dict(cols=2, rows=7, w=99.1, h=38.1, left=4.65, top=15.15, pitch_x=101.6, pitch_y=38.1)
COPIES = 2                  # per unit: one for the box, one for its papers
FIELD_W = 56.0              # mm of the label that holds the text and QR code
CUT_X = 58.0                # cut line for the box copy (flat area 63 mm wide)


# ---------------------------------------------------------------- reading units
def read_from_unit(port, timeout=20.0):
    """Restart a unit through its USB console (RTS resets the ESP32-S3) and read its WiFi
    name and password from the start-up log. None, None if they do not appear; the name
    is None too if the unit runs a renamed network and its MAC was not in the log."""
    import serial
    mac = current = password = None
    with serial.Serial(port, 115200, timeout=0.5) as s:
        s.dtr = False           # IO0 high: a normal start, not the download mode
        s.rts = True            # EN low: reset
        time.sleep(0.2)
        s.rts = False
        end = time.monotonic() + timeout
        while time.monotonic() < end and not (password and (mac or current)):
            line = s.readline().decode("utf-8", "replace")
            if m := PASS_RE.search(line):
                password = m.group(1)
            if m := MAC_RE.search(line):
                mac = m.group(1).split(":")
            if m := SSID_RE.search(line):
                current = m.group(1)
    if mac:
        return f"{SSID_BASE}-{mac[4].upper()}{mac[5].upper()}", password
    if current and not FACTORY_RE.fullmatch(current):
        print(f"  {port}: the network is renamed to {current!r} and the log has no MAC; "
              "add this unit by hand with the factory name from the portal (Settings > Wi-Fi)")
        return None, password
    return current, password


def load_units():
    if not UNITS.exists():
        return {}
    with UNITS.open(newline="", encoding="utf-8") as f:
        return {r["ssid"]: r["password"] for r in csv.DictReader(f)}


def save_unit(ssid, password):
    if not 8 <= len(password) <= 63:
        print(f"  {ssid}: password {password!r} is not 8 to 63 characters, not saved")
        return
    units = load_units()
    old = units.get(ssid)
    if old == password:
        print(f"  {ssid}  {password}  (already in units.csv)")
        return
    if old:
        print(f"  {ssid}: the password changed from {old} (flash erased?); its old labels are wrong")
    units[ssid] = password
    OUT.mkdir(exist_ok=True)
    with UNITS.open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["ssid", "password"])
        w.writerows(units.items())
    print(f"  {ssid}  {password}  saved ({len(units)} units in units.csv)")


def collect(only=()):
    """Read every Espressif port as it appears, or only the ports named (another ESP32 on
    the bench, a devkit say, is otherwise restarted and read too)."""
    from serial.tools import list_ports
    only = {p.upper() for p in only}
    print("Connect units by USB, PROG switch on. Ctrl+C ends.")
    done = set()
    try:
        while True:
            ports = {p.device for p in list_ports.comports()
                     if p.vid == ESPRESSIF_VID and (not only or p.device.upper() in only)}
            done &= ports       # a port that went away is free for the next unit
            for port in sorted(ports - done):
                print(f"{port}: reading...")
                try:
                    ssid, password = read_from_unit(port)
                except OSError as e:
                    print(f"  {port}: {e}")
                    continue
                done.add(port)
                if ssid and password:
                    save_unit(ssid, password)
                else:
                    print(f"  {port}: no WiFi name or password in the start-up log within 20 s")
            time.sleep(0.5)
    except KeyboardInterrupt:
        print()


# ---------------------------------------------------------------- drawing
def wifi_qr_text(ssid, password):
    """The text phones read as "join this network" (WPA2 personal)."""
    def esc(v):
        return re.sub(r'([\\;,:"])', r"\\\1", v)
    return f"WIFI:T:WPA;S:{esc(ssid)};P:{esc(password)};;"


def fit(text, font, max_pt, width):
    """The largest font size, up to max_pt, at which text fits in width (points)."""
    return min(max_pt, max_pt * width / stringWidth(text, font, max_pt))


def draw_label(c, x, y, w, h, ssid, password):
    """One label's content in the box x, y (bottom left), w x h, in points."""
    pad = 2.5 * mm
    # 24 mm is plenty for a phone camera; a bigger code only squeezes the text
    qr_size = min(h - 2 * pad, 24 * mm)
    qr = QrCodeWidget(wifi_qr_text(ssid, password), barLevel="M", barBorder=1)
    x0, y0, x1, y1 = qr.getBounds()
    d = Drawing(qr_size, qr_size, transform=[qr_size / (x1 - x0), 0, 0, qr_size / (y1 - y0), 0, 0])
    d.add(qr)
    renderPDF.draw(d, c, x + pad, y + (h - qr_size) / 2)
    # Text on the right of the code: a caption over each value, centred as a block. The
    # password is in a fixed-width font, so each character reads on its own.
    tx = x + pad + qr_size + 2 * mm
    tw = x + w - tx
    pairs = [("WiFi", ssid, "Helvetica-Bold", 10.0), ("Password", password, "Courier-Bold", 14.0)]
    cap = 7.0
    sizes = [fit(v, f, s, tw) for _, v, f, s in pairs]
    inner, between = 0.8 * mm, 3.0 * mm
    block = sum(cap + inner + s for s in sizes) + between * (len(pairs) - 1)
    ty = y + (h + block) / 2
    for (caption, value, font, _), size in zip(pairs, sizes):
        ty -= cap * 0.75
        c.setFont("Helvetica", cap)
        c.drawString(tx, ty, caption)
        ty -= cap * 0.25 + inner + size * 0.75
        c.setFont(font, size)
        c.drawString(tx, ty, value)
        ty -= size * 0.25 + between


def sheets(units, path, start=1, outline=False, offset=(0.0, 0.0)):
    s = SHEET
    per_sheet = s["cols"] * s["rows"]
    labels = [u for u in units for _ in range(COPIES)]
    slots = list(range(start - 1, start - 1 + len(labels)))
    c = canvas.Canvas(str(path), pagesize=A4)
    c.setTitle("OpenSoaringBridge WiFi labels")
    page_h = A4[1]
    page = 0
    for slot, (ssid, password) in zip(slots, labels):
        if slot // per_sheet != page:
            c.showPage()
            page = slot // per_sheet
        i = slot % per_sheet
        col, row = i % s["cols"], i // s["cols"]
        lx = (s["left"] + col * s["pitch_x"] + offset[0]) * mm
        top = (s["top"] + row * s["pitch_y"] + offset[1]) * mm
        ly = page_h - top - s["h"] * mm
        if outline:
            c.setLineWidth(0.3)
            c.rect(lx, ly, s["w"] * mm, s["h"] * mm)
        draw_label(c, lx, ly, FIELD_W * mm, s["h"] * mm, ssid, password)
        # cut line for the box copy: dashed over the full height, with solid ticks at the
        # edges so it can still be found if the dashes print faint
        cx = lx + CUT_X * mm
        c.setLineWidth(0.4)
        for y0, y1 in ((ly, ly + 2.5 * mm), (ly + s["h"] * mm - 2.5 * mm, ly + s["h"] * mm)):
            c.line(cx, y0, cx, y1)
        c.saveState()
        c.setLineWidth(0.3)
        c.setStrokeGray(0.4)
        c.setDash(2, 2)
        c.line(cx, ly + 2.5 * mm, cx, ly + s["h"] * mm - 2.5 * mm)
        c.restoreState()
    if outline and not labels:      # an empty alignment sheet
        for i in range(per_sheet):
            col, row = i % s["cols"], i // s["cols"]
            c.rect((s["left"] + col * s["pitch_x"] + offset[0]) * mm,
                   page_h - (s["top"] + row * s["pitch_y"] + offset[1] + s["h"]) * mm,
                   s["w"] * mm, s["h"] * mm)
    c.showPage()
    c.save()
    last = slots[-1] + 1 if slots else start - 1
    return page + 1, last % per_sheet + 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    a_col = sub.add_parser("collect", help="read units connected by USB into out/units.csv")
    a_col.add_argument("port", nargs="*", help="only these ports, e.g. COM17 (default: all)")
    a_add = sub.add_parser("add", help="add a unit by hand")
    a_add.add_argument("ssid")
    a_add.add_argument("password")
    a_sh = sub.add_parser("sheet", help="make out/labels.pdf")
    a_sh.add_argument("ssid", nargs="*", help="only these units (default: all in units.csv)")
    a_sh.add_argument("--start", type=int, default=1, help="first free label, 1..14")
    a_sh.add_argument("--outline", action="store_true", help="draw the label outlines")
    a_sh.add_argument("--offset", default="0,0", help="shift X,Y in mm (+ = right, down)")
    a = ap.parse_args()

    if a.cmd == "collect":
        collect(a.port)
    elif a.cmd == "add":
        save_unit(a.ssid, a.password)
    else:
        units = load_units()
        missing = [s for s in a.ssid if s not in units]
        if missing:
            sys.exit(f"not in units.csv: {', '.join(missing)}")
        chosen = [(s, units[s]) for s in (a.ssid or units)]
        if not chosen and not a.outline:
            sys.exit("no units: run 'collect' or 'add' first (or use --outline for a test sheet)")
        if not 1 <= a.start <= SHEET["cols"] * SHEET["rows"]:
            sys.exit("--start is 1 to 14")
        OUT.mkdir(exist_ok=True)
        path = OUT / "labels.pdf"
        dx, dy = (float(v) for v in a.offset.split(","))
        n, nxt = sheets(chosen, path, a.start, a.outline, (dx, dy))
        print(f"{len(chosen)} units, {len(chosen) * COPIES} labels on {n} sheet(s) -> {path}")
        if chosen:
            print(f"next free label on the last sheet: {nxt}")


if __name__ == "__main__":
    main()
