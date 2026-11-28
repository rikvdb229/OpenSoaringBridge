"""Repeated BLE connect / subscribe / disconnect, checking the data each time. argv: NAME CYCLES SECONDS"""
import asyncio, sys, time
from bleak import BleakClient, BleakScanner

NAME, CYCLES, SECS = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
CHAR = "0000ffe1-0000-1000-8000-00805f9b34fb"


def ok(line):
    if not line.startswith("$") or "*" not in line:
        return False
    body, cs = line[1:].rsplit("*", 1)
    x = 0
    for c in body.encode():
        x ^= c
    return f"{x:02X}" == cs.strip().upper()


async def once():
    dev = await BleakScanner.find_device_by_name(NAME, timeout=15)
    if not dev:
        return "not found"
    buf, lines = "", []

    def on_data(_, data):
        nonlocal buf
        buf += data.decode("ascii", "replace")
        while "\n" in buf:
            line, buf = buf.split("\n", 1)
            lines.append(line.strip())

    t0 = time.time()
    async with BleakClient(dev, timeout=20) as c:
        conn = time.time() - t0
        await c.start_notify(CHAR, on_data)
        await asyncio.sleep(SECS)
        await c.stop_notify(CHAR)
    good = sum(ok(x) for x in lines)
    return f"connect {conn:.1f} s, {len(lines)} lines, {len(lines)-good} bad"


async def main():
    fails = 0
    for i in range(CYCLES):
        try:
            r = await once()
        except Exception as e:  # noqa: BLE001
            r = f"ERROR {type(e).__name__}: {e}"
        bad = "ERROR" in r or "not found" in r or " 0 lines" in r or not r.endswith(" 0 bad")
        fails += bad
        print(f"  cycle {i}: {r}{'  <-- FAIL' if bad else ''}", flush=True)
        await asyncio.sleep(2)
    print(f"{CYCLES - fails}/{CYCLES} cycles clean")


asyncio.run(main())
