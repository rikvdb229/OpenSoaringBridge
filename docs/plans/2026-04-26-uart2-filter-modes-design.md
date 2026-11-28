# UART2 instrument-port filter modes — design

**Date:** 2026-04-26
**Status:** approved, ready to implement

## Problem

The bridge's UART2 (instrument port to LX160-class varios) is a low-baud
link — typically 4800 bps. Today it forwards every line from FLARM
(`router.cpp:191`) and every TCP/BLE-inbound line from clients
(`forward_to_instr`), with only `$PFLAU`/`$PFLAA` stripped when
`instr_baud < 19200`. Two consequences:

1. **Bandwidth waste.** `$PGRMZ`, `$PFLAS`, `$PFLAE`, `$PFLAV`, `$PFLAR`
   etc. all reach the LX160 even though it ignores them.
2. **Double GPS.** When XCSoar (LX160 driver) is connected, its
   `$GPGGA`/`$GPRMC` are forwarded *in addition to* FLARM's — effectively
   2 Hz of GPS sentences on a wire that can hold ~480 B/s. This causes
   noticeable interference with the LX160's spring-switch MC edit window
   (1-second auto-timeout).

## Goal

Make UART2 carry exactly what the downstream device needs, and no more.
Default config "just works" for the LX160-class vario use case (club
deployment); advanced users with traffic-display setups can opt in.

## Design

Two independent layers:

### Layer A — User-selectable forwarder mode (portal dropdown)

New config key `instr_filter` (uint8, default `2`) selecting which
sentence classes reach UART2. Vocabulary mirrors FLARM's own
`$PFLAC,NMEAOUT` per FTD-014 and the existing portal `u-nmeaout`
dropdown so users see the same words in two places:

| Value | Label | Forwarded to UART2 |
|---|---|---|
| `1` | All traffic + GPS | full FLARM stream |
| `2` | **GPS only** *(default)* | `$GPGGA`, `$GPRMC`, `$GPRMB` |
| `3` | Traffic only | `$PFLAU`, `$PFLAA` |
| `0` | Off | nothing |

**Applied in two places** in `Router`:

- `flarm_rx_loop` (router.cpp:191) — gates each FLARM-emitted line
  before writing to UART2. TCP/BLE fan-out via `flarm_sink_` is
  unaffected — full stream still goes out over WiFi regardless of mode.
- `forward_to_instr` (router.cpp:448) — gates each TCP/BLE-inbound
  line. Mode is symmetric: a client pushing `$PFLAU` while mode is
  "GPS only" gets dropped just like FLARM's own `$PFLAU` would.

The existing `kInstrTrafficStripThresholdBaud = 19200` magic constant
and the baud-gated PFLAU/PFLAA strip go away — replaced by the
explicit user choice.

### Layer B — Always-on FLARM-as-GPS-source dedup

Independent of mode A. Whenever FLARM is the GPS source, drop redundant
GPGGA/GPRMC arriving from TCP/BLE clients (i.e., XCSoar's LX160 driver
with "Emit GPGGA/GPRMC" enabled).

Two new atomics on `Router`:

```cpp
std::atomic<int64_t> last_flarm_gga_us_{0};
std::atomic<int64_t> last_flarm_rmc_us_{0};
```

Set by `flarm_rx_loop` whenever a `$GPGGA`/`$GPRMC` arrives from UART1
(regardless of mode A — we record liveness even when the sentence is
ultimately dropped from UART2 by mode 3 or 0).

Read by `forward_to_instr`: if the inbound line is `$GPGGA` and
`(now - last_flarm_gga_us_) < FLARM_GPS_FRESH_US` (5 seconds),
drop it. Same for `$GPRMC`. Otherwise pass through (mode-A filter
still applies on top).

Effect: when FLARM is healthy, only FLARM's GPS reaches UART2. When
FLARM is silent ≥ 5 s, XCSoar's GPS is promoted to fallback so the
LX160 keeps a fix.

`$GPRMB` is not dedup-gated here — RMB is already arbiter-deduped
upstream (`route_lx_port_line` short-circuits RMB to `rmb_arbiter`,
not `forward_to_instr`).

## 4800-baud safety interlock

Bandwidth math: full FLARM with 2 traffic targets ≈ 600 B/s. 4800 bps =
~480 B/s budget. **Mathematically impossible** to carry mode 1 or 3 at
4800.

- **Frontend:** `d-baud` change handler disables options 1 and 3 in
  `d-instr-filter` when baud === 4800. Snap selection to 2 if currently
  invalid; show inline note *"Traffic modes need ≥ 9600 baud."*
- **Backend:** `config_store::save` validates: `if (baud == 4800 && filter
  in {1, 3}) → reject 400` with explicit error.

9600 (~960 B/s) is the next standard step and *just barely* fits a quiet
FLARM. We don't block it — user judgment, real-world test if it works.

## Migration

- New `instr_filter` config key defaults to `2` if absent.
- Users on existing 4800 setups see no behavior change (PFLAU/PFLAA were
  already stripped at 4800; PGRMZ/PFLAS/etc. now also stripped — net
  improvement, no regression).
- Users on 19200+ setups previously got the full FLARM stream. After
  upgrade they'll silently get GPS-only and lose traffic on UART2 until
  they pick "All traffic + GPS." **Flag in release notes.**

## Files touched

- `firmware/components/router/include/router/router.hpp` — new enum,
  member `instr_filter_`, atomics, drop the baud-threshold constant.
- `firmware/components/router/src/router.cpp` — filter helper, gate
  the two write paths, record FLARM-GPS timestamps.
- `firmware/components/config_store/include/config_store/config_store.hpp` —
  new `instr_filter` field on the persisted struct.
- `firmware/components/config_store/src/config_store.cpp` — load/save,
  default `2`, baud↔filter validation.
- `firmware/components/http_api/src/server.cpp` — accept new field on
  the device-config endpoint, validate combination, return 400 on
  invalid.
- `firmware/components/http_api/assets/index.html` — new `<select>`
  next to `d-baud`, JS gating, send on save.
- `firmware/main/app_main.cpp` — pass `instr_filter` from config into
  Router constructor.

No changes to `nav_emitter_task` (it only emits `$GPRMB`, which is
always allowed in modes 1 and 2; in mode 3/0 it skips emission).

## Out of scope (YAGNI)

- Per-sentence configurability beyond the four modes.
- Rate limiting (different problem; address only if mode-2 still
  causes edit-mode interference at 4800 — which the bench trace
  suggests it won't).
- Auto-detecting downstream device class via probe.
- Counter / debug exposure in `/api/status` (can add later if a user
  asks "is the filter dropping anything?").

## Test plan

- Unit tests for the filter classifier helper (one per mode × sentence).
- Bench test: bridge at 4800/mode-2 with XCSoar (LX160 driver, "Emit
  GPGGA/GPRMC" left ON). Tap MC switch repeatedly — should be snappy
  (matches phase-3 of the 2026-04-26 wire trace).
- Bench test: pull FLARM cable mid-session; LX160 should fall back to
  XCSoar's GPS within ≤ 5 s.
- Bench test: portal — pick 4800 + mode 1 → must be blocked client-side
  AND server-side (test with curl).
- Regression: 19200 + mode 1 must still pass full FLARM stream
  (preserves any user who depends on traffic on UART2).
