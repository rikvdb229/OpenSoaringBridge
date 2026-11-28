# Pilot library — design

Date: 2026-04-26
Status: design approved, implementation pending (Phase 6c)

## Problem

The current Pilots screen ([index.html](../../firmware/components/http_api/assets/index.html) `view-pilots`) lets the user add a row, type a name, and click "Save pilots" — but the backend handler at [server.cpp:994-1006](../../firmware/components/http_api/src/server.cpp#L994-L1006) is a stub. `GET` returns `[]`, `PUT` drains the body and logs "stub". The roster cannot be persisted, exported, or shared between devices.

Clubs want to maintain the pilot list once on a PC and load it on every bridge in the fleet. Today there is no path for that.

## Constraints

- Target capacity: **500 pilots**. ~20 KB at typical name density (40 B per JSON object incl. brackets and quoting). Larger than any single club roster we expect; if a federation file is bigger, it can be split.
- Hardware: ESP32-S3, 16 MB flash. Reuse the existing 512 KB LittleFS partition currently named `wplib` (see [partitions.csv:7](../../firmware/partitions.csv#L7)) for both waypoints and pilots — pilot JSON adds ≈4% to its footprint.
- SD card is **optional** (Kconfig-gated). Library must work without it; SD is import/export transport only.
- Power-loss safety: a half-written roster must never replace a working one.
- Pre-production hardware: partition reorganisation is acceptable. No migration story is required for the `wplib` → `userdata` rename.

## Architecture

**Library is the source of truth on internal flash.** SD is a transport medium for import/export, not the live store. Same model as the waypoint library — by design, so users have one mental model for both.

### Storage

Rename the existing `wplib` partition entry in [partitions.csv](../../firmware/partitions.csv) to a neutral name and host both libraries side-by-side:

```
userdata,  data, littlefs, 0x820000, 0x80000   # 512 KB (was: wplib)
```

Mounted at `/userdata` via `joltwallet/littlefs`. Files:

- `/userdata/library.cup`  — waypoint library (existing, verbatim CUP text)
- `/userdata/pilots.json`  — pilot library (new)

JSON is the on-disk format too — same as the wire format, no double conversion. 500 entries × ~40 B ≈ 20 KB; LittleFS handles wear levelling.

### `pilot_store` component

New sibling to `wp_store`, `sd_store`, and `config_store`:

```cpp
namespace pilot_store {
    struct Pilot {
        std::string name;
    };
    void init();                                  // mount (shared with wp_store), load
    std::vector<Pilot> list();
    bool replace_all(std::span<const Pilot>);     // atomic rewrite
    bool add(const Pilot&);                       // for + Add button
    bool remove(const std::string& name);
    bool export_to_sd();                          // /sdcard/pilots/pilots.json
}
```

Mount is shared with `wp_store` — whichever component runs `init()` first mounts `/userdata`; the other no-ops on the mount call. Encapsulate the mount inside a small `userdata_fs::ensure_mounted()` helper to make the shared ownership explicit.

Atomic commit in `replace_all`:
1. Validate count ≤ 500, no duplicate names, no empty names.
2. Write `/userdata/pilots.json.tmp`.
3. `fsync` + `rename` over the live file.
4. On failure, `.tmp` is unlinked; live library is untouched.

In-RAM cache is rebuilt from the file at mount; mutations go through the cache and the file together.

### Parser

Lives in `telemetry` (host-testable) for symmetry with `parse_cup`, even though JSON parsing is one cJSON call:

```cpp
namespace telemetry {
    std::expected<std::vector<pilot_store::Pilot>, ParseError> parse_pilots_json(std::string_view);
}
```

The parser enforces the schema — top-level array, each element an object with a non-empty string `name`, no duplicates, count ≤ 500. Anything else returns `ParseError{line, reason}` (line is best-effort from cJSON's error pointer). Unknown extra fields per object are accepted and ignored, leaving room for future additions (`license_no`, `fai_id`) without bumping a schema version.

### HTTP API

Replaces the stub at [server.cpp:994-1006](../../firmware/components/http_api/src/server.cpp#L994-L1006):

| Method | Path | Purpose |
|--|--|--|
| `GET`  | `/api/pilots`                  | Library as JSON array |
| `PUT`  | `/api/pilots`                  | Replace library — body **or** `?sd=<file>` |
| `GET`  | `/api/sd/pilots`               | List `*.json` in `/sdcard/pilots/` |
| `GET`  | `/api/pilots/export`           | Download library as `pilots.json` |
| `POST` | `/api/pilots/export?sd=1`      | Write `pilots.json` to SD |

Five endpoints, vs. nine for waypoints. The collapse is justified: JSON is structured at the boundary so there is no `/preview` step (the browser parses and counts locally), and Save and Import both take the same JSON, so they collapse to one `PUT`. The UI keeps two distinct buttons (Save vs. Import) for clarity but both hit `PUT /api/pilots`.

**Wire format**: request body is JSON (`Content-Type: application/json`):

```json
[{"name":"Alice Smith"}, {"name":"Bob Jones"}]
```

**`PUT` response**:

```json
{"ok": true, "count": 247, "replaced": 198}
```

`replaced` is the previous count, so the toast can say "247 pilots imported (was 198)".

**Error matrix** (mirrors waypoint API):

- No SD → SD endpoints return `503 {error:"sd_not_present"}`.
- Parse fail → `400 {error:"parse_failed", line:N, reason:"..."}`.
- Schema fail → `400 {error:"schema", reason:"duplicate_name|empty_name|missing_name|...", value:"..."}`.
- Over 500 → `413 {error:"too_many", count:N, limit:500}`.
- Partition full → `507`.

The Declare typeahead at [index.html:2728](../../firmware/components/http_api/assets/index.html#L2728) already iterates the in-memory `pilots` array; once the library has real data, name-pick autocomplete on the Declare screen Just Works with no extra wiring.

## UI

Mirror of the Waypoints view ([index.html:1440-…](../../firmware/components/http_api/assets/index.html#L1440)) — two stacked cards with the same import-source radio toggle and the same library-actions button row, so the secretary's mental model is identical between the two screens.

```
┌─ Pilots ─────────────────────────────────────────┐
│ ┌─ Import (replaces library) ──────────────────┐ │
│ │ ⬡ From file                                  │ │
│ │   [Choose file…]  pilots.json                │ │
│ │ ⬡ From SD card           [↻ refresh]         │ │
│ │   ▾ pick a file (greyed when no SD)          │ │
│ │           [Import]                           │ │
│ └──────────────────────────────────────────────┘ │
│ ┌─ Library · 247 pilots ───────────────────────┐ │
│ │ [Search…]                          [+ Add]   │ │
│ │  Alice Smith                          🗑     │ │
│ │  Bob Jones                            🗑     │ │
│ │  …                                           │ │
│ │  [Save library]   [Export to PC]   [→ SD]    │ │
│ └──────────────────────────────────────────────┘ │
└──────────────────────────────────────────────────┘
```

Why an explicit Save button rather than auto-save: same reasoning as waypoints — a partition rewrite per row-edit is wasteful, and an explicit button is honest about what's happening. Imports bypass Save and commit straight to flash on confirmation, otherwise "Replace library" wouldn't actually replace anything until Save was clicked.

## Decisions made

- **Pilot record = `{name}` only.** Glider identity (type, registration, comp_id, comp_class) is per-device and lives in the existing `/api/aircraft` config; a bridge is bolted into one glider, and re-installing in a different aircraft is a one-time device reconfiguration. The pilot library does not need to model glider data.
- **Object shape `[{"name":"..."}]`, not flat `["..."]`.** Costs the secretary three extra characters per row in exchange for a no-break path to harmless future fields (e.g. `fai_id`, `license_no`).
- **JSON on flash, not a binary cache.** Same shape as the wire format and the SD file — one mental model, trivial to inspect with `cat /userdata/pilots.json` over USB serial.
- **Replace-on-import semantics** (not merge). Mirrors waypoint library; manual `+ Add` covers the build-from-multiple-sources case.
- **Internal flash, not SD, as source of truth.** Device must work without SD.
- **Shared `userdata` partition with waypoints**, renamed from `wplib`. Avoids a second partition entry for ~20 KB of data.

## Out of scope (deferred or rejected)

- Per-pilot fields beyond name (license, glider preference, photo). Add when there's a concrete need; the schema accepts unknown fields so a future PC tool can write them safely without firmware changes.
- Merge import.
- Paste-textarea for ad-hoc input (rare; `+ Add` covers it).
- In-place row editing of names. `+ Add` + delete covers correction; row-edit is YAGNI for a list this size with Replace semantics. *(Note: the current stub UI does have in-place text editing of the single `name` field; this design keeps that, since for one field it's free.)*
- Export format other than JSON (e.g. CSV for Excel-only secretaries). The JSON file opens in any text editor and Excel can import it via Power Query; the savings of a second format aren't worth the parser.

## Implementation phases

This work is "Phase 6c" — directly follows the waypoint library work in [2026-04-25-waypoint-library-design.md](2026-04-25-waypoint-library-design.md).

- **6c.1** — Rename `wplib` → `userdata` in [partitions.csv](../../firmware/partitions.csv). Extract `userdata_fs::ensure_mounted()` shared helper. Update `wp_store` to call it. Verify waypoints still load on boot.
- **6c.2** — `pilot_store` component skeleton, mount-on-boot, host test for round-trip through `replace_all` / `list` / atomic rename / power-loss simulation.
- **6c.3** — `parse_pilots_json` in `telemetry`. Host tests: happy path, empty array, duplicate names, empty name, missing `name` key, malformed JSON, oversize (501 entries).
- **6c.4** — Replace HTTP stub with the five routes above. Add `sd_store::list_pilots_files` helper (or generalise `list_dir` from the waypoint work).
- **6c.5** — Rebuild the Pilots view in [index.html](../../firmware/components/http_api/assets/index.html) to match the waypoint card layout. Update mock API at the existing `/api/pilots` mock.

## Verification gate

End-to-end before closing the phase: hand-edit `pilots.json` in a text editor on the PC → upload via the Import card → reboot device → confirm roster survives → on Declare screen, type two letters of a pilot name and confirm typeahead shows matches → copy file to SD → re-import from SD → export back to SD → pull card → diff on laptop with the original (modulo whitespace normalisation in the JSON serialiser).
