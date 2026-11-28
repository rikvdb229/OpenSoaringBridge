"""Overnight soak of the bridge over WiFi. usage: soak.py <hours> <outdir>

Threads:
  status   every 20 s /api/status (+ /api/rf each minute, /api/debug/tasks each 10 min) -> status.jsonl
  stream   two readers on TCP 2000: lines per minute, longest gap -> stream.jsonl
  churn    every 2 min: 6 quick TCP connects, portal page, a few API reads -> events.log on failure
  ws       one /ws client held open, bytes per minute -> stream.jsonl
  bincom   every 45 min, alternating: XCSoar-style binary session on TCP 2000
           (list, 20 s hold, EXIT), or the portal's flight list + session close
All events go to events.log with a UTC time stamp."""
import base64, json, os, socket, subprocess, sys, threading, time, datetime, urllib.request

H = "192.168.4.1"
HOURS = float(sys.argv[1])
OUT = sys.argv[2]
os.makedirs(OUT, exist_ok=True)
T_END = time.time() + HOURS * 3600
lock = threading.Lock()
state = {"reachable": True, "bincom_until": 0.0, "last_ok": time.time()}


def now():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M:%S")


def event(msg):
    with lock:
        with open(os.path.join(OUT, "events.log"), "a", encoding="utf-8") as f:
            f.write("%s  %s\n" % (now(), msg))


def jl(name, obj):
    obj["t"] = now()
    with lock:
        with open(os.path.join(OUT, name), "a", encoding="utf-8") as f:
            f.write(json.dumps(obj) + "\n")


def wifi():
    subprocess.run(["netsh", "wlan", "connect", "name=" + os.environ.get("OSB_SSID", "OpenSoaringBridge-5861")], capture_output=True)


def get(path, t=5):
    with urllib.request.urlopen("http://%s%s" % (H, path), timeout=t) as r:
        return r.read()


def getj(path, t=5):
    return json.loads(get(path, t).decode("utf-8-sig"))


def post(path, body=b"", t=10):
    req = urllib.request.Request("http://%s%s" % (H, path), data=body, method="POST")
    with urllib.request.urlopen(req, timeout=t) as r:
        return r.read().decode("utf-8", "replace")


# ---------------------------------------------------------------- status
def th_status():
    prev_up = None
    n = 0
    down_since = None
    while time.time() < T_END:
        try:
            s = getj("/api/status")
            state["reachable"] = True
            state["last_ok"] = time.time()
            if down_since:
                event("bridge reachable again after %.0f s" % (time.time() - down_since))
                down_since = None
            if prev_up is not None and s["uptime_s"] < prev_up - 5:
                event("BRIDGE RESTARTED: uptime %d -> %d, reason %s, crash_stored %s" % (
                    prev_up, s["uptime_s"], s["boot"]["reason"], s["boot"]["crash_stored"]))
            prev_up = s["uptime_s"]
            rec = {"up": s["uptime_s"], "link": s["link"], "lines": s["nmea_lines"],
                   "age": s["last_line_age_ms"], "sats": s["gps"]["sats"], "fix": s["gps"]["fix"],
                   "vbus": s["charge"]["vbus_v"], "die": s["charge"]["die_c"], "chg_on": s["charge"]["on"],
                   "chg_fault": s["charge"]["fault"], "at_limit": s["charge"]["at_limit"],
                   "backoff": s["charge"]["backoff"], "thermal": s["charge"]["thermal_off"],
                   "brown": s["charge"]["brownout_off"],
                   "int_free": s["mem"]["int_free"], "int_min": s["mem"]["int_min"],
                   "int_big": s["mem"]["int_big"], "ext_free": s["mem"]["ext_free"],
                   "apps": s["apps"]["tcp"], "wifi": s["wifi_clients"], "boot": s["boot"]["reason"],
                   "drops": [x["dropped"] for x in s.get("instr_tx", [])]}
            if n % 3 == 0:
                try:
                    r = getj("/api/rf")
                    rec["rf_wifi"] = [(w["rssi"], w["worst"], w["disconnects"]) for w in r.get("wifi", [])]
                    rec["rf_ble"] = r.get("ble", {}).get("connected")
                except Exception:
                    pass
            if n % 30 == 0:
                try:
                    rec["tasks"] = getj("/api/debug/tasks", 8)
                except Exception:
                    pass
            jl("status.jsonl", rec)
            n += 1
        except Exception as e:
            if state["reachable"]:
                state["reachable"] = False
                down_since = time.time()
                event("bridge NOT reachable: %s" % str(e)[:80])
            wifi()
        time.sleep(20)


# ---------------------------------------------------------------- stream readers
def th_stream(port, tag):
    while time.time() < T_END:
        try:
            s = socket.create_connection((H, port), timeout=8)
            s.settimeout(2.0)
        except Exception:
            time.sleep(10)
            continue
        t_min = time.time()
        lines = 0
        nbytes = 0
        last = time.time()
        gap = 0.0
        try:
            while time.time() < T_END:
                try:
                    d = s.recv(8192)
                    if not d:
                        break
                    nowt = time.time()
                    gap = max(gap, nowt - last)
                    last = nowt
                    lines += d.count(b"\n")
                    nbytes += len(d)
                except socket.timeout:
                    gap = max(gap, time.time() - last)
                if time.time() - t_min >= 60:
                    quiet_ok = time.time() < state["bincom_until"]
                    jl("stream.jsonl", {"who": tag, "lines": lines, "bytes": nbytes,
                                        "gap": round(gap, 1), "bincom_window": quiet_ok})
                    if gap > 5 and not quiet_ok and port == 2000:
                        event("%s: stream gap %.1f s outside a binary session" % (tag, gap))
                    t_min = time.time()
                    lines = 0
                    nbytes = 0
                    gap = 0.0
        except Exception as e:
            event("%s: reader error %s" % (tag, str(e)[:60]))
        try:
            s.close()
        except Exception:
            pass
        time.sleep(5)


# ---------------------------------------------------------------- websocket (raw)
def th_ws():
    while time.time() < T_END:
        try:
            s = socket.create_connection((H, 80), timeout=8)
            key = base64.b64encode(os.urandom(16)).decode()
            s.sendall(("GET /ws HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                       "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (H, key)).encode())
            s.settimeout(5.0)
            hdr = s.recv(1024)
            if b"101" not in hdr.split(b"\r\n")[0]:
                event("ws: upgrade refused: %r" % hdr[:60])
                s.close()
                time.sleep(30)
                continue
            t_min = time.time()
            nbytes = 0
            while time.time() < T_END:
                try:
                    d = s.recv(16384)
                    if not d:
                        break
                    nbytes += len(d)
                except socket.timeout:
                    pass
                if time.time() - t_min >= 60:
                    jl("stream.jsonl", {"who": "ws", "bytes": nbytes})
                    t_min = time.time()
                    nbytes = 0
            s.close()
        except Exception:
            pass
        time.sleep(10)


# ---------------------------------------------------------------- churn
def th_churn():
    paths = ["/", "/api/config", "/api/ports", "/api/firmware/info", "/api/sd/status", "/api/rf"]
    rounds = 0
    fails = 0
    while time.time() < T_END:
        time.sleep(120)
        if not state["reachable"]:
            continue
        ok = 0
        for i in range(6):
            try:
                s = socket.create_connection((H, 2000 if i % 2 == 0 else 8880), timeout=5)
                s.settimeout(1.0)
                try:
                    s.recv(512)
                except socket.timeout:
                    pass
                s.close()
                ok += 1
            except Exception:
                pass
        t0 = time.time()
        got = 0
        for p in paths:
            try:
                got += len(get(p, 8))
            except Exception as e:
                fails += 1
                event("churn: GET %s failed: %s" % (p, str(e)[:60]))
        rounds += 1
        jl("churn.jsonl", {"tcp_ok": ok, "http_bytes": got, "http_s": round(time.time() - t0, 2),
                           "rounds": rounds, "fails": fails})


# ---------------------------------------------------------------- binary sessions
START, ESC = 0x73, 0x78
PING, EXIT, SELECT, RECINFO, ACK, NACK = 0x01, 0x12, 0x20, 0x21, 0xA0, 0xB7


def crc16(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def frame(mtype, seq, payload=b""):
    hdr = bytes([(8 + len(payload)) & 0xFF, (8 + len(payload)) >> 8, 1, seq & 0xFF, seq >> 8, mtype])
    c = crc16(hdr + payload)
    out = bytearray([START])
    for b in hdr + bytes([c & 0xFF, c >> 8]) + payload:
        if b == ESC:
            out += bytes([ESC, 0x55])
        elif b == START:
            out += bytes([ESC, 0x31])
        else:
            out.append(b)
    return bytes(out)


def nmea(b):
    c = 0
    for ch in b:
        c ^= ord(ch)
    return ("$%s*%02X\r\n" % (b, c)).encode()


def count_type(buf, mtype):
    """Count frames of a type in a raw buffer (header only, unescaped)."""
    n = 0
    i = 0
    while True:
        i = buf.find(bytes([START]), i)
        if i < 0:
            return n
        raw = bytearray()
        j = i + 1
        while j < len(buf) and len(raw) < 6:
            b = buf[j]
            if b == START:
                break
            if b == ESC and j + 1 < len(buf):
                b = {0x55: ESC, 0x31: START}.get(buf[j + 1], buf[j + 1])
                j += 1
            raw.append(b)
            j += 1
        if len(raw) == 6 and raw[5] == mtype:
            n += 1
        i += 1


def rd(s, secs):
    buf = b""
    t = time.time()
    while time.time() - t < secs:
        try:
            d = s.recv(4096)
            if d:
                buf += d
        except socket.timeout:
            pass
    return buf


def xcsoar_session():
    s = socket.create_connection((H, 2000), timeout=8)
    s.settimeout(0.1)
    rd(s, 2.0)
    s.sendall(nmea("PFLAE,R") + nmea("PFLAV,R"))
    rd(s, 1.5)
    s.sendall(nmea("PFLAX"))
    seq = 1
    tries = 0
    for i in range(10):
        s.sendall(frame(PING, seq))
        seq += 1
        tries = i + 1
        if count_type(rd(s, 0.5), ACK):
            break
    else:
        s.close()
        return "FAIL: no ping acknowledgement in 10 tries"
    flights = 0
    for idx in range(64):
        s.sendall(frame(SELECT, seq, bytes([idx])))
        seq += 1
        b = rd(s, 0.35)
        if not count_type(b, ACK):
            break
        s.sendall(frame(RECINFO, seq))
        seq += 1
        rd(s, 0.3)
        flights += 1
    acks = 0
    for _ in range(4):
        s.sendall(frame(PING, seq))
        seq += 1
        acks += 1 if count_type(rd(s, 5.0), ACK) else 0
    s.sendall(frame(EXIT, seq))
    t_exit = time.time()
    back = None
    buf = b""
    while time.time() - t_exit < 150:
        buf += rd(s, 1.0)
        if b"$GP" in buf or b"$PFLAU" in buf:
            back = time.time() - t_exit
            break
    s.close()
    return "ping on try %d, %d flights, %d/4 hold pings, NMEA back %s after EXIT" % (
        tries, flights, acks, ("%.0f s" % back) if back else "NOT within 150 s")


def portal_session():
    t0 = time.time()
    try:
        body = get("/api/flights?page=soak", 90).decode("utf-8", "replace")
        n = body.count('"filename"') or body.count(".IGC")
        res = "flight list in %.0f s (%d entries, %d bytes)" % (time.time() - t0, n, len(body))
    except Exception as e:
        res = "flight list FAILED after %.0f s: %s" % (time.time() - t0, str(e)[:60])
    try:
        post("/api/session/close?page=soak", t=15)
    except Exception as e:
        res += "; close: %s" % str(e)[:40]
    t1 = time.time()
    back = None
    while time.time() - t1 < 180:
        try:
            st = getj("/api/status")
            if st["link"] == "NMEA" and st["last_line_age_ms"] >= 0 and st["last_line_age_ms"] < 2500:
                back = time.time() - t1
                break
        except Exception:
            pass
        time.sleep(3)
    return res + "; NMEA back %s after close" % (("%.0f s" % back) if back else "NOT within 180 s")


def th_bincom():
    k = 0
    time.sleep(600)
    while time.time() < T_END - 600:
        if state["reachable"]:
            state["bincom_until"] = time.time() + 240
            try:
                res = xcsoar_session() if k % 2 == 0 else portal_session()
            except Exception as e:
                res = "EXCEPTION %s" % str(e)[:80]
            state["bincom_until"] = time.time() + 30
            event("binary session %d (%s): %s" % (k + 1, "TCP passthrough" if k % 2 == 0 else "portal", res))
            k += 1
        time.sleep(45 * 60)


wifi()
event("soak started for %.1f h" % HOURS)
ths = [threading.Thread(target=th_status, daemon=True),
       threading.Thread(target=th_stream, args=(2000, "tcp2000-a"), daemon=True),
       threading.Thread(target=th_stream, args=(2000, "tcp2000-b"), daemon=True),
       threading.Thread(target=th_stream, args=(8880, "tcp8880"), daemon=True),
       threading.Thread(target=th_ws, daemon=True),
       threading.Thread(target=th_churn, daemon=True),
       threading.Thread(target=th_bincom, daemon=True)]
for t in ths:
    t.start()
while time.time() < T_END:
    time.sleep(30)
event("soak ended")
