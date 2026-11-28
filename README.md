# OpenSoaringBridge — V1.0

A small box that connects an installed FLARM to the rest of the cockpit: phone and tablet apps over WiFi and Bluetooth, soaring instruments over RS-232, and a built-in web portal for traffic, task declaration, flight download and settings.

![OpenSoaringBridge V1.0: assembled board, powered (green WiFi light on)](Images/board-top.jpg)

Power it from the 12 V glider supply → connect the FLARM with a standard RJ45 cable → join the bridge's WiFi network with a phone. The FLARM display keeps its own direct connection through the DISPLAY socket.

> **Status:** V1.0 is **built**. Five boards were assembled in November 2026; the first passed bring-up and bench tests with a Classic FLARM, an LX160, XCSoar and SeeYou Navigator. It has not flown yet. [Appendix C of the manual](docs/manual/OpenSoaringBridge-V1.0-manual.md) lists what has not been measured or tested.

> **Not certified equipment.** The bridge has no aviation approval and no environmental qualification. Everything it passes on is for situational awareness only; the collision warning in the glider is the FLARM and its own display. Installation in an EASA aircraft is the responsibility of the installer and the certifying staff. Read the [manual](docs/manual/OpenSoaringBridge-V1.0-manual.pdf) first.

> **Disclaimer:** This is an unofficial, community-built project. It is **not affiliated with, authorized, sponsored, or endorsed by FLARM Technology Ltd**, LXNAV, Naviter or the XCSoar project. "FLARM" and "PowerFLARM" are trademarks of FLARM Technology Ltd.; all names are used only to describe compatibility. Use at your own risk.

## Features

- Reads the FLARM's NMEA data on its RS-232 data port and passes commands back
- **WiFi:** TCP port 2000 for XCSoar and similar apps, including the FLARM's binary mode for flight download and task declaration from the app
- **Bluetooth Low Energy** in the form common FLARM Bluetooth adapters use (SeeYou Navigator and others)
- **Two RS-232 instrument ports** (for example an LX160 vario), each with its own baud rate, TCP port and choice of sentences
- Passes an app's active waypoint (`$GPRMB`) to the instruments, or sends a Goto waypoint set in the portal
- **Web portal** at `http://192.168.4.1`: live traffic radar, status, task declaration, flight download, FLARM settings, bridge settings
- **DISPLAY socket:** a receive-only tap of the FLARM data, so a FLARM display works with or without the bridge's processor
- **USB-A socket** that charges a phone (about 1 A, current-limited, switchable)
- **microSD slot** for downloaded flights and firmware files
- Firmware update over WiFi or from the SD card, signed releases only, with automatic return to the previous version if the new one does not run
- Each unit has its own WiFi password; in flight, apps cannot change the FLARM's settings
- Can feed the FLARM's position to a Mode S transponder (untested; see the manual, section 3.3)

## Hardware

Designed in **EasyEDA Pro** for JLCPCB SMT assembly.

**PCB V1.0:** 70 × 55 mm, 4 layers (signal / GND / +3V3 / signal). The board is marked `OSB V1.0`; the design files call the same spin "V4.0".

| Block | Part |
| ----- | ---- |
| Processor and radio | ESP32-S3-WROOM-1 N16R8 (16 MB flash, 8 MB PSRAM), PCB antenna |
| 12 V → 5 V | TPS54302 buck |
| 5 V → 3.3 V | TLV62569 buck |
| RS-232 | 2 × SP3232EEY |
| USB charge switch | AP22653, about 1 A limit, fault output |
| Input protection | 5 A fuse, SS34 reverse-polarity diode, SMAJ15A TVS |
| FLARM supply | 1.1 A resettable fuse, SS34 |
| USB ESD | USBLC6-2SC6 |

The full list with LCSC part numbers is the [BOM](EDA/BOM_OSB_V1.0_2026-11-10.csv). Pin map, power tree and the faults the board handles by itself are in the [hardware reference](docs/hardware.md).

### Connectors

| Label | Type | Function |
| ----- | ---- | -------- |
| 12V IN | 2 screw terminals | Supply, 9 to 16 V. Not for 24 V or 28 V systems. |
| FLARM | RJ45 | FLARM data both ways, 12 V out to the FLARM |
| DISPLAY | RJ45 | Receive-only tap for a FLARM display |
| INSTR1, INSTR2 | 3 screw terminals each | RS-232: GND, TX, RX; 4800 to 115200 baud |
| USB | USB-A | Phone charging; firmware programming with the internal switch on PROG |
| (slot) | microSD | Flights and firmware files |

### FLARM RJ45 pinout (FLARM numbering)

| Pin     | Signal    | This device |
| ------- | --------- | ----------- |
| 1, 2    | +12 V     | Output to the FLARM, through the resettable fuse. The bridge cannot be powered through this cable. |
| 3       | FLARM 3.3 V | Passed from FLARM to DISPLAY only; not connected to the bridge's own 3.3 V rail |
| 4, 7, 8 | GND       | GND |
| 5       | FLARM TX  | Data into the bridge, and on to DISPLAY |
| 6       | FLARM RX  | Data from the bridge. Not connected on DISPLAY. |

Use straight (1:1) cables. The connector footprint numbers its pads in the opposite direction; the [hardware reference](docs/hardware.md) has both.

The connectors, the switch positions and the electrical data are also printed on the back of the board:

![Board back: silkscreen with connectors, PROG/RUN switch and electrical data](Images/board-back.jpg)

## Enclosure

A 3D-printed box, 87.2 × 60 × 24.2 mm, with optional bolt-on mounting ears. Print files are in [enclosure/print/](enclosure/print/); the parametric model (build123d) that makes them is in [enclosure/](enclosure/README.md). Print in light-coloured ASA. Do not use carbon-filled filament: it detunes the antenna.

| Closed | Opened |
|---|---|
| ![Enclosure closed, with mounting ears (render)](Images/enclosure-closed.png) | ![Enclosure opened: lid, board and base (render)](Images/enclosure-exploded.png) |

The pictures are renders of the model; the printed box has not been photographed yet.

## Firmware

ESP-IDF **v6.0**, target `esp32s3`.

```
cd firmware
idf.py build
idf.py -p <port> flash monitor
```

The image is `firmware/build/open_soaring_bridge.bin`. The default configuration is the OSB V1.0 board; the Kconfig option that selects it is still called `CFB_PCB_V3_2`. For an ESP32-S3 devkit on a breadboard, turn it off in `idf.py menuconfig` and choose the SPI SD driver.

To flash a board over USB, slide the switch inside the enclosure to **P**, connect the USB-A socket to the PC with an A-to-A cable, flash, and slide it back to **R**. After the first flash, updates go over WiFi or the SD card.

Unit tests that run on a PC are in `firmware/host_tests/` and build with plain CMake; they need no IDF.

**Signed updates.** A unit accepts a firmware update over WiFi or from the SD card only when the file is signed with the same key as the firmware it runs. Official releases are signed with the project's release key, which is not in this repository. A plain `idf.py build` gives an unsigned image, which installs over USB as above. To update your own builds without USB, make your own key and sign with it: see [firmware/sdkconfig.release](firmware/sdkconfig.release). Once a unit runs your signed build, it accepts updates signed with your key only; a USB flash changes that again.

**WiFi password.** On first start a unit makes its own password from the chip's random number generator and keeps it through updates, factory resets and the recovery button. It is printed on the USB console at every start and shown under Settings, Wi-Fi. Only a full flash erase makes a new one.

## Documents

| For | Document |
| --- | -------- |
| Owners, pilots, installers | [Installation and Operating Manual, OSB-MAN-001](docs/manual/OpenSoaringBridge-V1.0-manual.md) ([PDF](docs/manual/OpenSoaringBridge-V1.0-manual.pdf)): wiring, tests, limitations, installation under EASA CS-STAN |
| Builders | [Build guide](docs/build-guide.md): ordering the board, printing, assembly, firmware, label, bench check |
| Portal users | [Portal Guide, OSB-MAN-002](docs/manual/OpenSoaringBridge-portal-guide.md) ([PDF](docs/manual/OpenSoaringBridge-portal-guide.pdf)) |
| Board and firmware developers | [Hardware reference](docs/hardware.md) |
| FLARM compatibility | [Classic FLARM](docs/flarm-compat-classic.md), [PowerFLARM](docs/flarm-compat-powerflarm.md) |
| Design history | [docs/plans/](docs/plans/): dated design notes, reviews and the power-path simulation |

## Files

- [EDA/ProPrj_OpenSoaringBridge_V4.0_2026-11-10_release.epro](EDA/ProPrj_OpenSoaringBridge_V4.0_2026-11-10_release.epro) — EasyEDA Pro project, schematic and layout as ordered
- [EDA/Gerber_OSB_V1.0_2026-11-10.zip](EDA/Gerber_OSB_V1.0_2026-11-10.zip) — Gerbers for JLCPCB
- [EDA/BOM_OSB_V1.0_2026-11-10.csv](EDA/BOM_OSB_V1.0_2026-11-10.csv) — BOM with LCSC part numbers
- [EDA/PickAndPlace_OSB_V1.0_2026-11-10.csv](EDA/PickAndPlace_OSB_V1.0_2026-11-10.csv) — SMT placement
- [EDA/OSB_V1.0_review_pack_2026-11-05.pdf](EDA/OSB_V1.0_review_pack_2026-11-05.pdf) — schematic and layout prints. Made from the 2 November files; the ordered board differs in one capacitor value (C12).
- [EDA/silkscreen_back_V1.0.svg](EDA/silkscreen_back_V1.0.svg) — back silkscreen artwork
- [firmware/](firmware/) — ESP-IDF project: `main/`, `components/` (router, tcp_nmea, ble_nmea, http_api with the portal, flarm_session, port_config, ...), `host_tests/`
- [enclosure/](enclosure/) — enclosure model and print files
- [tools/bench/](tools/bench/README.md) — bench and soak tests run from a PC
- [tools/flarm_sim.py](tools/flarm_sim.py), [tools/flarm_sim_gui.py](tools/flarm_sim_gui.py) — a FLARM simulator
- [tools/power-sim/](tools/power-sim/) — ngspice models of the power path
- [tools/manual/](tools/manual/README.md) — builds the manual and the portal guide
- [classic_flarm_igc/](classic_flarm_igc/) — Python helper: the FLARM binary protocol from a PC
- Component datasheets are not in the repository; each part's LCSC number in the BOM leads to its datasheet at lcsc.com
- The board 3D model (STEP, about 45 MB) is not in the repository; export it from the `.epro` in EasyEDA

## Where settings live

| Setting | Stored in |
| ------- | --------- |
| WiFi name and password, ports, baud rates, Bluetooth, charging, lights | the bridge |
| Waypoints, tasks, pilots | the bridge |
| Downloaded flights, firmware files | the microSD card |
| Pilot, glider, competition ID, aircraft type, ranges, privacy | **the FLARM** |
| Polar, MacCready, ballast | the vario; the bridge does not store them |

## Related project

**[FLARM USB Updater](https://github.com/rikvdb229/FLARM-USB-Updater)**: a USB-to-RS-232 adapter with its own 12 V supply, for updating a FLARM's firmware or downloading its flights from a PC without a bench power supply. Open hardware from the same author.

## Support the project

This is open hardware and open firmware: anyone can build the board from the files in [EDA/](EDA/) and flash the firmware from [firmware/](firmware/). If it saved you time, or you would like to back further development:

- ☕ **[Buy Me a Coffee](https://buymeacoffee.com/rikvdb)**: one-time thanks, any amount

**Units are not sold.** The bridge is a radio device and has no CE marking, so it is not offered for sale. To get one, build it from this repository with the [build guide](docs/build-guide.md): JLCPCB assembles the board, the enclosure prints from [enclosure/print/](enclosure/print/), and the [web installer](https://rikvdb229.github.io/OpenSoaringBridge/flasher/) puts the firmware on it from Chrome or Edge. Help with the build is in [Discussions](../../discussions).

## Questions & Contact

- 🐛 **Bug or technical problem** → [open an issue](../../issues/new)
- 💬 **Question or build help** → [GitHub Discussions](../../discussions)
- ✉️ **Private / direct** → [flarm@rvdb.dev](mailto:flarm@rvdb.dev)

## License

Copyright Rik Vanden Boer.

| Part | Licence |
| ---- | ------- |
| Hardware: [EDA/](EDA/), [enclosure/](enclosure/), [branding/](branding/), [Images/](Images/) | **CERN-OHL-S v2** (CERN Open Hardware Licence Version 2, Strongly Reciprocal): [LICENSE](LICENSE) |
| Firmware and software: [firmware/](firmware/), [tools/](tools/), [classic_flarm_igc/](classic_flarm_igc/) | **GPL-3.0-or-later**: [LICENSES/GPL-3.0.txt](LICENSES/GPL-3.0.txt) |
| Documents: [docs/](docs/), including the manual and the portal guide | **CC BY-SA 4.0**: [LICENSES/CC-BY-SA-4.0.txt](LICENSES/CC-BY-SA-4.0.txt) |

All three are strongly reciprocal: if you distribute a modified board, firmware or manual, you must publish its source under the same licence.

This source is distributed WITHOUT ANY EXPRESS OR IMPLIED WARRANTY, INCLUDING OF MERCHANTABILITY, SATISFACTORY QUALITY AND FITNESS FOR A PARTICULAR PURPOSE. It is not approved aviation equipment. See the licences for the full text.

"FLARM" and "PowerFLARM" are trademarks of FLARM Technology Ltd. and are **not** covered by these licences — see the disclaimer at the top of this document.
