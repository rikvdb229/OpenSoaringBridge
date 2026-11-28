# Two-port TCP architecture — design

**Status:** DESIGN — approved 2026-04-26, implementation starting.
**Driver:** XCSoar configured with both a FLARM device and an LX160 device
needs each on its own TCP endpoint with the matching driver. Today the bridge
serves a single mixed NMEA stream on `:2000`, forcing one driver to fight a
mixed stream.

---

## 1. Goal

Replace the single mixed `:2000` TCP endpoint with two device-partitioned
endpoints:

- `:2000` — FLARM only. Sentences originating from UART1 (FLARM data port).
  Inbound bytes go to UART1. Bincom passthrough lives here.
- `:4000` — LX160 only. Sentences originating from UART2 (instrument data
  port). Inbound bytes go to UART2. No bincom.

XCSoar then runs Device A = FLARM driver against `:2000`, Device B = LX
driver against `:4000`, no cross-stream noise.

In the same change, fix the long-standing portal mis-implementation where
the "Sentences" instrument-port control writes to FLARM's `NMEAOUT2`
(legitimate PowerFLARM PFLAC key, but **not** what the label implies). The
real bridge-side instrument-port content gate is added as an
auto-behaviour: strip `$PFLAU` / `$PFLAA` when UART2 baud is below 19200.

## 2. Non-goals

- Backward compatibility for clients pinned to the old "mixed `:2000`" shape.
  The user picked a clean break; this is documented as a breaking change.
- Per-output filters on TCP `:2000` or BLE — those pipes have no bandwidth
  problem and their consumers want the full stream. YAGNI.
- LX-port content filter — LXWP* is small, well-defined, no use case for
  filtering. Add later if one appears.
- LX160 declaration via XCSoar's LX driver — broken in XCSoar (issue #2424),
  not a bridge concern.

## 3. Outbound (UART → TCP) partitioning

| TCP port | Sentences emitted | Source task |
|---|---|---|
| `:2000` (FLARM) | `$PFLAU`, `$PFLAA`, `$PFLAV`, `$PFLAC,A,*`, `$GPGGA`, `$GPRMC`, `$PGRMZ`, any other FLARM-emitted line | `flarm_rx_task` (UART1) |
| `:4000` (LX) | `$LXWP0`, `$LXWP1`, `$LXWP2`, any other LX-emitted line (echo-filtered as today) | `instr_rx_task` (UART2) |

**Bridge-synth `$GPRMB` unaffected** — stays UART2 + BLE only, not echoed
onto either TCP port. (Add a portal toggle later if a debug case appears.)

**BLE stays a single mixed channel** — phone clients want everything.

**WebSocket `/ws` NMEA tail stays mixed** — debug visibility wants
everything.

## 4. Inbound (TCP → UART) write routing

Two-port split eliminates sentence-type classification — port determines
destination.

| Port | Non-`$` first byte | Each `$…` line |
|---|---|---|
| `:2000` (FLARM) | enter bincom passthrough (existing path) | if RMB → arbiter; else → UART1 (FLARM) |
| `:4000` (LX) | drop with log (no bincom on LX port) | if RMB → arbiter; else → UART2 (LX160) |

**RMB stays special** — both ports may receive it from different driver
paths; both feed the single `rmb_arbiter` with widened `Source` enum
(`TcpFlarm` | `TcpLx`).

**BLE inbound** — treated as FLARM-port equivalent. Real BLE clients send
PFLAC writes targeted at the FLARM; LX-targeted writes from a phone are
essentially never seen.

**Permissive cross-port writes** — `$PFLX2` arriving on `:2000` is forwarded
to UART1; FLARM ignores foreign sentences cleanly. Strict per-port
allow-lists not added — easier to break than to help.

## 5. Instrument-port content filter (auto, baud-driven)

**Rule:** if instrument-port baud `< 19200`, strip `$PFLAU` and `$PFLAA`
from the UART2 forward path. Otherwise pass everything.

**Why 19200 as the threshold:**
- 4800 baud (LX160 class) → ~480 B/s; full FLARM is 500–700 B/s → overflows.
- 9600 baud → ~960 B/s; marginal under heavy traffic.
- 19200 baud (LX EOS/Era/Nano class) → ~1920 B/s; comfortably fits.

The natural break in the device population is between 9600 and 19200 —
vario-class instruments below, nav-computer-class above.

**No user knob.** The instrument baud control already exists in the portal;
add help text under it: *"Below 19200, FLARM traffic sentences are stripped
to fit the bandwidth."*

**Code site:** one check in `flarm_rx_task` before
`forward_line_to_uart(self->instr_, *line)`. TCP `:2000` and BLE fan-out
paths in the same loop stay unfiltered.

## 6. Cleanup of the misleading "Sentences" portal control

The current portal "Sentences" control writes FLARM's `NMEAOUT2` PFLAC key.
That's:
- A legitimate PowerFLARM setting (controls FLARM's own data-port-2
  emission, gated by `CAP` to PowerFLARM only).
- **Not** the bridge's instrument-port content control — those are different
  concepts and the bridge owns its own, separate from FLARM's.

**Action:**
- Move `NMEAOUT2` (and `BAUD2`) out of the "Instrument port" section.
- Re-home under "FLARM advanced settings" / "Raw FLARM config" alongside
  other PFLAC keys, gated to `CAP` containing `DP2`. Honest label: "FLARM
  data port 2 emission (PowerFLARM only)".
- Remove the "Sentences" UI element from the instrument-port section. The
  bridge filter is automatic, no UI needed.

## 7. Implementation order

Each step independently testable, in this order:

1. **Config plumbing.** `config_store` gains `tcp_port_lx` (default 4000),
   renames `tcp_port` → `tcp_port_flarm` (default 2000). Both NVS-persisted.
2. **`Router::forward_to_instr`.** New method mirroring `forward_to_flarm`;
   calls `mark_instr_tx` so echo filter still catches LX160 loopback. No
   bincom check. No callers yet — pure addition.
3. **Two-sink Router.** Constructor takes `flarm_sink` + `lx_sink`.
   `flarm_rx_task` pushes to `flarm_sink_`, `instr_rx_task` pushes to
   `lx_sink_`. This is the moment outbound becomes port-partitioned.
4. **UART2 baud-based filter.** Plumb `instr_baud_` into Router. Check
   inserted before `forward_line_to_uart(self->instr_, *line)` in
   `flarm_rx_task` — drop `$PFLAU`/`$PFLAA` when baud `< 19200`.
5. **Spawn second `TcpServer`.** `:4000`, `passthrough_mgr_=nullptr`,
   `inbound_cb_=route_lx_port_line`. `:2000` keeps
   `passthrough_mgr_=&session_mgr` and switches its callback to
   `route_flarm_port_line`.
6. **Replace `classify_inbound`.** Delete it + old `route_external_line`.
   Add `route_flarm_port_line` and `route_lx_port_line` (each: if RMB →
   arbiter; else → forward to its UART). Switch BLE inbound to
   `route_flarm_port_line`.
7. **`rmb_arbiter::Source` widening.** `Tcp` → `TcpFlarm`; add `TcpLx`.
   Thread through arbiter + `/api/status` JSON.
8. **Portal cleanup.** Re-home `NMEAOUT2`/`BAUD2` controls. Add "Networking"
   panel showing both port numbers. Add help text under instrument baud.

## 8. Migration / config story

- **Defaults:** `:2000` FLARM, `:4000` LX. Both NVS-persisted, override
  via `POST /api/config`.
- **Existing setups:** XCSoar→`:2000` FLARM-driver: unchanged-or-better
  (less noise). LX-driver clients at `:2000`: must reconfigure to `:4000`.
- **Documented as breaking change** in the changelog and the portal
  "Networking" panel (`Now serving FLARM on :2000, LX160 on :4000.`).
- **Bincom behavioural change:** previously any TCP client could trip
  bincom on `:2000` by sending non-`$` first byte. Now only `:2000` (FLARM
  port) does this. `:4000` drops non-`$` with a warning. Note in changelog.

## 9. Rollout / verification

- Per-step host test where possible (Router refactor lends itself to a fake
  `UartBus` test rig).
- Bench: connect XCSoar to `:2000` with FLARM driver — traffic + GPS
  visible.
- Bench: `nc <bridge> 4000` — LXWP0/LXWP2 stream, no FLARM noise.
- Bench: re-run the FLARM declaration test (PILOT change + readback) on
  `:2000`. Clean path now; `kUart1ByteTrace` still available if needed.
- Smoke check: arbiter source on `/api/status` reports `TcpFlarm` vs `TcpLx`
  when each port supplies a GPRMB.

## 10. Risks

| Risk | Mitigation |
|---|---|
| Doubling listener tasks raises CPU/RAM | Negligible on ESP32 (4 KB stack each, idle most of the time). |
| LX-driver clients at `:2000` post-upgrade fail silently | Portal "Networking" panel + changelog call out the move to `:4000`. |
| Bincom-aware client tries `:4000` and silently fails | LX port logs the dropped non-`$` byte; user reads logs. |
| Baud-filter threshold of 19200 is wrong for an edge instrument | Threshold is a `constexpr` in router.cpp; trivial to revisit if a counter-example surfaces. |
| `NMEAOUT2` re-homing breaks bookmarked portal flows | Internal-only control, low blast radius. |

## 11. Estimated footprint

- ~250 LOC added (Router constructor changes, second TcpServer wiring,
  portal panel, two route lambdas).
- ~80 LOC deleted (`classify_inbound`, old single `route_external_line`).
- Single feature branch, single PR, single squash commit.
