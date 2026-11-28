# $PFLAC probe — Classic FLARM v7.4.3 on COM11

Hardware: `DEVTYPE=Flarm06`, `CAP=SD;BARO` (this is the non-IGC Classic FLARM
variant; the IGC-capable Classic FLARM reportedly supports additional keys —
that matrix will be produced separately when an IGC unit is on the bench).

| Group | Key | Supported | Value | Notes |
|---|---|---|---|---|
| Identity | `PILOT` | yes | Tester-1 |  |
| Identity | `COPIL` | yes |  |  |
| Identity | `GLIDERID` | yes | D-1234 |  |
| Identity | `GLIDERTYPE` | yes | LS-4 |  |
| Identity | `COMPID` | yes | TEST |  |
| Identity | `COMPCLASS` | yes | STANDARD |  |
| Privacy | `PRIV` | yes | 0 |  |
| Privacy | `NOTRACK` | yes | 0 |  |
| Radio | `ID` | yes | 0xFFFFFF |  |
| Radio | `RADIOID` | yes | 2,xxxxxx |  |
| Ports | `BAUD` | yes | 2 |  |
| Ports | `BAUD1` | no |  | timeout |
| Ports | `BAUD2` | no |  | timeout |
| Ports | `NMEAOUT` | yes | 61 |  |
| Ports | `NMEAOUT1` | no |  | timeout |
| Ports | `NMEAOUT2` | no |  | timeout |
| Ranges | `PCASRANGE` | no |  | timeout |
| Ranges | `ADSBRANGE` | no |  | timeout |
| Ranges | `PCASBEEP` | no |  | timeout |
| Ranges | `ADSBWARNINGS` | no |  | timeout |
| Task | `TASK` | no |  | timeout |
| Device | `HWVER` | yes | Flarm06 |  |
| Device | `DEVTYPE` | yes | Flarm06 |  |
| Device | `SWVER` | yes | 7.4.3 |  |
| Device | `BUILD` | yes | d35ea5156 |  |
| Device | `SER` | yes | (10 digits, withheld) |  |
| Device | `REGION` | yes | ALL |  |
| Device | `CAP` | yes | SD;BARO |  |
| Device | `OBSTDB` | yes | 1,3,, |  |
| Device | `OBSTEXP` | yes | NEVER |  |
| Device | `LIC` | no |  | timeout |
| Device | `LS` | no |  | timeout |
| Flags | `CFLAGS` | yes | 0 |  |

## Task-declaration keys — NOT YET PROBED

`PFLAC,S,NEWTASK` / `PFLAC,S,ADDWP` / `PFLAC,S,CLEARTASK` (and any `TASKSAVE`
variant) are **write-only** commands and therefore don't appear in the
read-via-`PFLAC,R` probe above. The fact that `PFLAC,R,TASK` times out on this
unit is a strong hint the entire TASK family is unimplemented on non-IGC
Classic — task declaration is the IGC flight-recorder interface, and
`CAP=SD;BARO` notably lacks `IGC`.

Identity fields (PILOT, GLIDERID, GLIDERTYPE, COMPID, COMPCLASS, COPIL) **do**
persist on this non-IGC unit — the probe above confirms they're all `yes` with
stored values. The "declaration doesn't take effect" symptom is therefore
specifically about the **task waypoint list**, not identity. Three
possibilities to distinguish, all separable with the `kUart1ByteTrace` log
plus a `$PFLAC,R,PILOT` readback right after a declaration attempt:

| Hypothesis | TX trace shows | PILOT readback after |
|---|---|---|
| FLARM accepts but no-ops task (no IGC logger) | `NEWTASK` + `ADDWP` lines present | identity updated |
| ~~XCSoar gates on `CAP`/`DEVTYPE`~~ | — | — |
| Bridge drops/mangles `NEWTASK`/`ADDWP` (real bridge bug) | task lines absent or corrupt | identity updated |

(The XCSoar-gating hypothesis was ruled out 2026-04-25 by reading
`src/Device/Driver/FLARM/Declare.cpp` on master — declaration is sent
unconditionally, with an in-source TODO acknowledging "Only works on IGC
approved devices.")

**Cheap distinguishing test (no flashing required):** change PILOT in XCSoar's
profile, declare, then read `/api/flarm/settings`. If PILOT updated → bridge
is fine, FLARM hardware limitation explains the missing task. If PILOT did
not update → real bridge bug, flip `kUart1ByteTrace` and capture.

**Validate** before treating this as a bridge bug:

1. Flip `kUart1ByteTrace=true` (firmware/components/router/src/router.cpp),
   reflash, attempt one declaration from XCSoar, capture the `TX UART1:` /
   `RX UART1:` log over `idf.py monitor`.
2. Read back via the portal: `/api/flarm/settings` (or a direct
   `$PFLAC,R,PILOT`). Identity fields should reflect what XCSoar sent.
3. Cross-check against a direct XCSoar→FLARM capture over USB-serial (no
   bridge). The TX byte stream must match.

Re-probe on the IGC-capable Classic FLARM once that unit is on the bench;
task declaration is expected to work there. XCSoar's declaration source is in
[src/Device/Driver/FLARM/Declare.cpp](https://github.com/XCSoar/XCSoar/blob/master/src/Device/Driver/FLARM/Declare.cpp)
if the byte trace is ambiguous about hypothesis 2 vs 1.
