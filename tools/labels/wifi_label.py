"""WiFi label for one OpenSoaringBridge unit: its WiFi name, its password and a QR code
that joins the network. Stick it on the base's underside (enclosure README, "Labels").

Read the values from a unit on USB (PROG switch on, laptop on the USB-A port). The script
restarts the unit and reads its start-up log:
    python wifi_label.py --port COM7
Or give them by hand, e.g. from the portal's Settings > Wi-Fi page:
    python wifi_label.py --ssid OpenSoaringBridge-8D3A --password K7RX-9QMH-4TPA

Writes out/<WiFi name>.pdf, one page at the label's size (default 55 x 22 mm). Print it at
100 % (no "fit to page") on a label printer or on sticker paper. out/ is not in git: the
labels hold the units' passwords, and this repository is public.

Needs reportlab (PDF and QR code) and, for --port, pyserial: pip install reportlab pyserial
"""
import argparse
import re
import sys
import time
from pathlib import Path

from reportlab.graphics import renderPDF
from reportlab.graphics.barcode.qr import QrCodeWidget
from reportlab.graphics.shapes import Drawing
from reportlab.lib.units import mm
from reportlab.pdfbase.pdfmetrics import stringWidth
from reportlab.pdfgen import canvas

OUT = Path(__file__).parent / "out"
# What the firmware logs at every start (app_main.cpp, wifi_ap/ap.cpp)
PASS_RE = re.compile(r"WiFi: this unit's own password is (\S+)")
SSID_RE = re.compile(r"AP up: ssid='([^']*)'")


def read_from_unit(port, timeout=20.0):
    """Restart the unit through its USB console (the ESP32-S3's own USB serial, which
    resets on RTS) and read the WiFi name and password from the start-up log."""
    import serial
    ssid = password = None
    with serial.Serial(port, 115200, timeout=0.5) as s:
        s.dtr = False           # IO0 high: a normal start, not the download mode
        s.rts = True            # EN low: reset
        time.sleep(0.2)
        s.rts = False
        end = time.monotonic() + timeout
        while time.monotonic() < end and not (ssid and password):
            line = s.readline().decode("utf-8", "replace")
            if m := PASS_RE.search(line):
                password = m.group(1)
            if m := SSID_RE.search(line):
                ssid = m.group(1)
    if not (ssid and password):
        sys.exit(f"{port}: no {'WiFi name' if not ssid else 'password'} in the start-up log "
                 f"within {timeout:.0f} s. Is the PROG switch on, and is the console on this port?")
    return ssid, password


def wifi_qr_text(ssid, password):
    """The text phones read as "join this network" (WPA2 personal)."""
    def esc(v):
        return re.sub(r'([\\;,:"])', r"\\\1", v)
    return f"WIFI:T:WPA;S:{esc(ssid)};P:{esc(password)};;"


def fit(text, font, max_pt, width):
    """The largest font size, up to max_pt, at which text fits in width (points)."""
    return min(max_pt, max_pt * width / stringWidth(text, font, max_pt))


def label_pdf(path, ssid, password, w_mm, h_mm):
    w, h = w_mm * mm, h_mm * mm
    c = canvas.Canvas(str(path), pagesize=(w, h))
    c.setTitle(f"WiFi label {ssid}")
    margin = 1.0 * mm
    # QR code on the left, as tall as the label allows (its quiet zone is inside it)
    qr_size = h - 2 * margin
    qr = QrCodeWidget(wifi_qr_text(ssid, password), barLevel="M", barBorder=2)
    x0, y0, x1, y1 = qr.getBounds()
    d = Drawing(qr_size, qr_size, transform=[qr_size / (x1 - x0), 0, 0, qr_size / (y1 - y0), 0, 0])
    d.add(qr)
    renderPDF.draw(d, c, margin, margin)
    # Text on the right: a caption over each value. The password is in a fixed-width font,
    # so each character reads on its own.
    tx = margin + qr_size + 1.5 * mm
    tw = w - tx - margin
    rows = [("WiFi", "Helvetica", 6.5), (ssid, "Helvetica-Bold", 8.0),
            ("Password", "Helvetica", 6.5), (password, "Courier-Bold", 10.5)]
    sizes = [fit(t, f, s, tw) for t, f, s in rows]
    gap = (h - 2 * margin - sum(sizes)) / (len(rows) + 1)
    y = h - margin
    for (text, font, _), size in zip(rows, sizes):
        y -= gap + size * 0.8
        c.setFont(font, size)
        c.drawString(tx, y, text)
        y -= size * 0.2
    c.showPage()
    c.save()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--port", help="the unit's USB console, e.g. COM7")
    ap.add_argument("--ssid", help="WiFi name, e.g. OpenSoaringBridge-8D3A")
    ap.add_argument("--password", help="the unit's WiFi password")
    ap.add_argument("--size", default="55x22", help="label size in mm, W x H (default 55x22)")
    a = ap.parse_args()
    if a.port:
        ssid, password = read_from_unit(a.port)
    elif a.ssid and a.password:
        ssid, password = a.ssid, a.password
    else:
        ap.error("give --port, or both --ssid and --password")
    if not 8 <= len(password) <= 63:
        sys.exit(f"password {password!r}: a WPA2 password has 8 to 63 characters")
    w_mm, h_mm = (float(v) for v in a.size.lower().split("x"))
    OUT.mkdir(exist_ok=True)
    path = OUT / f"{re.sub(r'[^A-Za-z0-9_.-]', '_', ssid)}.pdf"
    label_pdf(path, ssid, password, w_mm, h_mm)
    print(f"{ssid}  {password}  ->  {path}")


if __name__ == "__main__":
    main()
