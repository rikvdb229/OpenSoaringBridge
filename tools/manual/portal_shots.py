"""Take the portal screenshots for the portal guide.

    python tools/manual/portal_shots.py

Bundles firmware/components/http_api/assets/portal.{html,css,js} into one
page, opens every portal page in headless Edge (or Chrome) at phone width and
writes docs/manual/img/portal/<page>.png.

No board is needed. Opened from a file, the portal runs on its built-in demo
data (MOCK in portal.js), so the pictures are the same on every run and show
no real aircraft, names or positions. A `#page` in the address opens that page.

Run it again after any change to the portal, then rebuild the guide:

    python tools/manual/build_manual.py docs/manual/OpenSoaringBridge-portal-guide.md
"""
import os, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from build_manual import ROOT, find_browser

ASSETS = os.path.join(ROOT, "firmware", "components", "http_api", "assets")
OUT = os.path.join(ROOT, "docs", "manual", "img", "portal")

WIDTH = 390          # CSS pixels the portal is laid out at, a common phone width
WINDOW = 520         # a desktop browser window cannot be narrower than about 500
SCALE = 2            # device pixel ratio of the pictures
# The portal runs in a frame of WIDTH pixels, enlarged to fill the window, so
# the picture shows the phone layout and nothing else.
FRAME = """<!doctype html><meta charset="utf-8"><style>html,body{margin:0;overflow:hidden;background:#fff}
iframe{border:0;display:block;width:%dpx}</style><iframe id="f"></iframe><script>
var z = innerWidth / %d, f = document.getElementById('f');
f.style.zoom = z; f.style.height = (innerHeight / z) + 'px';
f.src = 'portal.html' + location.hash;</script>""" % (WIDTH, WIDTH)
# page (the #hash) and the height in CSS pixels to show, from the top of the page
PAGES = [("traffic", 780), ("status", 880), ("task", 900), ("flights", 600), ("settings", 900),
         ("ports", 760), ("wifi", 980), ("ble", 600), ("flarmcfg", 900), ("library", 760),
         ("sd", 600), ("charge", 600), ("display", 600), ("firmware", 900), ("live", 780), ("rf", 900)]


def bundle():
    rd = lambda n: open(os.path.join(ASSETS, n), encoding="utf-8-sig").read()
    page = rd("portal.html")
    for marker, name in (("/* INJECT_CSS */", "portal.css"), ("/* INJECT_JS */", "portal.js")):
        if marker not in page:
            sys.exit("%s not found in portal.html" % marker)
        page = page.replace(marker, rd(name).rstrip("\n"), 1)
    return page


def main():
    br = find_browser()
    if not br:
        print("no Edge or Chrome found")
        return 1
    os.makedirs(OUT, exist_ok=True)
    failed = []
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        src = os.path.join(tmp, "portal.html")
        open(src, "w", encoding="utf-8", newline="\n").write(bundle())
        frame = os.path.join(tmp, "frame.html")
        open(frame, "w", encoding="utf-8", newline="\n").write(FRAME)
        url = "file:///" + frame.replace("\\", "/")
        for n, (page, height) in enumerate(PAGES):
            png = os.path.join(OUT, page + ".png")
            if os.path.exists(png):
                os.remove(png)
            # a fresh profile per page: no saved theme, pane or session carries over
            subprocess.run([br, "--headless=new", "--disable-gpu", "--hide-scrollbars",
                            "--user-data-dir=" + os.path.join(tmp, "p%d" % n),
                            "--window-size=%d,%d" % (WINDOW, round(height * WINDOW / WIDTH)),
                            "--force-device-scale-factor=%d" % SCALE, "--allow-file-access-from-files",
                            "--virtual-time-budget=6000", "--lang=en-US",
                            "--screenshot=" + png, url + "#" + page],
                           check=False, capture_output=True, timeout=120)
            for _ in range(40):
                if os.path.exists(png) and os.path.getsize(png) > 0:
                    break
                time.sleep(0.5)
            else:
                failed.append(page)
                continue
            print("wrote", png, os.path.getsize(png), "bytes")
    if failed:
        print("no picture for:", ", ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
