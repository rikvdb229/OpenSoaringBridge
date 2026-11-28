# OpenSoaringBridge V1.0

## Portal Guide

| | |
|---|---|
| Document number | OSB-MAN-002 |
| Issue | 3 |
| Date | 28 November 2026 |
| Status | Draft |
| Portal version | Firmware {{portal-build}} |
| Related document | OSB-MAN-001, Installation and Operating Manual |

This guide describes the web portal of the OpenSoaringBridge. It is not part of the installation data. The limitations and procedures of OSB-MAN-001 apply. The pictures show the portal's built-in demonstration data, not a real aircraft.

<!-- pagebreak -->

## Notices

> **WARNING** The portal is not a collision warning display. The collision warning function is provided by the FLARM and its own display.

> **WARNING** The portal is not to be operated in flight. Flight download, task declaration, FLARM configuration, port settings and firmware update are for use on the ground only.

> **NOTE** The portal changes with the firmware. This guide states on its title page the firmware source it was made from. Where the portal and this guide differ, the portal on the unit is correct.

## Contents

<!-- toc -->

## 1. Opening the portal

1. Switch the unit on. The green indicator flashes slowly.
2. On the portable device, join the WiFi network `OpenSoaringBridge-XXXX`. The four characters differ per unit. Each unit has its own password, on the label under the unit. The QR code on the label joins the network.
3. The portal opens automatically. If it does not, open a browser and enter `http://192.168.4.1`.

The network of the unit has no internet access. A portable device notices this and may leave the network unless told to stay. The wording below depends on the make and software version of the device.

| Device | Action |
|---|---|
| iPhone, iPad | The portal opens in a sign-in window. Select "Cancel" at the top right, then "Use Without Internet". With "Use Other Network" the device leaves the unit. When an application asks for access to the local network, allow it. |
| Android | Open the notification "Sign in to Wi-Fi network". In the sign-in window, open the menu (three dots) and select "Use this network as is". If the device asks "This network has no internet access. Stay connected?", answer "Yes" and tick "Don't ask again for this network". |

The sign-in window cannot save files. To save flights or backups, close it, remain connected to the unit and open `http://192.168.4.1` in Safari or Chrome.

The portal has five pages, selected with the bar at the bottom of the screen: Traffic, Status, Task, Flights and Settings. The indicator at the top right ("2 of 3 links") shows how many connections are working; a touch on it opens the Status page.

Settings are not applied when they are changed. A bar appears at the bottom of the screen with the number of changes; the changes take effect when that bar is confirmed. Leaving a page with changes that are not applied asks for confirmation. Some changes restart the unit, which takes about 15 seconds.

<!-- pagebreak -->

## 2. Traffic

| | |
|---|---|
| ![Traffic](img/portal/traffic.png) | The start page.<br><br>**FLARM indicator** (top). The same indication as a FLARM display: RX, TX and GPS state, a ring showing the bearing of the nearest or most threatening aircraft, its distance and its relative height.<br><br>**Radar.** The aircraft the FLARM receives. With a GPS fix the picture is heading-up; without one it is north-up and says so. Heights are relative to the own aircraft. The buttons at the right change the range and enlarge the radar to the full screen.<br><br>**Nearby.** A list of the received aircraft, below the radar.<br><br>**Alarm.** During a FLARM alarm the alarm indication covers the whole screen, on every page.<br><br>**Landed.** After a landing a card offers to go to the Flights page to save the flight. |

## 3. Status

| | |
|---|---|
| ![Status](img/portal/status.png) | The state of every connection. A touch on a line opens the settings page for it.<br><br>**FLARM.** Baud rate and data rate. "Streaming" is the normal state. The unit finds the baud rate of the FLARM by itself, within about 15 seconds. During a flight download the state is "BINCOM" and no traffic data is passed on.<br><br>**GPS.** The fix state and number of satellites reported by the FLARM.<br><br>**INSTR1, INSTR2.** The setting and the data rate in each direction. "Overloaded" means the baud rate is too low for the selected data and traffic sentences are being omitted.<br><br>**Apps.** The number of applications connected by TCP and by Bluetooth.<br><br>**Goto.** The active waypoint, its source and the port it is sent to.<br><br>**Bridge.** USB charging state and voltage, the network name, the firmware version, the time since power-on and the processor temperature. |

## 4. Task

| | |
|---|---|
| ![Task](img/portal/task.png) | The page has two parts, selected at the top.<br><br>**Declaration.** The pilot, the co-pilot, the glider and the task, to be stored in the FLARM for the IGC flight record.<br>1. Enter or select the crew. The glider data is changed with "Edit".<br>2. Select a saved task or add waypoints with "+ Waypoint". "Save as task" stores the task in the unit's library.<br>3. "Send to FLARM" writes the declaration. The unit then restarts the FLARM, because a FLARM uses a new declaration only after a restart. Traffic data returns within about one minute.<br>4. "Read back from FLARM" shows what the FLARM has stored. A PowerFLARM reports the task. A Classic FLARM reports the crew and glider data only; its task is verified in the IGC file after the flight.<br><br>Only the start, the turnpoints and the finish are entered; the unit adds the take-off and landing lines. A FLARM without the IGC option stores the crew and glider data but rejects the task. "Show NMEA" lists the commands that will be sent.<br><br>**Goto.** The waypoint sent to the instruments. "Who sets the Goto?": with "Auto", the waypoint of an application has priority while the application sends one; otherwise the unit sends the waypoint entered here. A waypoint is selected from the library or entered by name (up to 11 characters) and position. For the waypoint of XCSoar, a second device is set up in XCSoar on the TCP port of the instrument port (8880 for INSTR1) with the driver "LX160". SeeYou Navigator sends no waypoint. When no position has been received for 5 seconds, the waypoint is sent as not valid and the instrument shows no distance. |

## 5. Flights

| | |
|---|---|
| ![Flights](img/portal/flights.png) | Download of the flights recorded in the FLARM. On the ground only.<br><br>1. "Scan" reads the list of flights. This places the FLARM in its data transfer mode. No traffic data is available while this session is open.<br>2. Select one or more flights and "Save selected". The flights are saved to the portable device or, with a microSD card fitted, to the card.<br>3. Close the session. The FLARM restarts and traffic data returns within about one minute.<br><br>The green indicator on the unit flickers rapidly during the download. Do not switch the unit off. The session belongs to the device that opened it.<br><br>The transfer rate is set by the FLARM's data port. A flight of one hour takes a few minutes. |

## 6. Settings

| | |
|---|---|
| ![Settings](img/portal/settings.png) | A list of settings pages in three groups. Each line shows the present setting.<br><br>**Connections:** Ports, Wi-Fi, Bluetooth.<br><br>**FLARM and data:** FLARM device, Libraries, SD card.<br><br>**Bridge:** Phone charging, Display and LEDs, Firmware.<br><br>**Tools:** Live monitor and RF test, for fault finding.<br><br>The arrow at the top left of a settings page returns to this list. |

### 6.1 Ports

| | |
|---|---|
| ![Ports](img/portal/ports.png) | One card per port. A touch on a card opens it.<br><br>**FLARM.** The TCP port for applications (default 2000). The baud rate follows the FLARM.<br><br>**INSTR1, INSTR2.**<br>Connected device: "Instrument", "ADS-B out", "Logger" or "Not used".<br>Baud: as required by the connected instrument.<br>TCP port: the port by which an application reaches this instrument. One application at a time; a second connection replaces the first.<br>Send the Goto waypoint: sends the active waypoint once per second.<br>Send to this instrument: "GPS only", "FLARM traffic only", "FLARM traffic and GPS", "Everything, unfiltered", "Custom" (selection of sentence types) or "Nothing".<br><br>Traffic data requires 9600 baud or more. "ADS-B out" is to be used only as described in OSB-MAN-001, sections 3.3 and 4.5.<br><br>**Live monitor.** Shows the sentences passing through the port in both directions. |

### 6.2 FLARM device

| | |
|---|---|
| ![FLARM device](img/portal/flarmcfg.png) | The settings of the FLARM itself. They are read from and stored in the FLARM, not in the unit. The settings available depend on the FLARM model.<br><br>"Read from FLARM" reads the present values.<br><br>**Privacy.** Stealth, no tracking, competition mode and the broadcast ID.<br><br>**FLARM data port.** Baud rate, sentences and protocol version of the port the unit is connected to. An unsuitable setting interrupts the link between the unit and the FLARM.<br><br>**Restart and backup.** Restart of the FLARM and a backup file of its settings.<br><br>Further cards cover the aircraft type, ranges and, on a PowerFLARM, the PCAS and ADS-B settings.<br><br>A restart of the FLARM interrupts the collision warning for up to two minutes. On the ground only. |

### 6.3 Other settings pages

| Page | Content |
|---|---|
| Wi-Fi | Network name and password. Applying a change restarts the unit; devices must then join the new network. The page also shows the unit's own network name and password, those on its label, with a QR code that joins the network; "Print label" prints the 45 × 22 mm label. They return after a factory reset or the recovery button. |
| Bluetooth | Bluetooth on or off, and whether instrument data is included. Applications find the unit as `FLARM-OSB-XXXX`. |
| Libraries | Pilots, waypoints, tasks and the aircraft database used on the Task and Traffic pages. Each list can be imported from and exported to a file or the microSD card. |
| SD card | State and free space of the microSD card. |
| Phone charging | USB charging on or off, effective immediately, and the state of the charging port. |
| Display and LEDs | Portal colours (follow the device, Day, Night) and the brightness of the indicators on the unit (On, Dim, Off). With "Off", a fault is still indicated, dimmed. |
| Firmware | The installed version and the update, from a file on the portable device or on the microSD card. |
| Live monitor | The present FLARM data in plain values, and the NMEA sentences. |
| RF test | Signal strength of the connected WiFi and Bluetooth devices, for choosing the position of the unit. |

### 6.4 Firmware update

| | |
|---|---|
| ![Firmware](img/portal/firmware.png) | On the ground only.<br><br>1. Select the firmware file (`.bin`) under "Firmware file", or copy it to the microSD card and select it under "From the SD card".<br>2. "Flash and restart". The unit checks the file and its signature, writes it and restarts. A file that is not signed with the key of the installed firmware is refused.<br>3. Leave the unit powered for at least one minute.<br><br>New firmware is accepted after it has run for 30 seconds. If power is removed earlier, the unit reverts to the previous firmware without notice. Settings are retained.<br><br>This page updates the unit, not the FLARM. |

## 7. Recovery

Lost WiFi password: with the unit on, hold the recessed RECOVERY button for 10 seconds until both indicators are steady. The network name and password return to those on the unit's label.

Erase all settings: hold the button while applying power until the red and green indicators alternate (5 seconds). The libraries are retained.
