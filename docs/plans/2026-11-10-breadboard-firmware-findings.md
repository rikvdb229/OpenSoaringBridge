# Breadboard bench findings for the firmware (2026-11-10)

Setup: ESP32-S3 devkit N16R8 (SSID OpenSoaringBridge-XXXX), firmware 2a2c2bb (V3.2
build), dual-channel SP3232 breakout modules, Classic FLARM on UART1 at 19200.
FLARM NMEA in and PFLAC config reads work through the SP3232. An IGC download
completed to the phone.

## Status after the firmware changes of 2026-11-11

Built clean (`idf.py build`), host tests 373/373, and portal.js syntax-checked.
Flashed and bench-tested on 2026-11-11 (second bench session, items 12–17 found
and fixed the same day; see the table).

Host tests on this PC: run `ctest` with `C:\msys64\ucrt64\bin` first on PATH and
without the ESP-IDF profile loaded. The profile puts an older `libstdc++-6.dll`
first, and every test exe then fails with "entry point not found".

| # | Status | Change |
|---|---|---|
| 1 | fixed | `capabilities_handler`: during a bincom session, serve the cache (stale or forced) or answer 503 "FLARM busy"; no probe. `refresh_capabilities_locked`: a no-SER probe keeps a good cache (`caps_good_`, set also by the NVS hydration) and retries in 30 s. |
| 2 | fixed, bench | Cause found with the new diagnostics: one Classic unit needs 51–60 s from EXIT to its first NMEA line (bincom ACK and boot banner at once, NMEA after ~55 s), longer than the 50 s ceiling. Another unit: 32–33 s. Ceiling raised to 120 s (owner OK) in `app_main` and `RECOVER_MS_DEFAULT`; the wait still ends at the first valid line. |
| 3 | fixed | `okToSaveFiles()`: in an iOS captive sheet or an Android WebView, IGC download, archive download and FLARM backup ask first ("This window cannot save files … open http://192.168.4.1 in Safari or Chrome"). |
| 4 | no change | `board_ui` already enables the internal pull-up on IO48. On the bench devkit IO48 still read low without the external 10 k (the devkit's RGB LED sits on IO48 on v1.0 boards, which is the likely cause). With 10 k to 3V3 it reads high. The PCB has an external 10 k pull-up, so it is not affected. |
| 5 | fixed, bench | `starts_with("$LXWP")`. Bench: `lxwp` 10–12 per 10 s. |
| 6 | fixed, bench | `EchoSlot` keeps the last 4 sentences per type; `ECHO_WINDOW_US` 2.5 s. Bench: `echoes` 28–32 per 10 s (was 0), `other` 0. |
| 7 | fixed, bench | Ports Apply reloads the list only after the bridge is back (`reloadPortsAfterSave`). Every "Save failed" now shows the bridge's reason (`saySaveFailed`, `e.detail`). |
| 8 | fixed | `app_main`: without a `port_cfg` blob, the live ports are seeded with the effective defaults (INSTR1 instrument / legacy baud and filter / forward waypoint; INSTR2 disabled at 4800, GPS only; FLARM baud). Not persisted. Portal: a baud of 0 shows as 4800, any unlisted value gets its own option, and Apply refuses a blank baud. Behaviour change: a new board now forwards `$GPRMB` to INSTR1, as V1 did. |
| 9 | open | Needs a decision; partly the XCSoar driver. |
| 10 | fixed, bench | Baud and TCP port moved above the waypoint switch in both instrument cards; "Advanced" holds only the filter. Card header shows e.g. "instrument · 4800 · TCP 8880". |
| 11 | built, bench (API) | On / Dim / Off: both LEDs on LEDC PWM (5 kHz, 10-bit, Dim = 10 % duty, `kDutyDim`). NVS `led_mode`, schema v4. `POST /api/config {"leds":{"mode":"dim"}}` applies live; `GET /api/config` reports it; portal Device › Display has a select. Button feedback always full; a fault shows dim when Off. Bench: migration v3→v4, live apply, persists over reboot. Brightness not yet judged by eye. |
| 12 | fixed, bench | `POST /api/config` drops `ports` when every client-settable field equals the live array; reply `fields_written:0`, no reboot. Portal says "No changes to save". |
| 13 | fixed | Portal: one socket per page (`dropWS` detaches the old one), only the current socket reconnects, a hidden page closes its socket and reconnects when shown, quick closes back off 2–30 s. |
| 14 | fixed | Session owner by page id (`?page=`, kept in sessionStorage): flights list, download, to-SD and archive claim it; `/api/session/close?page=` from another page is ignored. The explicit button sends no id and always closes. |
| 15 | fixed | `GET /api/flights` ran bincom entry + listing on the httpd task (seconds), freezing every request. Now `dispatch_async`. |
| 16 | fixed | `POST /api/session/close` ran `mgr_.close()` (EXIT + wait for NMEA, 32–60 s) on the httpd task: every leave-timer, pagehide or button close froze the portal ("cannot access the bridge"). Now answered at once, closed on a short-lived task. |
| 17 | fixed | The WS status frame used `bincom_in_progress=false`, so during a session it said OFFLINE while `/api/status` said BINCOM. The portal flapped every 10 s: Flights buttons greyed out, session banner toggled, and `capabilities?force=1` fired each time. ws_server now asks the session manager; the portal only force-refreshes on OFFLINE → NMEA. |
| 18 | fixed | `POST /api/archive` called `mgr_.run()` without a hold, so `run()` closed the session (MSG_EXIT + the whole Classic reboot wait, 56 s) before the closing boundary and final chunk were sent. The browser got the end of a finished archive a minute late; on the bench the response never completed. Now held for 5 min like the single download; the owner page closes it. |
| 19 | built | Landing detection for the redesign's after-landing card: `telemetry::FlightPhase` (airborne after > 50 km/h for 10 s, landed after < 10 km/h for 60 s, from valid `$GPRMC`), host-tested. `/api/status` `flight:{airborne,landed,landed_ago_s}`. Today's portal shows a "Landed at HH:MM" card on Flights (phone's local time). Not flight-tested. |
| 20 | fixed, bench | Archive `Content-Type` came from a stack buffer that `httpd_resp_set_type` only points at; the async worker sent garbage, so the portal found no multipart boundary. Now a static string. |
| 21 | fixed, bench | IGC flight-of-day (`-NN`) was counted from SD files, so with no card every file was `-01` and same-day downloads overwrote each other. The portal now sends `nn` from the FLARM's list (same date, by start time); the bridge uses it, SD count as fallback. Also: the portal's archive looked up dates in a global `flights` that never existed, so archive files had no dates. Bench via the real portal: 4/4 files, `…-08-…-01/02/03` and `…-15-…-03`, 259 KB in ~190 s. |
| 22 | fixed, bench | Flights buttons (Scan, select, Download selected, cancel, close) were wired only after all initial loads, the capability read included (up to ~35 s): Scan did nothing right after opening the portal. Now wired first. |
| 23 | fixed, bench | `capabilities_handler`'s cache path waited for `caps_mutex_` on the httpd task while a probe held it (35 s): every other request froze. Now a non-blocking take; a busy probe sends the request to a worker. Bench: config/ports/status 0.09–0.12 s during a forced sweep (was 34 s). Portal: a failed `/api/status` (bridge restarting) no longer counts as FLARM OFFLINE, which forced a sweep after every bridge restart. |
| 24 | fixed | `POST /api/flarm/settings` wrote each key (1.5 s round trips) under the write mutex on the httpd task. Now validated on httpd, written on a worker. A sweep confirms no other handler does FLARM I/O on the httpd task. |

## Open items

1. **Capabilities probe runs during a bincom download.** While the download holds
   UART1, the portal's capabilities request re-probes about every 10 s. Each probe
   fails ("capabilities probe got no SER — FLARM unreachable") and overwrites the
   good `caps_json_` with an all-unsupported result for 30 s. The portal visibly
   refreshes during the download. Fix: when a bincom session is active, skip the
   probe and serve the last good cache (or answer "busy"), and never replace a good
   cache with a blanket-failed probe. See `routes_flarm.cpp` (capabilities handler)
   and `server.cpp` `refresh_capabilities_locked()`.
2. **50 s wait after a download.** After EXIT, `SessionManager::close_held_locked()`
   logged "FLARM NMEA did not resume within 50000 ms after EXIT". As soon as the
   UART was released, the router read 41 good NMEA lines, so the FLARM was back
   well before 50 s and `wait_for_nmea()` missed it. Cause not yet found. Check
   first whether the UART baud is still at the download rate during the wait.
3. **Captive-portal window cannot save downloads.** The IGC download builds a blob
   and saves it via `a.download`. The phone's captive-portal mini-browser does not
   support that. Detect the captive browser, or show a hint before a download:
   "open http://192.168.4.1 in your normal browser to save files".
4. **Bare devkit waits 30 s at boot.** IO48 (recovery button) reads low on a devkit
   without the PCB's 10 k pull-up, so `board_ui` waits the stuck-button timeout.
   Harmless on the PCB. Consider also enabling the internal pull-up.

5. **INSTR1 `lxwp` counter is always 0.** `router.cpp` compares
   `line->substr(0, 6) == "$LXWP"`, a 6-character substring against a 5-character
   literal, so it never matches and every `$LXWP0` line is counted as `other`. The
   counter only feeds the 10 s log line, as far as checked. Fix: `substr(0, 5)`, or
   `starts_with("$LXWP")`.

6. **The LX160 echo filter misses at 4800 baud.** `ECHO_WINDOW_US` is 250 ms.
   At 4800 baud, a 50–70 byte line takes about 100–150 ms to send and the same again
   for the LX160 to echo back, so the echo lands after the window closes.
   Result: `echoes=0`, and the echoed `$GPGGA` and `$GPRMB` appear as INSTR1 RX in
   the monitor and on TCP :8880. The June bench notes saw the same echoes on TCP.
   **Measured in the portal monitor with a GPS fix:** TX `$GPRMC` at 43.448, its
   echo at RX 44.672 (1.22 s later); TX `$GPGGA` at 43.515, its echo at 44.519
   (1.0 s later). The LX160 echoes about one sentence-second late. Widening the
   window alone is therefore not enough: each `EchoSlot` holds only the latest
   sentence of its type, and by the time the echo arrives the next second's
   `$GPRMC` has already overwritten the slot. Fix: keep a short history per type
   (the last 3 bodies over about 2.5 s) and match against any of them.
7. **False "Save failed" after Apply & reboot** (Ports tab, `portal.js` `wirePorts()`).
   The POST succeeds and the bridge reboots. The handler then runs `await loadPorts()`
   while the bridge is down. That throws, and the catch replaces the "Saved" toast
   with "Save failed". **Not confirmed on the bench:** the log showed no reboot
   after the user's Apply (uptime continuous from 52 s to 842 s), so in that case
   the POST itself failed and the real reason is unknown. The latent reload bug
   above still stands from the code. Fix: when
   `reboot_in_s > 0`, wait for the bridge to come back before reloading. Separately,
   every `catch(e){ say('Save failed') }` drops `e.detail`, which carries the
   server's validation reason. Show it.

8. **On a new board the Ports tab cannot save. This is the real cause of item 7.**
   With no `port_cfg` blob in NVS (fresh device, schema v3 from the start),
   `GET /api/ports` reports `role 0, baud 0, filter 0` for every port. At runtime
   the UARTs use the legacy defaults (INSTR1 runs at 4800 and forwards GPS). The
   portal's baud dropdown has no 0 entry, so it shows blank. Apply then sends
   `baud:0`, and the bridge answers `400 {"error":"ports[].baud invalid"}`
   (reproduced from the PC). Fix: seed `port_cfg` with the effective defaults on
   first boot, or report those defaults from `/api/ports`. The portal should also
   never post a blank select value. Worked around on the bench by POSTing valid
   ports[] (INSTR1 1/4800/GPS-only/fw on, INSTR2 1/4800/GPS-only).

9. **External `$GPRMB` is passed through unchanged, however sparse it is.**
   XCSoar with the LXNAV driver sends no `$GPRMB` at all. The owner's own LX160
   driver (XCSoar) sends `$GPRMB,A,,,,,,,,,0036.0,61.4,V*5B`:
   range and bearing only, with no destination ID, no coordinates, and one field
   short of the standard layout. The arbiter took it (source `tcp_lx`) and the
   bridge forwarded it as-is. The LX160 shows only distance, both with that
   sentence and with the bridge's own full sentence (name + coordinates), so the
   LX160 does not display the name either way. Open question for other
   instruments: a strict parser may reject the short sentence, and a device that
   navigates from destination coordinates gets none. Options: normalise the field
   count before forwarding, or prefer the bridge's own sentence when the external
   one lacks coordinates. Test against the instruments we target. In the standard
   layout, field 12 is closing velocity and field 13 is the arrival flag. The
   driver's `V` lands in field 12 and field 13 is missing, so the closing-velocity
   field is the one left out. Fix belongs in the XCSoar LX160 driver: add the
   empty velocity field, and ideally the destination ID and coordinates.

10. **Ports tab: baud rate and TCP port are hidden under "Advanced".** On the
    bench the owner could not find either setting. Combined with item 8 (blank
    baud on a new board), Apply failed with no visible cause. Both settings are
    required for a working port: baud must match the instrument, and the TCP port
    must match the app. Move them to the top of each instrument card, next to
    Role (the FLARM card already shows its TCP port there). Keep only the filter
    under "Advanced". Show "4800 baud · TCP 8880" in the collapsed card header.

11. **Owner question, to discuss: LED behaviour.** Should the status LED blink as
    a heartbeat at all? Should there be a setting to dim the LEDs or switch them
    off (for example, a cockpit at night)? The heartbeat itself was verified on
    the bench (500/500 ms on IO21).

12. **Apply with no changes still writes and reboots** (bench 2026-11-11). `POST
    /api/config` sets `pending.ports` whenever a `ports` array is present
    (`routes_config.cpp`), even when every staged value equals the live one. The
    portal then says "Saved 1 field · rebooting". Fix: skip `pending.ports` when
    the staged array equals `port_config::snapshot()`, so the reply is
    `fields_written:0` and there is no reboot; the portal shows "No changes to
    save".

13. **WebSocket eviction loop** (bench 2026-11-11). With more than 4 portal pages
    open (phone tabs, the captive window, a PC tab), `/ws` stays at 4/4 and each
    new client replaces the oldest, which reconnects and replaces another: 40–60
    replacements a minute from boot onward. During one burst httpd accepted TCP but
    answered nothing for over 8 s, and the portal felt unstable. Fix: a page whose
    tab is hidden closes its socket (`visibilitychange`) and reconnects when shown;
    a page that is replaced backs off (the server can send a close code for
    "replaced") instead of reconnecting at once.
14. **Any portal page can close the shared FLARM session** (bench 2026-11-11).
    `/api/session/close` comes from the 30 s leave-Flights timer, from `pagehide`
    (sendBeacon) and from cancel, in every open page. With several pages open, one
    page ends the session another is using, the Classic FLARM restarts (32 s), and
    it looks as if ticking a flight reset the FLARM. Seen four times in four minutes.
    Fix: the session gets an owner token from the page that opened it, and the
    bridge ignores a close from any other page.

Item 2 result (bench 2026-11-11, second FLARM unit): four sessions, each time the
first NMEA line came 32–33 s after EXIT (333 bytes read) and the UART was
released at once. The 50 s miss did not recur.

## Portal redesign and bench, 2026-11-11 afternoon

The redesign agreed in the artifact (OpenSoaringBridge Portal Redesign, third draft),
built and tested end to end on the breadboard.

| # | Status | Change |
|---|---|---|
| 22 | built, bench | Portal rebuilt: five tabs (Traffic start screen, Status, Task, Flights, Settings) and one Settings page per topic. Top bar: page title, back button, link chip. Back is a browser history step, so the phone's back gesture stays in the portal. 16 px text, every colour pair 4.5:1 or better (checked), 44 px targets, pinch zoom allowed, inputs at 16 px so iOS does not zoom. Day / Night / follow-the-phone colours, radar included. Bundle 106 KB gz (was 108). |
| 23 | built, bench | Alarm overlay: during a FLARM alarm the FLARM display moves into a panel over every page, framed in the alarm colour, with the target's name; back to Traffic when the level returns to 0. Labels follow FTD-012: traffic advisory (AlarmType 4) → "Traffic nearby", type 3 → "Obstacle", 0x10+ → "Alert zone". |
| 24 | built, bench | One save bar per settings page (Ports, Wi-Fi, Bluetooth, FLARM device, Goto): counts changed fields, Undo, Apply. Leaving a page with changes asks first. The FLARM device page now writes only the changed PFLAC keys. |
| 25 | built, bench | Status page: links (FLARM lines/s, GPS, INSTR1/2 in and out rates from the per-port monitor), apps, Goto with distance and bearing, charging, bridge. `/api/status` gains `apps:{tcp:[flarm,instr1,instr2],ble}`; `POST /api/restart` (refused while a FLARM session is held). |
| 26 | fixed, bench | A single flight download ignored the bridge's IGC name and saved `flight-NN-date.igc`; the portal now uses Content-Disposition (bench: `2025-03-09-XFL-SD8-02.igc`). PFLAU `<GPS>` was labelled 2D/3D; per FTD-012 it is 0 none, 1 3D fix on the ground, 2 3D fix airborne. |
| 27 | closed, bench adapter | Full-duplex garbling on INSTR2 comes from the Dtech USB-RS232 adapter, not the bridge. The Dtech (COM2) hears 12–18 of 20 of its own lines while the bridge's monitor shows it never transmitted them; where they overlap the bridge's lines it receives garbage. The bridge's receive side stays clean. Isolation, see below. |

**INSTR2 baud test through the SP3232** (PC TCP 8881 → bridge → SP3232 → Dtech, and
back; numbered lines with checksums; `tools/bench/instr2_baud.py`):

| Baud | Load | Bridge → device | Device → bridge |
|---|---|---|---|
| 4800–57600 | 50 % | 120/120 each | 120/120 each |
| 115200 | 50 % / 95 % | 120/120, 300/300 | 119/120, 296/300 (lost, none corrupted) |
| 230400 | 95 % | 300/300 | 300/300 |
| 460800 | 95 % | 300/300 | 300/300 |
| 921600 | 95 % | 0/300, all corrupted | 292/300 |

Bench-only build for 230400 and above, reverted. The SP3232E guarantees 120 kbps
(MaxLinear datasheet); the portal keeps 115200 as its highest rate. On a short bench
cable the transmitter fails between 460800 and 921600. The odd lost line at 195 and
1560 lines/s does not follow the baud and is far above any instrument's rate.

**Bluetooth** (Windows BLE, `bleak`): connects in 2 s, 5 lines/s, all checksums good
(PFLAU, GPRMC, GPGGA, PGRMZ, GPGSA and the bridge's GPRMB). A `$GPRMB` written by the
app takes over the Goto (`rmb.source` = `ble`). Three reconnects clean.

**Several devices at once, 120 s, real FLARM data:** Bluetooth app, two apps on TCP
2000, one on 8880, one on 8881, two `/ws` pages. Every client got data, longest gap
1.2 s, no checksum errors; Status showed 2 + 1 + 1 + Bluetooth. A 4th app on TCP
2000 replaced the oldest. Internal RAM low point 60 KB; `/api/status` median 98 ms,
worst 263 ms. Budget gate afterwards: 0 failed.

**Item 27 isolation (2026-11-11 evening, owner's meter, `tools/bench/instr2_echo.py`):**

| Check | Result |
|---|---|
| Unpowered resistance: Dtech DB9 pin 2–3; module RS-232 TX2–RX2; same on the breadboard; module TTL RX2–TX2 (10 MΩ); IO11 → RX2 (beeps); each wire end to end | all clean |
| Echo, bridge off | 0 of 20 own lines; the undriven RX line gives noise only |
| Echo, bridge on | 12–18 of 20; the echo starts 1–2 ms after sending begins (one character), so it is electrical, not firmware (which forwards whole lines) |
| Echo, bridge on, ESP32 IO12 wire pulled | 14 of 20: the ESP32 receive pin is not in the loop |
| Idle DC level, module RS-232 TX | INSTR2 −4.6 V (averaged with GPS traffic), FLARM about −5 V: transmitters drive normally |
| Echo with the Dtech's RX wire moved to the FLARM channel's transmitter | 18 of 20 at 4800; every line at 19200, with the same bits wrong each time |

The echo follows the Dtech whichever SP3232 transmitter holds its RX line, so the
bridge firmware, both transmitters, the receive path and the wiring are cleared.
Likely mechanism (not proven): the adapter borrows its negative TX level from the
idle RX line, which couples its TX into its own RX; that would also explain why there
is no echo with the bridge off. Each direction alone is clean to 460800, and the
LX160 on INSTR1 runs full duplex correctly. To confirm, repeat with another adapter
(FTDI-based); not needed for the board.

## Not tested yet

- IGC file content checked in SeeYou or XCSoar (the phone showed it as text only).
- MC sync XCSoar → LX160 (LX160 → XCSoar works). Check INSTR1 monitor TX on an
  MC change.
- Thermal shedding at 85 / 75 °C (not reachable on the bench; die at about 31 °C).

Done on the bench: FLARM both ways plus an IGC download; LX160 on INSTR1 (GPS out,
`$LXWP` in, bridge and XCSoar waypoints); INSTR2 both ways; GPS fix through the
bridge.

Done on 2026-11-11:
- **LEDs:** heartbeat 500/500 ms on IO21. WiFi LED on IO47: slow blink with no
  clients, solid with a client.
- **Recovery button on IO48** (10 k pull-up + 100 nF): a short press is ignored,
  holding gives the fast flicker, 10 s clears the WiFi credentials, and holding at
  power-on then releasing after 5 s does a factory reset (config namespace
  cleared). Settings were restored from the PC afterwards.
- **Charge port** (IO40 1 k pull-up + LED, IO38 10 k pull-up, IO2 100 k/100 k +
  100 nF from devkit 5 V):
  - native-USB host → port held off (`host_off`);
  - on the UART port → port on;
  - portal toggle off/on works live;
  - VBUS reads 4.78 V;
  - FAULT# low with VBUS up → `at_limit`, keeps charging;
  - FAULT# low with VBUS down → back-off after 5 s, port off, fault pattern on the
    status LED;
  - automatic retry after the 300 s back-off.

  Without IO2 wired, `no_output` flags correctly (port on, no voltage).

- **SD card** (3V3 SPI breakout, 8 GB FAT32, 2026-11-11 evening). The first
  mount failed with `0x108` / `0x109` from wires on the wrong devkit pins (poor
  silk); with the wires right it mounted, no code change.
  - Save one flight to SD (`POST /api/flights/4`): 13 s, `2024-09-15-XFL-SD8-03.igc`.
  - The same flight downloaded over WiFi, plus its SD mirror: all three copies
    byte-identical (15,041 B, 298 B-records, G-record).
  - Archive of flights 9 and 10: 31 s; both SD mirrors identical to the
    multipart parts, named `…-09-08-XFL-SD8-01/02`.
  - Delete through `DELETE /api/sd/igc/<name>` works. Card pulled while running:
    `present:false`, no error; reinserted: mounts again without a reboot.
  - Saving to SD and then downloading the same flight left a second copy
    `… (1).igc` from the mirror. Fixed (`finalize_sd_igc`): a byte-identical file
    under the same name is kept and the new copy dropped; a different file still
    gets ` (n)`. Bench: save + download of flight 4 again, one file on the card.

- **Firmware update from SD.** At boot it installed `firmware/osb-f395086.bin`
  (743db5f → f395086, software restart, no crash). Found on the way: the
  portal's "From the SD card" list and its install button called
  `/api/firmware/sd` and `/api/firmware/sd-flash`, which the 2026-04-27 http_api
  split had dropped (declared, never defined), so they got the portal page back.
  Restored in cbb76d5, which also accepts a `.bin` in the card's root (where a
  user puts it first). Bench on cbb76d5: `osb-cbb76d5.bin` in the card's root was
  listed by the portal route, installed at boot (f395086 → cbb76d5, no crash) and
  renamed, so the list is empty afterwards; a made-up name is refused. The
  portal's install button itself (`sd-flash`) was not pressed on the bench.
