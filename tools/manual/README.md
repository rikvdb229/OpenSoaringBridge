# Manual and portal guide

Two documents are built from Markdown in `docs/manual/`:

| Document | Source | Changes when |
|---|---|---|
| OSB-MAN-001, Installation and Operating Manual | `OpenSoaringBridge-V1.0-manual.md` | the hardware, the installation rules or a limitation changes. A new issue needs the owner's review: installers reference it on EASA Form 123. |
| OSB-MAN-002, Portal Guide | `OpenSoaringBridge-portal-guide.md` | the portal changes. Not installation data; regenerate freely. |

## Build

```
python tools/manual/build_manual.py                                              # the manual
python tools/manual/build_manual.py docs/manual/OpenSoaringBridge-portal-guide.md  # the guide
```

Needs Edge or Chrome. With `pypdf` installed the contents list gets page numbers.

## Regenerating the portal guide after a firmware change

1. `python tools/manual/portal_shots.py` retakes every picture in `docs/manual/img/portal/`
   from the portal sources. No board is needed: the portal runs on its demo data.
2. `git diff --stat docs/manual/img/portal` shows which pages look different.
3. Update the text of those pages in the guide. Raise the issue number and date on its
   title page. The firmware version on the title page fills itself in from the git tag.
4. Build the guide and look at the PDF.

Steps 1 and 4 are scripts. Step 3 is the only part that needs reading and writing, and
this prompt hands it to a Claude Code session:

> The portal has changed since the Portal Guide was written. Run
> `python tools/manual/portal_shots.py`, then compare
> `docs/manual/OpenSoaringBridge-portal-guide.md` with the new pictures in
> `docs/manual/img/portal/` and with `firmware/components/http_api/assets/portal.html`.
> Correct every statement, label and step in the guide that no longer matches the
> portal, add pages or settings that are new, and remove what is gone. Quote labels
> exactly as the portal shows them. Keep the structure, the formal wording and the
> notices; do not add anything the portal does not show. Raise the issue number and
> the date, rebuild with `python tools/manual/build_manual.py
> docs/manual/OpenSoaringBridge-portal-guide.md`, check the PDF pages as images, and
> list what changed. Do not edit OSB-MAN-001; if a change affects it (a limitation, a
> ground-only function, the port settings for a transponder), say so instead.

## What the demo data does not show

The pictures come from the portal's built-in demo data (`MOCK` in `portal.js`). Some
pages are therefore plain: no traffic on the radar, no flights listed, dashes on the
Firmware and Live monitor pages. Better pictures need better demo data in `portal.js`,
not a change to the script.
