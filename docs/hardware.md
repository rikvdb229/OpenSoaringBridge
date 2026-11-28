# OpenSoaringBridge V1.0: hardware reference

For people working on the firmware or the board. Users and installers: see the
[manual](manual/OpenSoaringBridge-V1.0-manual.md).

The board is marked `OSB V1.0`. In the design files and in git it is the spin
"V4.0". It is the first revision that was built (5 assembled boards, ordered
2026-11-11). Earlier revisions (v1, v2, V3.x) existed only as design files and
are not published.

## Release files

| File | Content |
|---|---|
| `EDA/ProPrj_OpenSoaringBridge_V4.0_2026-11-10_release.epro` | EasyEDA Pro project: schematic and layout |
| `EDA/Gerber_OSB_V1.0_2026-11-10.zip` | Gerbers as ordered |
| `EDA/BOM_OSB_V1.0_2026-11-10.csv` | Bill of materials, with LCSC part numbers |
| `EDA/PickAndPlace_OSB_V1.0_2026-11-10.csv` | Placement file |
| `EDA/silkscreen_back_V1.0.svg` | Back silkscreen artwork |
| `EDA/OSB_V1.0_review_pack_2026-11-05.pdf` | Review pack: schematic and layout prints (from the 2 November files; C12 differs on the ordered board) |

The board 3D model (`EDA/*.step`, about 45 MB) is not tracked. Export it from
the `.epro` in EasyEDA when the enclosure model needs it.

Design decisions and reviews are in `docs/plans/2026-11-0*-v4.0-*.md`.

## Board

70 × 55 mm, 4 layers: signal, ground, +3V3, signal. Four M2 mounting holes.
The ESP32 module's antenna overhangs the right-hand edge.

## Connectors

| Ref | Label | Type | Function |
|---|---|---|---|
| P1 | 12V IN | 2 screw terminals | Supply, 9 to 16 V |
| J1 | FLARM | RJ45 | FLARM data both ways, 12 V out to the FLARM |
| J2 | DISPLAY | RJ45 | Listen-only tap for a FLARM display |
| P2 | INSTR1 | 3 screw terminals | RS-232: GND, TX, RX |
| P3 | INSTR2 | 3 screw terminals | RS-232: GND, TX, RX |
| USB1 | USB | USB-A, through-hole | Phone charging (RUN), programming (PROG) |
| J_SD1 | | microSD | Flights and firmware files |

### J1 and J2 pin assignment

Pad numbers are those of the connector footprint in the netlist. FLARM's manuals
number the same contacts in the opposite direction (FLARM pin = 9 − pad).

| Pad | FLARM pin | J1 net | J2 net |
|---|---|---|---|
| 1, 2 | 8, 7 | GND | GND |
| 3 | 6 | `FLARM_TX_RS232` (bridge → FLARM) | not connected |
| 4 | 5 | `FLARM_RX_RS232` (FLARM → bridge) | `FLARM_RX_RS232` (the same line) |
| 5 | 4 | GND | GND |
| 6 | 3 | `+3V3DISP` (the FLARM's 3.3 V, passed to J2 only) | `+3V3DISP` |
| 7, 8 | 2, 1 | `+12V_FLARM` | `+12V_FLARM` |

`+3V3DISP` is not connected to the bridge's own +3V3 rail.

## GPIO map

From `firmware/main/app_main.cpp` and the netlist.

| Function | GPIO | Notes |
|---|---|---|
| FLARM UART1 TX / RX | 10 / 9 | through U7 channel 1 to J1 |
| INSTR1 UART0 TX / RX | 14 / 13 | UART0 moved through the GPIO matrix; through U8 to P2 |
| INSTR2 UART2 TX / RX | 11 / 12 | through U7 channel 2 to P3 |
| Status LED (LED1, red) | 21 | |
| WiFi LED (LED2, yellow-green) | 47 | |
| Recovery button (SW4) | 48 | active low, 10 k pull-up |
| Charge switch enable `CHG_EN` | 40 | open drain; released or high = charging on; pull-up R14 |
| Charge fault `CHARGE_FAULT` | 38 | active low; pull-up R8 |
| USB port voltage `VBUS_SENSE` | 2 | ADC1 channel 1, divider R12 / R10 (ratio 0.5), C14 |
| USB D− / D+ | 19 / 20 | reach the connector only with SW1 at PROG |
| SD CLK / CMD / D0 | 7 / 15 / 6 | SDMMC 4-bit (default) or SPI |
| SD D1 / D2 / D3 | 5 / 17 / 16 | D3 is chip select in SPI mode |
| SD card detect | 18 | |

The three UART TX lines have 10 k pull-ups to +3V3 (R24, R25, R26), and the
bootloader hook pulls them up as well, so the RS-232 outputs idle at mark level
from reset until the UART drivers start.

## Main parts

| Ref | Part | Role |
|---|---|---|
| U1 | TPS54302 | 12 V → 5 V buck. Feedback R3 / R5, enable divider R4 / R2 |
| U2 | TLV62569 | `+5V_LOGIC` → 3.3 V buck |
| U3 | AP22653 | USB-A charge switch, about 1 A. Current limit set by R9 |
| U4 | ESP32-S3-WROOM-1 N16R8 | Processor and radio |
| U7 | SP3232EEY | RS-232: FLARM and INSTR2 |
| U8 | SP3232EEY | RS-232: INSTR1 (second transmitter input tied to GND) |
| D1 | SS34 | Reverse-polarity diode, P1 → +12V |
| D2 | SMAJ15A | Surge diode on +12V |
| D3 | SS34 | `USB_VBUS` → `+5V_LOGIC`: powers the logic from a laptop in PROG |
| D5 | SS34 | +5V → `+5V_LOGIC` |
| D6 | SS34 | FLARM supply, one way: `FLARM_PTC` → `+12V_FLARM` |
| D4 | USBLC6-2SC6 | USB ESD protection |
| F1 | 0452005 | Input fuse, 5 A slow, not resettable |
| F2 | 1812L110 | Resettable fuse, 1.1 A hold, in the FLARM supply |
| SW1 | slide switch | RUN / PROG: connects the USB data lines to the ESP32 only at PROG |
| SW2, SW3 | push-buttons | RESET, BOOT |
| SW4 | push-button | Recovery |
| TP1–TP5 | test pads | Supply rails and ground, labelled on the silkscreen |

## Power

```
P1 ─ F1 ─ D1 ─► +12V ─┬─ D2 (surge) ─ GND
                      ├─ U1 ─► +5V ─┬─ U3 ─► USB_VBUS ─► USB-A
                      │             └─ D5 ─► +5V_LOGIC ─ U2 ─► +3V3
                      └─ F2 ─ D6 ─► +12V_FLARM ─► J1 / J2
USB_VBUS (laptop, PROG) ─ D3 ─► +5V_LOGIC
```

- `+5V_LOGIC` feeds only U2. With a laptop on the USB socket in PROG and no
  12 V, only the logic runs; +5V, +12V and the FLARM stay unpowered apart from
  leakage (up to about 1 V on +5V).
- The start threshold at P1 is about 7.55 V and the stop threshold about 7.0 V
  (simulation, `docs/plans/2026-11-02-v4.0-power-path-simulation.md`).
- Nothing on J1 or J2 can feed the board: D6 blocks it.

## Faults the board handles by itself

| Fault | What limits it |
|---|---|
| Short on the FLARM cable supply | F2 trips and recovers when cool (simulated, not bench-tested) |
| Short or overload on USB-A | U3 limits to about 1 A; the firmware backs off after 5 s (bench-tested) |
| Reversed polarity at P1 | D1 blocks |
| Overload of the 5 V or 3.3 V rail | Regulator current limit and thermal shutdown |

24 V or more at P1 is not survivable without repair: D2 conducts and F1 opens.

## Checking the board files

The `.epro` opens in EasyEDA Pro (free). It is a zip archive of the schematic and
layout, so netlist scripts can read it directly. `tools/power-sim/` holds the
ngspice models of the power path.
