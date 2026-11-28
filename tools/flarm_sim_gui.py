"""
flarm_sim_gui.py -- Tkinter FLARM bench simulator.

Replaces the OGN p9 .exe for our bench setup. Adds what OGN lacks:
  * moving ownship GPS (GPGGA + GPRMC update each tick)
  * full $PFLAC,R/S echo with an in-memory keystore (Classic FLARM defaults)
  * multiple PFLAA traffic targets, each with its own velocity vector
  * declared-task capture (NEWTASK + ADDWP) and multi-line PFLAC,R,TASK readback

Stdlib + pyserial. Run on the dev box, wire USB-UART TTL to ESP32 UART1 RX
at 19200 8N1, common ground.

Usage:
    python tools\\flarm_sim_gui.py
"""
from __future__ import annotations

import dataclasses
import datetime as dt
import math
import os
import queue
import random
import sys
import threading
import time
import tkinter as tk
from dataclasses import dataclass
from tkinter import filedialog, messagebox, simpledialog, ttk

try:
    import serial
    import serial.tools.list_ports as list_ports
except ImportError:
    sys.stderr.write("pyserial not installed. Run: pip install pyserial\n")
    sys.exit(2)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _flarm_sim_core import (  # noqa: E402
    KNOTS_TO_MPS, Target, advance_target, dmm, framed, kmh_to_kt,
    kt_to_kmh, load_scenario, parse_nmea_fields, pflaa_body, step_latlon,
)


SCENARIO_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            "scenarios")


COMMON_BAUDS = (4800, 9600, 19200, 38400, 57600, 115200)
SPEED_UNITS = ("km/h", "kt")

# Realistic Classic-FLARM defaults so the bridge's Settings page reads
# something believable. Values mirror what a 7.x Classic emits in the
# field; readonly device keys (HWVER, SWVER, ...) match the OGN p9
# screenshot the bench is used to.
DEFAULT_KEYSTORE: dict[str, str] = {
    "PILOT": "", "COPIL": "", "GLIDERID": "", "GLIDERTYPE": "",
    "COMPID": "", "COMPCLASS": "", "IGCSER": "",
    "PRIV": "0", "NOTRACK": "0",
    "ID": "FFFFFF", "RADIOID": "1,DD1234",
    "BAUD": "2", "BAUD1": "2", "BAUD2": "2",
    "NMEAOUT": "93", "NMEAOUT1": "93", "NMEAOUT2": "93",
    "PCASRANGE": "7408", "PCASVRANGE": "610",
    "ADSBRANGE": "65535", "ADSBVRANGE": "1500",
    "PCASBEEP": "1", "ADSBWARNINGS": "1",
    "PCASPFLAU": "1", "PCASPFLAU1": "1", "PCASPFLAU2": "1",
    "OWNMODEC": "0", "MODESALT": "0",
    "HWVER": "4", "DEVTYPE": "ClassicFlarm",
    "SWVER": "7.22", "BUILD": "2010", "SER": "12345",
    "REGION": "0", "CAP": "TIS,IGC,ENL",
    "OBSTDB": "ASIA20240101", "OBSTEXP": "20251231",
    "LIC": "", "LS": "",
    "CFLAGS": "0",
}


@dataclass
class TaskWaypoint:
    lat: str
    lon: str
    name: str


@dataclass
class SimSnapshot:
    lat: float
    lon: float
    alt_m: float
    gs_kt: float
    track_deg: float
    rx_ok: bool
    tx_ok: bool
    gps_lock: bool
    power_ok: bool
    motion_paused: bool
    rate_hz: float
    targets: list[Target]


class SimState:
    """All mutable state, single RLock-protected. Worker mutates each tick;
    GUI snapshots every 250 ms for display."""

    def __init__(self) -> None:
        self._lock = threading.RLock()
        # Ownship
        self.lat = 44.7051
        self.lon = 6.6163
        self.alt_m = 250.0
        self.gs_kt = 45.0
        self.track_deg = 90.0
        # Status flags (PFLAU)
        self.rx_ok = True
        self.tx_ok = True
        self.gps_lock = True
        self.power_ok = True
        # Motion
        self.motion_paused = False
        self.rate_hz = 1.0
        # Thermalling: when true, advance() rotates track_deg at
        # turn_rate_deg_s. 9°/s ≈ 40-second turn — gentle, visible on
        # the bridge's heading-up radar without inducing motion sickness.
        # User can tune the rate live from the header.
        self.thermalling = False
        self.turn_rate_deg_s = 9.0
        # Traffic
        self.targets: list[Target] = []
        # Keystore
        self.keystore: dict[str, str] = dict(DEFAULT_KEYSTORE)
        self._keystore_ver = 0
        # Task
        self.task_name: str = ""
        self.task_waypoints: list[TaskWaypoint] = []
        self._task_ver = 0

    def snapshot(self) -> SimSnapshot:
        with self._lock:
            return SimSnapshot(
                lat=self.lat, lon=self.lon, alt_m=self.alt_m,
                gs_kt=self.gs_kt, track_deg=self.track_deg,
                rx_ok=self.rx_ok, tx_ok=self.tx_ok,
                gps_lock=self.gps_lock, power_ok=self.power_ok,
                motion_paused=self.motion_paused,
                rate_hz=self.rate_hz,
                targets=[dataclasses.replace(t) for t in self.targets],
            )

    def keystore_items(self) -> list[tuple[str, str]]:
        with self._lock:
            return sorted(self.keystore.items())

    def keystore_version(self) -> int:
        with self._lock:
            return self._keystore_ver

    def task_snapshot(self) -> tuple[str, list[TaskWaypoint]]:
        with self._lock:
            return self.task_name, list(self.task_waypoints)

    def task_version(self) -> int:
        with self._lock:
            return self._task_ver

    def advance(self, dt_s: float) -> None:
        with self._lock:
            if self.motion_paused or dt_s <= 0:
                return
            # Spiral if thermalling: rotate ownship track BEFORE the
            # position step so each leg of the spiral uses the new heading.
            if self.thermalling:
                self.track_deg = (self.track_deg
                                  + self.turn_rate_deg_s * dt_s) % 360.0
            self.lat, self.lon = step_latlon(
                self.lat, self.lon, self.gs_kt, self.track_deg, dt_s)
            for t in self.targets:
                if not t.enabled:
                    continue
                advance_target(t, self.track_deg, self.gs_kt, dt_s)

    def set_ownship(self, **kw) -> None:
        with self._lock:
            for k, v in kw.items():
                setattr(self, k, v)

    def set_status_flags(self, **kw) -> None:
        with self._lock:
            for k, v in kw.items():
                setattr(self, k, v)

    def add_target(self, t: Target) -> None:
        with self._lock:
            self.targets.append(t)

    def remove_target(self, idx: int) -> None:
        with self._lock:
            if 0 <= idx < len(self.targets):
                del self.targets[idx]

    def update_target(self, idx: int, t: Target) -> None:
        with self._lock:
            if 0 <= idx < len(self.targets):
                self.targets[idx] = t

    def clear_targets(self) -> None:
        with self._lock:
            self.targets.clear()

    def read_keystore(self, key: str) -> str | None:
        with self._lock:
            return self.keystore.get(key)

    def write_keystore(self, key: str, value: str) -> None:
        with self._lock:
            self.keystore[key] = value
            self._keystore_ver += 1

    def reset_keystore(self) -> None:
        with self._lock:
            self.keystore = dict(DEFAULT_KEYSTORE)
            self._keystore_ver += 1

    def task_new(self, name: str) -> None:
        with self._lock:
            self.task_name = name
            self.task_waypoints = []
            self._task_ver += 1

    def task_addwp(self, lat: str, lon: str, name: str) -> None:
        with self._lock:
            self.task_waypoints.append(TaskWaypoint(lat, lon, name))
            self._task_ver += 1

    def task_clear(self) -> None:
        with self._lock:
            self.task_name = ""
            self.task_waypoints = []
            self._task_ver += 1

    def task_readback_frames(self) -> list[bytes]:
        with self._lock:
            out: list[bytes] = [framed(f"PFLAC,A,TASK,{self.task_name}")]
            for wp in self.task_waypoints:
                out.append(framed(f"PFLAC,A,ADDWP,{wp.lat},{wp.lon},{wp.name}"))
            out.append(framed("PFLAC,A,TASK"))   # bare terminator per FTD-014
            return out


class SerialWorker(threading.Thread):
    def __init__(self, port: str, baud: int, state: SimState,
                 log_q: "queue.Queue[tuple[str, str]]") -> None:
        super().__init__(daemon=True)
        self.port = port
        self.baud = baud
        self.state = state
        self.log_q = log_q
        self._stop = threading.Event()
        self._ser: serial.Serial | None = None
        self._rx_buf = bytearray()

    def stop(self) -> None:
        self._stop.set()

    def run(self) -> None:
        try:
            self._ser = serial.Serial(self.port, self.baud,
                                      timeout=0.05, write_timeout=1)
        except serial.SerialException as e:
            self._log("err", f"open {self.port} failed: {e}")
            return
        self._log("info", f"connected {self.port} @ {self.baud}")

        last = time.monotonic()
        while not self._stop.is_set():
            now = time.monotonic()
            dt_s = now - last
            last = now
            self.state.advance(dt_s)
            snap = self.state.snapshot()

            try:
                self._emit_tick(snap)
                self._drain_rx()
            except serial.SerialException as e:
                self._log("err", f"serial: {e}")
                break

            period = 1.0 / max(snap.rate_hz, 0.1)
            end = now + period
            while not self._stop.is_set() and time.monotonic() < end:
                # 50 ms granularity keeps PFLAC reply latency low while
                # still letting stop() respond promptly.
                time.sleep(min(0.05, max(0.0, end - time.monotonic())))
                # Drain RX between ticks too, so PFLAC,R replies don't wait
                # a full tick period.
                try:
                    self._drain_rx()
                except serial.SerialException as e:
                    self._log("err", f"serial: {e}")
                    self._stop.set()

        try:
            if self._ser is not None:
                self._ser.close()
        except Exception:
            pass
        self._log("info", "disconnected")

    def _emit_tick(self, snap: SimSnapshot) -> None:
        assert self._ser is not None
        now_utc = dt.datetime.now(dt.timezone.utc)
        utc_t = now_utc.strftime("%H%M%S")
        utc_d = now_utc.strftime("%d%m%y")

        if snap.gps_lock:
            lat_s, lat_h = dmm(snap.lat, True)
            lon_s, lon_h = dmm(snap.lon, False)
            self._tx(framed(
                f"GPGGA,{utc_t}.00,{lat_s},{lat_h},{lon_s},{lon_h},"
                f"1,09,0.8,{snap.alt_m:.1f},M,47.0,M,,"))
            self._tx(framed(
                f"GPRMC,{utc_t}.00,A,{lat_s},{lat_h},{lon_s},{lon_h},"
                f"{snap.gs_kt:.1f},{snap.track_deg:.1f},{utc_d},,,A"))
        else:
            # 14 fields after GPGGA: time,lat,N/S,lon,E/W,quality,nsats,
            # hdop,alt,M,geoidsep,M,dgpsAge,dgpsRef.
            self._tx(framed(f"GPGGA,{utc_t}.00,,,,,,0,00,,,M,,M,"))
            self._tx(framed(f"GPRMC,{utc_t}.00,V,,,,,,,{utc_d},,,N"))

        tx = 1 if snap.tx_ok else 0
        gps = 1 if snap.gps_lock else 0
        pwr = 1 if snap.power_ok else 0
        # If the FLARM radio is off, we cannot receive anything — report
        # zero traffic and emit no PFLAA so the bridge sees a realistic
        # "RX-broken" state rather than a contradictory mix.
        active = [t for t in snap.targets if t.enabled] if snap.rx_ok else []
        worst = max((t.alarm_level for t in active), default=0)

        # Pick the most-threatening active target for PFLAU's per-target
        # fields. FTD-014 ranks by alarm level, then by proximity (closer
        # is more urgent). Bridge banner / radar code reads these, not
        # just the alarm level.
        threat = None
        if worst > 0:
            candidates = [t for t in active if t.alarm_level == worst]
            threat = min(candidates,
                         key=lambda t: math.hypot(t.rel_n_m, t.rel_e_m))
        if threat is not None:
            dist = int(math.hypot(threat.rel_n_m, threat.rel_e_m))
            true_brg = math.degrees(math.atan2(threat.rel_e_m, threat.rel_n_m))
            # PFLAU rel-bearing is relative to ownship track, range -180..+180.
            rel_brg = ((true_brg - snap.track_deg + 540) % 360) - 180
            rel_vert = int(threat.rel_v_m)
            ident = threat.ident
            alarm_type = 2   # 2 = aircraft (FLARM-tracked)
            pflau_body = (f"PFLAU,{len(active)},{tx},{gps},{pwr},{worst},"
                          f"{int(round(rel_brg))},{alarm_type},"
                          f"{rel_vert},{dist},{ident}")
        else:
            # PFLAU: rx,tx,gps,power,alarm_level,rel_brg,alarm_type,
            #        rel_vert,rel_dist,id  — alarm_type 0 means "no threat".
            pflau_body = (f"PFLAU,{len(active)},{tx},{gps},{pwr},{worst},"
                          f",0,,,")
        self._tx(framed(pflau_body))

        for t in active:
            self._tx(framed(pflaa_body(t)))
        try:
            self._ser.flush()
        except Exception:
            pass

    def _tx(self, frame: bytes) -> None:
        assert self._ser is not None
        self._ser.write(frame)
        try:
            text = frame.decode("ascii", errors="replace").strip()
        except Exception:
            text = repr(frame)
        self._log("tx", text)

    def _drain_rx(self) -> None:
        assert self._ser is not None
        data = self._ser.read(4096)
        if not data:
            return
        self._rx_buf.extend(data)
        while True:
            nl = self._rx_buf.find(b"\n")
            if nl < 0:
                break
            line = bytes(self._rx_buf[:nl]).rstrip(b"\r\n")
            del self._rx_buf[:nl + 1]
            if not line:
                continue
            try:
                text = line.decode("ascii")
            except UnicodeDecodeError:
                # Garbage on the wire: ESP32 ROM boot burst at the wrong
                # baud, line noise, or a transient cable glitch. NMEA is
                # strict ASCII — drop the line rather than echoing back
                # corrupted "PFLAC,A,ERROR,…" replies that themselves
                # contain non-ASCII bytes (which would crash framed()).
                self._log("err", f"non-ASCII rx, dropped {len(line)} bytes")
                continue
            self._log("rx", text)
            self._handle_line(text)

    def _handle_line(self, raw: str) -> None:
        fields = parse_nmea_fields(raw)
        if not fields:
            return
        if fields[0].upper() == "PFLAC":
            self._handle_pflac(fields)

    def _handle_pflac(self, fields: list[str]) -> None:
        if len(fields) < 3:
            return
        op = fields[1].upper()
        key = fields[2].upper()
        if op == "R":
            if key == "TASK":
                for line in self.state.task_readback_frames():
                    self._tx(line)
                return
            value = self.state.read_keystore(key)
            if value is None:
                self._tx(framed(f"PFLAC,A,ERROR,{key},UnknownKey"))
            else:
                self._tx(framed(f"PFLAC,A,{key},{value}"))
            return
        if op == "S":
            if key == "NEWTASK":
                name = fields[3] if len(fields) > 3 else ""
                self.state.task_new(name)
                self._tx(framed(f"PFLAC,A,NEWTASK,{name}"))
                return
            if key == "ADDWP":
                if len(fields) < 6:
                    self._tx(framed("PFLAC,A,ERROR,ADDWP,BadArgs"))
                    return
                lat, lon = fields[3], fields[4]
                # Waypoint name can legitimately contain commas; rejoin tail.
                name = ",".join(fields[5:])
                self.state.task_addwp(lat, lon, name)
                self._tx(framed(f"PFLAC,A,ADDWP,{lat},{lon},{name}"))
                return
            if key in ("SAVE", "LOAD", "RM"):
                slot = fields[3] if len(fields) > 3 else ""
                self._tx(framed(f"PFLAC,A,{key},{slot}"))
                return
            value = ",".join(fields[3:]) if len(fields) > 3 else ""
            self.state.write_keystore(key, value)
            self._tx(framed(f"PFLAC,A,{key},{value}"))
            return

    def _log(self, kind: str, text: str) -> None:
        try:
            self.log_q.put_nowait((kind, text))
        except queue.Full:
            pass


# ---------- GUI ----------

class App(tk.Tk):
    # Single source of truth for the colour palette. Restrained, instrument-
    # panel utilitarian — header is a light slate strip, alarms tint rows
    # progressively, log is mono on near-white.
    PALETTE = {
        "header_bg":   "#eef2f7",
        "header_fg":   "#102a43",
        "header_dim":  "#5a6776",
        "led_off":     "#bbb",
        "led_ok":      "#2e7d32",
        "led_warn":    "#e65100",
        "led_err":     "#c62828",
        "alarm1_bg":   "#fff8d6",   # advisory
        "alarm2_bg":   "#ffe0b2",   # caution
        "alarm3_bg":   "#ffcdd2",   # warning
        "readout_fg":  "#102a43",
        "log_bg":      "#fafafa",
        "tx":          "#1565c0",
        "rx":          "#2e7d32",
        "info":        "#666",
        "err":         "#c62828",
    }

    def __init__(self) -> None:
        super().__init__()
        self.title("FLARM bench simulator")
        self.geometry("1180x820")
        self.minsize(940, 600)
        self.state_obj = SimState()
        self.log_q: queue.Queue[tuple[str, str]] = queue.Queue(maxsize=4096)
        self.worker: SerialWorker | None = None

        # Display unit for ground speed. Wire format stays in knots
        # (GPRMC) and m/s (PFLAA) per spec — only input/display changes.
        # Default to km/h since gliders don't think in knots.
        self.speed_unit_var = tk.StringVar(value="km/h")
        self._current_speed_unit = "km/h"

        # Last-seen versions for keystore and task views — used to skip
        # full rebuilds when nothing changed since the previous poll.
        self._last_keystore_ver: int = -1
        self._last_task_ver: int = -1

        # Thermalling state. Defaults match SimState's ownership of these
        # values; the header widgets edit them via _push_ownship.
        self.thermalling_var = tk.BooleanVar(value=False)
        self.turn_rate_var = tk.DoubleVar(value=9.0)

        self._build_ui()
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        self.after(100, self._poll_log)
        self.after(250, self._poll_views)

    # ---------------- top-level layout ----------------

    def _build_ui(self) -> None:
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=1)

        self._build_menubar()
        self._build_header(0)

        # Vertical paned: notebook on top (Live / Config), log pinned bottom.
        # The user can drag the splitter to give the log more room when
        # diagnosing a chatty exchange.
        paned = ttk.PanedWindow(self, orient="vertical")
        paned.grid(row=1, column=0, sticky="nsew", padx=6, pady=(0, 6))

        nb = ttk.Notebook(paned)
        paned.add(nb, weight=3)

        live_tab = ttk.Frame(nb, padding=10)
        nb.add(live_tab, text="  Live  ")
        self._build_live_tab(live_tab)

        cfg_tab = ttk.Frame(nb, padding=10)
        nb.add(cfg_tab, text="  Config (PFLAC)  ")
        self._build_config_tab(cfg_tab)

        log_frame = ttk.LabelFrame(paned, text="Log", padding=4)
        paned.add(log_frame, weight=1)
        self._build_log(log_frame)

    # ---------------- menubar ----------------

    def _build_menubar(self) -> None:
        bar = tk.Menu(self)
        self.config(menu=bar)
        self._scenario_menu = tk.Menu(bar, tearoff=0)
        bar.add_cascade(label="Scenario", menu=self._scenario_menu)
        self._rebuild_scenario_menu()

    def _rebuild_scenario_menu(self) -> None:
        m = self._scenario_menu
        m.delete(0, "end")
        try:
            files = sorted(os.path.join(SCENARIO_DIR, f)
                           for f in os.listdir(SCENARIO_DIR)
                           if f.endswith(".json"))
        except OSError:
            files = []
        if files:
            for path in files:
                stem = os.path.splitext(os.path.basename(path))[0]
                m.add_command(label=stem,
                              command=lambda p=path: self._load_scenario_path(p))
        else:
            m.add_command(label="(no scenarios in tools/scenarios/)",
                          state="disabled")
        m.add_separator()
        m.add_command(label="Browse…", command=self._browse_scenario)
        m.add_command(label="Refresh list",
                      command=self._rebuild_scenario_menu)

    def _browse_scenario(self) -> None:
        path = filedialog.askopenfilename(
            title="Open scenario",
            initialdir=SCENARIO_DIR,
            filetypes=[("JSON scenarios", "*.json"), ("All files", "*.*")],
            parent=self,
        )
        if path:
            self._load_scenario_path(path)

    def _load_scenario_path(self, path: str) -> None:
        try:
            scn = load_scenario(path)
        except (OSError, ValueError, KeyError) as e:
            messagebox.showerror("Load scenario",
                                 f"Failed to load {path}:\n{e}")
            return
        # Apply ownship from scenario, then push to state.
        self.lat_var.set(scn.lat)
        self.lon_var.set(scn.lon)
        self.alt_var.set(scn.alt_m)
        self.gs_var.set(round(self._gs_kt_to_display(scn.gs_kt), 1))
        self.track_var.set(scn.track_deg)
        self.rate_var.set(scn.rate_hz)
        # Scenario can pre-bake an ownship turn (e.g. a thermalling pilot).
        self.thermalling_var.set(scn.turn_rate_deg_s != 0)
        if scn.turn_rate_deg_s != 0:
            self.turn_rate_var.set(scn.turn_rate_deg_s)
        self._push_ownship()
        # Replace traffic with scenario targets.
        self.state_obj.clear_targets()
        for t in scn.targets:
            self.state_obj.add_target(t)
        self.log_q.put_nowait(("info",
                               f"loaded scenario: {os.path.basename(path)} "
                               f"({len(scn.targets)} target"
                               f"{'s' if len(scn.targets) != 1 else ''})"))

    # ---------------- header bar ----------------

    def _build_header(self, r: int) -> None:
        # tk.Frame (not ttk) so we can reliably set a custom background on
        # all platforms — ttk theming sometimes ignores bg overrides.
        bg = self.PALETTE["header_bg"]
        bar = tk.Frame(self, bg=bg, padx=12, pady=8)
        bar.grid(row=r, column=0, sticky="ew")
        bar.columnconfigure(99, weight=1)   # spacer pushes right cluster

        def hdr_label(text, *, bold=False, dim=False, col=0, padx=(0, 4)):
            fg = (self.PALETTE["header_dim"] if dim
                  else self.PALETTE["header_fg"])
            font = ("Segoe UI", 10, "bold") if bold else ("Segoe UI", 10)
            tk.Label(bar, text=text, bg=bg, fg=fg, font=font
                     ).grid(row=0, column=col, padx=padx)

        hdr_label("FLARM bench sim", bold=True, col=0, padx=(0, 18))

        hdr_label("Port", dim=True, col=1)
        self.port_var = tk.StringVar(value="COM7")
        port_box = ttk.Combobox(bar, textvariable=self.port_var,
                                values=self._list_ports(), width=11)
        port_box.grid(row=0, column=2, padx=(0, 2))
        ttk.Button(bar, text="↻", width=3,
                   command=lambda: port_box.configure(values=self._list_ports())
                   ).grid(row=0, column=3, padx=(0, 14))

        hdr_label("Baud", dim=True, col=4)
        self.baud_var = tk.IntVar(value=19200)
        ttk.Combobox(bar, textvariable=self.baud_var,
                     values=COMMON_BAUDS, width=8
                     ).grid(row=0, column=5, padx=(0, 14))

        self.conn_btn = ttk.Button(bar, text="Connect", command=self._on_connect)
        self.conn_btn.grid(row=0, column=6, padx=(0, 10))

        # Status dot + state text — the at-a-glance "is the link up" cue.
        self.conn_dot = tk.Label(bar, text="●", bg=bg,
                                 fg=self.PALETTE["led_off"],
                                 font=("Segoe UI", 14))
        self.conn_dot.grid(row=0, column=7)
        self.conn_state = tk.StringVar(value="disconnected")
        tk.Label(bar, textvariable=self.conn_state, bg=bg,
                 fg=self.PALETTE["header_dim"], font=("Segoe UI", 10)
                 ).grid(row=0, column=8, padx=(4, 18))

        # Right cluster: pause + rate. These are run-time controls so they
        # belong next to Connect, not buried inside the Ownship panel.
        right = tk.Frame(bar, bg=bg)
        right.grid(row=0, column=99, sticky="e")
        self.paused_var = tk.BooleanVar(value=False)
        # ttk.Checkbutton renders cleanly on the light header bg.
        ttk.Checkbutton(right, text="Pause motion",
                        variable=self.paused_var,
                        command=self._push_ownship
                        ).grid(row=0, column=0, padx=(0, 14))

        ttk.Checkbutton(right, text="Thermalling",
                        variable=self.thermalling_var,
                        command=self._push_ownship
                        ).grid(row=0, column=10, padx=(0, 4))
        tk_rate = ttk.Entry(right, textvariable=self.turn_rate_var,
                            width=5, font=("Consolas", 10))
        tk_rate.grid(row=0, column=11)
        tk_rate.bind("<FocusOut>", lambda _e: self._push_ownship())
        tk_rate.bind("<Return>", lambda _e: self._push_ownship())
        # ±°/s makes the sign convention discoverable: -9 = left turn,
        # +9 = right turn. Range clamped to ±60 in _push_ownship.
        tk.Label(right, text="±°/s", bg=bg,
                 fg=self.PALETTE["header_dim"], font=("Segoe UI", 10)
                 ).grid(row=0, column=12, padx=(2, 14))

        tk.Label(right, text="Speed", bg=bg,
                 fg=self.PALETTE["header_dim"], font=("Segoe UI", 10)
                 ).grid(row=0, column=1, padx=(0, 4))
        unit_box = ttk.Combobox(right, textvariable=self.speed_unit_var,
                                values=SPEED_UNITS, width=6,
                                state="readonly")
        unit_box.grid(row=0, column=2, padx=(0, 14))
        unit_box.bind("<<ComboboxSelected>>",
                      lambda _e: self._on_unit_change())

        tk.Label(right, text="Rate", bg=bg,
                 fg=self.PALETTE["header_dim"], font=("Segoe UI", 10)
                 ).grid(row=0, column=3, padx=(0, 4))
        self.rate_var = tk.DoubleVar(value=1.0)
        rate_box = ttk.Combobox(right, textvariable=self.rate_var,
                                values=(0.5, 1.0, 2.0, 4.0), width=5)
        rate_box.grid(row=0, column=4)
        rate_box.bind("<<ComboboxSelected>>", lambda _e: self._push_ownship())
        rate_box.bind("<Return>", lambda _e: self._push_ownship())
        tk.Label(right, text="Hz", bg=bg,
                 fg=self.PALETTE["header_dim"], font=("Segoe UI", 10)
                 ).grid(row=0, column=5, padx=(2, 0))

    def _list_ports(self) -> list[str]:
        try:
            return [p.device for p in list_ports.comports()]
        except Exception:
            return []

    # ---------------- Live tab ----------------

    def _build_live_tab(self, parent: ttk.Frame) -> None:
        parent.columnconfigure(1, weight=1)
        parent.rowconfigure(0, weight=1)

        # Left column: Ownship (with promoted live readout) + status flags.
        left = ttk.Frame(parent)
        left.grid(row=0, column=0, sticky="ns", padx=(0, 10))
        self._build_ownship(left)
        self._build_status(left)

        # Right column: traffic table + inspector + buttons.
        right = ttk.Frame(parent)
        right.grid(row=0, column=1, sticky="nsew")
        right.columnconfigure(0, weight=1)
        right.rowconfigure(0, weight=1)
        self._build_traffic(right)

    def _build_ownship(self, parent: ttk.Frame) -> None:
        f = ttk.LabelFrame(parent, text="Ownship", padding=10)
        f.pack(side="top", fill="x", pady=(0, 10))
        f.columnconfigure(1, weight=1)

        self.lat_var = tk.DoubleVar(value=44.7051)
        self.lon_var = tk.DoubleVar(value=6.6163)
        self.alt_var = tk.DoubleVar(value=250.0)
        # Seed in the currently-displayed unit. State always stores knots.
        self.gs_var = tk.DoubleVar(
            value=round(self._gs_kt_to_display(45.0), 1))
        self.track_var = tk.DoubleVar(value=90.0)

        rows = (("Lat (°)", self.lat_var, None),
                ("Lon (°)", self.lon_var, None),
                ("Alt (m)", self.alt_var, None),
                (f"GS ({self.speed_unit_var.get()})", self.gs_var, "gs"),
                ("Track (°)", self.track_var, None))
        for i, (lbl, v, key) in enumerate(rows):
            label = ttk.Label(f, text=lbl)
            label.grid(row=i, column=0, sticky="w", padx=(0, 10), pady=2)
            if key == "gs":
                self._lbl_gs_ownship = label
            e = ttk.Entry(f, textvariable=v, width=12,
                          font=("Consolas", 10))
            e.grid(row=i, column=1, sticky="ew", pady=2)
            e.bind("<FocusOut>", lambda _e: self._push_ownship())
            e.bind("<Return>", lambda _e: self._push_ownship())

        # Live readout — promoted to "instrument" status. Single mono line
        # showing what the bridge is actually receiving right now.
        ttk.Separator(f, orient="horizontal"
                      ).grid(row=len(rows), column=0, columnspan=2,
                             sticky="ew", pady=(10, 6))
        tk.Label(f, text="LIVE", fg=self.PALETTE["header_dim"],
                 font=("Segoe UI", 8, "bold")
                 ).grid(row=len(rows) + 1, column=0, columnspan=2,
                        sticky="w")
        self.live_pos = tk.StringVar(value="—")
        tk.Label(f, textvariable=self.live_pos,
                 fg=self.PALETTE["readout_fg"],
                 font=("Consolas", 12, "bold"),
                 anchor="w", justify="left"
                 ).grid(row=len(rows) + 2, column=0, columnspan=2,
                        sticky="w", pady=(0, 2))

    def _build_status(self, parent: ttk.Frame) -> None:
        f = ttk.LabelFrame(parent, text="PFLAU status", padding=10)
        f.pack(side="top", fill="x", pady=(0, 10))

        self.flag_rx = tk.BooleanVar(value=True)
        self.flag_tx = tk.BooleanVar(value=True)
        self.flag_gps = tk.BooleanVar(value=True)
        self.flag_pwr = tk.BooleanVar(value=True)
        self._flag_dots: dict[str, tk.Label] = {}

        items = (("rx", "RX OK", self.flag_rx),
                 ("tx", "TX OK", self.flag_tx),
                 ("gps", "GPS lock", self.flag_gps),
                 ("pwr", "Power OK", self.flag_pwr))
        for i, (key, label, var) in enumerate(items):
            row, col = divmod(i, 2)
            cell = ttk.Frame(f)
            cell.grid(row=row, column=col, sticky="w", padx=(0, 18), pady=4)
            dot = tk.Label(cell, text="●",
                           font=("Segoe UI", 14),
                           fg=(self.PALETTE["led_ok"] if var.get()
                               else self.PALETTE["led_off"]))
            dot.pack(side="left", padx=(0, 6))
            self._flag_dots[key] = dot
            ttk.Checkbutton(cell, text=label, variable=var,
                            command=self._push_flags
                            ).pack(side="left")

    def _push_flags(self) -> None:
        self.state_obj.set_status_flags(
            rx_ok=self.flag_rx.get(),
            tx_ok=self.flag_tx.get(),
            gps_lock=self.flag_gps.get(),
            power_ok=self.flag_pwr.get())
        for key, var in (("rx", self.flag_rx), ("tx", self.flag_tx),
                         ("gps", self.flag_gps), ("pwr", self.flag_pwr)):
            self._flag_dots[key].configure(
                fg=(self.PALETTE["led_ok"] if var.get()
                    else self.PALETTE["led_off"]))

    def _push_ownship(self) -> None:
        try:
            self.state_obj.set_ownship(
                lat=float(self.lat_var.get()),
                lon=float(self.lon_var.get()),
                alt_m=float(self.alt_var.get()),
                gs_kt=self._gs_display_to_kt(float(self.gs_var.get())),
                track_deg=float(self.track_var.get()) % 360.0,
                rate_hz=max(0.1, float(self.rate_var.get())),
                motion_paused=self.paused_var.get(),
                thermalling=self.thermalling_var.get(),
                turn_rate_deg_s=max(-60.0,
                                    min(60.0, float(self.turn_rate_var.get()))))
        except (tk.TclError, ValueError):
            pass

    # ---------------- Speed-unit helpers ----------------

    def _gs_kt_to_display(self, kt: float) -> float:
        return kt_to_kmh(kt) if self.speed_unit_var.get() == "km/h" else kt

    def _gs_display_to_kt(self, val: float) -> float:
        return kmh_to_kt(val) if self.speed_unit_var.get() == "km/h" else val

    def _on_unit_change(self) -> None:
        new_unit = self.speed_unit_var.get()
        old_unit = self._current_speed_unit
        if new_unit == old_unit:
            return

        def convert(val: float) -> float:
            kt = kmh_to_kt(val) if old_unit == "km/h" else val
            return kt_to_kmh(kt) if new_unit == "km/h" else kt

        for var in (self.gs_var, self.t_gs):
            try:
                var.set(round(convert(float(var.get())), 1))
            except (ValueError, tk.TclError):
                pass

        self._lbl_gs_ownship.configure(text=f"GS ({new_unit})")
        self._lbl_gs_inspector.configure(text=f"GS ({new_unit})")
        self.tree.heading("gs_kt", text=f"GS {new_unit}")
        self._current_speed_unit = new_unit
        self._push_ownship()

    def _build_traffic(self, parent: ttk.Frame) -> None:
        f = ttk.LabelFrame(parent, text="Traffic ($PFLAA)", padding=8)
        f.grid(row=0, column=0, sticky="nsew")
        f.columnconfigure(0, weight=1)
        f.rowconfigure(0, weight=1)

        cols = ("on", "alarm", "n_m", "e_m", "v_m", "ident",
                "track", "gs_kt", "climb")
        unit = self.speed_unit_var.get()
        headings = ("On", "Alm", "N (m)", "E (m)", "V (m)", "Ident",
                    "Trk", f"GS {unit}", "Climb")
        widths = (36, 44, 70, 70, 60, 80, 50, 64, 56)
        anchors = ("center", "center", "e", "e", "e", "center",
                   "e", "e", "e")
        self.tree = ttk.Treeview(f, columns=cols, show="headings", height=12)
        for col, h, w, a in zip(cols, headings, widths, anchors):
            self.tree.heading(col, text=h)
            self.tree.column(col, width=w, anchor=a, stretch=False)
        self.tree.grid(row=0, column=0, sticky="nsew")
        sb = ttk.Scrollbar(f, orient="vertical", command=self.tree.yview)
        sb.grid(row=0, column=1, sticky="ns")
        self.tree.configure(yscrollcommand=sb.set)
        self.tree.bind("<<TreeviewSelect>>", self._on_target_select)

        # Alarm-level row tinting — instantly readable severity.
        self.tree.tag_configure("alarm0")
        self.tree.tag_configure("alarm1", background=self.PALETTE["alarm1_bg"])
        self.tree.tag_configure("alarm2", background=self.PALETTE["alarm2_bg"])
        self.tree.tag_configure("alarm3", background=self.PALETTE["alarm3_bg"])

        # Right-side inspector: vertical property panel + buttons. Property
        # form pattern (label-on-left, value-on-right) reads top-to-bottom
        # and doesn't fight the table for horizontal space.
        inspector = ttk.Frame(f, padding=(14, 0, 0, 0))
        inspector.grid(row=0, column=2, rowspan=2, sticky="ns")
        inspector.columnconfigure(1, weight=1)
        tk.Label(inspector, text="INSPECTOR",
                 fg=self.PALETTE["header_dim"],
                 font=("Segoe UI", 8, "bold")
                 ).grid(row=0, column=0, columnspan=2,
                        sticky="w", pady=(0, 8))

        self.t_alarm = tk.IntVar(value=0)
        self.t_n = tk.DoubleVar(value=200.0)
        self.t_e = tk.DoubleVar(value=150.0)
        self.t_v = tk.DoubleVar(value=20.0)
        self.t_ident = tk.StringVar(value="AABBCC")
        self.t_track = tk.DoubleVar(value=90.0)
        # Default 50 kt → render in current display unit.
        self.t_gs = tk.DoubleVar(value=round(self._gs_kt_to_display(50.0), 1))
        self.t_climb = tk.DoubleVar(value=0.0)
        # Per-target signed turn rate. 0 = straight, +ve = right turn.
        self.t_turn = tk.DoubleVar(value=0.0)
        self.t_enabled = tk.BooleanVar(value=True)

        fields = (("Alarm", self.t_alarm, 8, None),
                  ("Rel N (m)", self.t_n, 12, None),
                  ("Rel E (m)", self.t_e, 12, None),
                  ("Rel V (m)", self.t_v, 12, None),
                  ("Ident", self.t_ident, 12, None),
                  ("Track (°)", self.t_track, 8, None),
                  (f"GS ({unit})", self.t_gs, 8, "gs"),
                  ("Climb m/s", self.t_climb, 8, None),
                  ("Turn ±°/s", self.t_turn, 8, None))
        for i, (lbl, var, w, key) in enumerate(fields):
            label = ttk.Label(inspector, text=lbl)
            label.grid(row=i + 1, column=0, sticky="w", padx=(0, 10), pady=2)
            if key == "gs":
                self._lbl_gs_inspector = label
            ttk.Entry(inspector, textvariable=var, width=w,
                      font=("Consolas", 10)
                      ).grid(row=i + 1, column=1, sticky="ew", pady=2)
        ttk.Checkbutton(inspector, text="Enabled", variable=self.t_enabled
                        ).grid(row=len(fields) + 1, column=0, columnspan=2,
                               sticky="w", pady=(10, 4))

        ttk.Separator(inspector, orient="horizontal"
                      ).grid(row=len(fields) + 2, column=0, columnspan=2,
                             sticky="ew", pady=10)

        btn_grid = ttk.Frame(inspector)
        btn_grid.grid(row=len(fields) + 3, column=0, columnspan=2,
                      sticky="ew")
        btn_grid.columnconfigure(0, weight=1)
        btn_grid.columnconfigure(1, weight=1)
        ttk.Button(btn_grid, text="Add",
                   command=self._on_target_add
                   ).grid(row=0, column=0, sticky="ew", padx=(0, 2), pady=2)
        ttk.Button(btn_grid, text="Update",
                   command=self._on_target_update
                   ).grid(row=0, column=1, sticky="ew", padx=(2, 0), pady=2)
        ttk.Button(btn_grid, text="Delete",
                   command=self._on_target_delete
                   ).grid(row=1, column=0, sticky="ew", padx=(0, 2), pady=2)
        ttk.Button(btn_grid, text="Random",
                   command=self._on_target_random
                   ).grid(row=1, column=1, sticky="ew", padx=(2, 0), pady=2)
        ttk.Button(btn_grid, text="Clear all",
                   command=self._on_target_clear
                   ).grid(row=2, column=0, columnspan=2,
                          sticky="ew", pady=(2, 0))

    def _read_target_form(self) -> Target:
        return Target(
            enabled=self.t_enabled.get(),
            alarm_level=int(self.t_alarm.get()),
            rel_n_m=float(self.t_n.get()),
            rel_e_m=float(self.t_e.get()),
            rel_v_m=float(self.t_v.get()),
            id_type=1,
            ident=self.t_ident.get().strip().upper() or "AABBCC",
            track_deg=float(self.t_track.get()),
            gs_kt=self._gs_display_to_kt(float(self.t_gs.get())),
            climb_mps=float(self.t_climb.get()),
            aircraft_type=1,
            turn_rate_deg_s=max(-60.0, min(60.0, float(self.t_turn.get()))),
        )

    def _on_target_add(self) -> None:
        try:
            self.state_obj.add_target(self._read_target_form())
        except (ValueError, tk.TclError) as e:
            messagebox.showerror("Add target", str(e))

    def _on_target_update(self) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        idx = self.tree.index(sel[0])
        try:
            self.state_obj.update_target(idx, self._read_target_form())
        except (ValueError, tk.TclError) as e:
            messagebox.showerror("Update target", str(e))

    def _on_target_delete(self) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        idx = self.tree.index(sel[0])
        self.state_obj.remove_target(idx)

    def _on_target_clear(self) -> None:
        self.state_obj.clear_targets()

    def _on_target_random(self) -> None:
        ang = random.uniform(0, 360)
        dist = random.uniform(500, 5000)
        rel_n = dist * math.cos(math.radians(ang))
        rel_e = dist * math.sin(math.radians(ang))
        rel_v = random.uniform(-200, 200)
        used = {t.ident for t in self.state_obj.snapshot().targets}
        for _ in range(32):
            ident = f"{random.randint(0, 0xFFFFFF):06X}"
            if ident not in used:
                break
        self.state_obj.add_target(Target(
            enabled=True, alarm_level=0,
            rel_n_m=rel_n, rel_e_m=rel_e, rel_v_m=rel_v,
            id_type=1, ident=ident,
            track_deg=random.uniform(0, 360),
            gs_kt=random.uniform(40, 130),
            climb_mps=random.uniform(-2, 4),
        ))

    def _on_target_select(self, _ev=None) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        idx = self.tree.index(sel[0])
        snap = self.state_obj.snapshot()
        if not (0 <= idx < len(snap.targets)):
            return
        t = snap.targets[idx]
        self.t_alarm.set(t.alarm_level)
        self.t_n.set(round(t.rel_n_m, 1))
        self.t_e.set(round(t.rel_e_m, 1))
        self.t_v.set(round(t.rel_v_m, 1))
        self.t_ident.set(t.ident)
        self.t_track.set(round(t.track_deg, 1))
        self.t_gs.set(round(self._gs_kt_to_display(t.gs_kt), 1))
        self.t_climb.set(round(t.climb_mps, 2))
        self.t_turn.set(round(t.turn_rate_deg_s, 1))
        self.t_enabled.set(t.enabled)

    # ---------------- Config tab ----------------

    def _build_config_tab(self, parent: ttk.Frame) -> None:
        # Keystore on the left (the bigger surface), task on the right.
        # 2:1 weight gives the keystore room to breathe — its 40 rows
        # benefit far more from height than the task's typical 3-5 WPs.
        parent.columnconfigure(0, weight=2)
        parent.columnconfigure(1, weight=1)
        parent.rowconfigure(0, weight=1)

        ks = ttk.LabelFrame(parent,
                            text="PFLAC keystore  ·  double-click a row to edit",
                            padding=10)
        ks.grid(row=0, column=0, sticky="nsew", padx=(0, 10))
        ks.columnconfigure(0, weight=1)
        ks.rowconfigure(0, weight=1)

        cols = ("key", "value")
        self.kv = ttk.Treeview(ks, columns=cols, show="headings", height=14)
        self.kv.heading("key", text="Key")
        self.kv.heading("value", text="Value")
        self.kv.column("key", width=160, anchor="w")
        self.kv.column("value", width=320, anchor="w")
        self.kv.grid(row=0, column=0, sticky="nsew")
        sb = ttk.Scrollbar(ks, orient="vertical", command=self.kv.yview)
        sb.grid(row=0, column=1, sticky="ns")
        self.kv.configure(yscrollcommand=sb.set)
        self.kv.bind("<Double-1>", self._on_keystore_edit)
        ttk.Button(ks, text="Reset keystore",
                   command=self._on_keystore_reset
                   ).grid(row=1, column=0, sticky="w", pady=(10, 0))

        task = ttk.LabelFrame(parent,
                              text="Declared task  ·  PFLAC,S,NEWTASK + ADDWP",
                              padding=10)
        task.grid(row=0, column=1, sticky="nsew")
        task.columnconfigure(0, weight=1)
        task.rowconfigure(1, weight=1)

        self.task_label = tk.StringVar(value="(none)")
        tk.Label(task, textvariable=self.task_label,
                 fg=self.PALETTE["readout_fg"],
                 font=("Segoe UI", 10, "bold"),
                 anchor="w"
                 ).grid(row=0, column=0, sticky="ew", pady=(0, 8))
        self.task_list = tk.Listbox(task, height=12, font=("Consolas", 10),
                                    activestyle="none", borderwidth=0,
                                    highlightthickness=1,
                                    highlightbackground="#cfd6dd")
        self.task_list.grid(row=1, column=0, sticky="nsew")
        ttk.Button(task, text="Clear task", command=self._on_task_clear
                   ).grid(row=2, column=0, sticky="w", pady=(10, 0))

    def _refresh_keystore_view(self) -> None:
        items = self.state_obj.keystore_items()
        existing = {self.kv.item(iid, "values")[0]: iid
                    for iid in self.kv.get_children("")}
        seen = set()
        for k, v in items:
            seen.add(k)
            if k in existing:
                self.kv.item(existing[k], values=(k, v))
            else:
                self.kv.insert("", "end", values=(k, v))
        for k, iid in existing.items():
            if k not in seen:
                self.kv.delete(iid)
        self._last_keystore_ver = self.state_obj.keystore_version()

    def _on_keystore_edit(self, _ev) -> None:
        sel = self.kv.selection()
        if not sel:
            return
        k, v = self.kv.item(sel[0], "values")
        new = simpledialog.askstring(
            "Edit PFLAC value", f"{k} =", initialvalue=v, parent=self)
        if new is None:
            return
        self.state_obj.write_keystore(k, new)
        self._refresh_keystore_view()

    def _on_keystore_reset(self) -> None:
        self.state_obj.reset_keystore()
        self._refresh_keystore_view()

    def _on_task_clear(self) -> None:
        self.state_obj.task_clear()

    def _refresh_task_view(self) -> None:
        name, wps = self.state_obj.task_snapshot()
        self.task_label.set(f"Task: {name or '(none)'}   ·   {len(wps)} WP")
        self.task_list.delete(0, tk.END)
        for i, wp in enumerate(wps):
            self.task_list.insert(tk.END,
                                  f"{i + 1:>2}.  {wp.name}    {wp.lat}  {wp.lon}")
        self._last_task_ver = self.state_obj.task_version()

    # ---------------- Log ----------------

    def _build_log(self, parent: ttk.LabelFrame) -> None:
        parent.columnconfigure(0, weight=1)
        parent.rowconfigure(0, weight=1)
        self.log = tk.Text(parent, height=10, font=("Consolas", 9),
                           wrap="none", borderwidth=0,
                           background=self.PALETTE["log_bg"])
        self.log.grid(row=0, column=0, sticky="nsew")
        sb = ttk.Scrollbar(parent, orient="vertical", command=self.log.yview)
        sb.grid(row=0, column=1, sticky="ns")
        self.log.configure(yscrollcommand=sb.set, state="disabled")
        self.log.tag_configure("tx", foreground=self.PALETTE["tx"])
        self.log.tag_configure("rx", foreground=self.PALETTE["rx"])
        self.log.tag_configure("info", foreground=self.PALETTE["info"])
        self.log.tag_configure("err", foreground=self.PALETTE["err"])

    def _append_log(self, kind: str, text: str) -> None:
        self.log.configure(state="normal")
        prefix = {"tx": "→ ", "rx": "← ",
                  "info": "i ", "err": "! "}.get(kind, "  ")
        self.log.insert(tk.END, prefix + text + "\n", kind)
        lines = int(self.log.index("end-1c").split(".")[0])
        if lines > 400:
            # Tk text.delete(start, end) is half-open: deletes lines
            # [start, end). To keep last 400 of N, drop lines 1..(N-400).
            self.log.delete("1.0", f"{lines - 400 + 1}.0")
        self.log.see(tk.END)
        self.log.configure(state="disabled")

    # ---------------- Connect / lifecycle / polling ----------------

    def _on_connect(self) -> None:
        if self.worker is not None and self.worker.is_alive():
            self.worker.stop()
            self.worker.join(timeout=1.5)
            self.worker = None
            self._set_link_state("disconnected")
            return
        port = self.port_var.get().strip()
        if not port:
            messagebox.showerror("Connect", "Pick a serial port first.")
            return
        baud = int(self.baud_var.get())
        self._push_ownship()
        self._push_flags()
        self.worker = SerialWorker(port, baud, self.state_obj, self.log_q)
        self.worker.start()
        # Show yellow "connecting…" until the worker confirms it stayed
        # alive past serial.open(). 200 ms covers the typical CDC enumerate
        # latency on Windows; if the port can't open, run() returns sooner
        # than that and is_alive() comes back False.
        self._pending_port, self._pending_baud = port, baud
        self._set_link_state("connecting")
        self.after(220, self._verify_link)

    def _verify_link(self) -> None:
        if self.worker is None:
            return
        if self.worker.is_alive():
            self._set_link_state("connected",
                                 port=self._pending_port,
                                 baud=self._pending_baud)
        else:
            self.worker = None
            self._set_link_state("error")

    def _set_link_state(self, kind: str, *, port: str = "",
                        baud: int = 0) -> None:
        # kind ∈ {"disconnected", "connecting", "connected", "error"}
        if kind == "connected":
            self.conn_btn.configure(text="Disconnect")
            self.conn_state.set(f"{port} @ {baud}")
            self.conn_dot.configure(fg=self.PALETTE["led_ok"])
        elif kind == "connecting":
            self.conn_btn.configure(text="Disconnect")
            self.conn_state.set("connecting…")
            self.conn_dot.configure(fg=self.PALETTE["led_warn"])
        elif kind == "error":
            self.conn_btn.configure(text="Connect")
            self.conn_state.set("open failed")
            self.conn_dot.configure(fg=self.PALETTE["led_err"])
        else:  # disconnected
            self.conn_btn.configure(text="Connect")
            self.conn_state.set("disconnected")
            self.conn_dot.configure(fg=self.PALETTE["led_off"])

    def _poll_log(self) -> None:
        drained = 0
        while drained < 200:
            try:
                kind, text = self.log_q.get_nowait()
            except queue.Empty:
                break
            self._append_log(kind, text)
            drained += 1
        # If the worker died (e.g. cable yanked, port closed), reflect that
        # in the header so the user doesn't sit there wondering why nothing
        # is moving on the bridge.
        if (self.worker is not None
                and not self.worker.is_alive()
                and self.conn_btn.cget("text") == "Disconnect"):
            self.worker = None
            self._set_link_state("error")
        self.after(100, self._poll_log)

    def _poll_views(self) -> None:
        snap = self.state_obj.snapshot()
        unit = self.speed_unit_var.get()
        self.live_pos.set(
            f"{snap.lat:+10.5f}°  {snap.lon:+10.5f}°    "
            f"{self._gs_kt_to_display(snap.gs_kt):>6.1f} {unit}  "
            f"{snap.track_deg:>5.1f}°")

        existing = list(self.tree.get_children(""))
        if len(existing) != len(snap.targets):
            for iid in existing:
                self.tree.delete(iid)
            existing = []
        for i, t in enumerate(snap.targets):
            row = ("●" if t.enabled else "·",
                   t.alarm_level,
                   f"{t.rel_n_m:.0f}",
                   f"{t.rel_e_m:.0f}",
                   f"{t.rel_v_m:.0f}",
                   t.ident,
                   f"{t.track_deg:.0f}",
                   f"{self._gs_kt_to_display(t.gs_kt):.0f}",
                   f"{t.climb_mps:.1f}")
            tag = (f"alarm{max(0, min(3, t.alarm_level))}",)
            if i < len(existing):
                self.tree.item(existing[i], values=row, tags=tag)
            else:
                self.tree.insert("", "end", values=row, tags=tag)

        # Keystore + task only change on PFLAC writes / explicit clears,
        # so skip the full Treeview/Listbox rebuild unless a version bump
        # signals a real change.
        ks_ver = self.state_obj.keystore_version()
        if ks_ver != self._last_keystore_ver:
            self._refresh_keystore_view()
            self._last_keystore_ver = ks_ver
        tk_ver = self.state_obj.task_version()
        if tk_ver != self._last_task_ver:
            self._refresh_task_view()
            self._last_task_ver = tk_ver
        self.after(250, self._poll_views)

    def _on_close(self) -> None:
        if self.worker is not None and self.worker.is_alive():
            self.worker.stop()
            self.worker.join(timeout=1.5)
        self.destroy()


def main() -> int:
    app = App()
    app.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
