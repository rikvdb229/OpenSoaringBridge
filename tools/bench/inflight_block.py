"""Bench test: what an app may send to the FLARM on the ground and in flight.

    python tools/bench/inflight_block.py COM15            # app on WiFi, TCP 2000
    python tools/bench/inflight_block.py COM15 --ble FLARM-OSB-XXXX   # app on Bluetooth

A USB-serial adapter plays the FLARM (FLARM-USB-Updater on a crossover RJ45 cable,
pins 5/6 swapped, 12 V and 3.3 V not connected, into the FLARM socket). It sends
GGA/RMC/PFLAU at 1 Hz with the ground speed of each phase and records every line
the bridge passes to the FLARM. The PC must be on the bridge's WiFi (for
/api/status, and for the app in WiFi mode).

Phases: ground (0 km/h), flight (100 km/h until airborne), landed (0 km/h for
60 s). On the ground every command passes. In flight only $PFLAx,R queries and
$PFLAI,PILOTEVENT pass, a Goto ($GPRMB) is still taken, and $PFLAX with binary
frames does not start a session (WiFi mode). See port_config/app_link.hpp.
Bench 2026-11-28/29, v1.1.0: PASS over WiFi and Bluetooth.
"""
import argparse, asyncio, json, socket, sys, threading, time, urllib.request
import serial

ap = argparse.ArgumentParser()
ap.add_argument('port', help='serial port of the FLARM simulator')
ap.add_argument('--ble', metavar='NAME', help='send the app commands over Bluetooth to this device name')
ARGS = ap.parse_args()
PORT, BAUD = ARGS.port, 19200
CHAR = "0000ffe1-0000-1000-8000-00805f9b34fb"
BLE = {"client": None, "loop": None}
LAT, LON = 44.7051, 6.6163        # demo position, Alps
speed_kmh = 0.0
stop = False
rx_lines = []                     # (time, line) the bridge sent to the "FLARM"


def nmea(body):
    cs = 0
    for c in body.encode():
        cs ^= c
    return ('$%s*%02X\r\n' % (body, cs)).encode()


def dmm(deg, lat):
    d = int(abs(deg)); m = (abs(deg) - d) * 60
    return ('%02d%07.4f' % (d, m) if lat else '%03d%07.4f' % (d, m)), ('N' if deg >= 0 else 'S') if lat else ('E' if deg >= 0 else 'W')


def sim(ser):
    while not stop:
        t = time.gmtime()
        hms = time.strftime('%H%M%S.00', t); dmy = time.strftime('%d%m%y', t)
        la, ns = dmm(LAT, True); lo, ew = dmm(LON, False)
        kt = speed_kmh / 1.852
        ser.write(nmea('GPRMC,%s,A,%s,%s,%s,%s,%.1f,90.0,%s,,,A' % (hms, la, ns, lo, ew, kt, dmy)))
        ser.write(nmea('GPGGA,%s,%s,%s,%s,%s,1,09,0.9,1500.0,M,48.0,M,,' % (hms, la, ns, lo, ew)))
        ser.write(nmea('PFLAU,0,1,2,1,0,,0,,,'))
        time.sleep(1.0)


def reader(ser):
    buf = b''
    while not stop:
        buf += ser.read(512)
        while b'\n' in buf:
            line, buf = buf.split(b'\n', 1)
            rx_lines.append((time.time(), line.decode('ascii', 'replace').strip()))


def ble_send(lines):
    async def go():
        for l in lines:
            data = nmea(l)
            for i in range(0, len(data), 20):
                await BLE["client"].write_gatt_char(CHAR, data[i:i + 20], response=False)
                await asyncio.sleep(0.05)
            await asyncio.sleep(0.3)
    asyncio.run_coroutine_threadsafe(go(), BLE["loop"]).result(30)
    time.sleep(2.0)


def start_ble(name):
    from bleak import BleakClient, BleakScanner
    loop = asyncio.new_event_loop()
    BLE["loop"] = loop
    threading.Thread(target=loop.run_forever, daemon=True).start()
    async def connect():
        dev = await BleakScanner.find_device_by_name(name, timeout=15.0)
        if dev is None:
            raise SystemExit("Bluetooth: %s not found" % name)
        c = BleakClient(dev, timeout=20.0)
        await c.connect()
        await c.start_notify(CHAR, lambda *_: None)
        BLE["client"] = c
    asyncio.run_coroutine_threadsafe(connect(), loop).result(60)
    print("Bluetooth connected to", name)


def status():
    with urllib.request.urlopen('http://192.168.4.1/api/status', timeout=4) as r:
        return json.load(r)


def app_send(lines):
    if ARGS.ble:
        return ble_send(lines)
    s = socket.create_connection(('192.168.4.1', 2000), timeout=5)
    time.sleep(1.0)
    for l in lines:
        s.sendall(nmea(l))
        time.sleep(0.3)
    time.sleep(2.0)
    s.close()


PROBES = ['PFLAC,S,PRIV,0', 'PFLAR,0', 'PFLAC,R,RADIOID', 'PFLAI,PILOTEVENT']


def probe(phase):
    t0 = time.time()
    app_send(PROBES)
    time.sleep(1.5)
    got = [l for (t, l) in rx_lines if t >= t0]
    res = {p: any(l.startswith('$' + p) for l in got) for p in PROBES}
    print('  %-8s reached the FLARM: %s' % (phase, ', '.join('%s=%s' % (k, 'yes' if v else 'no') for k, v in res.items())))
    return res


def wait_airborne(want, limit):
    t0 = time.time()
    while time.time() - t0 < limit:
        try:
            f = status().get('flight', {})
            if f.get('airborne') == want:
                return time.time() - t0, f
        except Exception:
            pass
        time.sleep(2)
    return None, None


def tcp_flight_checks():
    """In flight, over TCP: a Goto is taken; $PFLAX + binary frames start no session."""
    ok = True
    # Goto from an app must still be taken in flight.
    before = status().get('rmb')
    s = socket.create_connection(('192.168.4.1', 2000), timeout=5); time.sleep(1)
    s.sendall(nmea('GPRMB,A,0.12,L,,TESTWP,4442.300,N,00636.980,E,1.5,270.0,0.0,V,A')); time.sleep(2.5)
    after = status().get('rmb'); s.close()
    print('  flight   Goto from app: rmb before', before, '-> during', after)
    ok &= bool(after) and after != before
    # Binary session request in flight: $PFLAX, then a bincom frame start (0x73) within 15 s.
    t0 = time.time()
    s = socket.create_connection(('192.168.4.1', 2000), timeout=5); time.sleep(1)
    s.sendall(nmea('PFLAX')); time.sleep(0.5)
    s.sendall(bytes([0x73, 0x0D, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00]) * 3); time.sleep(3)
    s.close(); time.sleep(1)
    got = [l for (t, l) in rx_lines if t >= t0]
    # A binary frame starts with 0x73 ('s'); the reader splits on newlines, so it shows as a line starting with 's'.
    leaked = any('PFLAX' in l for l in got) or any(l.startswith('s') for l in got)
    st = status()
    print('  flight   binary request reached the FLARM: %s | link afterwards: %s' % ('yes' if leaked else 'no', st.get('link')))
    ok &= (not leaked) and st.get('link') == 'NMEA'
    return ok


def main():
    global speed_kmh, stop
    if ARGS.ble:
        start_ble(ARGS.ble)
    ser = serial.Serial(PORT, BAUD, timeout=0.2)
    threading.Thread(target=sim, args=(ser,), daemon=True).start()
    threading.Thread(target=reader, args=(ser,), daemon=True).start()
    ok = True
    try:
        print('Phase 1: on the ground (0 km/h)')
        time.sleep(8)
        st = status(); print('  link', st.get('link'), '| gps fix', st.get('gps', {}).get('fix'), '| flight', st.get('flight'))
        r = probe('ground'); ok &= all(r.values())

        print('Phase 2: flying (100 km/h)')
        speed_kmh = 100.0
        dt, f = wait_airborne(True, 40); print('  airborne after %s s: %s' % (round(dt or -1), f))
        ok &= dt is not None
        r = probe('flight'); ok &= (not r['PFLAC,S,PRIV,0']) and (not r['PFLAR,0']) and r['PFLAC,R,RADIOID'] and r['PFLAI,PILOTEVENT']
        if not ARGS.ble:
            ok &= tcp_flight_checks()

        print('Phase 3: landed (0 km/h for 60 s)')
        speed_kmh = 0.0
        dt, f = wait_airborne(False, 90); print('  on the ground after %s s: %s' % (round(dt or -1), f))
        ok &= dt is not None
        r = probe('landed'); ok &= all(r.values())
    finally:
        stop = True
        time.sleep(1.2)
        ser.close()
    print('RESULT:', 'PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
