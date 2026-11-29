# Bench tests

Run from a PC joined to the bridge's WiFi. `bridge_bench.py` holds the shared helpers; `SSID` in it names the devkit's access point. COM3 is the native USB console, and opening it can reset the board.

Close any portal tab first: it holds a WebSocket slot and fails the client-count checks. `wscount.py` shows how many clients the bridge sees.

Run in this order. Boot recovery holds the link in BINCOM for about 2 minutes with no FLARM, so run `waitready.sh` after any reset.

| Step | Command | Checks |
|---|---|---|
| 1 | `persist.py` | Settings survive a reboot, RAM-only state does not, 8 resets |
| 2 | `bridge_bench.py routes` | Every route answers |
| 3 | `bridge_bench.py abuse` | Bad requests. The half-sent request freeze is a known failure |
| 4 | `bridge_bench.py tcp` | TCP clients, slots, dead peers |
| 5 | `bridge_bench.py ws 10` | WebSocket clients and WiFi drops |
| 6 | `keepalive.py` | A silent client that vanishes frees its slot |
| 7 | `maxload.py` | Every slot full: portal speed and the RAM low point |
| 8 | `bridge_bench.py budget` | RAM and stack targets |
| 9 | `bridge_bench.py ota IMAGE` | OTA both ways, interrupted upload |
| 10 | `blecycle.py NAME 8 6` | BLE connect, data, disconnect. Needs `bleak` and the dummy stream on |
| 11 | `bridge_bench.py soak 30` | Everything at once for 30 minutes |

`listen.py` logs the console during a run, without resetting the board.

With real FLARM data flowing (not the dummy stream):

| Command | Checks |
|---|---|
| `multidev.py --secs 120` | Cockpit scenario: Bluetooth, two apps on the FLARM port, one per instrument port, two `/ws` pages. Lines, checksums and longest gap per client; RAM low point; a 4th FLARM-port app replaces the oldest |
| `ble_nmea.py --secs 30 --cycles 3` | Bluetooth: connect time, NMEA lines and checksums, an app's `$GPRMB` taking over the Goto, reconnects. Needs `bleak` |

With a USB-serial adapter as simulated FLARM (FLARM-USB-Updater on a crossover RJ45 cable, pins 5/6 swapped, 12 V and 3.3 V not connected, into the FLARM socket):

| Command | Checks |
|---|---|
| `inflight_block.py COM15` and `inflight_block.py COM15 --ble FLARM-OSB-XXXX` | What an app may send to the FLARM on the ground, in flight and after landing, over WiFi and over Bluetooth: settings writes and restarts refused in flight, queries, pilot events and the Goto still pass, no binary session in flight. About 3 minutes each. Passed on v1.1.0, 2026-11-29 |
| `sim_flight.py COM15` | A whole simulated flight with the bridge's own Goto set: ground, take-off, tow, a 10 km leg with a thermal and traffic, return, landing. Checks every waypoint sentence on INSTR1 (distance, bearing, closing speed), what INSTR1 is sent, the in-flight and landed switches, app commands in each phase, the traffic stream on TCP 2000, restarts and RAM. About 16 minutes; `--wp-km 5` is shorter. Passed on v1.1.0, 2026-11-29 |
| `instr2_baud.py 4800 … 115200` | INSTR2 both ways at each baud through the RS-232 driver: numbered lines PC TCP 8881 → bridge → adapter on COM2 and back. Sets the baud (restart) each time; set INSTR2 back afterwards |
| `instr2_echo.py 9600` | Does the COM2 adapter hear its own transmission? The Dtech does whenever its RX line is driven (finding 27); use another adapter for full-duplex tests |
| `curl -X POST "http://192.168.4.1/api/debug/led?duty=N"` | Both LEDs steady at duty N of 1023, to pick the Dim level (`kDutyDim`, now 102 = 10 %) by eye; `duty=-1` returns to normal. RAM only |

## Fault tests

Each one builds a throwaway image that must fail in a known way:

```
python tools/bench/fault.py crash      # or unhealthy, hang
idf.py build                           # in firmware/, then copy the .bin aside
python tools/bench/fault.py clean
python tools/bench/faulttest.py crash IMAGE
```

Run `fault.py clean` before anything else, and never commit `BENCHFAULT`. Crash and hang leave a core dump, so erase the `coredump` partition afterwards. Hang stays installed, so reflash over USB.

## With a simulated FLARM (added 2026-11-23)

These need no real FLARM in range and no flying. The PC plays the FLARM through
the FLARM-USB-Updater (an FTDI RS-232 adapter with an RJ45 socket):

- **Simulator:** updater on a **crossover** cable (FLARM pins 5 and 6 swapped,
  pins 1 to 3 not connected) into the bridge's FLARM socket.
- **Tap:** updater on a **straight** cable in the DISPLAY socket, with a real
  FLARM on the FLARM socket. The PC then hears everything the FLARM says.

The scripts rejoin the bridge's WiFi by themselves; set `OSB_SSID` to the
network name. `flarm_*` scripts need `pyserial`.

| Command | Checks |
|---|---|
| `flarm_serial_sim.py COM15 19200 600 25 2` | Plays a FLARM: position plus 25 aircraft and 2 unknown sentences a second, for 600 s |
| `flarm_scene_sim.py COM15 19200 2400` | A 90 s loop for app tests: three gliders around, then one head-on with alarm levels 1 to 3 |
| `flarm_tap.py COM15 19200 3000` | Logs what a real FLARM says, without the once-a-second routine lines |
| `port_filter_test.py` | Every "Send to this instrument" choice: sends out of one port, reads back on the other. Needs loop wires P2 TX → P3 RX and P3 TX → P2 RX, and the simulator |
| `port_load_test.py` | A full sky into a slow instrument port: the app stream must stay complete, position and alarm lines must survive. Same wiring |
| `xcsoar_binary_session.py [hold=30] [noexit]` | Plays XCSoar on TCP 2000 against a real FLARM: NMEA query, `$PFLAX`, binary pings, flight list, EXIT, time until NMEA returns |
| `soak.py 7.5 outdir` | Hours of status logging, three stream readers, a WebSocket, connection churn and a binary session every 45 minutes |

A firmware image installed over WiFi must run 30 s before the bridge is
restarted, or it rolls back. `port_filter_test.py` and `port_load_test.py`
restart the bridge for each case, so wait for `/api/firmware/info` to show
`"state":2` before starting them.
