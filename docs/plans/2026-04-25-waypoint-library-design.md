# Waypoint library — design

Date: 2026-04-25
Status: design approved, implementation pending (Phase 6b)

## Problem

The current Waypoints screen ([index.html](../../firmware/components/http_api/assets/index.html) `view-waypoints`) presents a confusing import UI (manual format dropdown + file picker + paste textarea, all visible at once) and the backend handlers at [server.cpp:1013-1030](../../firmware/components/http_api/src/server.cpp#L1013-L1030) are stubs. There is nowhere to persist a library; users cannot save anything to the device.

We need a clear, persistent, device-resident waypoint library that survives reboot, works without an SD card inserted, and supports import from either a PC upload or an SD-card file.

## Constraints

- Target capacity: **1000 waypoints**. ~120 KB at typical CUP density.
- Hardware: ESP32-S3, 16 MB flash. NVS is too small (24 KB) and wrong-shape (key/value, not blob). 8 MB unpartitioned flash is reserved per [partitions.csv](../../firmware/partitions.csv) for "future data partition (e.g. onboard FATFS for IGC archive when SD is absent)".
- SD card is **optional** (Kconfig-gated). Library must work without it.
- Power-loss safety: a half-written library must never replace a working one.

## Architecture

**Library is the source of truth on internal flash.** SD is a transport medium for import/export, not the live store.

### Storage

New partition in [partitions.csv](../../firmware/partitions.csv), carved from the spare 8 MB:

```
wplib,     data, littlefs, 0x820000, 0x80000   # 512 KB
```

Mounted at `/wplib` via `joltwallet/littlefs`. Single file: `/wplib/library.cup`. CUP text is stored verbatim — it is the wire format already, so no double conversion. 1000 entries × ~120 B fits 4× over in 512 KB. LittleFS handles wear levelling.

### `wp_store` component

New sibling to `sd_store` and `config_store`:

```cpp
namespace wp_store {
    struct Waypoint {
        std::string name, code;
        double lat, lon;
        int elev_m;
        std::string style, desc;
    };
    void init();                                   // mount, format if blank
    std::vector<Waypoint> list();
    bool replace_all(std::span<const Waypoint>);   // atomic rewrite
    bool add(const Waypoint&);                     // for manual + Add
    bool remove(const std::string& name);
    bool export_to_sd();                           // /sdcard/waypoints/library.cup
}
```

Atomic commit in `replace_all`:
1. Validate count ≤ 1000.
2. Write `/wplib/library.cup.tmp`.
3. `fsync` + `rename` over the live file.
4. On failure, `.tmp` is unlinked; live library is untouched.

In-RAM cache is rebuilt from the file at mount; mutations go through the cache and the file together.

### Parsers

Live in `telemetry` (host-testable). The JS code at [index.html:2773-2802](../../firmware/components/http_api/assets/index.html#L2773-L2802) is the reference for CUP parsing.

```cpp
namespace telemetry {
    enum class WpFormat { cup, gpx, csv, unknown };
    WpFormat detect_format(std::string_view text);
    std::expected<std::vector<wp_store::Waypoint>, ParseError> parse_cup(std::string_view);
    // parse_gpx, parse_csv → return ParseError{"unsupported_format"} for v1
}
```

Format priority: **CUP for v1.** GPX/CSV are stubbed but `detect_format()` runs so wrong-format uploads get a clear error.

### HTTP API

Replaces the two stubs in [server.cpp:1013-1030](../../firmware/components/http_api/src/server.cpp#L1013-L1030):

| Method | Path | Purpose |
|--|--|--|
| `GET`  | `/api/waypoints`                  | Library as JSON array |
| `PUT`  | `/api/waypoints`                  | Replace library (Save button) |
| `POST` | `/api/waypoints/preview`          | Parse body, return summary; **no commit** |
| `POST` | `/api/waypoints/import`           | Parse + commit (Replace) |
| `GET`  | `/api/sd/waypoints`               | List `*.cup/*.gpx/*.csv` in `/sdcard/waypoints/` |
| `POST` | `/api/waypoints/preview?sd=<file>` | Preview from SD file |
| `POST` | `/api/waypoints/import?sd=<file>` | Import from SD file |
| `GET`  | `/api/waypoints/export`           | Download library as `.cup` |
| `POST` | `/api/waypoints/export?sd=1`      | Write `library.cup` to SD |

**Wire format**: file body is sent raw (`Content-Type: text/plain`), not multipart. Browser side: `fetch(url, {method:'POST', body: text})`.

**Preview response**:
```json
{ "format": "cup",
  "count": 312,
  "sample": [{"name":"Vinon","lat":43.7567,"lon":5.8089}, …],
  "warnings": ["line 14: missing elevation, defaulted to 0"] }
```

**Error matrix**:
- No SD → SD endpoints return `503 {error:"sd_not_present"}`.
- Parse fail → `400 {error:"parse_failed", line:N, reason:"..."}`.
- Over 1000 → `413 {error:"too_many", count:N, limit:1000}`.
- Partition full → `507`.

Declaration handler at [server.cpp:1217](../../firmware/components/http_api/src/server.cpp#L1217) is unchanged — task building still passes inline `{name,lat,lon}` per waypoint; the library is just a picker source.

## UI

Two clearly distinct import sources via radio toggle (not parallel always-enabled inputs), no format dropdown (auto-detect), preview-before-commit modal, library editing buffered in browser RAM and committed on Save.

```
┌─ Waypoints ──────────────────────────────────────┐
│ ┌─ Import (replaces library) ──────────────────┐ │
│ │ ⬡ From file                                  │ │
│ │   [Choose file…]  format auto-detected       │ │
│ │ ⬡ From SD card           [↻ refresh]         │ │
│ │   ▾ pick a file (greyed when no SD)          │ │
│ │           [Preview]                          │ │
│ └──────────────────────────────────────────────┘ │
│ ┌─ Library · 247 waypoints ────────────────────┐ │
│ │ [Search…]                          [+ Add]   │ │
│ │  Vinon              43.7567 5.8089  ✎  🗑    │ │
│ │  …                                           │ │
│ │  [Save library]   [Export to PC]   [→ SD]    │ │
│ └──────────────────────────────────────────────┘ │
└──────────────────────────────────────────────────┘
```

Why an explicit Save button rather than auto-save: a 120 KB partition rewrite per row-edit would be wasteful; explicit save is honest about what's happening. Imports bypass Save and commit straight to flash on confirmation, otherwise "Replace library" wouldn't actually replace anything until Save was clicked.

## Decisions made

- **Replace-on-import semantics** (not merge). Cleanest, mirrors desktop tools, the manual `+ Add` covers the build-from-multiple-sources case.
- **CUP-only for v1.** GPX/CSV deferred; auto-detection still gives clear errors.
- **Internal flash, not SD, as source of truth.** Device must work without SD.
- **Verbatim CUP text on flash, not normalized JSON or binary.** Same wire format throughout.

## Out of scope (deferred or rejected)

- GPX / CSV parsers (Phase 6c).
- Merge import.
- Paste-textarea (rare use; can return as third radio if asked).
- In-place row editing of lat/lon. `+ Add` covers correction; row-edit is YAGNI for a 1000-entry list with Replace semantics.

## Implementation phases

This work is "Phase 6b" per the existing stub comments.

- **6b.1** — `wplib` partition, `wp_store` component skeleton, mount on boot. Host test for round-trip through `replace_all`/`list`.
- **6b.2** — `parse_cup` + `detect_format` in `telemetry`. Host tests using the example CUP plus crafted error cases. GPX/CSV stubs return `unsupported_format`.
- **6b.3** — Replace HTTP stubs with the nine routes above. Add `sd_store::list_dir` helper symmetric with `list_igc`.
- **6b.4** — Rebuild the Waypoints view in [index.html](../../firmware/components/http_api/assets/index.html). Update mock API at line 1885.

## Verification gate

End-to-end before closing the phase: upload example `.cup` from PC → replace library → reboot device → confirm library survives → copy file to SD → re-import from SD → export back to SD → pull card → byte-compare on laptop with the original (modulo any CRLF normalization).
