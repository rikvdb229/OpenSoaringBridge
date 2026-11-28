"""Cockpit scenario with real FLARM data: several apps at once.

  tcp2000.a, tcp2000.b   two navigation apps on the FLARM port
  tcp8880                an app on INSTR1 (LX160 passthrough)
  tcp8881                an app on INSTR2
  ble                    a Bluetooth app (HM-10 0xFFE1 notifications)
  ws0, ws1               two portal pages (/ws)

For --secs, per client: lines (or bytes for /ws), checksum failures, longest
gap without data. Also: /api/status latency and internal RAM through the run.
Then a 4th client on TCP 2000 (3 slots) to check the oldest is replaced.
"""
import argparse, asyncio, base64, json, os, socket, threading, time, urllib.request

H = '192.168.4.1'
CHAR = '0000ffe1-0000-1000-8000-00805f9b34fb'
stats = {}
stop = threading.Event()


def status():
    t0 = time.time()
    with urllib.request.urlopen(f'http://{H}/api/status', timeout=8) as r:
        d = json.load(r)
    return d, time.time() - t0


def cs_ok(line):
    if not line.startswith('$') or '*' not in line:
        return False
    body, c = line[1:].rsplit('*', 1)
    x = 0
    for ch in body.encode():
        x ^= ch
    return f'{x:02X}' == c[:2].upper()


class Stat:
    def __init__(self):
        self.lines = 0; self.bad = 0; self.bytes = 0; self.last = time.time(); self.gap = 0.0; self.closed = False
        self.kinds = {}

    def feed_lines(self, buf, data):
        now = time.time()
        self.gap = max(self.gap, now - self.last); self.last = now
        self.bytes += len(data)
        buf.extend(data)
        while b'\n' in buf:
            i = buf.index(b'\n')
            l = buf[:i].decode('ascii', 'replace').strip()
            del buf[:i + 1]
            if not l:
                continue
            self.lines += 1
            k = l[:6]; self.kinds[k] = self.kinds.get(k, 0) + 1
            if not cs_ok(l):
                self.bad += 1


def tcp_reader(name, port):
    st = stats[name] = Stat()
    s = socket.create_connection((H, port), timeout=5)
    s.settimeout(0.5)
    buf = bytearray()
    while not stop.is_set():
        try:
            d = s.recv(4096)
            if not d:
                st.closed = True; break
            st.feed_lines(buf, d)
        except socket.timeout:
            pass
        except OSError:
            st.closed = True; break
    s.close()


def ws_reader(name):
    st = stats[name] = Stat()
    s = socket.create_connection((H, 80), timeout=5)
    k = base64.b64encode(os.urandom(16)).decode()
    s.sendall(f'GET /ws HTTP/1.1\r\nHost: {H}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
              f'Sec-WebSocket-Key: {k}\r\nSec-WebSocket-Version: 13\r\n\r\n'.encode())
    s.settimeout(0.5)
    while not stop.is_set():
        try:
            d = s.recv(8192)
            if not d:
                st.closed = True; break
            now = time.time(); st.gap = max(st.gap, now - st.last); st.last = now; st.bytes += len(d)
        except socket.timeout:
            pass
        except OSError:
            st.closed = True; break
    s.close()


def ble_thread(name, secs):
    from bleak import BleakClient, BleakScanner
    st = stats[name] = Stat()
    async def run():
        dev = None
        for _ in range(3):
            dev = await BleakScanner.find_device_by_filter(lambda d, a: (d.name or a.local_name or '').startswith('FLARM-OSB'), timeout=10)
            if dev:
                break
        if not dev:
            st.closed = True; return
        buf = bytearray()
        async with BleakClient(dev, timeout=20) as c:
            await c.start_notify(CHAR, lambda _, d: st.feed_lines(buf, d))
            st.last = time.time(); st.gap = 0
            while not stop.is_set():
                await asyncio.sleep(0.5)
    try:
        asyncio.run(run())
    except Exception as e:
        st.closed = repr(e)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--secs', type=int, default=120)
    ap.add_argument('--noble', action='store_true')
    a = ap.parse_args()
    s0, _ = status()
    print('start mem', s0['mem'], 'apps', s0['apps'], flush=True)
    th = []
    if not a.noble:
        th.append(threading.Thread(target=ble_thread, args=('ble', a.secs), daemon=True))
        th[-1].start(); time.sleep(12)
    for name, port in (('tcp2000.a', 2000), ('tcp2000.b', 2000), ('tcp8880', 8880), ('tcp8881', 8881)):
        th.append(threading.Thread(target=tcp_reader, args=(name, port), daemon=True)); th[-1].start(); time.sleep(0.3)
    for name in ('ws0', 'ws1'):
        th.append(threading.Thread(target=ws_reader, args=(name,), daemon=True)); th[-1].start(); time.sleep(0.3)
    time.sleep(3)
    for st in stats.values():
        st.gap = 0; st.last = time.time()
    lat, mem_lo, t_end = [], None, time.time() + a.secs
    apps_seen = None
    while time.time() < t_end:
        try:
            d, dt = status()
            lat.append(dt)
            mi = d['mem']['int_free']
            mem_lo = mi if mem_lo is None else min(mem_lo, mi)
            apps_seen = d['apps']
        except Exception as e:
            lat.append(99)
        time.sleep(3)
    for name, st in stats.items():
        # gap up to now for still-silent clients
        st.gap = max(st.gap, time.time() - st.last)
    print(f'apps reported during run: {apps_seen}', flush=True)
    print(f'/api/status latency: median {sorted(lat)[len(lat)//2]*1000:.0f} ms, worst {max(lat)*1000:.0f} ms; '
          f'internal RAM low point during run {mem_lo}', flush=True)
    for name, st in stats.items():
        unit = f'{st.bytes} B' if name.startswith('ws') else f'{st.lines} lines ({st.lines / a.secs:.1f}/s), {st.bad} bad checksum'
        print(f'  {name:<10} {unit}, longest gap {st.gap:.1f} s, closed={st.closed}', flush=True)
    # 4th client on the 3-slot FLARM port: the oldest should be replaced.
    for extra in ('tcp2000.c', 'tcp2000.d'):
        threading.Thread(target=tcp_reader, args=(extra, 2000), daemon=True).start()
        time.sleep(4)
    time.sleep(4)
    print('  after a 3rd and 4th TCP 2000 client: closed =', {k: v.closed for k, v in stats.items() if k.startswith('tcp2000')},
          'lines c/d', stats['tcp2000.c'].lines, stats['tcp2000.d'].lines, flush=True)
    stop.set()
    time.sleep(3)
    s1, _ = status()
    print('end mem', s1['mem'], 'apps', s1['apps'], flush=True)


if __name__ == '__main__':
    main()
