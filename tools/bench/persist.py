"""Settings across reboots, RAM-only safety state, and a reset loop. argv: IDF-python-reset-command is in reset()."""
import os, json, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bridge_bench as b

J = {"Content-Type": "application/json"}


def reset():
    r = subprocess.run(["powershell", "-NoProfile", "-Command",
                        ". 'C:\\Espressif\\tools\\Microsoft.v6.0.PowerShell_profile.ps1' *> $null; "
                        "python -m esptool --port COM3 --before default-reset --after hard-reset read-mac 2>&1 | Select-Object -Last 1"],
                       capture_output=True, text=True)
    t0 = time.time()
    time.sleep(4)
    ok = b.rejoin()
    st = b.status() if ok else None
    return st, time.time() - t0


def get(path):
    return json.loads(b.req("GET", path)[1])


cfg0 = get("/api/config")
nav0 = get("/api/nav/target")
trace0 = get("/api/debug/uart-trace")
print("before", cfg0["charge"], nav0, trace0)

b.check("set charge off", b.req("POST", "/api/config", '{"charge":{"enabled":false}}', J)[0] == 200)
b.check("set nav target", b.req("POST", "/api/nav/target", json.dumps({"name": "BENCH", "lat": 51.0, "lon": 5.0, "active": True}), J)[0] == 200)
b.check("set uart trace on", b.req("POST", "/api/debug/uart-trace", '{"enabled":true}', J)[0] == 200)
b.check("dummy stream on", b.req("POST", "/api/rf/stream", '{"enabled":true}', J)[0] == 200)

st, dt = reset()
b.check("back after reset", st is not None and st["uptime_s"] < 40, f"{dt:.0f} s, up {st and st['uptime_s']}")
c, n, tr, rf = get("/api/config"), get("/api/nav/target"), get("/api/debug/uart-trace"), get("/api/rf")
b.check("charge off survived", c["charge"]["enabled"] is False, c["charge"])
b.check("nav target survived", n["name"] == "BENCH" and abs(n["lat"] - 51.0) < 1e-4, n)
b.check("uart trace survived", tr["enabled"] is True, tr)
b.check("dummy stream off after boot", rf["stream"]["enabled"] is False, rf["stream"])
b.check("ports survived", [p["tcp_port"] for p in get("/api/ports")] == [2000, 4000, 8881])

b.req("POST", "/api/config", json.dumps({"charge": {"enabled": cfg0["charge"]["enabled"]}}), J)
b.req("POST", "/api/nav/target", json.dumps(nav0), J)
b.req("POST", "/api/debug/uart-trace", json.dumps({"enabled": trace0["enabled"]}), J)
c, n, tr = get("/api/config"), get("/api/nav/target"), get("/api/debug/uart-trace")
b.check("settings restored", c["charge"]["enabled"] == cfg0["charge"]["enabled"] and n == nav0 and tr == trace0, n)

times = []
for i in range(8):
    st, dt = reset()
    ok = st is not None and st["uptime_s"] < 40 and st["mem"]["int_free"] > 50000
    times.append(dt)
    print(f"  reset {i}: {dt:.0f} s  up {st and st['uptime_s']}  mem {st and st['mem']['int_free']}", flush=True)
    b.check(f"reset {i} healthy", ok)
print("reset loop done, worst", round(max(times)), "s")
print("failed:", b.fails)
