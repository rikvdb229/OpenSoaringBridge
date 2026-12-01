"""Build the manual PDF from its Markdown source.

    python tools/manual/build_manual.py [source.md]

Reads  docs/manual/OpenSoaringBridge-V1.0-manual.md, or the file named
Writes the .html and .pdf next to it

Needs Microsoft Edge (or Chrome) for the PDF step. With pypdf installed the
contents list gets page numbers (a second pass); without it the list has none.

The Markdown subset it understands is what the manual uses: headings,
paragraphs, bullet and numbered lists (two levels), tables, block quotes,
images, rules, bold, italic, code and links. Additions:

- Everything before the first `<!-- pagebreak -->` is the title page. Its
  table rows "Document number", "Issue" and "Date" also go in the page footer.
- `<!-- pagebreak -->` starts a new page.
- `<!-- toc -->` becomes the contents list of the sections after it.
- A block quote that starts with **WARNING**, **CAUTION** or **NOTE** is set
  as a boxed notice.
- A table without a heading row whose first cell is a picture puts the picture
  beside the text; `<br>` starts a new line in a cell.
- `{{portal-build}}` becomes the release tag (or commit) that last changed the portal."""
import html, os, re, subprocess, sys, tempfile, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SRC = os.path.join(ROOT, "docs", "manual", "OpenSoaringBridge-V1.0-manual.md")
if __name__ == "__main__" and len(sys.argv) > 1:
    SRC = os.path.abspath(sys.argv[1])
HTML = SRC[:-3] + ".html"
PDF = SRC[:-3] + ".pdf"
PORTAL = "firmware/components/http_api/assets"

MARGIN = "font: 8pt Arial, Helvetica, sans-serif; color: #333;"
CSS = """
@page { size: A4; margin: 18mm 16mm 17mm 16mm;
  @top-left { content: "%(head_l)s"; %(m)s border-bottom: 0.5pt solid #777; padding-bottom: 2mm; margin-bottom: 4mm; vertical-align: bottom; }
  @top-right { content: "%(head_r)s"; %(m)s border-bottom: 0.5pt solid #777; padding-bottom: 2mm; margin-bottom: 4mm; vertical-align: bottom; }
  @bottom-left { content: "%(foot_l)s"; %(m)s border-top: 0.5pt solid #777; padding-top: 2mm; margin-top: 4mm; vertical-align: top; }
  @bottom-right { content: "Page " counter(page) " of " counter(pages); %(m)s border-top: 0.5pt solid #777; padding-top: 2mm; margin-top: 4mm; vertical-align: top; }
}
@page :first { @top-left { content: none; border: 0; } @top-right { content: none; border: 0; }
               @bottom-left { content: none; border: 0; } @bottom-right { content: none; border: 0; } }
body { font-family: Arial, Helvetica, sans-serif; font-size: 9.4pt; line-height: 1.3; color: #000; }
h1, h2, h3 { color: #000; break-after: avoid; }
h2 { font-size: 12.5pt; margin: 13pt 0 5pt; padding-bottom: 2pt; border-bottom: 0.8pt solid #000; }
h3 { font-size: 10.5pt; margin: 9pt 0 3pt; }
p { margin: 4.5pt 0; }
ul, ol { margin: 3pt 0 5pt; padding-left: 17pt; }
li { margin: 1.6pt 0; }
table { border-collapse: collapse; width: 100%%; margin: 5pt 0 7pt; font-size: 9pt; break-inside: auto; }
tr { break-inside: avoid; }
table.keep { break-inside: avoid; }
li { break-inside: avoid; }
p:has(+ table), p:has(+ ul), p:has(+ ol) { break-after: avoid; }
th, td { border: 0.5pt solid #666; padding: 2.4pt 5pt; vertical-align: top; text-align: left; }
th { background: #e6e6e6; font-weight: bold; }
td:empty::after { content: "\\00a0"; }
table.form { table-layout: fixed; }
table.shot { margin: 4pt 0 10pt; font-size: 9.6pt; }
table.shot td { border: 0; padding: 0 0 0 12pt; line-height: 1.5; }
table.shot td:first-child { width: 28%%; padding: 0; }
table.shot img { max-width: 100%%; margin: 0; border: 0.5pt solid #999; }
blockquote { margin: 7pt 0; padding: 4pt 9pt; border: 0.8pt solid #000; break-inside: avoid; }
blockquote.warning { border-width: 1.6pt; }
blockquote p { margin: 2.5pt 0; }
code { font-family: Consolas, "Courier New", monospace; font-size: 9pt; }
hr { border: 0; border-top: 0.5pt solid #888; margin: 10pt 0; }
img { max-width: 64%%; display: block; margin: 6pt auto; }
a { color: #000; text-decoration: none; }
div.pb { break-before: page; height: 0; }
table.toc { margin: 2pt 0 8pt; font-size: 9.6pt; }
table.toc td { border: 0; border-bottom: 0.5pt dotted #999; padding: 2.6pt 0; }
table.toc td.pg { text-align: right; width: 12mm; }
section.title { height: 255mm; display: flex; flex-direction: column; break-after: page; }
section.title h1 { font-size: 30pt; margin: 62mm 0 0; }
section.title h2 { font-size: 16pt; font-weight: normal; margin: 5mm 0 0; padding: 5mm 0 0; border: 0; border-top: 1.6pt solid #000; }
section.title table { margin-top: auto; font-size: 10pt; }
section.title td { padding: 4pt 6pt; }
section.title td:first-child { width: 42mm; font-weight: bold; background: #e6e6e6; }
section.title p { font-size: 9pt; margin: 8pt 0 0; }
"""


def slug(s):
    return re.sub(r"[^a-z0-9]+", "-", s.lower()).strip("-")


def inline(s):
    s = html.escape(s, quote=False)
    s = re.sub(r"`([^`]+)`", lambda m: "<code>%s</code>" % m.group(1), s)
    s = re.sub(r"!\[([^\]]*)\]\(([^)]+)\)", r'<img alt="\1" src="\2">', s)
    s = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r'<a href="\2">\1</a>', s)
    s = re.sub(r"\*\*([^*]+)\*\*", r"<b>\1</b>", s)
    s = s.replace("&lt;br&gt;", "<br>")
    s = re.sub(r"(?<![\w*])\*([^*\n]+)\*(?![\w*])", r"<em>\1</em>", s)
    return s


def cells(line):
    line = line.strip()
    if line.startswith("|"):
        line = line[1:]
    if line.endswith("|"):
        line = line[:-1]
    return [c.strip() for c in line.split("|")]


def convert(md):
    lines = md.replace("\r\n", "\n").split("\n")
    out = []
    i = 0
    para = []

    def flush():
        if para:
            out.append("<p>%s</p>" % inline(" ".join(para)))
            para.clear()

    while i < len(lines):
        ln = lines[i]
        st = ln.strip()
        if not st:
            flush()
            i += 1
            continue
        m = re.match(r"^(#{1,3})\s+(.*)$", ln)
        if m:
            flush()
            lvl = len(m.group(1))
            if lvl == 2:
                out.append('<h2 id="%s">%s</h2>' % (slug(m.group(2)), inline(m.group(2))))
            else:
                out.append("<h%d>%s</h%d>" % (lvl, inline(m.group(2)), lvl))
            i += 1
            continue
        if st == "<!-- toc -->":
            flush()
            out.append("<!-- toc -->")
            i += 1
            continue
        if st == "<!-- pagebreak -->":
            # sections run on; a new page only where the source asks for one
            flush()
            out.append('<div class="pb"></div>')
            i += 1
            continue
        if st == "---":
            flush()
            out.append("<hr>")
            i += 1
            continue
        if st.startswith("|") and i + 1 < len(lines) and re.match(r"^\s*\|[\s:|-]+\|\s*$", lines[i + 1]):
            flush()
            head = cells(ln)
            i += 2
            rows = []
            while i < len(lines) and lines[i].strip().startswith("|"):
                rows.append(cells(lines[i]))
                i += 1
            # A short table is kept on one page; a long one may break between rows.
            keep = len(rows) <= 8
            if any(h for h in head):
                t = ['<table class="keep">' if keep else "<table>"]
            elif rows and rows[0][0].startswith("!["):
                t = ['<table class="shot">']
            else:
                t = ['<table class="form keep">' if keep else '<table class="form">']
            if any(h for h in head):
                t.append("<thead><tr>%s</tr></thead>" % "".join("<th>%s</th>" % inline(h) for h in head))
            t.append("<tbody>")
            for r in rows:
                t.append("<tr>%s</tr>" % "".join("<td>%s</td>" % inline(c) for c in r))
            t.append("</tbody></table>")
            out.append("".join(t))
            continue
        if st.startswith(">"):
            flush()
            block = []
            while i < len(lines) and lines[i].strip().startswith(">"):
                block.append(re.sub(r"^\s*>\s?", "", lines[i]))
                i += 1
            m = re.match(r"\*\*(WARNING|CAUTION|NOTE)\*\*", block[0].strip())
            cls = ' class="%s"' % m.group(1).lower() if m else ""
            out.append("<blockquote%s>%s</blockquote>" % (cls, convert("\n".join(block))))
            continue
        if re.match(r"^\s*([-*]|\d+\.)\s+", ln):
            flush()
            stack = []          # (indent, tag)
            while i < len(lines):
                m = re.match(r"^(\s*)([-*]|\d+\.)\s+(.*)$", lines[i])
                if not m:
                    if lines[i].strip() and lines[i].startswith("  ") and stack:
                        out[-1] = out[-1] + " " + inline(lines[i].strip())   # continuation line
                        i += 1
                        continue
                    break
                indent = len(m.group(1))
                tag = "ol" if m.group(2)[0].isdigit() else "ul"
                while stack and indent < stack[-1][0]:
                    out.append("</li></%s>" % stack.pop()[1])
                if not stack or indent > stack[-1][0]:
                    out.append("<%s>" % tag)
                    stack.append((indent, tag))
                else:
                    out.append("</li>")
                out.append("<li>" + inline(m.group(3)))
                i += 1
            while stack:
                out.append("</li></%s>" % stack.pop()[1])
            continue
        para.append(st)
        i += 1
    flush()
    return "\n".join(out)


def find_browser():
    for p in (r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
              r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
              r"C:\Program Files\Google\Chrome\Application\chrome.exe",
              "/usr/bin/chromium", "/usr/bin/google-chrome"):
        if os.path.exists(p):
            return p
    return None


def toc_html(titles, pages):
    rows = ['<tr><td><a href="#%s">%s</a></td><td class="pg">%s</td></tr>' % (slug(t), inline(t), pages.get(t, ""))
            for t in titles]
    return '<table class="toc"><tbody>%s</tbody></table>' % "".join(rows)


def heading_pages(titles):
    """Page number of each section heading in the PDF just written, or {}."""
    try:
        import pypdf
    except ImportError:
        return {}
    norm = lambda x: re.sub(r"\s+", " ", x).strip()
    texts = [norm(p.extract_text() or "") for p in pypdf.PdfReader(PDF).pages]
    toc_page = next((n for n, t in enumerate(texts) if "Contents" in t), 0)
    found = {}
    for t in titles:
        # last page that has it: the contents list itself also holds every title
        for n in range(len(texts) - 1, toc_page - 1, -1):
            if norm(t) in texts[n]:
                found[t] = n + 1
                break
    return found


def main():
    md = open(SRC, encoding="utf-8").read().replace("\r\n", "\n")
    if "{{portal-build}}" in md:
        # the release tag (or commit) that last changed the portal, and its date
        git = lambda *a: subprocess.run(["git", "-C", ROOT] + list(a), capture_output=True, text=True).stdout.strip()
        rev = git("log", "-1", "--format=%H", "--", PORTAL)
        when = git("log", "-1", "--format=%ad", "--date=format:%d %B %Y", rev) if rev else ""
        name = git("describe", "--tags", "--always", rev) if rev else ""
        md = md.replace("{{portal-build}}", ("%s of %s" % (name, when)) if rev else "unknown")
    title_md, _, rest_md = md.partition("<!-- pagebreak -->")
    meta = dict(re.findall(r"^\|\s*([^|]+?)\s*\|\s*([^|]+?)\s*\|\s*$", title_md, flags=re.M))
    name = re.search(r"^#\s+(.*)$", title_md, flags=re.M).group(1)
    sub = re.search(r"^##\s+(.*)$", title_md, flags=re.M).group(1)
    q = lambda x: x.replace("\\", "").replace('"', "'")
    css = CSS % {"m": MARGIN, "head_l": q(name), "head_r": q(sub),
                 "foot_l": q("%s  \u00b7  Issue %s  \u00b7  %s" % (meta.get("Document number", ""), meta.get("Issue", ""),
                                                     meta.get("Date", "")))}
    titles = re.findall(r"^##\s+(.*)$", rest_md.partition("<!-- toc -->")[2], flags=re.M)
    body = '<section class="title">%s</section>\n%s' % (convert(title_md), convert(rest_md))
    br = find_browser()

    def write(pages):
        doc = ("<!doctype html><html lang='en'><head><meta charset='utf-8'>"
               "<title>%s: %s</title><style>%s</style></head><body>%s</body></html>"
               % (html.escape(name), html.escape(sub), css, body.replace("<!-- toc -->", toc_html(titles, pages))))
        open(HTML, "w", encoding="utf-8", newline="\n").write(doc)
        if not br:
            return False
        if os.path.exists(PDF):
            os.remove(PDF)
        # Its own profile folder: with the user's browser open, a headless start
        # otherwise hands the job to that browser and returns before the file exists.
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as prof:
            subprocess.run([br, "--headless=new", "--disable-gpu", "--no-pdf-header-footer",
                            "--user-data-dir=" + prof,
                            "--print-to-pdf=" + PDF, "file:///" + HTML.replace("\\", "/")],
                           check=False, capture_output=True, timeout=120)
            for _ in range(40):
                if os.path.exists(PDF) and os.path.getsize(PDF) > 0:
                    return True
                time.sleep(0.5)
        return False

    ok = write({})
    print("wrote", HTML)
    if not br:
        print("no Edge or Chrome found: open the HTML and print it to PDF by hand")
        return 1
    if not ok:
        print("the browser did not write the PDF")
        return 1
    pages = heading_pages(titles)
    if pages:
        write(pages)          # second pass: the contents list with page numbers
    print("wrote", PDF, os.path.getsize(PDF), "bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
