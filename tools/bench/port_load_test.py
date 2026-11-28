"""Load test: simulated FLARM (updater on COM15, 19200) -> bridge -> INSTR1
at a chosen baud -> wire -> INSTR2 RX -> TCP 8881. Shows what the bridge
does when the FLARM sends more than the instrument port can carry."""
import os, datetime, json, socket, subprocess, sys, time, urllib.request

H = "192.168.4.1"
SECS = 30
D = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable
CLASSES = ["GGA", "RMC", "GSA", "PGRMZ", "PFLAU", "PFLAA", "other"]
NAMES = {1: "Traffic and GPS", 2: "GPS only", 4: "Everything"}


def say(*a):
    print(*a, flush=True)


def wifi():
    subprocess.run(["netsh", "wlan", "connect", "name=" + os.environ.get("OSB_SSID", "OpenSoaringBridge-5861")], capture_output=True)


def get(path, t=4):
    with urllib.request.urlopen("http://%s%s" % (H, path), timeout=t) as r:
        return json.loads(r.read().decode())


def post(body):
    req = urllib.request.Request("http://%s/api/config" % H, data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=8) as r:
            return r.read().decode()
    except urllib.error.HTTPError as e:
        return "HTTP %d %s" % (e.code, e.read().decode()[:200])
    except Exception as e:
        return "ERR %s" % e


def wait_stream(max_s=200):
    t0 = time.time()
    while time.time() - t0 < max_s:
        try:
            s = get("/api/status")
            if s.get("link") == "NMEA" and s.get("nmea_lines", 0) > 15:
                return s
        except Exception:
            wifi()
        time.sleep(3)
    return None


def cls(line):
    head = line[1:line.find(",")] if "," in line else line[1:]
    if head in ("PGRMZ", "PFLAU", "PFLAA"):
        return head
    if len(head) == 5 and head[2:] in ("GGA", "RMC", "GSA"):
        return head[2:]
    return "other"


def good(line):
    if not line.startswith("$") or "*" not in line:
        return False
    body, _, cs = line[1:].rpartition("*")
    x = 0
    for ch in body:
        x ^= ord(ch)
    return cs[:2].upper() == "%02X" % x


def listen(ports, secs):
    socks = {}
    for p in ports:
        s = socket.create_connection((H, p), timeout=5)
        s.settimeout(0.02)
        socks[p] = {"s": s, "buf": b"", "c": {k: 0 for k in CLASSES}, "bad": 0, "bytes": 0, "delay": []}
    t0 = time.time()
    while time.time() - t0 < secs:
        for p, e in socks.items():
            try:
                d = e["s"].recv(8192)
            except socket.timeout:
                continue
            if not d:
                continue
            e["bytes"] += len(d)
            e["buf"] += d
            while b"\n" in e["buf"]:
                raw, e["buf"] = e["buf"].split(b"\n", 1)
                l = raw.decode("ascii", "replace").strip()
                if not l:
                    continue
                if not good(l):
                    e["bad"] += 1
                    continue
                k = cls(l)
                e["c"][k] += 1
                if k == "GGA":
                    f = l.split(",")[1]
                    try:
                        now = datetime.datetime.now(datetime.timezone.utc)
                        sent = now.replace(hour=int(f[0:2]), minute=int(f[2:4]), second=int(f[4:6]), microsecond=0)
                        e["delay"].append((now - sent).total_seconds())
                    except Exception:
                        pass
    for e in socks.values():
        e["s"].close()
    return socks


def case(baud, filt, ntr, nother):
    sim = subprocess.Popen([PY, "-u", os.path.join(D, "flarm_serial_sim.py"), "COM15", "19200", "600", str(ntr), str(nother)],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        ports = [{}, {"role": 1, "baud": baud, "filter": filt, "pass": 0, "forward_waypoint": False},
                 {"role": 1, "baud": baud, "filter": 0, "pass": 0, "forward_waypoint": False}]
        applied = False
        r = ""
        for attempt in range(3):
            r = post({"ports": ports})
            time.sleep(8)
            s = wait_stream()
            try:
                chk = get("/api/ports")
                if s and chk[1]["filter"] == filt and chk[1]["baud"] == baud and chk[2]["role"] == 1 and chk[2]["baud"] == baud:
                    applied = True
                    break
            except Exception:
                wifi()
        say("\n== INSTR1 '%s' at %d baud, FLARM sends %d aircraft + %d unknown per second" % (NAMES[filt], baud, ntr, nother))
        if not applied:
            say("   setting NOT applied; bridge answered:", r[:200])
            return
        time.sleep(15)                      # let any queue reach its steady state
        st0 = get("/api/status")
        res = listen([2000, 8881], SECS)
        st1 = None
        for _ in range(5):
            try:
                st1 = get("/api/status")
                break
            except Exception:
                wifi()
                time.sleep(2)
        ref, w = res[2000], res[8881]
        say("   wire capacity %d bytes/s; FLARM stream %d bytes/s; arrived on the wire %d bytes/s" % (
            baud // 10, ref["bytes"] // SECS, w["bytes"] // SECS))
        say("   class   FLARM  wire   kept")
        for k in CLASSES:
            a, b = ref["c"][k], w["c"][k]
            say("   %-6s %6d %5d   %s" % (k, a, b, ("%3d %%" % round(100.0 * b / a)) if a else "-"))
        say("   damaged lines on the wire: %d (FLARM stream: %d)" % (w["bad"], ref["bad"]))
        for name, e in (("TCP 2000", ref), ("wire", w)):
            dl = sorted(e["delay"])
            if dl:
                say("   position age on %-8s: median %.1f s, worst %.1f s" % (name, dl[len(dl) // 2], dl[-1]))
        if st1:
            say("   bridge: uptime %d -> %d s, internal RAM free %d kB (lowest %d kB), boot reason %s" % (
                st0["uptime_s"], st1["uptime_s"], st1["mem"]["int_free"] // 1000, st1["mem"]["int_min"] // 1000,
                st1["boot"]["reason"]))
    finally:
        sim.kill()
        time.sleep(1.5)


def main():
    cases = [(19200, 4, 25, 2), (9600, 4, 25, 2), (4800, 4, 25, 2), (4800, 1, 5, 0), (9600, 1, 10, 0), (4800, 2, 25, 2)]
    try:
        for c in cases:
            case(*c)
    finally:
        post({"ports": [{}, {"role": 1, "baud": 4800, "filter": 2, "pass": 0, "forward_waypoint": True},
                        {"role": 0, "baud": 4800, "filter": 2, "pass": 0, "forward_waypoint": False}]})
        time.sleep(10)
        for _ in range(30):
            try:
                pc = get("/api/ports")
                say("\n== restored:", " | ".join("%s r%d f%d b%d fw%d" % (
                    p["name"], p["role"], p["filter"], p["baud"], p["forward_waypoint"]) for p in pc[1:]))
                st = get("/api/status")
                say("   mem", st["mem"], "boot", st["boot"])
                break
            except Exception:
                wifi()
                time.sleep(3)
    say("DONE")


main()
