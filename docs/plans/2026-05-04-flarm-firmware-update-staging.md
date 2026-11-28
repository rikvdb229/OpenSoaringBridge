# FLARM Firmware Update via Staging Partition (+ optional SD mirror)

> **Status: DEFERRED — feature parked pending external trigger.**
>
> **Trigger to revisit:** the next time a Classic FLARM firmware
> update is released *and* we can sandwich a USB-serial logger
> between a PC running `flarmcfg` and a Classic FLARM to capture the
> bincom byte stream. Phase A (staging + portal UI + SD mirror) is
> independently shippable before that, but only valuable if the user
> has a Classic FLARM with a built-in SD slot — otherwise wait for
> Phase B unblocking.
>
> Supersedes the earlier rough sketch in
> [2026-04-25-flarm-firmware-update.md](2026-04-25-flarm-firmware-update.md)
> with confirmed `.fw` header layout, confirmed bincom protocol gap,
> and a phased Phase A / Phase B split.

## Context

Last pre-launch feature considered for ClassicFlarmBridge v0.1: a
one-click "update your FLARM" flow in the web portal. User picks a
`.fw` from their phone, the bridge stages it locally, validates it,
and streams it over bincom to the FLARM. Today the only ways a
Classic FLARM gets updated are (a) drop `.fw` on an SD card the
FLARM itself reads, or (b) plug into a PC running `flarmcfg` /
`flarm_tool` — neither is acceptable for a glider pilot at the
field. This bridge already owns the only RS-232 link to the FLARM,
so it is the natural place to do this.

The user's idea: **stage to SD if present, then stream to FLARM**.
Refined after design discussion: stage to a **dedicated `flarm_fw`
flash partition** as the canonical store, *and* mirror to SD when
present. Reasons:

- Survives reboot — retry after a WiFi drop or bincom hiccup
  without re-uploading from the phone.
- Identical behaviour with or without SD — one staging path, one
  state machine. SD becomes a convenience mirror, not a fork in the
  code.
- CRC/header verification happens against the partition copy
  *before* any bincom session is opened, so the FLARM only ever
  sees a verified blob.

LXNAV's FlarmLink appears to work the same way, judging from its web
portal: a single HTTP POST to the device, which handles bincom, with a
3 MB file limit. That limit is the sizing reference for our partition.

## Honest gating: the bincom side is not yet known

[2026-04-25-flarm-firmware-update.md](2026-04-25-flarm-firmware-update.md)
already flagged this. After research on 2026-05-04:

- `FRAME_FLASHUPLOAD = 0x10` is declared in
  [Cumulus' flarmbincom.h](https://github.com/kflog-project/Cumulus/blob/master/cumulus/flarmbincom.h)
  but **not implemented** in `flarmbincom.cpp`. XCSoar's
  BinaryProtocol also lacks it.
- FTD-013 / FTD-014 do **not** describe the bincom firmware-upload
  payload (verified — extracted both PDFs, only `$PFLAC,R,SWVER`
  style read-back is documented).
- No open-source client streams firmware via bincom. Only `flarmcfg`
  (closed) and LXNAV FlarmLink (closed) do.
- Working hypothesis (from FLARM's own SD-update behaviour): the
  `.fw` is a self-contained, FLARM-validated blob; the client
  streams raw file bytes inside `FRAME_FLASHUPLOAD` payloads of
  some unknown but fixed block size, FLARM ACKs each block, FLARM
  resets itself on the final block. **Block size, exit semantics,
  baud-rate switch requirement = unknown, must be confirmed by
  sniffer capture.**

### `.fw` file format — confirmed from a real Classic FLARM 7.43 image

Source: `cf_7_43_d35ea5156_exp_1_1_2099.fw` — 2,168,436 bytes.
Verified by hex dump 2026-05-04. (Sample file is gitignored under
`FLARMFIRMWARE/` — keep one around for fixture testing.)

| Offset | Size | Field | Example |
|---:|---:|---|---|
| `0x00` | 2 | Magic | `ab 23` |
| `0x02` | 2 | Format version | `11 00` (=17) |
| `0x04` | 4 | Record count | `50 00 00 00` (=80) |
| `0x08` | 16 × 4 | Record offset table (uint32 LE) | first entry `ac f8 01 00` |
| `0x60` | 16 | Device-type ASCII (NUL-padded) | `"Flarm05"` |
| `0x80` | 16 | Firmware version ASCII (NUL-padded) | `"7.4.3"` |
| `0xA0` | – | (further header / payload) | — |

**Phase A validation rules** (concrete, no longer "TBD"):

1. Reject if magic `[0x00..0x02]` ≠ `ab 23`.
2. Read device-type string at `0x60`, version at `0x80`, expose in
   `/api/flarm-fw/info` so the portal can show "Staged: Flarm05
   v7.4.3".
3. **Critical safety check before `/api/flarm-fw/apply` (Phase B):**
   query `$PFLAC,R,DEVTYPE` over NMEA, refuse to send if the FLARM's
   reported DEVTYPE ≠ the `.fw` device-type field. This single rule
   prevents the catastrophic "PowerFLARM `.fw` pushed to a Classic
   FLARM" footgun.

The plan therefore splits cleanly:

- **Phase A (build now, if shipping pre-Phase-B):** staging
  partition, UI, upload, validation, SD mirror, progress reporting.
  Independently useful — even if Phase B takes weeks, users can
  already upload and archive a `.fw` to SD for the FLARM to read on
  next power-up (assuming their FLARM has an SD slot).
- **Phase B (gated on protocol capture):** the bincom send loop
  itself. Do not implement until we have a USB-serial sniff of
  `flarmcfg` updating a Classic FLARM, or a FLARM-published spec.

## Phase A — Staging + portal UI

### A1. Add `flarm_fw` partition

File: [firmware/partitions.csv](../../firmware/partitions.csv)

Add a `data, 0x40, ...` entry sized **3 MB** (matches LXNAV's cap,
leaves ~1 MB headroom for future PowerFLARM `.fw` growth — current
Classic FLARM v7.x firmwares are ~2 MB). Recompute offsets so total
≤ 16 MB and OTA slots remain 4 MB each.

Verification: `idf.py partition-table` shows the new entry; build
still fits flash; OTA still works (regression-test by re-flashing
the bridge firmware over WiFi).

### A2. `flarm_fw_store` component

New component: `firmware/components/flarm_fw_store/`

Public API (mirrors existing `sd_store` + `config_store` style):

```cpp
namespace flarm_fw_store {
  struct StagedInfo { bool present; size_t size; uint32_t crc32;
                      std::array<char,32> sha256_hex; uint64_t staged_at_ms; };

  esp_err_t init();                        // mount partition, read manifest
  StagedInfo info();                       // metadata about staged blob
  esp_err_t begin_write();                 // erase + reset
  esp_err_t write_chunk(const uint8_t*, size_t);  // appends, updates CRC/SHA
  esp_err_t finalize();                    // commit manifest (size/crc/sha)
  esp_err_t stream(std::function<bool(const uint8_t*, size_t)>); // for bincom send
  esp_err_t clear();
}
```

Manifest stored at the **start** of the partition (small fixed-size
record: magic + size + crc32 + sha256 + timestamp), then raw payload.
On boot, `init()` validates manifest CRC; if corrupt, treat as empty.

Reuses pattern from
[firmware/components/config_store/src/config_store.cpp](../../firmware/components/config_store/src/config_store.cpp)
(transactional commit) — write payload first, manifest last.

### A3. HTTP routes

New file: `firmware/components/http_api/src/routes_flarm_fw.cpp`

Modeled exactly on
[routes_firmware.cpp](../../firmware/components/http_api/src/routes_firmware.cpp)
(bridge OTA upload):

| Route | Method | Behaviour |
|---|---|---|
| `/api/flarm-fw/info` | GET | Returns staged info (size, sha256, staged_at). |
| `/api/flarm-fw/upload` | POST | Streams `application/octet-stream` body via `httpd_req_recv()` 4 KB chunks → `flarm_fw_store::write_chunk()` → on success, also writes to `/sdcard/firmware/<sha-prefix>.fw` if SD mounted. Uses `dispatch_async()`. |
| `/api/flarm-fw/clear` | DELETE | Wipes the staged blob (and SD copy). |
| `/api/flarm-fw/apply` | POST | **Phase B** — opens bincom session and streams to FLARM. Stub for now: returns `501 Not Implemented` with an explicit `"reason": "bincom_protocol_not_yet_captured"` payload. |

Register in
[firmware/components/http_api/src/server.cpp](../../firmware/components/http_api/src/server.cpp)
— note the `max_uri_handlers` cap pitfall (currently 64; 4 new
routes are fine).

Stack size: per the dispatch_async stack-overflow note, use **≥8192**
for the upload handler (it's a 4 KB chunk receiver — buffer on the
heap, not the stack — plus SHA-256 / CRC contexts).

### A4. SD mirror

When SD is mounted, after `flarm_fw_store::finalize()` succeeds,
also write to `/sdcard/firmware/<filename>` via a new
`sd_store::write_flarm_firmware(bytes, basename)` helper that
follows the existing
[sd_store.hpp](../../firmware/components/sd_store/include/sd_store/sd_store.hpp)
`write_pilots_library` / `write_tasks_library` pattern. Directory
`/sdcard/firmware/` created on demand. SD failure is non-fatal —
the partition copy is canonical.

This is the user's "stream to SD as well" requirement. It also
gives the old "drop on SD, power-cycle FLARM" workflow as a
fallback if Phase B isn't yet shipped: tell user "SD already has
the file; insert into FLARM SD slot and power-cycle".

### A5. WS progress reporting

Reuse the
[archive_progress.hpp](../../firmware/components/ws_server/include/ws_server/archive_progress.hpp)
pattern (atomic counters + epoch bump). Add `FlarmFwProgress` to
ws_server with same fields; broadcast topic `{"topic":"flarm_fw"}`.
Phase A only reports upload bytes (already covered by browser-side
`xhr.upload.onprogress` though, so this is mainly stubs for Phase
B).

### A6. Portal UI

File:
[firmware/components/http_api/assets/index.html](../../firmware/components/http_api/assets/index.html)

Add a new "FLARM Firmware" tab (sibling of the existing bridge OTA
tab). Reuse the existing OTA upload-progress XHR pattern. UI:

- File picker (`accept=".fw"`)
- Staged-info card: "Currently staged: Flarm05 v7.4.3 · 2.07 MB ·
  2026-05-04 14:22"
- "Upload" button → POST `/api/flarm-fw/upload`
- "Clear" button → DELETE `/api/flarm-fw/clear`
- "Send to FLARM" button → POST `/api/flarm-fw/apply` (Phase B; in
  Phase A renders disabled with tooltip "Coming soon — protocol
  capture pending. Use SD-card workflow for now.")
- If SD present: green tick "Mirrored to SD card"

Designed fresh in the look of our existing portal; no code, markup or
text from another vendor's portal.

### A7. Verification

End-to-end Phase A test:

1. Build & flash. `idf.py partition-table` shows `flarm_fw` at
   expected offset.
2. Open portal → FLARM Firmware tab.
3. Upload the sample `.fw` from `FLARMFIRMWARE/`.
4. Reboot bridge → confirm staged blob persists via
   `/api/flarm-fw/info`; device-type / version still display
   correctly.
5. With SD inserted: confirm `/sdcard/firmware/<name>.fw` exists,
   byte-identical to upload (`sha256sum`).
6. Pull SD, insert into a real Classic FLARM v7.x with SD slot,
   power-cycle: FLARM accepts the file → confirms partition copy is
   bit-perfect and our manifest format hasn't corrupted the
   payload.
7. `DELETE /api/flarm-fw/clear` → `/api/flarm-fw/info` reports
   empty.

## Phase B — Bincom send (gated)

Do not start until at least one of:

- A USB-serial sniff capture of `flarmcfg` updating a Classic FLARM
  exists, **decoded** to byte-level: block payload, ACK cadence,
  baud-rate switch behaviour, exit/reset semantics.
- FLARM publishes the protocol.
- A second open-source client (not Cumulus, not XCSoar) implements
  it.

When unblocked:

- Extend
  [flarm_session/session.hpp](../../firmware/components/flarm_session/include/flarm_session/session.hpp)
  with `upload_firmware(stream_fn, progress_cb)` mirroring the
  existing `download_flight_chunked` shape.
- Add `MSG_FLASHUPLOAD = 0x10` to
  [bincom/constants.hpp](../../firmware/components/bincom/include/bincom/constants.hpp)
  (currently absent — Cumulus has it but our bincom lib doesn't
  yet).
- Implement `/api/flarm-fw/apply` for real:
  `session_manager::run(cb, hold_ms = upload_estimate_ms + 30000)`
  to keep UART1 owned for the duration; stream from
  `flarm_fw_store::stream()` into the session.
- Bench-test on a **sacrificial Classic FLARM**, NOT on a flying
  unit, until ≥5 successful round-trips.

## Files to touch (when work resumes)

- [firmware/partitions.csv](../../firmware/partitions.csv) (A1)
- `firmware/components/flarm_fw_store/` — new component (A2)
- `firmware/components/http_api/src/routes_flarm_fw.cpp` — new (A3)
- [firmware/components/http_api/src/server.cpp](../../firmware/components/http_api/src/server.cpp)
  — register routes (A3)
- [firmware/components/sd_store/include/sd_store/sd_store.hpp](../../firmware/components/sd_store/include/sd_store/sd_store.hpp)
  + `.cpp` — add `write_flarm_firmware()` (A4)
- [firmware/components/ws_server/](../../firmware/components/ws_server/)
  — add `FlarmFwProgress` (A5)
- [firmware/components/http_api/assets/index.html](../../firmware/components/http_api/assets/index.html)
  — new tab (A6)
- Phase B only: bincom + flarm_session extensions

## Existing code we reuse (do not reinvent)

- `dispatch_async()` —
  [http_api/src/internal.cpp](../../firmware/components/http_api/src/internal.cpp)
- Bridge OTA upload pattern —
  [http_api/src/routes_firmware.cpp](../../firmware/components/http_api/src/routes_firmware.cpp)
- Atomic-progress + WS broadcast —
  [ws_server/include/ws_server/archive_progress.hpp](../../firmware/components/ws_server/include/ws_server/archive_progress.hpp)
- Session manager `run(cb, hold_ms)` —
  [session_manager/include/session_manager/manager.hpp](../../firmware/components/session_manager/include/session_manager/manager.hpp)
- Bincom frame send/recv with CRC —
  [flarm_session/include/flarm_session/session.hpp](../../firmware/components/flarm_session/include/flarm_session/session.hpp)
- Transactional NVS commit pattern (apply for manifest) —
  [config_store.cpp `apply_pending`](../../firmware/components/config_store/src/config_store.cpp)

## Risks

- **Bricking the FLARM (Phase B only).** A botched bincom upload
  may corrupt firmware. Mitigations: validate manifest before send;
  keep a sacrificial unit; ≥5 successful round-trips before
  declaring shippable.
- **Partition shrinks future flexibility.** 3 MB out of 16 MB is
  fine today; we have headroom. Document it so a future
  hand doesn't try to grow OTA slots blindly.
- **Phase A without Phase B looks like a half-feature.** Mitigated
  by the "Use SD-card workflow for now" tooltip, which is genuinely
  useful — pilot uploads `.fw` once, the bridge mirrors to SD,
  pilot pulls SD and feeds the FLARM. Same UX win as Phase B,
  slower last-mile. *Only valuable if the user's FLARM has an SD
  slot.*
