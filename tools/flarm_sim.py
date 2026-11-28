"""
flarm_sim.py -- pretend to be a Classic FLARM so we can validate the bridge
without fighting RS232 level-shifter wiring. Pipe TTL-serial output from a
USB-UART adapter (Dtech, FT232, CP2102, ...) at 19200 8N1 into the ESP32's
UART1 RX (GPIO18). Common ground required.

Emits a believable sentence group every second:

    $GPGGA   -- fix, sats, alt
    $GPRMC   -- position, ground speed, track, date
    $PFLAU   -- FLARM status (no traffic by default, gps locked, tx on)
    $PFLAA   -- optional traffic target, if --traffic or --scenario is passed

Position drifts at a realistic ground speed along a heading (default: 45
kt, 90 deg / due east) so the bridge sees movement and the LX/phone gets
something to display.

Usage:
    python tools\\flarm_sim.py -p COM7
    python tools\\flarm_sim.py -p COM7 --lat 44.7051 --lon 6.6163 --gs 60 --track 270
    python tools\\flarm_sim.py -p COM7 --traffic
    python tools\\flarm_sim.py -p COM7 --scenario tools/scenarios/co_directional_slower.json
    python tools\\flarm_sim.py -p COM7 --scenario foo.json --duration 30

Scenario format (JSON, all fields optional unless noted):

    {
      "own":   { "lat": 44.7051, "lon": 6.6163, "alt": 250, "gs": 45, "track": 90 },
      "duration_s": 30,
      "rate_hz": 1.0,
      "targets": [
        { "id": "AABBCC", "rel_n": 50, "rel_e": 90, "rel_v": -20,
          "track": 90, "gs": 50, "acft": 1, "alarm": 0, "climb": 0 }
      ]
    }

Targets advance per the same relative-motion physics as the GUI (see
`_flarm_sim_core.advance_target`), so a co-directional slower target
correctly drifts rearward on the bridge's heading-up radar.

Start this BEFORE resetting the ESP32 so boot_recov sees NMEA in its 3 s
listen window and skips the 50 s recovery wait.
"""

from __future__ import annotations

import argparse
import datetime as dt
import os
import signal
import sys
import time

try:
    import serial
except ImportError:
    sys.stderr.write("pyserial not installed. Run: pip install pyserial\n")
    sys.exit(2)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _flarm_sim_core import (  # noqa: E402
    Target, advance_target, dmm, framed, kmh_to_kt, kt_to_kmh, load_scenario,
    pflaa_body, step_latlon as step,
)


def emit_pflaa(ser: serial.Serial) -> None:
    # Legacy --traffic body, kept verbatim so bench scripts that grep for
    # this exact frame still pass.
    ser.write(framed("PFLAA,0,200,150,20,1,AABBCC,60,,42,1.2,1"))


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("-p", "--port", required=True)
    p.add_argument("-b", "--baud", type=int, default=19200)
    p.add_argument("--lat", type=float, default=44.7051)
    p.add_argument("--lon", type=float, default=6.6163)
    p.add_argument("--alt", type=float, default=250.0, help="metres")
    p.add_argument("--gs", type=float, default=None,
                   help="Ground speed in --gs-unit (default: 83 km/h ≈ 45 kt)")
    p.add_argument("--gs-unit", choices=("kmh", "kt"), default="kmh",
                   help="Unit for the --gs flag (default: kmh)")
    p.add_argument("--track", type=float, default=90.0, help="degrees true")
    p.add_argument("--traffic", action="store_true",
                   help="Emit a single hardcoded synthetic $PFLAA target")
    p.add_argument("--scenario", default=None,
                   help="JSON scenario path (overrides --lat/--lon/--gs/--track and adds full target physics)")
    p.add_argument("--rate", type=float, default=1.0, help="Hz")
    p.add_argument("--duration", type=float, default=0.0,
                   help="Stop after N seconds (0 = run forever)")
    args = p.parse_args()

    targets: list[Target] = []
    own_turn_rate = 0.0
    if args.scenario:
        # Scenario files always express gs in knots (the storage unit,
        # matching the wire format). --gs-unit only affects the --gs flag.
        scn = load_scenario(args.scenario)
        targets = scn.targets
        lat, lon = scn.lat, scn.lon
        alt, gs, track = scn.alt_m, scn.gs_kt, scn.track_deg
        own_turn_rate = scn.turn_rate_deg_s
        rate = scn.rate_hz
        duration = scn.duration_s if scn.duration_s > 0 else args.duration
    else:
        if args.gs is None:
            gs = 45.0   # knots
        elif args.gs_unit == "kmh":
            gs = kmh_to_kt(args.gs)
        else:
            gs = args.gs
        lat, lon = args.lat, args.lon
        alt, track = args.alt, args.track
        rate = args.rate
        duration = args.duration

    try:
        ser = serial.Serial(args.port, args.baud, timeout=0, write_timeout=1)
    except serial.SerialException as e:
        sys.stderr.write(f"open {args.port} failed: {e}\n")
        return 2

    stop = False
    def _sigint(*_):
        nonlocal stop
        stop = True
    signal.signal(signal.SIGINT, _sigint)

    period = 1.0 / max(rate, 0.1)
    tick = 0
    scn_tag = f" scenario={args.scenario}" if args.scenario else ""
    dur_tag = f" duration={duration:.1f}s" if duration > 0 else ""
    print(f"sim: emitting at {rate} Hz to {args.port} @ {args.baud} baud "
          f"(lat={lat:.4f} lon={lon:.4f} "
          f"gs={kt_to_kmh(gs):.1f}km/h ({gs:.1f}kt) "
          f"trk={track}{scn_tag}{dur_tag})",
          file=sys.stderr, flush=True)

    started = time.monotonic()
    last = started
    while not stop:
        now = dt.datetime.now(dt.timezone.utc)
        utc_t = now.strftime("%H%M%S")
        utc_d = now.strftime("%d%m%y")

        lat_s, lat_h = dmm(lat, True)
        lon_s, lon_h = dmm(lon, False)

        ser.write(framed(
            f"GPGGA,{utc_t}.00,{lat_s},{lat_h},{lon_s},{lon_h},"
            f"1,09,0.8,{alt:.1f},M,47.0,M,,"))
        ser.write(framed(
            f"GPRMC,{utc_t}.00,A,{lat_s},{lat_h},{lon_s},{lon_h},"
            f"{gs:.1f},{track:.1f},{utc_d},,,A"))
        # $PFLAU fields: rx,tx,gps,power,alarm_level,rel_brg,alarm_type,rel_vert,rel_dist,id
        worst = max((t.alarm_level for t in targets if t.enabled), default=0)
        rx_count = sum(1 for t in targets if t.enabled)
        ser.write(framed(f"PFLAU,{rx_count},1,1,1,{worst},,0,,,"))
        if args.traffic and not args.scenario:
            emit_pflaa(ser)
        for t in targets:
            if t.enabled:
                ser.write(framed(pflaa_body(t)))
        ser.flush()

        tick += 1
        now_mono = time.monotonic()
        step_dt = now_mono - last
        last = now_mono
        # Rotate ownship track BEFORE the position step so each leg of
        # the spiral uses the new heading (matches GUI's SimState.advance).
        if own_turn_rate:
            track = (track + own_turn_rate * step_dt) % 360.0
        lat, lon = step(lat, lon, gs, track, step_dt)
        for t in targets:
            if t.enabled:
                advance_target(t, track, gs, step_dt)

        if duration > 0 and (now_mono - started) >= duration:
            break

        sleep_s = period - (time.monotonic() - now_mono)
        if sleep_s > 0:
            time.sleep(sleep_s)

    ser.close()
    print(f"sim: stopped after {tick} bursts", file=sys.stderr)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
