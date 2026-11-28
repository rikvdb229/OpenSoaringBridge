import os
"""INSTR2 baud sweep through the SP3232: PC TCP 8881 -> bridge UART -> SP3232
-> Dtech COM2 (direction "out"), and COM2 -> SP3232 -> bridge -> TCP 8881
(direction "in"), then both at once ("duplex").

Each line is $PTEST,<dir>,<seq>,<payload>*CS so loss, corruption and
reordering all show. Rate is a fraction of the line's byte capacity.
Usage: python baudsweep.py 4800 9600 ... [--load 0.5] [--n 200] [--noset]
"""
import argparse, json, socket, subprocess, sys, threading, time, urllib.request
import serial

BRIDGE = '192.168.4.1'
COM = 'COM2'


def cs(body):
    c = 0
    for ch in body.encode():
        c ^= ch
    return f'{c:02X}'


def line(d, seq):
    body = f'PTEST,{d},{seq:05d},ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'
    return f'${body}*{cs(body)}\r\n'


def http(method, path, body=None, timeout=5):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(f'http://{BRIDGE}{path}', data=data, method=method,
                                 headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read() or b'null')


def wait_bridge(want_baud=None, limit=90):
    t0 = time.time()
    n = 0
    while time.time() - t0 < limit:
        try:
            p = http('GET', '/api/ports', timeout=3)
            if want_baud is None or p[2]['baud'] == want_baud:
                return True
        except Exception:
            pass
        n += 1
        if n % 4 == 0:
            subprocess.run(['netsh', 'wlan', 'connect', 'name=' + os.environ.get('OSB_SSID', 'OpenSoaringBridge-XXXX')], capture_output=True)
        time.sleep(2)
    return False


def set_baud(b):
    # filter 0: nothing from the FLARM goes to INSTR2, so only test lines flow.
    r = http('POST', '/api/config', {'ports': [{}, {}, {'index': 2, 'role': 1, 'baud': b, 'filter': 0,
                                                        'forward_waypoint': False, 'tcp_port': 8881}]})
    if r.get('reboot_in_s', 0) > 0:
        time.sleep(r['reboot_in_s'] + 4)
    return wait_bridge(b)


def parse(buf, d):
    """Count good lines of direction d in raw bytes."""
    good, bad, seqs = 0, 0, []
    for raw in buf.split(b'\n'):
        raw = raw.strip(b'\r')
        if not raw:
            continue
        s = raw.decode('ascii', 'replace')
        i = s.find('$PTEST,' + d + ',')
        if i < 0:
            if 'PTEST' in s or (s and not s.startswith('$')):
                bad += 1
            continue
        s = s[i:]
        if '*' not in s:
            bad += 1; continue
        body, c = s[1:].rsplit('*', 1)
        if cs(body) != c[:2] or len(body) != len('PTEST,X,00000,ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'):
            bad += 1; continue
        good += 1
        seqs.append(int(body.split(',')[2]))
    order = all(a < b for a, b in zip(seqs, seqs[1:]))
    return good, bad, order


def run(baud, n, load, modes):
    out = {}
    lb = len(line('O', 0))
    rate = load * (baud / 10) / lb          # lines per second
    ser = serial.Serial(COM, baud, timeout=0.05)
    ser.reset_input_buffer()
    sock = socket.create_connection((BRIDGE, 8881), timeout=5)
    sock.settimeout(0.05)
    time.sleep(0.5)

    def drain_ser(stop, acc):
        while not stop.is_set():
            acc.extend(ser.read(4096))

    def drain_sock(stop, acc):
        while not stop.is_set():
            try:
                b = sock.recv(4096)
                if not b:
                    break
                acc.extend(b)
            except socket.timeout:
                pass

    def send_sock(d):
        t0 = time.time()
        for i in range(n):
            sock.sendall(line(d, i).encode())
            dt = t0 + (i + 1) / rate - time.time()
            if dt > 0:
                time.sleep(dt)

    def send_ser(d):
        t0 = time.time()
        for i in range(n):
            ser.write(line(d, i).encode())
            dt = t0 + (i + 1) / rate - time.time()
            if dt > 0:
                time.sleep(dt)

    for mode in modes:
        acc_s, acc_t = bytearray(), bytearray()
        stop = threading.Event()
        th = [threading.Thread(target=drain_ser, args=(stop, acc_s)),
              threading.Thread(target=drain_sock, args=(stop, acc_t))]
        for t in th: t.start()
        t0 = time.time()
        if mode == 'out':
            send_sock('O')
        elif mode == 'in':
            send_ser('I')
        else:
            a = threading.Thread(target=send_sock, args=('O',)); b = threading.Thread(target=send_ser, args=('I',))
            a.start(); b.start(); a.join(); b.join()
        time.sleep(1.5 + lb * 20 / (baud / 10))
        stop.set()
        for t in th: t.join()
        secs = time.time() - t0
        res = {}
        if mode in ('out', 'duplex'):
            res['out'] = parse(bytes(acc_s), 'O')
        if mode in ('in', 'duplex'):
            res['in'] = parse(bytes(acc_t), 'I')
        out[mode] = res
        print(f'  {baud:>6} {mode:<6} {rate:5.1f} lines/s ' +
              ' '.join(f'{k}: {g}/{n} ok, {b} bad, order {"ok" if o else "BROKEN"}' for k, (g, b, o) in res.items()) +
              f'  ({secs:.0f} s)', flush=True)
    ser.close()
    sock.close()
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('bauds', nargs='+', type=int)
    ap.add_argument('--n', type=int, default=200)
    ap.add_argument('--load', type=float, default=0.5)
    ap.add_argument('--noset', action='store_true')
    ap.add_argument('--modes', default='out,in,duplex')
    a = ap.parse_args()
    for b in a.bauds:
        if not a.noset:
            print(f'set INSTR2 to {b}', flush=True)
            if not set_baud(b):
                print('  bridge did not come back', flush=True); continue
        try:
            run(b, a.n, a.load, a.modes.split(','))
        except Exception as e:
            print(f'  {b}: error {e!r}', flush=True)


if __name__ == '__main__':
    main()
