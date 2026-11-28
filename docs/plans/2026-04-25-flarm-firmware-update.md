# FLARM firmware update over the bridge

**Status:** PLAN — not implemented. Phase W5.
**Author:** parked from 2026-04-25 portal session.
**Risk:** HIGH — a botched upload can brick the FLARM. Needs a sacrificial unit before exposing in the portal.

---

## 1. Goal

Allow a pilot connected to the ClassicFlarmBridge AP to upload an official
FLARM firmware `.fw` file via the portal and have the bridge stream it onto
the wired FLARM via bincom. Mirrors the workflow LXNAV's FlarmCfg / FLARMtool
already do over USB-serial, but reuses our existing WiFi → bincom path.

Surface (planned):
- `POST /api/flarm/firmware/upload` — multipart or raw `.fw`, streams to FLARM.
- Push view "FLARM firmware" under the More sheet, distinct from "Bridge firmware".
- Per-block progress over the existing `/ws` `archive`-style channel.

## 2. Non-goals

- Bridge firmware OTA — already shipped (`/api/firmware/upload`, **not** to be
  confused with this).
- Field rescue of a half-flashed FLARM — that needs a JTAG and the FLARM
  manufacturer's recovery image, neither of which we control. We will detect
  + recover from a *suspended* upload (bootloader awaiting next block) but
  not from a corrupted partition.
- Signed-image generation — we just stream what FLARM Technology AG signed
  and shipped in the `.fw` file.

## 3. What we know about the protocol

### 3.1 Sources

- `firmware/components/bincom/` — reverse-engineered bincom frame layer
  (start byte, escape stuffing, CRC-16-CCITT) is already implemented and
  unit-tested. See [components/bincom/include/bincom/constants.hpp](../../firmware/components/bincom/include/bincom/constants.hpp).
- `classic_flarm_igc/bincom.py` — Python reference implementation; same
  framer/parser. **Note:** XCSoar's BinaryProtocol.hpp (which is what
  bincom.py and the C++ component were ported from) does NOT implement
  MSG_FLASHUPLOAD — XCSoar only does IGC download.
- **Cumulus** (KFLog/Cumulus by Axel Pauli) is the only open-source nav app
  we know of that ships a FLARM firmware updater. Its source files
  `cumulus/flarmbincom.cpp` + `cumulus/flarmupdate.cpp` are MIT-licensed and
  contain the upload state machine. **Read these before writing our own.**
  Repo: <https://github.com/kflog-project/Cumulus>.
- FTD-014 (FLARM Configuration Specification, in `docs/`) describes ONLY
  the NMEA-side $PFLAC interface. It does NOT describe bincom or
  MSG_FLASHUPLOAD. The bincom protocol is unpublished by FLARM Technology AG.

### 3.2 Bincom frame (already implemented)

```
[0x73] [len_lo len_hi] [version=0x01] [seq_lo seq_hi] [type] [crc_lo crc_hi] [payload...]
```

Escape stuffing on everything after `0x73`:
- `0x78 0x55` → `0x78` (ESCAPE byte)
- `0x78 0x31` → `0x73` (START_FRAME byte)

CRC-16-CCITT (poly 0x1021, init 0x0000) over header (excluding crc bytes
themselves) + payload. Already in [bincom/src/frame.cpp](../../firmware/components/bincom/src/frame.cpp).

### 3.3 Message types relevant to this work

Already defined in [bincom/constants.hpp](../../firmware/components/bincom/include/bincom/constants.hpp):

| Const | Value | Purpose |
|-------|-------|---------|
| `MSG_PING` | `0x01` | keepalive / probe |
| `MSG_SETBAUDRATE` | `0x02` | bump UART1 to a higher rate during the transfer |
| `MSG_FLASHUPLOAD` | `0x10` | **firmware block upload** |
| `MSG_EXIT` | `0x12` | leave bincom; FLARM reboots into the (new) firmware |
| `MSG_ACK` | `0xA0` | block accepted |
| `MSG_NACK` | `0xB7` | block rejected — retry |

The `MSG_FLASHUPLOAD` payload format is **the unknown** we need to confirm
from Cumulus source. Working hypothesis based on community references:
- A flat byte sequence of the next firmware chunk.
- Block size: typically 1024 bytes per packet (frame header + payload + CRC
  fits comfortably in the bincom 16-bit length field).
- Sequence number ratcheted in the bincom header (already-implemented
  `seq_lo/seq_hi`).
- ACK after each block before the next is sent.
- An "all done" signal — possibly just a final empty-payload MSG_FLASHUPLOAD
  or implicit on MSG_EXIT.

**Action item before coding:** clone Cumulus, read `flarmbincom.cpp` +
`flarmupdate.cpp`, and write down the exact payload + ack flow in §3.4.

### 3.4 [TODO] Confirmed protocol (from Cumulus reading)

Fill this out before implementation:
- [ ] MSG_FLASHUPLOAD payload layout (header / body / footer).
- [ ] Block size used by Cumulus.
- [ ] How FLARM signals "ready for next block" vs "done".
- [ ] Recovery: what does FLARM do if we drop a block mid-upload?
- [ ] Whether MSG_SETBAUDRATE 57600 is required or just nice-to-have.
- [ ] Whether MSG_EXIT is needed at the end or FLARM auto-reboots on the
      last block.

## 4. `.fw` file format

FLARM `.fw` files are a packed binary with a header. Public observations
(needs cross-check against Cumulus + a real `.fw`):

| Offset | Size | Field | Notes |
|--------|------|-------|-------|
| 0 | 4 | magic | suspected `FLRM` ASCII or similar |
| 4 | 4 | product code | matches `DEVTYPE` (e.g. `Flarm06` for Classic non-IGC) |
| 8 | 4 | firmware version | matches `SWVER` after install |
| 12 | 4 | image length | bytes that follow |
| 16 | 4 | image CRC | CRC-32 over the image (?) |
| 20 | n | image bytes | streamed verbatim via MSG_FLASHUPLOAD |

**Pre-validation policy:** before any byte hits MSG_FLASHUPLOAD, the bridge
checks:
1. Magic matches.
2. Product code matches `DEVTYPE` of the wired FLARM (read via $PFLAC,R,DEVTYPE).
3. Image length consistent with file size minus header.
4. (Optional) Image CRC over the body matches the header.

Mismatch → `400 Bad Request` with the human-readable reason. Saves a 90 s
wasted upload and protects against "uploaded the PowerFLARM .fw to a
Classic FLARM" class of mistake.

## 5. Component design

### 5.1 New: `flarm_session::FlarmDevice::upload_firmware`

```cpp
// In components/flarm_session/include/flarm_session/session.hpp
struct FirmwareUploadProgress {
    uint32_t bytes_done;
    uint32_t bytes_total;
    uint16_t blocks_done;
    uint16_t blocks_total;
};
using OnFirmwareProgress = std::function<void(const FirmwareUploadProgress&)>;

bool FlarmDevice::upload_firmware(std::span<const std::uint8_t> fw_image,
                                  OnFirmwareProgress on_progress);
```

Implementation pattern mirrors `download_flight_chunked` in reverse:
1. (Optional) MSG_SETBAUDRATE 57600 + bus reconfigure.
2. Loop: take next block of FW_BLOCK_SIZE bytes → MSG_FLASHUPLOAD → wait
   for MSG_ACK with retry on MSG_NACK (max 3 retries per block).
3. Final block — same shape, possibly empty or marked.
4. MSG_EXIT — FLARM reboots into new firmware (~30 s blackout on Classic).
5. SessionManager's recover_ms_fn returns the post-reboot wait.

### 5.2 New: `POST /api/flarm/firmware/upload`

In [http_api/src/server.cpp](../../firmware/components/http_api/src/server.cpp).
Pattern matches `firmware_upload_handler` (the bridge OTA):
- `dispatch_async` to release the httpd worker.
- Read first 1 KB into a probe buffer; validate `.fw` header against the
  wired FLARM's DEVTYPE; reject 400 on mismatch.
- Stream the rest into `FlarmDevice::upload_firmware` via the chunk
  callback.
- On success: respond `{ok, version, bytes_written}` and let the client
  poll `/api/status` to see the FLARM come back online.
- On failure: respond with structured error AND attempt to stay in bincom
  so the pilot can retry without power-cycling the FLARM.

### 5.3 New push view: "FLARM firmware"

Distinct from "Bridge firmware". Lives under More → FLARM firmware.
- File picker accepts `.fw`.
- Shows current FLARM `SWVER` + `DEVTYPE` from `/api/config`'s `flarm` block.
- Big yellow callout: **"This will reboot the FLARM. Do not use in flight.
  A failed upload may require a return to FLARM Technology AG."**
- Progress bar driven by XHR `upload.progress` (client→server bytes) AND
  a new `/ws` topic `flarm_fw` carrying server→FLARM block ACK count.

### 5.4 Recovery / safety

The most likely failure mode is mid-stream: pilot's WiFi drops, a block
NACKs three times, the bridge crashes. In all of these the FLARM ends up
sitting in its bootloader awaiting the next block. Detection:
- After upload aborts, the bridge tries `MSG_PING` on the bincom session.
- If the FLARM still ACKs PING, we can either retry the upload from
  scratch or send MSG_EXIT to reboot. The FLARM bootloader keeps the
  *previous* firmware until the entire new image is written and committed,
  so an aborted upload should leave the previous version intact (verify
  this assumption against Cumulus source — **CRITICAL**).
- Expose "Resume / restart upload" button on the FLARM firmware view if
  the bridge detects a stuck-bootloader state on next session.

## 6. Test plan

**Bench prep:**
1. Acquire one expendable FLARM (NOT the primary bench unit). Document
   its DEVTYPE, SWVER, SER in the project memory file.
2. Download two official `.fw` files for that device — one current, one
   one-step-behind — from FLARM Technology AG's update portal.

**Validation steps:**
1. Read DEVTYPE/SWVER via `/api/config`, confirm against the `.fw` header
   we plan to upload.
2. First upload: same-version `.fw` (idempotent reflash) to validate the
   protocol without changing the firmware version. Reboot, verify SWVER
   unchanged.
3. Second upload: one-step-behind `.fw` (downgrade). Verify SWVER changes
   and the FLARM stays functional.
4. Third upload: re-flash to current. Verify recovery.
5. **Adversarial:** kill the bridge mid-upload (~50% in). Reboot the
   bridge, reconnect, attempt to retry upload. Document recovery steps.

Only after steps 1-5 pass on the sacrificial unit, expose the endpoint to
the production bench FLARM.

## 7. Risks + mitigations

| Risk | Mitigation |
|------|-----------|
| Wrong-product `.fw` overwrites a Classic with PowerFLARM image (or vice versa). | Header product-code check before any write; reject 400. |
| Mid-upload abort leaves FLARM in bootloader. | MSG_PING detection + Resume button; document the manual recovery path. |
| Bumping baud to 57600 then crashing leaves UART1 desynced. | Always reset baud back to 19200 in the SessionManager teardown. The bridge UART driver also re-inits on every `run()`. |
| Pilot uploads during flight. | UI confirmation modal explicitly says ground-only; portal won't show FLARM-firmware view if `link === BINCOM` already (busy). |
| Stale `.fw` (older than the device's current SWEXP). | Read SWEXP via $PFLAC; compare to the `.fw`'s build date if available. Warn but don't block — pilot may explicitly want a downgrade. |
| Bricked partition (CRC mismatch but FLARM accepted). | We can't fix this in firmware — it's a return-to-manufacturer event. Document it. |

## 8. Open questions

1. **`.fw` header format** — get a real `.fw` and dump the first 64 bytes;
   cross-check with Cumulus's parser.
2. **Block size + MSG_FLASHUPLOAD payload** — confirm against Cumulus.
3. **Does FLARM commit the new firmware atomically (only on the last
   block) or incrementally?** Determines whether an aborted upload is
   recoverable.
4. **Does MSG_SETBAUDRATE work in the bootloader?** If not, all uploads
   are ~90 s @ 19200 — annoying but not blocking.
5. **License of FLARM Technology AG `.fw` files** — pilots who own a
   FLARM are entitled to firmware updates, but redistributing the `.fw`
   is likely restricted. The portal must require the pilot to upload
   their own download; we never bundle firmware.

## 9. Implementation order

When we pick this up:

1. **Read Cumulus source.** Fill out §3.4 + §4 with confirmed details.
2. **Acquire sacrificial FLARM + two `.fw` files.** Document in memory.
3. **Add `flarm_session::FlarmDevice::upload_firmware`** with host tests
   that drive a mock transport (block + ACK + EXIT sequence).
4. **Add `POST /api/flarm/firmware/upload`** handler with header
   pre-validation.
5. **Add the "FLARM firmware" push view** to the portal.
6. **Run the test plan §6** end-to-end on the sacrificial unit.
7. **Promote to production bench** only after §6 passes clean.

Estimate: 3-4 days of bench time once Cumulus source is read + sacrificial
FLARM is in hand. Most of the unknown is in step 1.

## 10. Naming convention (already established)

The route namespace was renamed in the 2026-04-25 session to keep these
distinct in the portal and the API:

- `/api/firmware/upload` — **bridge** (ESP32) OTA. Already shipped.
- `/api/flarm/settings/backup` and `/api/flarm/settings/restore` — PFLAC
  config snapshots. Already shipped (renamed from `/api/flarm/backup`).
- `/api/flarm/firmware/upload` — **FLARM** firmware OTA. **Reserved for
  this work; not yet implemented.**

The push views in the portal More sheet follow the same split:
- "Bridge firmware" — bridge OTA (today).
- "FLARM firmware" — placeholder for this work.
