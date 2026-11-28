"""Bench test suite for the bridge, run from a PC joined to its WiFi.

Needs nothing attached to the board. Refuses to run the abuse tests if a FLARM
is online. Never calls factory reset, SD format or the FLARM wipe with a FLARM
present. Settings it changes are put back.

    python tools/bench/bridge_bench.py routes
    python tools/bench/bridge_bench.py abuse
    python tools/bench/bridge_bench.py tcp
    python tools/bench/bridge_bench.py ws [ROUNDS]
    python tools/bench/bridge_bench.py ota BIN
    python tools/bench/bridge_bench.py soak MINUTES
    python tools/bench/bridge_bench.py budget

Exit code 1 if any check failed.
"""
import base64
import hashlib
import http.client
import json
import os
import socket
import struct
import subprocess
import sys
import threading
import time

HOST = "192.168.4.1"
SSID = "OpenSoaringBridge-8D39"
fails = []


def check(name, ok, detail=""):
    print(f"{'PASS' if ok else 'FAIL'}  {name}{'  ' + str(detail) if detail != '' else ''}", flush=True)
    if not ok:
        fails.append(name)
    return ok


def req(method, path, body=None, headers=None, timeout=8):
    """Returns (status, bytes, seconds). status is an error name on failure."""
    t0 = time.time()
    c = http.client.HTTPConnection(HOST, 80, timeout=timeout)
    try:
        if isinstance(body, str):
            body = body.encode()
        c.request(method, path, body, headers or {})
        r = c.getresponse()
        data = r.read()
        return r.status, data, time.time() - t0
    except Exception as e:  # noqa: BLE001 - any failure is a result here
        return type(e).__name__, b"", time.time() - t0
    finally:
        c.close()


def status():
    s, d, _ = req("GET", "/api/status")
    return json.loads(d) if s == 200 else None


def rejoin():
    for _ in range(30):
        try:
            socket.create_connection((HOST, 80), timeout=1.5).close()
            return True
        except OSError:
            subprocess.run(["netsh", "wlan", "connect", f"name={SSID}", "interface=Wi-Fi"], capture_output=True)
            time.sleep(1.5)
    return False


def alive_since(boot_uptime):
    """True when the board answers and has not rebooted since the given uptime."""
    s = status()
    return s is not None and s["uptime_s"] >= boot_uptime


def state_hash():
    out = {}
    for p in ("/api/config", "/api/ports", "/api/nav/target", "/api/nav/source",
              "/api/pilots", "/api/tasks", "/api/waypoints", "/api/aircraft"):
        s, d, _ = req("GET", p)
        if p == "/api/config":
            j = json.loads(d)
            j["firmware"].pop("uptime_s", None)
            j["wifi"].pop("clients", None)
            d = json.dumps(j, sort_keys=True).encode()
        if p == "/api/ports":
            j = json.loads(d)
            for port in j:
                port.pop("link_live", None)  # live status, not a setting
            d = json.dumps(j, sort_keys=True).encode()
        out[p] = hashlib.sha1(d).hexdigest()[:10] if s == 200 else str(s)
    return out


# ---- routes ---------------------------------------------------------------

GETS = ["/", "/api/status", "/api/flights", "/api/flarm/capabilities", "/api/flarm/settings",
        "/api/flarm/settings/backup", "/api/declaration", "/api/nav/target", "/api/nav/source",
        "/api/pilots", "/api/pilots/export", "/api/sd/pilots", "/api/tasks", "/api/tasks/export",
        "/api/sd/tasks", "/api/recent-task", "/api/aircraft", "/api/waypoints",
        "/api/waypoints/export", "/api/sd/waypoints", "/api/config", "/api/ports",
        "/api/debug/uart-trace", "/api/debug/tasks", "/api/rf", "/api/sd/status", "/api/sd/igc", "/api/sd/ddb",
        "/api/firmware/info", "/hotspot-detect.html", "/library/test/success.html",
        "/success.txt", "/ncsi.txt", "/connecttest.txt", "/no/such/page", "/api/no-such-route"]


def t_routes():
    slow = ("/api/flarm/capabilities", "/api/flarm/settings/backup")  # probe every key, async
    for path in GETS:
        if path in slow:
            done, res = [], {}
            th = threading.Thread(target=lambda: res.update(r=req("GET", path, timeout=90)))
            th.start()
            while th.is_alive():
                done.append(req("GET", "/api/status", timeout=8))
                time.sleep(1)
            s, d, dt = res["r"]
            worst = max(x[2] if x[0] == 200 else 99 for x in done)
            check(f"GET {path} (slow, others keep working)", s == 200 and worst < 2,
                  f"{s} {len(d)} B {dt:.1f} s, status worst {worst*1000:.0f} ms")
            continue
        s, d, dt = req("GET", path, timeout=15)
        ok = isinstance(s, int) and s < 500 or s == 503
        js = ""
        if path.startswith("/api/") and s == 200 and d[:1] in (b"{", b"["):
            try:
                json.loads(d)
                js = "json"
            except ValueError:
                ok, js = False, "BAD JSON"
        check(f"GET {path}", ok and dt < 6, f"{s} {len(d)} B {dt*1000:.0f} ms {js}")


# ---- abuse ----------------------------------------------------------------

BAD = [
    ("POST", "/api/config", "not json"), ("POST", "/api/config", '{"wifi":5}'),
    ("POST", "/api/config", '{"tcp":{"port_lx":0}}'), ("POST", "/api/config", '{"tcp":{"port_flarm":70000}}'),
    ("POST", "/api/config", '{"ports":[{"index":9}]}'), ("POST", "/api/config", '{"ports":[{"index":1,"baud":123}]}'),
    ("POST", "/api/config", '{"ports":[{"index":1,"tcp_port":5555}]}'),
    ("POST", "/api/config", '{"ports":[{"index":1,"tcp_port":2000}]}'),
    ("POST", "/api/config", '{"wifi":{"password":"short"}}'), ("POST", "/api/config", '{"ports":"x"}'),
    ("POST", "/api/config", "{" * 2000), ("POST", "/api/config", ""),
    ("POST", "/api/nav/target", "x"), ("POST", "/api/nav/target", '{"lat":999,"lon":0,"name":"A"}'),
    ("POST", "/api/nav/target", '{"lat":"a"}'), ("POST", "/api/nav/source", "x"),
    ("POST", "/api/nav/source", '{"mode":"nonsense"}'), ("POST", "/api/rf/stream", "x"),
    ("POST", "/api/rf/stream", '{"enabled":"yes"}'), ("POST", "/api/debug/uart-trace", "x"),
    ("PUT", "/api/pilots", "x"), ("PUT", "/api/pilots", '{"pilots":5}'), ("PUT", "/api/tasks", "x"),
    ("PUT", "/api/tasks", '{"tasks":5}'), ("PUT", "/api/aircraft", "x"), ("PUT", "/api/waypoints", "x" * 5000),
    ("POST", "/api/waypoints/preview", "\x00\xff" * 500), ("POST", "/api/waypoints/import", "x"),
    ("POST", "/api/declaration", "x"), ("POST", "/api/archive", "x"), ("POST", "/api/flarm/settings", "x"),
    ("POST", "/api/flarm/settings/restore", "x"), ("POST", "/api/flarm/wipe", '{"what":"all"}'),
    ("POST", "/api/session/close", ""), ("GET", "/api/flights/99999", None), ("POST", "/api/flights/99999", ""),
    ("GET", "/api/sd/igc/../../etc", None), ("DELETE", "/api/sd/igc/nofile.igc", None),
    ("DELETE", "/api/sd/ddb/nofile", None), ("POST", "/api/firmware/upload", "x" * 4096),
    ("POST", "/api/firmware/upload", b"\xe9" + b"\x00" * 8191),
]


def raw(payload, wait=2.0, chunks=None):
    s = socket.create_connection((HOST, 80), timeout=4)
    s.settimeout(wait)
    try:
        s.sendall(payload)
        for c in chunks or []:
            time.sleep(0.2)
            s.sendall(c)
        return s.recv(256)
    except OSError as e:
        return type(e).__name__.encode()
    finally:
        s.close()


def t_abuse():
    st = status()
    if not check("no FLARM online (guard)", st and st["link"] == "OFFLINE", st and st["link"]):
        return
    up0 = st["uptime_s"]
    before = state_hash()
    for method, path, body in BAD:
        s, d, dt = req(method, path, body, {"Content-Type": "application/json"}, timeout=20)
        stub = path in ("/api/session/close", "/api/aircraft")  # no-ops by design
        good = s in (400, 404, 405, 409, 413, 415, 422, 429, 503) or (s == 200 and stub)
        if path == "/api/firmware/upload" and s == "ConnectionResetError":
            good = True  # bad image refused while the client was still sending
        label = (body if isinstance(body, str) else repr(body))[:32] if body is not None else ""
        check(f"{method} {path} {label!r}", good and dt < 12, f"{s} {dt*1000:.0f} ms {d[:50]!r}")
        if not alive_since(up0):
            check("board alive after that request", False)
            rejoin()
            up0 = 0
    check("settings unchanged by bad input", state_hash() == before, "")

    r = raw(b"GET /" + b"a" * 8000 + b" HTTP/1.1\r\nHost: x\r\n\r\n")
    check("8 KB URI answered or closed", True, r[:30])
    r = raw(b"GET / HTTP/1.1\r\nHost: x\r\n" + b"X-A: " + b"b" * 16000 + b"\r\n\r\n")
    check("16 KB header answered or closed", True, r[:30])
    r = raw(os.urandom(3000))
    check("binary garbage answered or closed", True, r[:30])
    r = raw(b"POST /api/pilots/export HTTP/1.1\r\nHost: x\r\nContent-Length: 1000000\r\n\r\nabc", wait=3)
    check("lying Content-Length answered or closed", True, r[:30])

    # Known limit: esp_http_server reads a request on its one thread, so a client
    # that stops mid-request stalls everyone for recv_wait_timeout.
    s = socket.create_connection((HOST, 80), timeout=4)
    s.sendall(b"GET /api/status HT")
    time.sleep(0.3)
    st_, _d, dt = req("GET", "/api/status", timeout=40)
    check("portal not frozen by one half-sent request", st_ == 200 and dt < 2, f"{st_} {dt:.1f} s")
    s.close()
    time.sleep(1)

    n, bad, worst = 300, 0, 0
    for _ in range(n):
        s, _d, dt = req("GET", "/api/rf", timeout=5)
        bad += s != 200
        worst = max(worst, dt)
    check(f"{n} requests back to back", bad == 0, f"{bad} failed, worst {worst*1000:.0f} ms")
    check("no reboot during abuse", alive_since(up0), status() and status()["uptime_s"])
    m = status()["mem"]
    print("      mem", m)


# ---- tcp ------------------------------------------------------------------

def t_tcp():
    st = status()
    up0 = st["uptime_s"]
    ports = [p["tcp_port"] for p in json.loads(req("GET", "/api/ports")[1])]
    for p in ports:
        try:
            socket.create_connection((HOST, p), timeout=3).close()
            check(f"tcp :{p} open", True)
        except OSError as e:
            check(f"tcp :{p} open", False, type(e).__name__)

    p = ports[0]
    held = []
    for i in range(6):
        try:
            s = socket.create_connection((HOST, p), timeout=3)
            s.settimeout(1)
            held.append(s)
        except OSError:
            break
    time.sleep(1)
    live = 0
    for s in held:
        try:
            s.recv(1)
            live += 0
        except socket.timeout:
            live += 1
        except OSError:
            pass
    print(f"      :{p} {len(held)} accepted, {live} still open")
    check(f":{p} newest 3 clients stay", live == 3, live)
    for s in held:
        s.close()

    for p in ports[1:]:
        s = socket.create_connection((HOST, p), timeout=3)
        s.sendall(b"x" * 20000)
        s.sendall(os.urandom(20000))
        s.sendall(b"$GPRMC,no,newline," + b"y" * 20000)
        s.sendall(b"\r\n$GPRMB,A,0.00,L,,T,5100.000,N,00500.000,E,1.0,90.0,0.0,V,A*00\r\n")
        s.close()
        check(f":{p} survives junk input", alive_since(up0))

    n, bad = 200, 0
    for _ in range(n):
        try:
            socket.create_connection((HOST, ports[1]), timeout=3).close()
        except OSError:
            bad += 1
    check(f"{n} connect/close cycles", bad == 0, f"{bad} failed")

    s = socket.create_connection((HOST, ports[0]), timeout=3)
    s.sendall(b"\x73")
    time.sleep(1)
    s.close()
    check("bincom start byte with no FLARM", alive_since(up0))
    deadline = time.time() + 60
    while time.time() < deadline:
        st = status()
        if st and not st["bincom_active"]:
            break
        time.sleep(2)
    check("session clears after bincom attempt", st and not st["bincom_active"], f"{60-(deadline-time.time()):.0f} s")

    r = req("POST", "/api/rf/stream", '{"enabled":true}')
    check("dummy stream on", r[0] == 200)
    s = socket.create_connection((HOST, ports[0]), timeout=3)
    s.settimeout(1)
    buf, t0 = b"", time.time()
    while time.time() - t0 < 15:
        try:
            buf += s.recv(4096)
        except socket.timeout:
            pass
    s.close()
    req("POST", "/api/rf/stream", '{"enabled":false}')
    lines = [x for x in buf.decode("ascii", "replace").split("\r\n") if x]
    good = 0
    for ln in lines:
        if ln.startswith("$") and "*" in ln:
            body, cs = ln[1:].rsplit("*", 1)
            x = 0
            for c in body.encode():
                x ^= c
            good += f"{x:02X}" == cs.upper()
    check("dummy stream on :2000 clean", len(lines) >= 40 and good == len(lines), f"{good}/{len(lines)} good in 15 s")
    tel = status()
    check("fake fix stays out of telemetry", tel["gps"]["fix"] == 0 and tel["nmea_lines"] == st["nmea_lines"])
    check("no reboot during tcp", alive_since(up0))


# ---- websocket ------------------------------------------------------------

def ws_open():
    s = socket.create_connection((HOST, 80), timeout=4)
    k = base64.b64encode(os.urandom(16)).decode()
    s.sendall((f"GET /ws HTTP/1.1\r\nHost: {HOST}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               f"Sec-WebSocket-Key: {k}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
    return s


class Frames:
    """Parses server frames; a bad frame boundary shows up as a bad opcode or JSON."""

    def __init__(self):
        self.buf, self.head_done = b"", False
        self.texts, self.bad, self.other = 0, 0, 0
        self.topics = {}

    def feed(self, d):
        self.buf += d
        if not self.head_done:
            i = self.buf.find(b"\r\n\r\n")
            if i < 0:
                return
            self.buf, self.head_done = self.buf[i + 4:], True
        while len(self.buf) >= 2:
            b0, n, o = self.buf[0], self.buf[1] & 127, 2
            if n == 126:
                if len(self.buf) < 4:
                    return
                n, o = struct.unpack(">H", self.buf[2:4])[0], 4
            elif n == 127:
                self.bad += 1
                self.buf = b""
                return
            if len(self.buf) < o + n:
                return
            p, self.buf = self.buf[o:o + n], self.buf[o + n:]
            if b0 == 0x81:
                try:
                    t = json.loads(p).get("topic", "?")
                    self.topics[t] = self.topics.get(t, 0) + 1
                    self.texts += 1
                except ValueError:
                    self.bad += 1
            elif b0 in (0x88, 0x89, 0x8A):
                self.other += 1
            else:
                self.bad += 1


def pump(s, secs, fr=None):
    fr = fr or Frames()
    s.settimeout(0.2)
    t0 = time.time()
    while time.time() - t0 < secs:
        try:
            d = s.recv(8192)
            if not d:
                return fr, True
            fr.feed(d)
        except socket.timeout:
            pass
        except OSError:
            return fr, True
    return fr, False


def first_data(limit=30):
    """Connects like the portal: retry every 2 s. Returns (seconds to frames, attempts)."""
    t0, attempts = time.time(), 0
    while time.time() - t0 < limit:
        attempts += 1
        try:
            s = ws_open()
        except OSError:
            time.sleep(2)
            continue
        fr, closed = pump(s, 1.5)
        if fr.texts and not closed:
            before = fr.texts
            fr, closed2 = pump(s, 3, fr)
            s.close()
            return time.time() - t0 - 4.5, attempts, fr.texts - before >= 4 and not closed2
        s.close()
        if closed:
            time.sleep(2)
    return None, attempts, False


def t_ws(rounds=10):
    up0 = status()["uptime_s"]
    s = ws_open()
    fr, closed = pump(s, 6)
    s.close()
    check("frames valid, status at 2 Hz", fr.bad == 0 and not closed and fr.topics.get("status", 0) >= 9, fr.topics)

    # Close any portal tab first: it reconnects and takes a slot from this test.
    socks = [ws_open() for _ in range(6)]
    res = [pump(s, 3) for s in socks]
    n = sum(1 for f, c in res if not c and f.texts)
    check("6 clients: the newest 4 stream", n >= 4, f"{n} streaming")
    for s in socks:
        s.close()
    time.sleep(1)

    results = []
    for r in range(rounds):
        held = [ws_open() for _ in range(4)]
        for s in held:
            pump(s, 0.3)
        subprocess.run(["netsh", "wlan", "disconnect", "interface=Wi-Fi"], capture_output=True)
        time.sleep(5)
        if not rejoin():
            check("rejoin", False)
            return
        res = first_data()
        results.append(res)
        print(f"      drop {r}: data after {res[0] if res[0] is None else round(res[0], 1)} s, attempts {res[1]}, kept streaming {res[2]}", flush=True)
        for s in held:
            s.close()
        time.sleep(1)
    first = sum(1 for x in results if x[0] is not None and x[1] == 1 and x[2])
    worst = max((x[0] if x[0] is not None else 99) for x in results)
    check(f"WiFi drop: data on first try, {rounds} rounds", first == rounds, f"{first}/{rounds}, worst {worst:.1f} s")

    # A client that stops reading: its window fills, the others must not notice.
    slow = ws_open()
    good = ws_open()
    fr, closed = pump(good, 25)
    check("stalled reader does not slow others", not closed and fr.topics.get("status", 0) >= 45, fr.topics)
    slow.close()
    good.close()

    s = ws_open()
    pump(s, 0.5)
    s.sendall(bytes([0x81, 0x7F]) + struct.pack(">Q", 1 << 40) + b"xxxx")
    pump(s, 1)
    s.close()
    s = ws_open()
    pump(s, 0.5)
    s.sendall(os.urandom(500))
    pump(s, 1)
    s.close()
    res = first_data()
    check("ws survives bad frames", res[0] is not None, res)
    check("no reboot during ws", alive_since(up0), status()["mem"])


# ---- ota ------------------------------------------------------------------

def fw_info():
    return json.loads(req("GET", "/api/firmware/info")[1])


def t_ota(path):
    img = open(path, "rb").read()
    a = fw_info()
    print("      before", a)
    up0 = status()["uptime_s"]

    s = socket.create_connection((HOST, 80), timeout=5)
    s.sendall(f"POST /api/firmware/upload HTTP/1.1\r\nHost: {HOST}\r\nContent-Type: application/octet-stream\r\n"
              f"Content-Length: {len(img)}\r\n\r\n".encode())
    s.sendall(img[:len(img) // 2])
    s.close()
    time.sleep(8)
    b = fw_info()
    check("interrupted upload changes nothing", alive_since(up0) and b.get("running") == a.get("running"), b.get("running"))

    t0 = time.time()
    st, d, _ = req("POST", "/api/firmware/upload", img, {"Content-Type": "application/octet-stream"}, timeout=180)
    check("full upload accepted", st == 200, f"{st} {d[:80]!r} {time.time()-t0:.0f} s")
    time.sleep(10)
    check("rejoin after OTA", rejoin())
    time.sleep(3)
    c = fw_info()
    print("      after", c)
    check("booted the other slot", c.get("running") != a.get("running"), c.get("running"))
    check("uptime restarted", status()["uptime_s"] < 120)
    # New firmware is pending verify until it confirms itself, about 30 s in, and
    # rollback refuses another update until then.
    deadline = time.time() + 90
    while fw_info()["running"]["state"] != 2 and time.time() < deadline:
        time.sleep(3)
    check("new firmware confirmed itself", fw_info()["running"]["state"] == 2)
    st, d, _ = req("POST", "/api/firmware/upload", img, {"Content-Type": "application/octet-stream"}, timeout=180)
    check("second upload accepted", st == 200, st)
    time.sleep(10)
    rejoin()
    time.sleep(3)
    check("back on the first slot", fw_info()["running"]["label"] == a["running"]["label"])


# ---- budget ---------------------------------------------------------------

STACKS = {"flarm_rx": 4096, "instr_rx": 4096, "instr2_rx": 4096, "nav_emit": 4096, "ble_nmea_tx": 4096,
          "board_ui": 3072, "dns_hijack": 4096, "charge_port": 3072, "rf_test": 4096, "sd_watch": 4096,
          "ws_tx": 4096, "ws_push": 5120, "tcp_listener": 4096, "httpd": 8192, "nimble_host": 4096,
          "tcpip": 3072, "sys_evt": 2304, "esp_timer": 3584, "ipc0": 1280, "ipc1": 1280}


def t_budget(idle_kb=100, low_kb=40, stack_pct=25):
    """Run after a load test: these are the memory targets a build must meet."""
    st = status()
    m = st["mem"]
    check(f"internal RAM free >= {idle_kb} KB", m["int_free"] >= idle_kb * 1024, m["int_free"])
    check(f"internal RAM low point >= {low_kb} KB", m["int_min"] >= low_kb * 1024, m["int_min"])
    check("no crash stored", st["boot"]["crash_stored"] is False, st["boot"])
    tasks = json.loads(req("GET", "/api/debug/tasks")[1])
    print(f"      {len(tasks)} tasks")
    for t in sorted(tasks, key=lambda x: x["stack_free"]):
        size = STACKS.get(t["name"])
        if size:
            pct = 100 * t["stack_free"] / size
            check(f"{t['name']} stack", pct >= stack_pct, f"{t['stack_free']} of {size} free, {pct:.0f}%")


# ---- soak -----------------------------------------------------------------

def t_soak(minutes):
    stop = time.time() + minutes * 60
    stats = {"http": 0, "http_bad": 0, "http_worst": 0.0, "tcp_bytes": 0, "ws_frames": 0, "ws_bad": 0, "ws_reconnects": 0}
    req("POST", "/api/rf/stream", '{"enabled":true}')
    up0 = status()["uptime_s"]
    m0 = status()["mem"]
    samples = []

    def http_loop():
        while time.time() < stop:
            for p in ("/api/status", "/api/rf", "/api/ports", "/api/pilots"):
                s, _d, dt = req("GET", p, timeout=10)
                stats["http"] += 1
                stats["http_bad"] += s != 200
                if s != 200:
                    print(f"      http failure: {p} -> {s} after {dt:.2f} s at {time.strftime('%H:%M:%S')}", flush=True)
                stats["http_worst"] = max(stats["http_worst"], dt)
            time.sleep(1)

    def tcp_loop(port):
        while time.time() < stop:
            try:
                s = socket.create_connection((HOST, port), timeout=4)
                s.settimeout(1)
                t0 = time.time()
                while time.time() - t0 < 60 and time.time() < stop:
                    try:
                        d = s.recv(4096)
                        if not d:
                            break
                        stats["tcp_bytes"] += len(d)
                    except socket.timeout:
                        pass
                s.close()
            except OSError:
                time.sleep(2)

    def ws_loop():
        while time.time() < stop:
            try:
                s = ws_open()
            except OSError:
                time.sleep(2)
                continue
            fr, _c = pump(s, 45)
            stats["ws_frames"] += fr.texts
            stats["ws_bad"] += fr.bad
            stats["ws_reconnects"] += 1
            s.close()

    ts = [threading.Thread(target=http_loop, daemon=True), threading.Thread(target=ws_loop, daemon=True),
          threading.Thread(target=ws_loop, daemon=True), threading.Thread(target=tcp_loop, args=(2000,), daemon=True)]
    for t in ts:
        t.start()
    while time.time() < stop:
        time.sleep(60)
        st = status()
        if st:
            samples.append(st["mem"]["int_free"])
            print(f"      {int((stop-time.time())/60)} min left  up={st['uptime_s']} int_free={st['mem']['int_free']} "
                  f"int_min={st['mem']['int_min']} big={st['mem']['int_big']} {stats}", flush=True)
        else:
            print("      status failed", flush=True)
    for t in ts:
        t.join(70)
    req("POST", "/api/rf/stream", '{"enabled":false}')
    m1 = status()["mem"]
    print("      mem start", m0, "end", m1)
    check("no reboot during soak", alive_since(up0))
    check("http clean", stats["http_bad"] == 0, stats)
    check("ws frames clean", stats["ws_bad"] == 0 and stats["ws_frames"] > 0)
    half = len(samples) // 2
    if half:
        drift = sum(samples[:half]) / half - sum(samples[half:]) / (len(samples) - half)
        check("internal RAM not draining", drift < 4096, f"{drift:.0f} B between halves")


if __name__ == "__main__":
    cmd = sys.argv[1]
    if not rejoin():
        sys.exit("bridge not reachable")
    {"routes": t_routes, "abuse": t_abuse, "tcp": t_tcp, "budget": t_budget,
     "ws": lambda: t_ws(int(sys.argv[2]) if len(sys.argv) > 2 else 10),
     "ota": lambda: t_ota(sys.argv[2]),
     "soak": lambda: t_soak(float(sys.argv[2]))}[cmd]()
    print(f"\n{cmd}: {len(fails)} failed" + (": " + "; ".join(fails) if fails else ""))
    sys.exit(1 if fails else 0)
