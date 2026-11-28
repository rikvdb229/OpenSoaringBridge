# Task readback in the FLARM declaration panel

**Date:** 2026-05-05
**Status:** Design — implementation pending

Surface the FLARM's declared task (name + waypoints) under the existing
"Read back from FLARM" button on the Declaration card. Closes the
roadmap item the placeholder note has been carrying since 2026-04-25:
"surfacing the waypoints here is on the roadmap. For now, IGC C-records
after flight remain the authoritative confirmation."

The infrastructure has been in place for a while:
[`Router::send_and_wait_pflac_multi`](../../firmware/components/router/src/router.cpp)
already collects the multi-line `$PFLAC,A,TASK,…` reply per FTD-014
§4.1.16 and returns a `PflacResultMulti` with `vector<string> values`.
This change wires that into a new HTTP route, parses the C-records, and
renders the result in the existing readback panel.

## Gating

Show the task panel iff `capabilities.CAP` contains the substring `IGC`.
Non-IGC Classic devices (e.g. `CAP=SD;BARO`) don't expose `$PFLAC,R,TASK`
and instead get the existing fallback note pointing at IGC C-records
post-flight.

CAP-based gating has a known soft spot — a memory note from 2026-04-27
flags one PowerMouse+ unit reporting `CAP=SD;BARO` despite emitting IGC
A-records. We accept that risk: it would only hide the panel on that
device, not break it. If real users hit it, switch to a runtime probe.

## Server

**New route:** `GET /api/declaration` (parallels existing
`POST /api/declaration`).

Wraps in `dispatch_async` (multi-line readback blocks for the full
`collect_ms` window, can't sit on the httpd thread). Calls
`router.send_and_wait_pflac_multi("TASK", 2000)` — 2 s window matches
PowerFLARM's typical reply burst.

**Response shape (HTTP 200 in all cases — failures are data, not
transport errors, matching the existing `/api/flarm/settings` POST
convention):**

```json
{
  "ok": true,
  "name": "BENCH-DECL-1",
  "waypoints": [
    {"name": "Les Eplatures", "lat": 47.08367, "lon": 6.79283},
    {"name": "Yverdon",       "lat": 46.78333, "lon": 6.65000}
  ]
}
```

Failure shape:

```json
{"ok": false, "status": "empty|timeout|busy|error|send_failed", "error": "..."}
```

`status` mirrors `PflacResultMulti::Status` lower-cased.

### C-record parser

New helper in `firmware/components/router/`:

```cpp
struct CRecordWp { std::string name; double lat; double lon; };
std::optional<CRecordWp> parse_c_record(std::string_view tail);
```

Parses `C4658600N00651800E,Yverdon` → `{name="Yverdon", lat=46.973333,
lon=6.863333}`. Tolerates leading whitespace; rejects malformed input
(missing `C` prefix, missing direction letter, non-numeric digits) by
returning `nullopt`. Caller skips and logs at WARN.

DDMM.mmmm conversion: degrees = whole / 100; minutes = whole - degrees *
100; decimal = degrees + minutes / 60. Sign from the direction letter.

### Multi-line interpretation

Per FTD-014 §4.1.16, the response is:
- `$PFLAC,A,TASK,<task name>` — line 0
- `$PFLAC,A,TASK,Cdddmmmmmlat,dddmmmmmlon,<wp name>` — N waypoint lines
- `$PFLAC,A,TASK` — empty terminator (already excluded by router)

The handler treats `values[0]` as the task name and `values[1..N]` as
waypoint C-records.

## Client

**Gating:** the existing `btn-readback-decl` handler at
[`index.html`](../../firmware/components/http_api/assets/index.html) line
~5048 fires the identity readback. We add a parallel `/api/declaration`
call when `capabilities.CAP` includes `IGC`. Both fetches via
`Promise.all` so the click latency stays bounded by the slower of the
two (≈ 2-3 s).

**HTML additions** inside `#decl-readback`, after the identity `<dl>`,
before the existing `#rb-task-note`:

```html
<div id="rb-task-block" style="display:none; margin-top:10px;">
  <b>Declared task:</b>
  <div id="rb-task-name" class="mono" style="margin-top:4px;">—</div>
  <ol id="rb-task-wps" class="mono dim" style="margin:6px 0 0 18px; padding:0;"></ol>
  <div id="rb-task-empty" class="dim" style="display:none; font-size:12px;">
    No task declared on this FLARM.
  </div>
</div>
```

**Render function:** lat/lon as `46.97667°N, 6.86333°E` (5 decimal
places, signed → cardinal letter for readability).

**Existing `#rb-task-note`:** repurposed. Hidden when the IGC gate
triggers (the new block carries the task). Otherwise shows
"Task waypoints aren't readable from this device — verify via IGC
C-records after the flight." (the non-IGC fallback already in the
existing string).

**Status mapping:**

| Server `status` | UI |
|---|---|
| `ok` + waypoints | render task name + WP list |
| `ok` + empty | "No task declared on this FLARM" |
| `empty` / `timeout` | block hidden, fallback note shown |
| `busy` | inline note: "FLARM busy — try again." |
| `error` | inline note: "FLARM rejected the read: <error>." |
| `send_failed` | inline note: "Bridge could not send the read." |

## What we're NOT doing

- **No mismatch highlighting.** The primary use case is across-power-
  cycle verification, when the form fields are typically empty. In-
  session same-task highlighting can come later if proven missing.
- **No raw C-record display.** Pilot-facing portal stays clean.
  Power-user debugging stays in the bridge log via UART byte trace.
- **No SeeYou .cup export of the read-back task.** Out of scope; the
  parsing helper is reusable when that day comes.
- **No new route for arbitrary `PFLAC,R,KEY` (the "B" debug endpoint
  proposed earlier).** The dedicated `/api/declaration` GET is the
  cleaner pair with the POST and avoids exposing a generic write/read
  PFLAC interface from the portal.

## Files touched

| File | Change |
|---|---|
| `firmware/components/router/include/router/c_record.hpp` *(new)* | `CRecordWp` + `parse_c_record()` |
| `firmware/components/router/src/c_record.cpp` *(new)* | Parser implementation |
| `firmware/components/router/CMakeLists.txt` | Add the new .cpp |
| `firmware/components/http_api/include/http_api/server.hpp` | Declare handler |
| `firmware/components/http_api/src/server.cpp` | Register `GET /api/declaration` |
| `firmware/components/http_api/src/routes_flarm.cpp` | Implement handler |
| `firmware/components/http_api/assets/index.html` | HTML + JS additions |
| `firmware/host_tests/c_record/` *(new)* | CMake + test cases |

## Implementation order

1. **Parser + host test.** Write `parse_c_record`, host test, run, green.
   No reflash.
2. **Server route.** Wire handler + register. Flash. Verify with
   `curl http://<bridge>/api/declaration` from PowerShell.
3. **Client wiring.** Extend readback handler, reflash, hard-refresh
   browser, click Read back, render OK.
4. **Across-power-cycle verification (test #3).** Power-cycle PowerMouse,
   click Read back, confirm task persists.

## Done criteria

- Host test passes (valid N/S, valid E/W, no name, leading whitespace,
  malformed inputs).
- Curl against `/api/declaration` on PowerMouse with a declaration
  returns valid `{ok:true, name, waypoints[…]}`.
- Curl on non-IGC Classic returns `{ok:false, status:"empty"}` or
  `"timeout"` without crashing the bridge.
- Browser button: PowerMouse renders the task; non-IGC Classic doesn't
  render the panel and shows the existing fallback note.
- `idf.py build` warnings-clean for new files.
- `max_uri_handlers` cap (currently 64 per project memory) checked
  before flash — adding one route should be safe but the boot-loop
  failure mode is silent at runtime.

## Test #3 outcome (deferred until feature lands)

Once the readback works, the actual test #3 ("does PowerMouse persist
declarations across power-cycle?") becomes: declare → click Read back
→ power-cycle → click Read back. Save the result as a project memory
entry, and update
`memory/project_xcsoar_declaration_diagnosis_2026-04-25.md` to either
confirm the prediction or contradict it.
