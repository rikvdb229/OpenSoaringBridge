#!/usr/bin/env python3
"""Build-time portal bundler.

Reads three sources:
    assets/portal.html  - shell with /* INJECT_CSS */ and /* INJECT_JS */ markers
    assets/portal.css   - all CSS (no <style> tags)
    assets/portal.js    - all JS  (no <script> tags)

Inlines CSS/JS into the shell, gzips with max compression, writes one
gzip blob to --out. The blob is embedded into the firmware via
EMBED_FILES and served with Content-Encoding: gzip from
src/routes_status.cpp::root_handler.

Best practice ESP32 portal pattern (WLED, Tasmota, ESPHome): one
request, gzipped over the air, sources kept editable.
"""
import argparse
import gzip
import sys
from pathlib import Path

CSS_MARKER = "/* INJECT_CSS */"
JS_MARKER = "/* INJECT_JS */"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True, help="assets directory")
    ap.add_argument("--out", required=True, help="output .gz path")
    args = ap.parse_args()

    src = Path(args.src)
    # encoding="utf-8-sig" silently strips a leading BOM if a Windows editor
    # added one on save. The browser doesn't care, but a BOM in the middle
    # of a gzip stream costs 3 bytes per cold load, and `﻿` showing up
    # in `<head>` looks broken in DevTools.
    html = (src / "portal.html").read_text(encoding="utf-8-sig")
    # Strip exactly one trailing newline (the convention most editors add
    # on save). The marker sits on its own line in portal.html so the
    # newlines around the injected content come from the template itself.
    css = (src / "portal.css").read_text(encoding="utf-8-sig")
    if css.endswith("\n"):
        css = css[:-1]
    js = (src / "portal.js").read_text(encoding="utf-8-sig")
    if js.endswith("\n"):
        js = js[:-1]

    if CSS_MARKER not in html:
        print(f"error: {CSS_MARKER} not found in portal.html", file=sys.stderr)
        return 1
    if JS_MARKER not in html:
        print(f"error: {JS_MARKER} not found in portal.html", file=sys.stderr)
        return 1

    bundled = html.replace(CSS_MARKER, css, 1).replace(JS_MARKER, js, 1)
    raw = bundled.encode("utf-8")
    # mtime=0 => reproducible builds (no timestamp in gzip header).
    gz = gzip.compress(raw, compresslevel=9, mtime=0)

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(gz)

    pct = 100.0 * len(gz) / len(raw)
    print(
        f"bundle_portal: {len(raw):>7} bytes raw -> {len(gz):>6} bytes gz ({pct:.1f}%)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
