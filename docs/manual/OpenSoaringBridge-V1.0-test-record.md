# OpenSoaringBridge V1.0: bench test record

Bench tests on the first production units, November and December 2026, firmware v1.1.0.
The manufacturer's declaration (Appendix B of the
[Installation and Operating Manual](OpenSoaringBridge-V1.0-manual.md)) refers to this record.
The scripts for the automated tests are in [tools/bench/](../../tools/bench/README.md).

## Tests completed

| Test | Result |
|---|---|
| Firmware v1.1.0 functions of manual section 6: own password, signed updates, commands refused in flight over WiFi and Bluetooth | Pass |
| Simulated flight (take-off, tow, cruise with traffic, thermal, landing) with the unit's own Goto | Pass. Every Goto sentence to the instrument port matched the simulated position. |
| FLARM link in both directions, Classic FLARM (hardware 3.00, software 7.43) | Pass |
| Instrument ports, 4800 to 115200 baud | Pass |
| 25 simulated aircraft into a low-speed instrument port (manual section 4.5) | Pass. Lines that did not fit were dropped and reported; the position kept up. |
| USB socket: portable device charging; short circuit for 10 seconds | Pass |
| Firmware update by WiFi and from microSD, including reversion to the previous firmware | Pass |
| Applications of manual section 6 | Pass |
| Task declaration to a Classic FLARM with IGC option (software 7.4.3) from the portal, XCSoar and SeeYou Navigator; flight download from it | Pass |
| LX160 on INSTR1: position to the LX160, its data to XCSoar, Goto waypoint from the portal and from XCSoar | Pass |
| 7.5 hours of continuous operation in the enclosure, room temperature | Pass. No restart; unit temperature 35 °C to 44 °C. |
| One hour in the closed enclosure, room temperature, a phone charging and NMEA arriving on the FLARM port | Pass. Charging not interrupted (phone 9 % to 50 %), no restart; unit temperature 36 °C to 45 °C. |

## Measurements

| Quantity | Value |
|---|---|
| Mass | 65 g in the enclosure; bare board 37 g |
| Supply current at 12 V, unit alone, also with a device connected by WiFi | 40 mA |
| With a Classic FLARM powered through the unit | 100 mA |
| With the FLARM and a phone charging | 550 mA |

## Not yet demonstrated

- Operation in flight. The unit has not been flown; flight was simulated on the bench.
- Operation with a device charging at a high ambient temperature (a cockpit in the sun).
- WiFi and Bluetooth range from inside the enclosure in a carbon-fibre cockpit.
- Compass safe distance.
- Short circuit on the FLARM cable (designed and simulated only).
- Option B wiring with a data-only cable.
- Flight download and declaration read-back with a PowerFLARM on this hardware.
- Supply of position to a transponder; the delay the unit adds to the position data.
