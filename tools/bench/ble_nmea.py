"""Bluetooth test of the bridge's HM-10 style NMEA service (0xFFE0 / 0xFFE1).

1. Scan for FLARM-OSB-*, connect, subscribe to 0xFFE1 notifications.
2. Count NMEA lines for --secs, check checksums, measure line rate.
3. Write a $GPRMB to 0xFFE1 and check /api/status reports rmb.source = ble.
4. Disconnect / reconnect --cycles times and time each connect.
"""
import argparse, asyncio, json, time, urllib.request
from bleak import BleakClient, BleakScanner

CHAR = '0000ffe1-0000-1000-8000-00805f9b34fb'


def cs_ok(line):
    if not line.startswith('$') or '*' not in line:
        return False
    body, c = line[1:].rsplit('*', 1)
    x = 0
    for ch in body.encode():
        x ^= ch
    return f'{x:02X}' == c[:2].upper()


def status():
    with urllib.request.urlopen('http://192.168.4.1/api/status', timeout=4) as r:
        return json.loads(r.read())


def rmb_line():
    body = 'GPRMB,A,0.12,L,,TESTWP,5114.000,N,00521.000,E,1.5,270.0,0.0,V,A'
    x = 0
    for ch in body.encode():
        x ^= ch
    return f'${body}*{x:02X}\r\n'


async def find(name_part):
    devs = await BleakScanner.discover(timeout=8.0, return_adv=True)
    for d, adv in devs.values():
        if (d.name or adv.local_name or '').startswith(name_part):
            return d, adv.rssi
    return None, None


async def session(dev, secs, write_rmb):
    buf = bytearray()
    lines = []
    def on(_, data):
        buf.extend(data)
        while b'\n' in buf:
            i = buf.index(b'\n')
            lines.append(buf[:i].decode('ascii', 'replace').strip())
            del buf[:i + 1]
    t0 = time.time()
    async with BleakClient(dev, timeout=20.0) as c:
        t_conn = time.time() - t0
        await c.start_notify(CHAR, on)
        t1 = time.time()
        await asyncio.sleep(secs)
        res = {'connect_s': round(t_conn, 1)}
        n = len(lines)
        good = sum(1 for l in lines if cs_ok(l))
        kinds = {}
        for l in lines:
            k = l[:6]
            kinds[k] = kinds.get(k, 0) + 1
        res.update(lines=n, checksum_ok=good, per_s=round(n / (time.time() - t1), 1), kinds=kinds)
        if write_rmb:
            for _ in range(6):
                await c.write_gatt_char(CHAR, rmb_line().encode(), response=False)
                await asyncio.sleep(1.0)
            try:
                res['rmb_source_while_writing'] = status()['rmb']['source']
            except Exception as e:
                res['rmb_source_while_writing'] = repr(e)
        await c.stop_notify(CHAR)
    return res


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--name', default='FLARM-OSB')
    ap.add_argument('--secs', type=float, default=30)
    ap.add_argument('--cycles', type=int, default=3)
    a = ap.parse_args()
    dev, rssi = await find(a.name)
    if not dev:
        print('no device found'); return
    print(f'found {dev.name} {dev.address} rssi {rssi}', flush=True)
    for i in range(a.cycles):
        try:
            r = await session(dev, a.secs if i == 0 else 8, write_rmb=(i == 0))
            try:
                r['apps_after'] = status().get('apps')
            except Exception:
                pass
            print(f'cycle {i + 1}:', json.dumps(r), flush=True)
        except Exception as e:
            print(f'cycle {i + 1}: error {e!r}', flush=True)
        await asyncio.sleep(3)


asyncio.run(main())
