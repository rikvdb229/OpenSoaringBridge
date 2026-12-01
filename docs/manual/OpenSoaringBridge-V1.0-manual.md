# OpenSoaringBridge V1.0

## Installation and Operating Manual

| | |
|---|---|
| Document number | OSB-MAN-001 |
| Issue | 3 |
| Date | 28 November 2026 |
| Status | Draft for manufacturer review |
| Applicability | Hardware `OSB V1.0`; firmware `open_soaring_bridge`, version `v1.1.0` or later |
| Regulatory reference | EASA CS-STAN Issue 4 (ED Decision 2022/009/R of 27 April 2022) |

The OpenSoaringBridge is not certified equipment. It holds no ETSO authorisation and has not been tested to an aviation environmental or EMC standard. All information it provides is for situational awareness only.

<!-- pagebreak -->

## Record of revisions

| Issue | Date | Description |
|---|---|---|
| 1 | 23 November 2026 | Initial draft. |
| 2 | 23 November 2026 | Document shortened and reformatted. ADS-B out through a transponder permitted under CS-SC005b Configuration 3 (section 3.3). Continued-airworthiness section and ICA template removed. |
| 3 | 28 November 2026 | Firmware v1.1.0: each unit has its own WiFi password; applications cannot change the FLARM in flight; firmware updates must be signed (section 6). |

## Notices

A **WARNING** identifies a hazard to persons or to the safety of flight. A **CAUTION** identifies a risk of damage to equipment or loss of function. A **NOTE** gives supplementary information.

> **WARNING** The collision warning function in the aircraft is provided by the FLARM and its display. The bridge only distributes FLARM data. An application connected through the bridge may show traffic late, incompletely or without any alarm.

> **WARNING** Flight download, FLARM configuration and firmware update interrupt the traffic data for about one minute. These functions are for use on the ground only.

> **NOTE** In an aircraft under EASA rules the installation is a change to the aircraft. Section 3 describes its embodiment as a Standard Change. The Standard Changes concerned do not permit release to service by the pilot-owner.

## Contents

<!-- toc -->

<!-- pagebreak -->

## 1. Description

The OpenSoaringBridge is a data interface for an installed FLARM. It reads the serial data of the FLARM and distributes it:

- by WiFi (TCP) and Bluetooth Low Energy to applications such as XCSoar and SeeYou Navigator;
- by two RS-232 ports to instruments such as an LX160 variometer;
- to a built-in web portal, displayed in the browser of a portable device.

In the opposite direction it passes commands from an application or from the portal to the FLARM (configuration, task declaration, flight download) and the active waypoint from an application to an instrument. A FLARM display connected to the DISPLAY socket receives the FLARM data directly and is not affected by the bridge. The unit also provides a USB-A socket for charging a portable device and a microSD slot for downloaded flights and firmware files.

The unit transmits only in the 2.4 GHz band (WiFi and Bluetooth). It does not alter the data the FLARM sends to its own display and it replaces no required instrument.

![Connections](img/wiring.svg)

## 2. Technical data

Values marked *(estimate)* are derived from the design or from simulation and have not been measured on a finished unit (Appendix C).

| Item | Value |
|---|---|
| Dimensions, in enclosure | 87.2 × 60 × 24.2 mm; optional mounting ears add to the length |
| Mass | 67 g in the enclosure with the board screws only; without microSD card, mounting ears, remaining screws and cables (weighed 23 November 2026, scale resolution 1 g). Bare board 37 g. To be weighed as installed, with mount and cables. |
| Enclosure | 3D-printed ASA, light colour, unvented. Not sealed against water or dust. |
| Internal batteries | None |
| Supply voltage | 12 V system, 9 V to 16 V. Not suitable for 24 V or 28 V systems. |
| Supply current at 12 V | Unit alone approx. 0.1 A; with a Classic FLARM approx. 0.2 A; with FLARM and a device charging approx. 0.7 A *(estimates)*. Electrical load analysis: use 1.5 A. |
| Internal protection | 5 A input fuse (not resettable), reverse-polarity diode, surge suppressor, resettable 1.1 A fuse on the FLARM supply, current limit on the USB socket |
| Protection required in the aircraft | Circuit breaker or fuse of 2 A to 3 A, and a switch (section 4.3) |
| Supply to the FLARM | Input voltage less 0.6 V to 0.9 V at the FLARM socket, output only. The unit cannot be powered through the FLARM cable. |
| USB-A socket | 5 V, limited to approx. 1 A, maximum 5.5 W. Charging only. |
| FLARM socket (RJ45) | RS-232, bidirectional, 19200 baud by default, detected automatically |
| DISPLAY socket (RJ45) | Receive-only tap of the FLARM data for a FLARM display. No device on this socket can transmit to the FLARM. |
| INSTR1, INSTR2 | RS-232, screw terminals GND / TX / RX, 4800 to 115200 baud. INSTR2 is disabled until enabled in the portal. |
| WiFi | 2.4 GHz access point, WPA2, up to 4 devices, portal address `192.168.4.1` |
| Bluetooth | Bluetooth Low Energy, one application at a time |
| Radio module | ESP32-S3-WROOM-1, pre-certified module with integral antenna at the end of the enclosure marked ANTENNA. The complete unit has not undergone its own radio or EMC conformity assessment. |
| Temperature | Components rated −40 °C to +85 °C. USB charging is suspended at 85 °C at the charge switch and resumes at 75 °C. ASA retains its shape to approx. 90 °C. |
| Environmental qualification | None to an aviation standard (vibration, altitude, humidity, temperature, EMC) |

Connector and pin details for developers are given in [docs/hardware.md](../hardware.md) in the project repository.

## 3. Installation under CS-STAN

The installer, not the manufacturer, determines whether the installation meets a Standard Change and records this on EASA Form 123. Quotations in this section are from CS-STAN Issue 4. The installer should verify that no later issue has been published.

### 3.1 Applicable Standard Changes

| Standard Change | Application |
|---|---|
| CS-SC402c, Installation of sailplane equipment | The unit itself, in a sailplane or powered sailplane as defined in ELA2. |
| CS-SC102b, Installation of DC power supply systems for portable electronic devices | The USB-A charging socket. Not required if the socket is blanked off and this is recorded. |
| CS-SC105b, Installation of mounting systems to hold equipment | Only if the unit is held by a bracket, clamp or adhesive mount instead of a permanent attachment. |
| CS-SC005b, Installation of an ADS-B OUT system combined with a transponder system, Configuration 3 | Only if the unit supplies the FLARM position to a transponder (section 3.3). |

Each of these Standard Changes states: "This SC is not suitable for the release to service of the aircraft by the pilot-owner." The release is made by appropriately licensed certifying staff or an approved organisation in accordance with AMC M.A.801 or AMC1 ML.A.801.

### 3.2 Installer's responsibilities

1. **Location and attachment.** The installation must take into account "crashworthiness, arrangement and visibility, interference with other equipment, the jettison of the canopy and the emergency exit" and the structural integrity of the attachment point, with "special consideration" for a location behind the occupants (sections 4.1 and 4.2).
2. **Circuit protection and switch.** A fuse or circuit breaker of 2 A to 3 A, and "a switch ... which allows the pilot to turn off the installed equipment independently" (section 4.3).
3. **Electrical load.** To be considered, using 1.5 A; in a powered sailplane with a generator, by an electrical-load analysis.
4. **Data connections.** Only a FLARM, a FLARM display and non-required soaring instruments may be connected. No ETSO-authorised or required equipment may be connected, with the single exception of section 3.3.
5. **FLARM installation.** The FLARM installation must continue to meet CS-SC051d: "The installation should allow the pilot to isolate the FLARM unit in flight from the aircraft's electrical system without interrupting the power supply to other essential avionics." Section 4.3 gives two arrangements.
6. **USB socket (CS-SC102b).**
   - The limit of 20 W per outlet is met; the socket delivers at most 5.5 W.
   - A separate switch is not required if the charging cable can be reached and disconnected in flight: "The ON/OFF switch is not mandatory for USB outlets, provided that the PEDs power supply cables are easily accessible in flight to be disconnected from the USB outlets at any time".
   - The socket, or the panel end of its extension cable, must be positioned to prevent the ingress of fluid, and the unit and its cable must not affect the magnetic compass, the controls or the pilot's view.
   - If the aircraft has equipment "necessary for continued safe flight and landing" on an essential supply: supply the unit from a non-essential bus, record a load analysis or measurement in Form 123 and perform a full aircraft EMI test.
7. **Manufacturer's instructions and tests.** Sections 4 and 5 of this manual.
8. **Environmental suitability (CS STAN.42).** Appendix B is the manufacturer's declaration. It states what has and has not been demonstrated. The installer assesses whether this is sufficient for the aircraft and its operation.
9. **Documentation.** An Aircraft Flight Manual Supplement (Appendix D) and EASA Form 123 (Appendix A).

**Continued airworthiness.** CS-SC402c requires the ICAs to be amended "as required". The unit requires no scheduled maintenance; no ICA supplement is needed for it. Where a mounting system under CS-SC105b is used, that Standard Change requires periodic inspection of the mounting system.

### 3.3 ADS-B OUT: supply of position to a transponder (CS-SC005b, Configuration 3)

The unit may pass the GNSS position of the FLARM to a Mode S transponder for transmission as ADS-B OUT. This is Configuration 3 of CS-SC005b: "an ADS-B OUT system with a GNSS position source that is not approved". CS-SC005b sets the following conditions:

- "The ADS-B transmitter forms part of the Mode S transponder equipment. The transponder equipment and its installation are compliant with CS-SC002c or later amendments, or are otherwise approved."
- "The GNSS receiver is not authorised or its installation is not certified. Nevertheless, the installer follows the instructions from the manufacturer of the transponder to connect the GNSS source."
- "The antenna for the GNSS receiver and the GNSS receiver itself may be installed without an EASA Form 1."
- "The quality indicators are configured according to the manufacturer instructions to report the lowest quality (e.g. SIL = 0 and SDA = 0, NACp = 0)."
- "A ground test verifies the correct transmission of the quality indicators. Such a ground test is performed in accordance with the instructions provided by the manufacturer of the transponder. The ground test shall include transmitted ADS-B data and ELS (elementary surveillance) data. The ground test must also check that all the parameters transmitted for the extended squitter are consistent with the data transmitted for elementary surveillance."
- "The installation configuration shall be recorded, or referred to, in EASA Form 123."
- The AFMS is to include "information stating 'ADS-B OUT installation for airborne traffic awareness only' or similar information".
- The Standard Change is limited to units "that the manufacturer has declared as 'transponder-based 1090ES ADS-B'".

**Relationship to CS-SC402c.** CS-SC402c does not allow a data connection to equipment that is ETSO authorised or required by airspace requirements "unless the equipment being installed is explicitly listed as compatible equipment by the manufacturer of the equipment to be connected to". A transponder is such equipment, and no transponder manufacturer lists the OpenSoaringBridge. CS-SC402c therefore does not cover this connection. In the manufacturer's interpretation it is covered by CS-SC005b: CS-SC402c "covers the installation of equipment which is not already described in another specific SC", and CS-SC005b is the specific Standard Change for a GNSS source connected to a transponder, accepting a source that is not authorised provided the transponder manufacturer's instructions are followed. EASA has not confirmed this interpretation. The decision rests with the installer who signs Form 123.

**To be confirmed from the transponder's installation manual before wiring:**

1. The transponder is declared as transponder-based 1090ES ADS-B, and its own installation is approved or compliant with CS-SC002c.
2. The manual permits a GNSS source that is not certified and specifies the settings for it (SIL 0, SDA 0, NACp 0, or that manufacturer's equivalent).
3. The manual neither restricts the source to named devices nor requires the receiver to be wired directly to the transponder. If it does either, the unit must not be placed in the data path; the source is then wired to the transponder as that manual specifies.
4. The input accepts NMEA 0183 over RS-232 at a baud rate the unit provides, and the sentences required are among those the FLARM transmits. The unit generates no position data. It forwards the `GGA` and `RMC` sentences of the FLARM (setting "GPS only") and, if selected under "Custom", `GSA` and `PGRMZ`.

If any of these four points cannot be confirmed, the transponder must not be connected to the unit. Wiring and settings are given in section 4.5. This function has not been tested with any transponder (Appendix C).

## 4. Installation

### 4.1 Location

- Antenna end of the enclosure directed towards the position of the portable device, several centimetres clear of metal and carbon fibre. Not inside a closed carbon or metal compartment.
- Shaded from direct sunlight. The enclosure is unvented.
- As far from the magnetic compass and from the VHF and FLARM antennas as the cables allow; then test in accordance with section 5.
- Clear of the controls, the canopy jettison mechanism and the emergency exit. No cable may be routed where it can foul a control, a hand or a parachute.
- The unit is designed to be mounted out of the way, for example behind the instrument panel, with two extension cables brought to a position the pilot can reach: a USB-A extension for the charging socket, and a microSD-to-SD extension for the card. The conditions for the USB socket (section 3.2, item 6) then apply to the panel end of the USB extension: accessible, so that the charging cable can be disconnected in flight, and not facing upward.
- Where the unit itself is mounted within reach, the same applies to its own USB socket, and the extensions are not needed.
- Not behind the occupants' heads unless secured to the same standard as any other mass in that location.

### 4.2 Mounting

- The circuit board must remain in its enclosure. The bare board must not be mounted on metal standoffs.
- Permanent attachment: the two optional mounting ears with M4 screws to a bracket or panel.
- Mounting system (CS-SC105b): the unit is weighed with its mount ("The total mass of the unit shall not exceed 300 g") and loaded with "9 times the weight of the unit forwards, 4.5 times the weight of the unit upwards, 6 times the weight of the unit downwards, 3 times the weight of the unit to port, 3 times the weight of the unit to starboard", each "for at least 3 seconds with no failures, damage or permanent deformation". The location, the mount and the mass are recorded.
- Cables are supported close to the unit so that they place no load on the connectors.

### 4.3 Power supply

Wire of 0.5 mm² (AWG 20) or larger; a circuit breaker or fuse of 2 A to 3 A close to the battery; a switch within reach of the pilot. A circuit breaker may serve as the switch only if it is switch-rated.

> **CAUTION** Verify the polarity at terminal P1 with a meter before any other connector is fitted. Do not connect P1 to a 24 V or 28 V system or to the output of a battery charger: above 16 V the surge suppressor conducts and the input fuse opens, and the unit must be returned for repair.

The unit supplies 12 V to the FLARM through the FLARM cable. One of the following two arrangements is to be chosen.

| | Option A: FLARM powered through the unit | Option B: FLARM on its own supply |
|---|---|---|
| Wiring | One circuit breaker and one switch supply the unit. The FLARM has no other supply. | The FLARM remains on its own circuit breaker. The unit has its own switch. |
| FLARM cable | Standard cable, as supplied with the FLARM | Data-only cable: straight-through, with pins 1 and 2 (FLARM numbering, the 12 V pair) not connected |
| Switching | Unit and FLARM are switched off together | Each can be switched off independently |
| Remarks | The unit cannot be switched off without the FLARM | With a standard cable the unit would continue to power the FLARM after the FLARM circuit breaker is opened. A 12 V display on DISPLAY is powered by the unit and is off when the unit is off. Not yet bench-tested (Appendix C). |

To identify the cable pins: with only the unit powered, the two adjacent pins at one edge of the FLARM socket that carry the supply voltage are pins 1 and 2.

### 4.4 FLARM and display

- The FLARM is connected to the socket marked FLARM and the display to the socket marked DISPLAY. A FLARM connected to DISPLAY still delivers traffic data, but configuration, declaration and flight download do not function.
- Straight-through RJ45 cable, wired 1:1. Crossover and reversed cables are not suitable.

> **CAUTION** The RJ45 sockets are not Ethernet ports. Two pins carry 12 V. Do not connect them to a computer or to network equipment.

- Only one transmitting device may be connected to a FLARM data port. The unit must not share a FLARM port with a second bridge, a Bluetooth adapter or a logger that transmits. A second FLARM must not be connected to DISPLAY.

### 4.5 Instruments and transponder

- Each port has three terminals, GND, TX and RX, named from the unit's side. The receive line of the instrument is connected to TX and its transmit line to RX. Reversed lines cause no damage; no data is exchanged.
- No supply voltage may be connected to these terminals.
- In the portal under Settings, Ports, select the baud rate of the instrument (LX160: 4800) and the data to be sent. A low baud rate cannot carry a large number of aircraft: the unit then retains the position and FLARM alarm sentences and omits traffic sentences, and the Status page reports the port as "Overloaded". Traffic data requires 9600 baud or more.
- LX160: the NMEA plug (9-pin, male) is used: pin 2 (data into the LX160) to TX, pin 3 (data out) to RX, pin 5 to GND; 4800 baud, "GPS only", "Send the Goto waypoint" on. The 9-pin female connector of the LX160 harness is the RS-485 link to the vario indicator and carries 12 V; it must not be connected to the unit.

**GNSS input of a transponder** (only in accordance with section 3.3):

- Connect TX and GND only, to the input and signal ground specified in the transponder manual. RX is left unconnected.
- Port settings: Connected device "ADS-B out"; baud rate as specified in the transponder manual; Send to this instrument "GPS only". With this selection the unit sends no Goto waypoint to the port and discards anything an application sends to the TCP port of this port.
- Set the quality indicators of the transponder to the lowest values and perform its ground test (section 5).
- During a flight download from the FLARM the transponder receives no position.

### 4.6 Before closing the enclosure

Internal slide switch at R (RUN); at P the USB socket is a programming port. microSD card or microSD-to-SD extension fitted, if flights are to be archived. Extension cables secured so that they place no load on the sockets. Lid screws tightened.

## 5. Post-installation tests

To be performed on the ground with the aircraft's own battery. The results are recorded with Form 123.

| Test | Required result |
|---|---|
| P1 wired, no other connection: measure at the terminal | Battery voltage, correct polarity |
| Switch on | Green indicator flashes slowly within a few seconds |
| Switch off | Both indicators off; no other equipment affected (Option A: the FLARM is also off) |
| Option B: open the FLARM circuit breaker with the unit on | The FLARM is off. If it remains on, the cable carries power; rectify before flight. |
| FLARM connected; wait one minute | Red indicator off. Portal, Status: FLARM "Streaming"; outdoors, GPS "Fix". |
| FLARM display | Operates as before |
| Instrument | Receives the position |
| Portable device on the USB socket; then disconnect the cable | Device charges; no other equipment affected |
| Application on WiFi or Bluetooth | Shows position and traffic |

**Interference.** With all radios and instruments on, and the engine running where fitted and safe to do so:

1. VHF radio: open the squelch on a quiet frequency. Switch the unit on and off; repeat with a device connected to the unit's WiFi and with a device charging; on at least three frequencies across the band. No additional noise, no opening of the squelch, no loss of a weak station.
2. FLARM: the number of satellites and of received aircraft must not deteriorate with the unit on.
3. Transponder, GNSS and other receivers: normal operation with the unit on and a device charging.
4. Magnetic compass: on two headings at right angles, compare the reading with the unit off, on, and on with a device charging. If the reading changes, relocate the unit or the cable and repeat.
5. Variometer: no disturbance of indication or audio when a device connects and disconnects.

If a test fails and relocation of the unit or its cables does not correct it, the installation must not be released.

**ADS-B OUT (section 3.3 only).** The ground test specified by the transponder manufacturer, with a transponder test set: quality indicators at the lowest values, ADS-B and ELS data consistent, position correct.

CS-SC402c does not require a check flight. A short flight is nevertheless recommended to confirm radio reception, FLARM range and the application connection.

## 6. Operation

**Power-on.** The unit starts when power is applied. The green indicator flashes slowly within a few seconds.

**Portal.** Connect the portable device to the WiFi network `OpenSoaringBridge-XXXX`. Each unit has its own password, on the label under the unit and under Settings, Wi-Fi; a copy should be kept elsewhere, as mounting ears hide the label. It may be changed in the portal. The portal opens automatically or at `http://192.168.4.1`. It has five pages: Traffic (radar view; a FLARM alarm occupies the full screen), Status (connections and their state), Task (declaration to the FLARM; Goto waypoint to the instruments), Flights (download from the FLARM) and Settings. Settings are saved with the bar at the bottom of the screen. Some changes restart the unit, which takes about 15 seconds. The portal is described page by page in the Portal Guide, OSB-MAN-002.

**Indicators.**

| Indication | Meaning |
|---|---|
| Both off | No power |
| Green, slow flash / steady | Operating, no device connected / a device is connected |
| Green, rapid flicker | Flight download or firmware update in progress. Do not switch off. |
| Red, slow flash | No data received from the FLARM |
| Red, three short flashes, pause | USB socket overloaded or short-circuited. Disconnect the device; the socket recovers automatically. |

**USB charging.** 5 V at approx. 1 A. Charging is suspended automatically at high temperature, after a short circuit, and for 5 minutes after a supply interruption that restarted the unit; the Status page shows the reason. To stop charging in flight, disconnect the cable.

**Flight download, task declaration, FLARM configuration.** On the ground only. A flight download places the FLARM in its data transfer mode; traffic data resumes about one minute after the session is closed, when the FLARM has restarted. After a task declaration from the portal the unit restarts the FLARM, because a FLARM uses a new declaration only after a restart; traffic data resumes within about one minute. A Classic FLARM cannot report its declared task: the declaration is verified in the IGC file after the flight. A FLARM without the IGC option rejects a task declaration. FLARM settings are stored in the FLARM, not in the unit.

In flight (10 seconds above 50 km/h, until 60 seconds below 10 km/h) the unit discards application commands that change FLARM settings, declare a task, restart the FLARM or start a flight download; queries and the Goto waypoint pass.

**Firmware update.** On the ground only, under Settings, Firmware, from the portable device or from the microSD card. The unit must remain powered for at least one minute after the update. New firmware is accepted after it has run for 30 seconds; if power is removed earlier, the unit reverts to the previous firmware without notice. Settings are retained. Only firmware signed with the key of the installed firmware is accepted; other firmware is installed over USB (project repository).

**Recovery button** (recessed, marked RECOVERY). Lost password: with the unit on, hold for 10 seconds until both indicators are steady; the network name and password return to those on the unit's label. Erase all settings: hold while applying power until red and green alternate (5 seconds).

**Applications.** Results of tests in November 2026 on an iPhone. To be re-checked after an application update.

| Application | Settings | Result |
|---|---|---|
| XCSoar, WiFi | Device A: TCP client, `192.168.4.1`, port `2000`, driver FLARM | Position, traffic, alarm view, FLARM configuration, flight download. No alarm sound in the test. |
| XCSoar, WiFi | Device B: TCP client, port `8880`, driver LX160 | The active waypoint of XCSoar is sent to the instrument on INSTR1, and the instrument data (LX160: altitude, airspeed, vario, MacCready) is shown in XCSoar. Only one application at a time can use the TCP port of an instrument port. |
| SeeYou Navigator, Bluetooth | Device `FLARM-OSB-XXXX` | Position and traffic. No collision warning was shown in the test. Pilot, glider and task can be written to the FLARM. |

## 7. Limitations

1. Situational awareness only. Information from the unit is advisory and gives no credit for any function required by airworthiness or operational rules (no hazard, no credit).
2. The unit is not a collision warning device. This function is provided by the FLARM and its display.
3. Not for navigation. The position forwarded is that of the FLARM and carries no integrity assurance.
4. ADS-B OUT, where supplied through the unit: for airborne traffic awareness only. With the quality indicators at zero, the data "might not be seen by other aircraft systems or by ATC" (CS-SC005b).
5. Day VFR only.
6. On the ground only: flight download, task declaration, changes to FLARM or port settings, firmware update. The portal is not to be operated in flight.
7. 12 V systems only, 9 V to 16 V.
8. Connections: a FLARM, a FLARM display and non-required soaring instruments only; a transponder only in accordance with section 3.3.
9. USB socket: charging of a portable device only, approx. 1 A. The use of the portable device remains the responsibility of the operator and the pilot-in-command.
10. If interference is suspected, the unit is to be switched off.
11. The unit is to be protected from direct sunlight and from moisture.

## 8. Abnormal operation and fault finding

| Condition | Action |
|---|---|
| Smoke, smell of burning or overheating of the unit, its wiring or a charging device | Unit switch OFF. Disconnect the USB cable. Land as soon as practicable. Do not switch on again before inspection. |
| Radio noise or abnormal behaviour of an instrument | Unit switch OFF. If the condition ceases, leave the unit off and report it. |
| Unit switched off in flight (Option A) | The FLARM is also off: no FLARM warnings, and the aircraft is not visible to other FLARM units. |
| Application shows no traffic or no position | Use the FLARM display and maintain lookout. Investigate on the ground. |
| Green indicator flickers rapidly in flight | A download or update session is open and traffic data is interrupted. Switch the unit off and on. |
| No indicators | Measure at P1: no supply, reversed polarity or open circuit breaker |
| Red indicator flashes slowly | Check that the FLARM is on, that its cable is in the FLARM socket and that the cable is straight-through |
| Instrument receives no data | TX and RX reversed, incorrect baud rate, or port set to "Not used" or "Nothing" |
| Portable device does not charge | Internal switch at P, or charging suspended (see the Status page) |
| Previous firmware version shown after an update | Power was removed within one minute. Repeat the update and leave the unit powered. |
| P1 was connected to 24 V or 28 V | Return the unit to the manufacturer for repair |

The unit contains no user-serviceable parts.

## Appendix A. EASA Form 123: entries

The instructions of the form (AMC M.A.801 or AMC1 ML.A.801) take precedence. The following content derives from this manual.

| Subject | Content |
|---|---|
| Description | Installation of an OpenSoaringBridge V1.0 data interface for the installed FLARM, with USB charging socket |
| Standard Changes | CS-SC402c; CS-SC102b (USB socket); CS-SC105b (mounting system); CS-SC005b Configuration 3 (ADS-B OUT). With revision letter; CS-STAN Issue 4. |
| Parts | The unit with its serial (the four characters of its network name), circuit breaker, switch, cables, mount. Installed without an EASA Form 1 under the Standard Change. |
| Location and mounting | Position and method; measured mass; for CS-SC105b the test loads and result |
| Electrical | Circuit breaker rating, switch, wire size, Option A or B, bus; the load figure used or measured |
| Data connections | Equipment connected to FLARM, DISPLAY, INSTR1 and INSTR2. A statement that no ETSO-authorised or required equipment is connected, or the ADS-B OUT entry below. |
| ADS-B OUT (if applicable) | The installation configuration: Configuration 3; GNSS source: the FLARM (type) through the OpenSoaringBridge; transponder type and the section of its manual followed; SIL, SDA and NACp as set; ground test result |
| Tests | Results of section 5 |
| Documents | AFMS number; this manual and its issue; the signed manufacturer's declaration |
| Continued airworthiness | No scheduled maintenance for the unit. For a CS-SC105b mounting system: its periodic inspection. |

## Appendix B. Manufacturer's declaration (draft)

*This declaration is a draft. It becomes valid when the manufacturer has completed items 6 and 7 and has signed and dated it. The installer should obtain the signed version.*

**Equipment:** OpenSoaringBridge V1.0, hardware `OSB V1.0`, firmware `open_soaring_bridge` build (version).

**Intended use:** non-required data interface for an installed FLARM in sailplanes and powered sailplanes, operated by day under VFR, installed inside the cockpit.

For the purpose of CS STAN.42 the manufacturer declares:

1. The equipment is designed for a supply of 9 V to 16 V and for use inside the cockpit of a sailplane.
2. Its electronic components are rated for an ambient temperature of −40 °C to +85 °C. The enclosure is made of ASA. The equipment contains no battery.
3. The equipment transmits only in the 2.4 GHz band (WiFi and Bluetooth Low Energy), using a pre-certified radio module.
4. The equipment has not been tested to an aviation environmental or EMC standard. Its suitability rests on the component ratings, on the bench tests listed in Appendix C, and on the tests of section 5, which the installer performs in each aircraft.
5. The equipment provides advisory information only. It forwards the position data of the connected FLARM unchanged and adds no integrity information. As a data path to a transponder it is suitable only for ADS-B OUT at the lowest quality indicators (CS-SC005b Configuration 3).
6. (To be completed) Results of the closed-enclosure temperature test and of the radio test in the enclosure.
7. (To be completed) Radio and EMC conformity of the complete device for the countries in which it is supplied.

Name, date, signature: ____________________

## Appendix C. Items not yet measured or tested

1. Mass of the complete unit: the 67 g in section 2 is a lower bound. The mounting ears, the remaining enclosure screws and the cables have not been weighed.
2. Supply current of a finished unit; the figures in section 2 are estimates.
3. Any test to an aviation environmental or EMC standard.
4. One-hour operation in the closed enclosure with a device charging at 1 A.
5. WiFi and Bluetooth range from inside the enclosure in a carbon-fibre cockpit.
6. Radio and EMC conformity of the complete device (for example CE marking).
7. Option B wiring, with a separately powered FLARM and a data-only cable.
8. Short circuit on the FLARM cable (designed and simulated only).
9. Compass safe distance.
10. USB extension: not tested. A microSD-to-SD extension of unrecorded type has been used on one unit. After fitting, verify charging and the SD card (portal, Settings, SD card).
11. Supply of position to a transponder: not tested with any transponder. The delay the unit adds to the position data has not been measured.
12. Declaration read-back and flight download with a PowerFLARM, on the V1.0 hardware.
13. The interpretation of CS-STAN in section 3 (in particular 3.3) is the manufacturer's; EASA has not confirmed it.
14. Operation in flight: the unit has not been flown; flight was simulated on the bench (below).

**Bench tests completed, November 2026, first production units:** firmware v1.1.0 security functions (signed updates, own password, commands refused in flight over WiFi and Bluetooth); a simulated flight with the unit's own Goto; power-up and both regulators; FLARM link in both directions with a Classic FLARM (hardware 3.00, software 7.43); instrument ports from 4800 to 115200 baud; 25 simulated aircraft into a low-speed port (traffic omitted, position and alarm sentences retained); USB socket with a portable device and with a short circuit for 10 seconds; firmware update by WiFi and from microSD, including reversion to the previous firmware; XCSoar by WiFi and SeeYou Navigator by Bluetooth on an iPhone; task declaration to a Classic FLARM with IGC option (software 7.4.3) from the portal, XCSoar and SeeYou Navigator, and flight download from it; LX160 on INSTR1 (position to the LX160, its data to XCSoar, Goto waypoint from the portal and from XCSoar); 7.5 hours of continuous operation in the enclosure at room temperature without restart, unit temperature 35 °C to 44 °C.

*FLARM is a registered trademark of FLARM Technology Ltd. Other product names describe compatibility only.*

<!-- pagebreak -->

## Appendix D. Aircraft Flight Manual Supplement (template)

Template in accordance with GM1 STAN.60. Bracketed items are adapted or deleted by the installer.

| | | | |
|---|---|---|---|
| **AFMS Doc No:** | | **Edition / Revision / Date:** | |
| **Standard Change reference:** | CS-SC402c (CS-SC102b; CS-SC105b; CS-SC005b Configuration 3) | **Company approval reference, if any:** | |
| **Title:** | OpenSoaringBridge V1.0 data interface | **A/C, Version:** | |
| **S/N:** | | **Registration:** | |

This Aircraft Flight Manual Supplement (AFMS) must be attached to the approved Aircraft Flight Manual (AFM) kept on board the aircraft. The information contained in this document integrates and, in some cases, supersedes the information reported in the corresponding section of the approved AFM.

### Scope

The OpenSoaringBridge V1.0 distributes the data of the installed FLARM to portable devices by WiFi and Bluetooth and to the following non-required instruments: (list). It has a USB-A charging socket. Supply: (bus) through (circuit breaker, rating) and the switch (designation, location). (Option A: the FLARM is powered through the unit. / Option B: the FLARM has its own supply.) (The unit supplies the GNSS position of the FLARM to the transponder (type) for ADS-B OUT, with the quality indicators set to SIL 0, SDA 0, NACp 0.)

### Limitations

- The OpenSoaringBridge and any device connected to it are for situational awareness only. Their information is advisory and gives no credit for any required function.
- The collision warning is provided by the FLARM and its display. Devices connected through the unit may show traffic without warning.
- (ADS-B OUT installation for airborne traffic awareness only.)
- Day VFR only.
- Flight download, task declaration, FLARM configuration and firmware update: on the ground only.
- USB socket: charging of portable devices only, maximum 1 A (5.5 W). The use of portable electronic devices is not approved by this supplement and remains the responsibility of the operator and the pilot-in-command.
- Placards: at the switch "BRIDGE" (Option A: "FLARM + BRIDGE"); near the unit or the display device "For situational awareness only".
- No other change to the limitations, markings or placards of the AFM.

### Emergency procedures

- Smoke, smell of burning or overheating of the unit, its wiring or a charging device: BRIDGE switch OFF; disconnect the USB cable; land as soon as practicable.
- Suspected interference with the radio or any instrument: BRIDGE switch OFF.
- (Option A: with the BRIDGE switch OFF the FLARM is off. No FLARM warnings are given and the aircraft is not visible to other FLARM units.)
- (With the BRIDGE switch OFF the transponder transmits no ADS-B position.)
- No other change to the emergency procedures of the AFM.

### Normal procedures

- Before flight: BRIDGE switch ON; green indicator on or flashing; red indicator off after one minute; FLARM display normal; all settings made.
- In flight: the portal is not operated. To stop charging, disconnect the USB cable.
- Software update: on the ground, in accordance with section 6 of manual OSB-MAN-001. The new version is recorded in the aircraft records.

**Performance.** No change. **Weight and balance.** Unit as installed: (mass) kg at arm (value).
