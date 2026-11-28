# $PFLAC probe — PowerFLARM (LX PowerMouse)

Hardware: `DEVTYPE=LXNAV,PowerMouse`, `HWVER=NG`, `SWVER=7.40`, `SER` withheld,
`CAP=DP2;USBH;BARO;RFB;ENL;IGC`, `LIC=ENL:1;IGC:1;RFB:1;USBH:1;PRE:1`.
Probed on COM9 (Dtech USB-serial) on 2026-04-23. All keys below were read one
at a time via `flarm_live get <key>`, not via `flarm_live probe` — the batch
probe tool currently produces false timeouts against PowerMouse because the
OS serial input buffer fills with pre-query NMEA traffic faster than
the 1500 ms per-key timeout can drain it. See tracking note at bottom.

| Group | Key | Supported | Value | Notes |
|---|---|---|---|---|
| Identity | `PILOT` | yes |  | empty (factory) |
| Identity | `COPIL` | yes |  | empty |
| Identity | `GLIDERID` | yes |  | empty |
| Identity | `GLIDERTYPE` | yes |  | empty |
| Identity | `COMPID` | yes |  | empty |
| Identity | `COMPCLASS` | yes |  | empty |
| Privacy | `PRIV` | yes | 0 |  |
| Privacy | `NOTRACK` | yes | 0 |  |
| Radio | `ID` | yes | FFFFFF |  |
| Radio | `RADIOID` | yes | 2,xxxxxx |  |
| Ports | `BAUD` | yes | 2 | alias of port 1 on this device |
| Ports | `BAUD1` | yes | 2 |  |
| Ports | `BAUD2` | yes | 2 |  |
| Ports | `NMEAOUT` | yes | 61 | alias of port 1 |
| Ports | `NMEAOUT1` | yes | 61 |  |
| Ports | `NMEAOUT2` | yes | 61 |  |
| Ranges | `PCASRANGE` | yes | 7000 |  |
| Ranges | `ADSBRANGE` | yes | 65535 |  |
| Ranges | `PCASBEEP` | yes | 1 |  |
| Ranges | `ADSBWARNINGS` | yes | 1 |  |
| Task | `TASK` | yes | C230426204034000000000100COMPAT-TEST | with loaded declaration; **multi-line response** — see below |
| Device | `HWVER` | yes | NG |  |
| Device | `DEVTYPE` | yes | LXNAV,PowerMouse |  |
| Device | `SWVER` | yes | 7.40 |  |
| Device | `BUILD` | yes | ea7cf80c9 |  |
| Device | `SER` | yes | (withheld) |  |
| Device | `REGION` | yes | ALL |  |
| Device | `CAP` | yes | DP2;USBH;BARO;RFB;ENL;IGC |  |
| Device | `OBSTDB` | yes | 1,0,, |  |
| Device | `OBSTEXP` | yes |  | empty |
| Device | `LIC` | yes | ENL:1;IGC:1;RFB:1;USBH:1;PRE:1 |  |
| Device | `LS` | yes | OK |  |
| Flags | `CFLAGS` | yes | 0 |  |

## Delta vs Classic FLARM (Flarm06, SWVER 7.4.3)

PowerMouse supports every key Classic supports, plus the PowerFLARM-only set:

- **Dual data ports:** `BAUD1`/`BAUD2` and `NMEAOUT1`/`NMEAOUT2` (Classic rejects — single port).
- **ADS-B / PCAS ranges & alerts:** `PCASRANGE`, `ADSBRANGE`, `PCASBEEP`,
  `ADSBWARNINGS` (Classic has no ADS-B receiver).
- **Licensing:** `LIC` (`ENL:1;IGC:1;RFB:1;USBH:1;PRE:1`) and `LS=OK`
  (Classic rejects both — the non-IGC Classic has no per-feature licenses).
- **TASK read-back:** Classic times out on `$PFLAC,R,TASK` regardless of
  declaration state; PowerMouse answers when a declaration is loaded.
  Verified today by writing a 3-waypoint mock declaration
  (`NEWTASK COMPAT-TEST` + three `ADDWP` lines) then reading back — device
  returned the IGC C-record header
  `C230426204034000000000100COMPAT-TEST` (date 2026-04-23, 20:40:34Z).

Net: **33/33 keys supported on PowerMouse, vs 20/33 on Classic.** PowerFLARM
is a strict superset, confirming the plan assumption "Classic FLARM is a
subset of PowerFLARM" from §Phase 1c strategy.

Notable capability differences surfaced by the `CAP` / `LIC` / `LS` values:

- PowerMouse advertises `DP2` (dual data ports) and `USBH` (USB host for
  stick-based IGC download) — Classic has neither.
- PowerMouse `BAUD=BAUD1=BAUD2=2` and `NMEAOUT=NMEAOUT1=NMEAOUT2=61`. On this
  device the suffix-less keys appear to be aliases for port 1, unlike Classic
  where suffix-less is the only form. Firmware capability probe must not
  assume `BAUD` is a separate port — writing to `BAUD` may move port 1.
- `ID=FFFFFF` on PowerMouse (unset / random-mode default) vs `ID=0xFFFFFF` on
  Classic: same semantic but different text format (no `0x` prefix). Any
  firmware code that parses `ID` via `$PFLAC,R,ID` must tolerate both.
- `HWVER=NG` — PowerFLARM-NG hardware marker; firmware detection code keyed
  off `HWVER` should treat `NG` as PowerFLARM and `Flarm06` as Classic.

## Known tool issue (re-probe later)

The C++ `flarm_live probe` command incorrectly reports most keys as "timeout"
against this PowerMouse. Individual `flarm_live get <key>` calls succeed for
the same keys in <500 ms. Root cause: the PowerMouse streams PFLAU/GPGGA/GPRMC
continuously, so the OS serial input buffer can hold several seconds of
pre-query NMEA; `wait_for_ack()` in
[firmware/components/flarm_session/src/pflac.cpp:81-101](firmware/components/flarm_session/src/pflac.cpp#L81-L101)
consumes that stale data line-by-line until the 1500 ms window expires. Fix
direction: drain the transport's read buffer right before each `send_nmea()`
in `pflac_get()` (equivalent of `tcflush(TCIFLUSH)` on the host transport), or
bump the per-key timeout to ~5 s. Low priority — doesn't affect firmware
runtime behaviour because `capabilities` probes one key at a time triggered
by UI navigation, not 33 back-to-back.

## TASK read-back — multi-line response (Phase 5b impact)

Per FTD-014 §4.1.16, `$PFLAC,R,TASK` returns multiple `$PFLAC,A,TASK,<line>`
sentences (one C-record header line, one per waypoint, a takeoff/landing
line, and finally a bare `$PFLAC,A,TASK*` as termination — the termination
line was added in spec v1.13). Our current
[`pflac_get`](firmware/components/flarm_session/src/pflac.cpp#L105-L128)
returns on the **first** matching ack, so on PowerMouse we captured only the
header `C230426204034000000000100COMPAT-TEST` and dropped the waypoints.

For P5b "verify declaration via read-back" on PowerFLARM we need a
multi-line variant — e.g. `pflac_get_multi(t, "TASK", ...)` that keeps
reading PFLAC,A,TASK lines until it sees the empty terminator. On Classic
this path isn't useful anyway (TASK query itself times out), so the verify
step already needs a Classic-only fallback based on watching each ADDWP ack
during the write phase.

## Other spec-documented PFLAC keys not in our probe list

The 33-key probe list in
[pflac.cpp:28-70](firmware/components/flarm_session/src/pflac.cpp#L28-L70) is
drawn from FTD-014 §3.1/3.3/4.1. It excludes operational keys that aren't
relevant for the bridge's settings UI but are documented in the spec:
`CLEARMEM`, `SAVE` / `LOAD` / `RM` (named settings management), `FFS`,
`MSG`, `ADSL`, `IGCSER`, `THRE`. Worth probing if/when the UI grows
"settings backup/restore" (W3) beyond the ad-hoc
`GET /api/flarm/backup` idea currently in the backlog.

## PowerMouse-specific capabilities worth noting

- `CAP=DP2;USBH;BARO;RFB;ENL;IGC` — `USBH` (USB host) is the documented
  PowerFLARM mechanism for IGC extraction; this is the reason LXNAV's
  own bridge skips bincom. (Our bridge still offers bincom on Classic where
  USBH doesn't exist.)
- **Bincom `list-flights` works on this PowerMouse** — returned 4 flights
  from 2026-04-01/02 when queried with `flarm_live list`. Contradicts the
  earlier hypothesis that PowerFLARM devices only support IGC extraction via
  USB/SD.
- **MSG_EXIT on PowerMouse does NOT trigger a reboot** (Classic quirk
  confirmed absent here). Evidence: the full enter-bincom → list → MSG_EXIT
  → port-close cycle completed in **0.985 s**, and the very next `$PFLAC,R,*`
  queries returned in <500 ms. On Classic the identical command sequence
  leaves the FLARM silent for 35-50 s post-exit while it reboots. This means
  PowerFLARM IGC download via bincom doesn't need the router yield +
  reboot-wait + post-boot NMEA resume state machine that the Classic path
  requires. Firmware IGC download should branch on `HWVER` — fast path on
  `HWVER=NG` (PowerFLARM), reboot-aware path on `HWVER=Flarm06` (Classic).
  Currently the code assumes the Classic flow universally
  ([firmware/components/router/src/boot_recovery.cpp](firmware/components/router/src/boot_recovery.cpp)
  and [classic_flarm_igc/stress.py:53-54](classic_flarm_igc/stress.py#L53-L54)
  comment "Classic FLARM reboots on MSG_EXIT").
- `LS=OK` — this is the "no saved settings" form; spec example with saved
  settings would read `$PFLAC,A,LS,0,Settings01*`. If we expose SAVE/LOAD in
  the UI we'll need the same multi-line handling as TASK.
