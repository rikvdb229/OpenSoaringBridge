"""OTA a fault image from fault.py and check the bridge saves itself. argv: unhealthy|crash|hang IMAGE

unhealthy  boots, fails the 30 s health check, must roll back.
crash      panics at 10 s, before confirming itself; the bootloader must roll back.
hang       confirms itself, then nav_emit hangs: the watchdog must reboot and store a dump.
           This one stays installed, so reflash over USB afterwards.
"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bridge_bench as b

mode, image = sys.argv[1], sys.argv[2]


def snap():
    """(firmware info, status), rejoining WiFi if the bridge rebooted."""
    for _ in range(8):
        try:
            b.rejoin()
            return b.fw_info(), b.status()
        except Exception:  # noqa: BLE001
            time.sleep(2)
    return None, None


info, st = snap()
home = info["running"]["label"]
print("start", info["running"], st["boot"], flush=True)
t0 = time.time()
while info["running"]["state"] not in (2, -1, 4, 5) and time.time() - t0 < 140:
    time.sleep(2)
    info, st = snap()
if mode != "hang":
    b.check("no stale crash before the test", st["boot"]["crash_stored"] is False, st["boot"])

code, body, secs = b.req("POST", "/api/firmware/upload", open(image, "rb").read(),
                         {"Content-Type": "application/octet-stream"}, timeout=180)
b.check("image accepted", code == 200, f"{code} {body[:70]!r} {secs:.0f} s")

if mode == "unhealthy":
    time.sleep(14)
    info, st = snap()
    print("during", info["running"], "up", st["uptime_s"], flush=True)
    b.check("the bad image really ran", info["running"]["label"] != home, info["running"])
    time.sleep(50)
    info, st = snap()
    print("after", info["running"], "up", st["uptime_s"], st["boot"], flush=True)
    b.check("rolled back to the good slot", info["running"]["label"] == home, info["running"])
    b.check("restart was the deliberate one", st["boot"]["reason"] == "software", st["boot"])
elif mode == "crash":
    time.sleep(45)
    info, st = snap()
    print("after", info["running"], "up", st["uptime_s"], st["boot"], flush=True)
    b.check("rolled back to the good slot", info["running"]["label"] == home, info["running"])
    b.check("reset reason is the panic", st["boot"]["reason"] == "panic", st["boot"])
    b.check("crash stored", st["boot"]["crash_stored"] is True, st["boot"])
elif mode == "hang":
    time.sleep(10)
    info, st = snap()
    print("booted", info["running"], flush=True)
    t0, last, seen = time.time(), -1, None
    while time.time() - t0 < 130:
        time.sleep(2)
        info, st = snap()
        if st is None:
            continue
        if st["uptime_s"] < last:
            print(f"  reboot after {last} s up, boot {st['boot']}", flush=True)
            seen = st
            break
        last = st["uptime_s"]
    b.check("hang caused a reboot", seen is not None, last)
    b.check("reset reason reported", seen is not None and seen["boot"]["reason"] == "task_watchdog", seen and seen["boot"])
    b.check("crash stored", seen is not None and seen["boot"]["crash_stored"] is True)
print("failed", b.fails)
sys.exit(1 if b.fails else 0)
