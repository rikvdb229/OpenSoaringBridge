# Feature request: dedicated LX160 device driver (bidirectional: read LXWPx, write GPGGA/GPRMC/GPRMB)

## Motivation

The LX Navigation LX160 is a legacy but still widely flown vario/final-glide computer in club fleets. It has no internal GPS and requires an external source feeding it `$GPGGA` + `$GPRMC` on its NMEA IN line, plus optional `$GPRMB` for waypoint bearing/distance/arrival. It outputs its own telemetry on NMEA OUT as `$LXWP0`/`$LXWP1`/`$LXWP2`/`$LXWP3` (vario, TAS, pressure altitude, MC, ballast, bugs, polar, SC/vario mode, filter constants).

Today XCSoar has no single driver that covers both directions on one port, which is the only port the LX160 exposes:

- The **Cambridge L-Nav** (`cai_lnav`) driver emits `$GPRMC` + `$GPRMB` + `$PCAIB`. The GPRMB is fine for the LX160 (fields 10/11/13 are what the LX160 reads), but fields 5–9 (waypoint name, destination lat/lon) are left empty, so the LX160 cannot display the waypoint name. No `$GPGGA` is emitted, and `$PCAIB` is meaningless to the LX160. It also does not parse LXWP.
- The **LX** driver parses LXWP, but does not emit `$GPRMC`/`$GPRMB`/`$GPGGA` — it targets the modern LXNAV vario family (LX9000/Eos/Era etc.) and uses a very different command set.

Result: with the LX160 you have to choose one direction or the other, which defeats the point of having a bidirectional NMEA port.

## Proposal

Add a dedicated `LX160` device driver that combines both directions on a single port:

### Read side (LX160 → XCSoar)
- Parse `$LXWP0` (TAS, altitude, vario/netto/avg)
- Parse `$LXWP1` (device name, serial, sw/hw version)
- Parse `$LXWP2` (MacCready, load factor / ballast, bugs, polar a/b/c, volume)
- Parse `$LXWP3` (alt offset, SC mode, filter constants, etc.)

The existing `LX` driver already contains parsers for these sentences (`src/Device/Driver/LX/LXWP*.cpp` or similar). Those can be reused / factored out.

### Write side (XCSoar → LX160)
- On `OnCalculatedUpdate()` emit `$GPGGA` + `$GPRMC` + `$GPRMB` at ~1 Hz:
  - `FormatGPGGA()` — already in `src/Formatter/NMEAFormatter.hpp` (prior art: `AirControlDisplay.cpp:252`)
  - `FormatGPRMC()` — already used by `cai_lnav`
  - `FormatGPRMB()` — already in `cai_lnav`, but ideally extended (see below) to populate fields 5–9

### GPRMB field enrichment
The current `FormatGPRMB()` in `cai_lnav` (`src/Device/Driver/CaiLNav.cpp:37-54`) populates only fields 1 (validity), 10 (range), 11 (bearing), 13 (arrival). For the LX160 the missing waypoint name (field 5) and destination lat/lon (fields 6–9) would let the LX160 show the active turnpoint name on its display. Small enhancement; could be a separate PR if preferred.

### Configuration
One device option: **"Emit position sentences (GPGGA/GPRMC)"**, default ON.
- Default ON covers the common case: LX160 paired with XCSoar running on a phone/tablet as the GPS source.
- Off for installations where another GPS source (e.g. a FLARM or dedicated GPS module) is already feeding the LX160's NMEA IN on the same bus — in that case XCSoar should emit only `$GPRMB` so it doesn't collide with the upstream GPS feed.

### MC writeback (added after bench review)
Correction to an earlier note in this doc: **MC on the LX160 is a spring-loaded centre-return knob**, not a fixed switch. It cannot retain a value of its own, so MC sync needs an NMEA write path to be useful. The LXNAV-family `$PFLX2,<mc>,,,,,,` sentence (already used by `LX/LX1600.hpp` for LX1600/1606) is the obvious candidate. The LX160 manual's input list ("only GPGGA, GPRMB and GPRMC") appears to be incomplete on this point; bench verification pending.

### Explicitly out of scope
- No task declaration upload — LX160 doesn't accept it over NMEA.
- No ballast / bugs writeback — those are physical front-panel switches.
- No polar sync — same reason.

## References

- LX160 user manual (v0212), ch. 9.13 "Enabling NMEA reception" and ch. 11 "Wiring extension for WinPilot": confirms LX160 NMEA input is "only GPGGA, GPRMB and GPRMC".
- LX160 manual ch. 8.13–8.16: confirms MC/BAL/BUGS are hardware switch settings; no NMEA input sentence accepts them.
- XCSoar source: `src/Device/Driver/CaiLNav.cpp`, `src/Device/Driver/LX/`, `src/Formatter/NMEAFormatter.{hpp,cpp}`, `src/Device/Driver/AirControlDisplay.cpp`.

## Estimated effort / willingness to contribute

Small — roughly one new file, ~150 lines of glue reusing existing formatters and LXWP parsers. Happy to submit a PR if the approach is acceptable. Would appreciate feedback on:

1. Preferred driver name in the device picker (`LX160`? `LX160 (LX Navigation)`? other convention?).
2. Whether the GPRMB field-5–9 enrichment should be in this PR or split out.
3. Whether the "emit position sentences" option belongs on the driver itself or as a device-config flag.

Thanks.
