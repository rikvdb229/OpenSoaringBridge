"""Cross-loop filter test: P2 TX -> P3 RX and P3 TX -> P2 RX, FLARM on J1.
For each case the sending port gets the filter under test, the other port
listens (role on, filter Nothing). Counts sentence classes on TCP 2000 (the
FLARM stream, reference) and on the listening port's TCP port for SECS."""
import os, json, socket, subprocess, sys, time, urllib.request

H = "192.168.4.1"
SECS = 20
BAUD = 19200
CLASSES = ["GGA", "RMC", "GSA", "PGRMZ", "PFLAU", "PFLAA", "RMB", "other"]
BITS = {"GGA": 1, "RMC": 2, "GSA": 4, "PGRMZ": 8, "PFLAU": 16, "PFLAA": 32, "RMB": 64, "other": 128}
PRESET = {0: 0, 1: 127, 2: 67, 3: 48, 4: 0xFFFF}
NAMES = {0: "Nothing", 1: "Traffic and GPS", 2: "GPS only", 3: "Traffic only", 4: "Everything", 5: "Custom"}


def say(*a):
    print(*a, flush=True)


def wifi():
    subprocess.run(["netsh", "wlan", "connect", "name=" + os.environ.get("OSB_SSID", "OpenSoaringBridge-5861")],
                   capture_output=True)


def get(path, t=4):
    with urllib.request.urlopen("http://%s%s" % (H, path), timeout=t) as r:
        return json.loads(r.read().decode())


def post(body):
    req = urllib.request.Request("http://%s/api/config" % H, data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=8) as r:
            return r.read().decode()
    except Exception as e:
        return "ERR %s" % e


def wait_stream(max_s=240):
    """Wait until the bridge is back and FLARM lines are flowing."""
    t0 = time.time()
    while time.time() - t0 < max_s:
        try:
            s = get("/api/status")
            if s.get("link") == "NMEA" and s.get("nmea_lines", 0) > 15 and s.get("uptime_s", 0) < 400:
                return s
        except Exception:
            wifi()
        time.sleep(3)
    return None


def cls(line):
    if not line.startswith("$") or len(line) < 6:
        return "other"
    head = line[1:line.find(",")] if "," in line else line[1:]
    for k in ("PGRMZ", "PFLAU", "PFLAA"):
        if head == k:
            return k
    if len(head) == 5 and head[2:] in ("GGA", "RMC", "GSA", "RMB"):
        return head[2:]
    return "other"


def listen(ports, secs):
    socks = {}
    for p in ports:
        s = socket.create_connection((H, p), timeout=5)
        s.settimeout(0.05)
        socks[p] = [s, b""]
    t0 = time.time()
    while time.time() - t0 < secs:
        for p, e in socks.items():
            try:
                d = e[0].recv(8192)
                if d:
                    e[1] += d
            except socket.timeout:
                pass
    out = {}
    for p, e in socks.items():
        e[0].close()
        lines = [l.strip() for l in e[1].decode("ascii", "replace").splitlines() if l.strip()]
        c = {k: 0 for k in CLASSES}
        heads = {}
        for l in lines:
            k = cls(l)
            c[k] += 1
            if k == "other":
                h = l.split(",")[0][:12]
                heads[h] = heads.get(h, 0) + 1
        out[p] = (c, heads, len(lines))
    return out


def case(sender, filt, mask):
    recv = 2 if sender == 1 else 1
    ports = [{}, {}, {}]
    ports[sender] = {"role": 1, "baud": BAUD, "filter": filt, "pass": mask, "forward_waypoint": False}
    ports[recv] = {"role": 1, "baud": BAUD, "filter": 0, "pass": 0, "forward_waypoint": False}
    for attempt in range(4):
        r = post({"ports": ports})
        time.sleep(8)
        s = wait_stream()
        try:
            chk = get("/api/ports")
            if s and chk[sender]["filter"] == filt and chk[sender].get("pass", 0) == mask and chk[recv]["role"] == 1 and chk[recv]["filter"] == 0 and chk[sender]["baud"] == BAUD:
                break
        except Exception:
            wifi()
        say("   (setting not applied yet, sending again)")
    if not s:
        say("!! bridge or FLARM stream did not come back; post said:", r[:120])
        return False
    pc = get("/api/ports")
    rep = " ".join("%s r%d f%d p%d b%d" % (p["name"], p["role"], p["filter"], p.get("pass", -1), p["baud"]) for p in pc[1:])
    eff = PRESET[filt] if filt != 5 else (mask | 64)
    time.sleep(3)
    res = listen([2000, 8879 + recv], SECS)
    ref, _, nref = res[2000]
    got, heads, ngot = res[8879 + recv]
    say("\n== INSTR%d sends '%s'%s -> read on INSTR%d (TCP %d)   [%s]" % (
        sender, NAMES[filt], (" mask %d" % mask) if filt == 5 else "", recv, 8879 + recv, rep))
    say("   class   FLARM  wire  expect  verdict")
    ok_all = True
    for k in CLASSES:
        allow = bool(eff & BITS[k])
        if allow:
            ok = (ref[k] == 0 and got[k] == 0) or (got[k] > 0 and abs(got[k] - ref[k]) <= max(2, ref[k] * 0.15))
            if ref[k] == 0 and got[k] == 0:
                v = "n/a (FLARM sends none)"
            else:
                v = "ok" if ok else "MISMATCH"
        else:
            ok = got[k] == 0
            v = "ok" if ok else "LEAK"
        ok_all &= ok
        say("   %-6s %6d %5d  %-6s  %s" % (k, ref[k], got[k], "pass" if allow else "block", v))
    if heads:
        say("   'other' on the wire:", dict(sorted(heads.items(), key=lambda x: -x[1])[:6]))
    say("   lines: FLARM %d, wire %d  ->  %s" % (nref, ngot, "PASS" if ok_all else "CHECK"))
    return ok_all


def main():
    wifi()
    results = []
    cases = [(1, 1, 0), (1, 4, 0), (1, 3, 0), (1, 2, 0), (1, 5, 160), (1, 5, 3), (2, 5, 32), (2, 4, 0)]
    try:
        for c in cases:
            results.append((c, case(*c)))
    finally:
        r = post({"ports": [{}, {"role": 1, "baud": 4800, "filter": 2, "pass": 0, "forward_waypoint": True},
                            {"role": 0, "baud": 4800, "filter": 2, "pass": 0, "forward_waypoint": False}]})
        time.sleep(8)
        for _ in range(30):
            try:
                pc = get("/api/ports")
                say("\n== restored:", " | ".join("%s r%d f%d p%d b%d fw%d" % (
                    p["name"], p["role"], p["filter"], p.get("pass", -1), p["baud"], p["forward_waypoint"]) for p in pc[1:]))
                st = get("/api/status")
                say("   mem", st["mem"], "boot", st["boot"])
                break
            except Exception:
                wifi()
                time.sleep(3)
    say("\nSUMMARY:", ", ".join("%s" % ("PASS" if ok else "CHECK") for _, ok in results))
    say("DONE")


main()
