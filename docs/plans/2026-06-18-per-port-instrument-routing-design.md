# Per-port instrument routing (V3β.2) — INSTR2 RX, per-port TCP ports, bidirectional NMEA monitor

- **Date:** 2026-06-18
- **Branch:** `v3`
- **Status:** Design approved (brainstorm 2026-06-18), implementing.

## Problem

INSTR2 (P3 / UART2) is wired in firmware as a **write-only sink**: the router
fans the FLARM stream *to* it ([router.cpp:246](../../firmware/components/router/src/router.cpp))
and the nav emitter taps `$GPRMB` to it, but **nothing reads its RX**. The
router header says as much — *"TX-only: INSTR2's RX is not consumed by the
router … that's V3β.2 per-port routing"*
([router.hpp:180](../../firmware/components/router/include/router/router.hpp)).

Bench-confirmed 2026-06-18 (DTECH USB-RS232 → P3 at 115200, watching the ESP32
console on COM4): traffic injected into INSTR2 never reached any parser —
`lxwp=0` throughout, a 29 KB flood and 4 KB no-terminator line moved no
counters, `reader-drops` never incremented. The bridge stayed completely
stable (1 Hz nav output unbroken through clean / proprietary / binary-garbage /
flood). The `instr:` stats being watched were INSTR1's real LX160 the whole
time. Conclusion: the RX path simply does not exist for INSTR2.

## Goals

1. **Read INSTR2's RX** and surface it on its own TCP port — symmetric with
   how INSTR1 is surfaced today.
2. **Move TCP port config per-port into the Ports tab.** Each port owns its
   listener port. Defaults: FLARM **2000**, INSTR1 **8880**, INSTR2 **8881**.
   Configurable, constrained to XCSoar's preset dropdown set.
3. **Bidirectional per-port NMEA monitor** (RX **and** TX) in the Ports tab —
   a live, color-coded tail per port. This is the bench tool we lacked today.

## Non-goals (explicitly out of scope)

- **INSTR2 → nav arbiter participation** (scope decision "A"). INSTR2's
  `$GPRMB`/GPS is *published*, not consumed internally. No instrument-vs-
  instrument arbitration. Matches INSTR1's current behaviour (wired
  instruments don't drive the bridge's nav today; only TCP/BLE apps do).
- **BLE fan-out of INSTR2.** BLE stays one stream (FLARM + optional INSTR1 via
  `ble.include_lx`). Per-port isolation lives on the TCP ports.
- **IGC / flight download *from* the instrument via XCSoar.** *Future, noted
  so we don't preclude it:* the instrument TCP ports are **NMEA-only** —
  `TcpClient` drops any line whose first byte isn't `$`, so binary can't flow
  (FLARM downloads work on :2000 only because that port has bincom
  passthrough). A future flight-download would need a per-port "passthrough"
  flag (same shape the FLARM port already uses). Not built now; the per-port
  architecture leaves room.

## Design

### A. INSTR2 RX surfacing (symmetric with INSTR1)

Give INSTR2 its own RX consumer mirroring [`instr_rx_task`](../../firmware/components/router/src/router.cpp):

```
INSTR2 UART RX ─► instr2_rx_task ─► LineReader ─► per line:
                     ├─ is_recent_echo2()  → drop (instrument loops back the
                     │                        FLARM/nav stream we fanned to it)
                     ├─ monitor_observer_(port=2, dir=rx)   (live monitor)
                     └─ instr2_sink_->push_line()  → TCP :8881
```

Additive (not a refactor of the working INSTR1 path):
- New router members: `instr2_sink_`, a second echo-slot set
  (`echo2_gga_/rmc_/rmb_`), `instr2_rx_handle_`.
- New `mark_instr2_tx()` / `is_recent_echo2()` — INSTR2 is fed a *different*
  filtered copy than INSTR1, so it needs its own echo slots (sharing INSTR1's
  could falsely drop a genuine INSTR2 RX line).
- The existing INSTR2 fan-out write (router.cpp:246) and the nav emitter's
  INSTR2 tap now call `mark_instr2_tx()` so loopback is suppressed.
- `instr2_rx_task` started in `Router::start()` only when `instr2_bus_` and
  `instr2_sink_` are set (INSTR2 configured `role=instrument_in`).

### B. Per-port TCP port config

Add `tcp_port` (u16) to `PortConfig`, stored in the **existing reserved bytes**
of the per-port blob — **no blob-size change, no version bump**:

```
  off 41 : tcp_port  u16 LE     (was reserved[0..1]; 0 = use role default)
  off 43 : reserved  u8[5]      (was reserved[2..6])
```

Old blobs have these bytes zeroed → `tcp_port == 0` → role default. New saves
write the chosen port. Forward/backward compatible (old firmware reads them as
reserved and ignores them). `kPortCfgBlobVersion` stays **1**.

- **Resolution at boot** (mirrors the existing baud/filter fallback pattern in
  [app_main.cpp:413](../../firmware/main/app_main.cpp)): for each port,
  `tcp_port = blob[i].tcp_port` if non-zero, else the legacy device key
  (`tcp_port_f`/`tcp_port_l`) if present, else the role default
  (2000/8880/8881). No new NVS migration needed — the blob is authoritative;
  the legacy keys become vestigial fallback, exactly like `baud_instr` /
  `instr_filt` already are.
- **Defaults:** `TCP_LX_PORT` 4000 → INSTR1 default **8880**; add INSTR2
  default **8881**.
- **API/UI:** `to_api_json` emits `tcp_port`; the Ports-tab save path accepts
  it, validated against the XCSoar preset set
  `{4353,10110,4352,2000,4000,23,8880,8881,8882}` and rejecting duplicates
  across the three ports. The Device tab keeps only global settings (WiFi/BLE).
- **Bind:** the three `TcpServer`s bind from the resolved per-port values at
  boot instead of from `tcp_port_f`/`tcp_port_l`. INSTR2 gets a third
  `TcpServer` (no bincom; `passthrough_mgr=nullptr`, like the LX port).

### C. Bidirectional per-port NMEA monitor

One router-level hook, six call sites (3 ports × {rx, tx}):

```cpp
using NmeaMonitor = std::function<void(std::uint8_t port, bool tx,
                                       std::string_view line)>;
void set_nmea_monitor(NmeaMonitor cb);          // set before start()
void note_monitor_tx(std::uint8_t port, std::string_view line);  // for emit_to_taps
```

- **RX taps:** `flarm_rx_task` (port 0, after the PFLAC-ack matcher),
  `instr_rx_task` (port 1, after echo drop), `instr2_rx_task` (port 2, after
  echo drop).
- **TX taps:** `forward_to_flarm` + the PFLAC write path (port 0);
  `forward_to_instr` (port 1); the INSTR2 fan-out write (port 2). The nav
  emitter's `emit_to_taps` calls `g_router->note_monitor_tx(port, line)` for
  its `$GPRMB` taps.
- **Transport:** extend `ws_server` with a tagged broadcast →
  `{"t":"nmea","port":N,"dir":"rx|tx","line":"$..."}`. The status page's
  existing untagged tail keeps working (ignores the new fields). Enqueue stays
  non-blocking / drop-on-full so a slow browser can't stall an RX task.
- **Portal:** each Ports-tab row gets an expandable **Monitor** panel — an
  interleaved, timestamped, color-coded tail (RX one colour, TX another) with
  pause/clear. Closed by default; opening it filters the single `/ws` stream
  client-side (no new firmware state, no second socket).

Volume is line-level at a few Hz/port — not the byte-level firehose the UART1
byte-trace warns about, so always-on tagging is fine.

## Edge cases

- Echo-vs-TX: the INSTR loopback is dropped by the echo filter *before* the RX
  monitor tap, so the monitor never shows phantom RX duplicates of TX lines.
- A 3-wire instrument that loops our fan-out back on INSTR2 is handled exactly
  like the LX160 on INSTR1 (250 ms echo window, per-kind slot match).
- Duplicate TCP ports across rows are rejected at save time, before reboot.

## Testing

- **host_tests/port_config:** extend for the `tcp_port` field round-trip; a v1
  blob (reserved bytes zero) deserializes to `tcp_port == 0`; defaults applied.
- **host_tests** for the save-time validation: preset-list membership +
  cross-port duplicate rejection.
- **Bench:** DTECH on INSTR2 at 8881 — confirm injected NMEA now appears on
  TCP :8881 and in the Ports-tab monitor (RX), the fanned FLARM/nav stream
  shows as TX, and the LX160 on INSTR1 shows on :8880. Re-run the scrambled /
  flood stress and confirm the parser/echo path handles it without disturbing
  INSTR1.

## File-by-file

| File | Change |
|---|---|
| `port_config/include/.../port_config.hpp` | `tcp_port` field; doc the blob byte-map change |
| `port_config/src/port_config.cpp` | (de)serialize `tcp_port` in reserved bytes; emit in `to_api_json`; defaults |
| `config_store` | keep `tcp_port_f/l` as fallback readers (no new key) |
| `router/include/.../router.hpp` | `instr2_sink_`, echo2 slots, `set_nmea_monitor`, `note_monitor_tx`, INSTR2 setters |
| `router/src/router.cpp` | `instr2_rx_task`, `mark_instr2_tx`/`is_recent_echo2`, monitor taps, INSTR2 echo registration |
| `ws_server` | tagged `broadcast_nmea` (port + dir) |
| `http_api` ports route | accept/validate `tcp_port` (preset + dedup) |
| `main/app_main.cpp` | resolve 3 TCP ports from the array; 3rd `TcpServer`; wire `instr2_sink_` + monitor |
| `http_api/assets` portal | per-port TCP dropdown + bidirectional Monitor panel |
| `host_tests/port_config` | `tcp_port` round-trip + v1-blob default test |
