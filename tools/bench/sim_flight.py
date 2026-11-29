"""Bench test: a whole simulated flight through the bridge.

A USB-RS232 adapter on J1 (crossover, e.g. the FLARM-USB-Updater) plays the
FLARM. It flies a small task from a demo airfield: ground, take-off and tow,
a leg to a waypoint with a thermal on the way, the way back, landing, and a
minute on the ground. The pilot's Goto is set to the waypoint through the
portal API, so the bridge computes the waypoint sentence ($GPRMB) itself.

What is checked:
  1. Every $GPRMB the bridge sends to INSTR1 (read from the portal's port
     monitor on /ws) has the right distance, bearing and closing speed for
     the position the simulated FLARM sent just before.
  2. INSTR1 is sent only position sentences and $GPRMB (its filter is
     "GPS only"), and no line is dropped.
  3. The bridge goes to "in flight" after take-off, stays there while
     circling, and back to "on the ground" 60 s after landing.
  4. App commands to the FLARM: settings and restart refused in flight,
     queries passed; everything passed again after landing.
  5. An app on TCP 2000 gets the traffic ($PFLAA) and the position.
  6. No restart, internal RAM above its 40 KB low-point target, and the
     position in /api/status follows the simulated one.

INSTR1 must have role Instrument with "send Goto" on (the default). The Goto
set at the start is cleared at the end.

    python tools/bench/sim_flight.py COM15
    python tools/bench/sim_flight.py COM15 --wp-km 5     # shorter flight
"""
import argparse, json, math, socket, sys, threading, time, urllib.request

import serial
import websocket

H = '192.168.4.1'
HOME = (44.7051, 6.6163)          # demo airfield, Alps
ELEV = 600.0
NM = 1852.0

lock = threading.Lock()
stop = False
sim = {'lat': HOME[0], 'lon': HOME[1], 'alt': ELEV, 'kmh': 0.0, 'trk': 45.0,
       'phase': 'ground', 'traffic': False}
samples = []                      # (t, lat, lon, kmh, trk) as sent
flarm_rx = []                     # (t, line) the bridge sent to the "FLARM"
mon = []                          # (t, port, dir, line) from /ws
app_lines = []                    # (t, line) seen by the app on TCP 2000
status_log = []                   # (t, status dict)
events = []                       # (t, text)


def log(text):
    t = time.time()
    events.append((t, text))
    print(time.strftime('%H:%M:%S ', time.localtime(t)) + text, flush=True)


def nmea(body):
    cs = 0
    for c in body.encode():
        cs ^= c
    return ('$%s*%02X\r\n' % (body, cs)).encode()


def dmm(deg, lat):
    d = int(abs(deg)); m = (abs(deg) - d) * 60
    if lat:
        return '%02d%07.4f' % (d, m), ('N' if deg >= 0 else 'S')
    return '%03d%07.4f' % (d, m), ('E' if deg >= 0 else 'W')


def bearing(a, b):
    la1, la2 = math.radians(a[0]), math.radians(b[0])
    dlo = math.radians(b[1] - a[1])
    y = math.sin(dlo) * math.cos(la2)
    x = math.cos(la1) * math.sin(la2) - math.sin(la1) * math.cos(la2) * math.cos(dlo)
    return (math.degrees(math.atan2(y, x)) + 360) % 360


def dist_m(a, b):
    la1, la2 = math.radians(a[0]), math.radians(b[0])
    dla, dlo = la2 - la1, math.radians(b[1] - a[1])
    h = math.sin(dla / 2) ** 2 + math.cos(la1) * math.cos(la2) * math.sin(dlo / 2) ** 2
    return 2 * 6371008.8 * math.asin(math.sqrt(h))


def offset(p, brg_deg, m):
    lat = p[0] + m * math.cos(math.radians(brg_deg)) / 111320.0
    lon = p[1] + m * math.sin(math.radians(brg_deg)) / (111320.0 * math.cos(math.radians(p[0])))
    return lat, lon


def angdiff(a, b):
    return abs((a - b + 180) % 360 - 180)


# ------------------------------------------------------------ simulated FLARM
def flarm_tx(ser):
    while not stop:
        t0 = time.time()
        with lock:
            s = dict(sim)
        tm = time.gmtime()
        hms = time.strftime('%H%M%S.00', tm); dmy = time.strftime('%d%m%y', tm)
        la, ns = dmm(s['lat'], True); lo, ew = dmm(s['lon'], False)
        kt = s['kmh'] / 1.852
        airborne_gps = 2 if s['kmh'] > 30 else 1
        out = [nmea('GPRMC,%s,A,%s,%s,%s,%s,%.1f,%.1f,%s,,,A' % (hms, la, ns, lo, ew, kt, s['trk'], dmy)),
               nmea('GPGGA,%s,%s,%s,%s,%s,1,09,0.9,%.1f,M,48.0,M,,' % (hms, la, ns, lo, ew, s['alt']))]
        if s['traffic']:
            out.append(nmea('PFLAU,2,1,%d,1,0,,0,,' % airborne_gps))
            out.append(nmea('PFLAA,0,420,-310,35,2,DDA1B2,%.0f,,30,0.8,1' % s['trk']))
            out.append(nmea('PFLAA,0,-900,650,-60,2,DDC3D4,%.0f,,28,-0.4,1' % ((s['trk'] + 20) % 360)))
        else:
            out.append(nmea('PFLAU,0,1,%d,1,0,,0,,' % airborne_gps))
        samples.append((t0, s['lat'], s['lon'], s['kmh'], s['trk']))
        for b in out:
            ser.write(b)
        time.sleep(max(0.0, 1.0 - (time.time() - t0)))


def flarm_reader(ser):
    buf = b''
    while not stop:
        buf += ser.read(512)
        while b'\n' in buf:
            line, buf = buf.split(b'\n', 1)
            flarm_rx.append((time.time(), line.decode('ascii', 'replace').strip()))


# ------------------------------------------------------------ observers
def ws_reader():
    while not stop:
        try:
            ws = websocket.create_connection('ws://%s/ws' % H, timeout=5)
            while not stop:
                try:
                    msg = ws.recv()
                except websocket.WebSocketTimeoutException:
                    continue
                if not msg:
                    break
                try:
                    j = json.loads(msg)
                except ValueError:
                    continue
                if j.get('topic') == 'mon':
                    mon.append((time.time(), j.get('port'), j.get('dir'), j.get('line', '').strip()))
            ws.close()
        except Exception as e:
            if not stop:
                log('ws: %s, reconnecting' % e)
                time.sleep(2)


def app_reader():
    while not stop:
        try:
            s = socket.create_connection((H, 2000), timeout=5)
            s.settimeout(1.0)
            buf = b''
            while not stop:
                try:
                    d = s.recv(4096)
                except socket.timeout:
                    continue
                if not d:
                    break
                buf += d
                while b'\n' in buf:
                    line, buf = buf.split(b'\n', 1)
                    app_lines.append((time.time(), line.decode('ascii', 'replace').strip()))
            s.close()
        except Exception as e:
            if not stop:
                log('app: %s, reconnecting' % e)
                time.sleep(2)


def get(path):
    with urllib.request.urlopen('http://%s%s' % (H, path), timeout=5) as r:
        return json.load(r)


def post(path, body):
    req = urllib.request.Request('http://%s%s' % (H, path), data=json.dumps(body).encode(),
                                 headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=5) as r:
        return json.load(r)


def status_poller():
    while not stop:
        try:
            status_log.append((time.time(), get('/api/status')))
        except Exception as e:
            log('status: %s' % e)
        for _ in range(10):
            if stop:
                return
            time.sleep(0.5)


PROBES = ['PFLAC,S,PRIV,0', 'PFLAR,0', 'PFLAC,R,RADIOID']


def probe(phase):
    t0 = time.time()
    s = socket.create_connection((H, 2000), timeout=5)
    time.sleep(1.0)
    for p in PROBES:
        s.sendall(nmea(p))
        time.sleep(0.3)
    time.sleep(2.0)
    s.close()
    time.sleep(1.0)
    got = [l for (t, l) in flarm_rx if t >= t0]
    res = {p: any(l.startswith('$' + p) for l in got) for p in PROBES}
    log('probe %-7s reached the FLARM: %s' % (phase, ', '.join('%s=%s' % (k, 'yes' if v else 'no') for k, v in res.items())))
    return res


# ------------------------------------------------------------ the flight
def set_state(**kw):
    with lock:
        sim.update(kw)


def fly(seconds, kmh_from, kmh_to, climb, steer=None, turn=0.0, phase=None, until=None):
    """Advance the simulated glider once a second. steer(pos) gives a track to
    hold; turn is degrees per second (circling). until(pos) ends early."""
    if phase:
        set_state(phase=phase)
        log('phase: ' + phase)
    for i in range(int(seconds)):
        if stop:
            return
        with lock:
            pos = (sim['lat'], sim['lon'])
            kmh = kmh_from + (kmh_to - kmh_from) * (i + 1) / seconds
            trk = steer(pos) if steer else (sim['trk'] + turn) % 360
            lat, lon = offset(pos, trk, kmh / 3.6)
            sim.update(lat=lat, lon=lon, kmh=kmh, trk=trk, alt=max(ELEV, sim['alt'] + climb))
        if until and until((lat, lon)):
            return
        time.sleep(1.0)


def main():
    global stop
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('port')
    ap.add_argument('--baud', type=int, default=19200)
    ap.add_argument('--wp-km', type=float, default=10.0)
    a = ap.parse_args()

    wp = offset(HOME, 45.0, a.wp_km * 1000)
    ser = serial.Serial(a.port, a.baud, timeout=0.2)
    for f, args in ((flarm_tx, (ser,)), (flarm_reader, (ser,)), (ws_reader, ()), (app_reader, ()), (status_poller, ())):
        threading.Thread(target=f, args=args, daemon=True).start()

    st0 = get('/api/status')
    log('bridge %s, up %d s, boot %s, link %s' % (st0.get('version'), st0['uptime_s'], st0['boot']['reason'], st0['link']))
    post('/api/nav/target', {'name': 'SIM WP', 'lat': round(wp[0], 6), 'lon': round(wp[1], 6)})
    log('Goto set: SIM WP %.5f %.5f, %.1f km at 045' % (wp[0], wp[1], a.wp_km))
    probes = {}
    t_mark = {}
    try:
        fly(60, 0, 0, 0, phase='ground')
        probes['ground'] = probe('ground')
        t_mark['fast'] = time.time() + 12     # 50 km/h is passed ~12 s into the roll
        fly(25, 0, 120, 0.5, steer=lambda p: 45.0, phase='take-off')
        fly(150, 120, 120, 3.0, steer=lambda p: 45.0, phase='tow')
        to_wp = lambda p: bearing(p, wp)
        set_state(traffic=True)
        fly(120, 100, 100, -0.8, steer=to_wp, phase='cruise to WP, traffic on',
            until=lambda p: dist_m(p, wp) < 3000)
        probes['flight'] = probe('flight')
        fly(120, 85, 85, 2.0, turn=18.0, phase='thermal (circling)')
        fly(900, 100, 100, -0.8, steer=to_wp, phase='cruise to WP',
            until=lambda p: dist_m(p, wp) < 150)
        t_mark['wp'] = time.time()
        set_state(traffic=False)
        home = lambda p: bearing(p, HOME)
        fly(900, 110, 110, -1.0, steer=home, phase='return home',
            until=lambda p: dist_m(p, HOME) < 1200)
        fly(40, 100, 0, -3.0, steer=home, phase='landing')
        t_mark['stopped'] = time.time()
        set_state(kmh=0.0, alt=ELEV)
        fly(75, 0, 0, 0, phase='on the ground')
        probes['landed'] = probe('landed')
        fly(5, 0, 0, 0)
    finally:
        try:
            post('/api/nav/target', {'active': False})
            log('Goto cleared')
        except Exception as e:
            log('Goto clear failed: %s' % e)
        stop = True
        time.sleep(1.5)
        ser.close()

    return report(st0, probes, t_mark, wp)


# ------------------------------------------------------------ checks
def pos_before(t, window=4.0):
    return [s for s in samples if t - window <= s[0] <= t]


def report(st0, probes, t_mark, wp):
    ok = True
    def check(cond, text):
        nonlocal ok
        ok &= bool(cond)
        print('  %s  %s' % ('PASS' if cond else 'FAIL', text))

    print('\nRESULTS')
    # 1. Waypoint sentences.
    rmb = [(t, l) for (t, p, d, l) in mon if p == 1 and d == 'tx' and l.startswith('$GPRMB')]
    bad, closing_bad, n_a = [], 0, 0
    for t, l in rmb:
        f = l.split('*')[0].split(',')
        if len(f) < 14 or f[1] != 'A':
            continue
        n_a += 1
        rng_nm, brg, close = float(f[10]), float(f[11]), float(f[12])
        cands = pos_before(t)
        if not cands:
            continue
        # The bridge uses the last position it had; accept the sentence when
        # any position sent in the 4 s before it gives the same figures.
        pos_ok = close_ok = False
        for s in cands:
            exp_nm = dist_m((s[1], s[2]), wp) / NM
            exp_brg = bearing((s[1], s[2]), wp)
            exp_close = s[3] / 1.852 * math.cos(math.radians(exp_brg - s[4]))
            p = abs(exp_nm - rng_nm) <= 0.15 and (exp_nm <= 0.3 or angdiff(exp_brg, brg) <= 3.0)
            pos_ok |= p
            close_ok |= p and abs(exp_close - close) <= 3.0
        if not pos_ok:
            s = cands[-1]
            bad.append((l, round(dist_m((s[1], s[2]), wp) / NM, 2), round(bearing((s[1], s[2]), wp), 1)))
        elif not close_ok:
            closing_bad += 1
    flight_s = (t_mark.get('stopped', time.time()) - samples[0][0]) if samples else 0
    check(n_a > 0.8 * flight_s, '%d waypoint sentences with status A over %.0f s (about 1 a second)' % (n_a, flight_s))
    check(not bad, 'distance within 0.15 NM and bearing within 3 deg of the simulated position (%d off)' % len(bad))
    for b in bad[:5]:
        print('        %s  expected %s NM %s deg' % b)
    check(closing_bad <= 3, 'closing speed matches ground speed along the bearing (%d off by > 3 kt)' % closing_bad)
    arrivals = [t for (t, l) in rmb if l.split(',')[13:14] == ['A']]
    print('        arrival flag A seen %d times (set inside 0.01 NM)' % len(arrivals))

    # 2. What INSTR1 was sent.
    tx1 = [l for (t, p, d, l) in mon if p == 1 and d == 'tx']
    kinds = sorted({l.split(',')[0] for l in tx1})
    allowed = {'$GPRMC', '$GPGGA', '$GPRMB', '$GPGSA', '$PGRMZ', '$GNRMC', '$GNGGA'}
    check(set(kinds) <= allowed, 'INSTR1 was sent only %s' % ', '.join(kinds))
    drops = [s['instr_tx'][0]['dropped'] for (t, s) in status_log if 'instr_tx' in s]
    check(drops and drops[-1] == drops[0], 'no line dropped on INSTR1 (%s)' % (drops[-1] if drops else '?'))

    # 3. Flight state.
    air = [(t, s['flight']['airborne']) for (t, s) in status_log]
    t_air = next((t for (t, a) in air if a and t > t_mark.get('fast', 0) - 15), None)
    check(t_air and t_air - t_mark['fast'] <= 25,
          'in flight %s s after passing 50 km/h' % (round(t_air - t_mark['fast']) if t_air else '-'))
    stop_t = t_mark.get('stopped', 0)
    gap = [t for (t, a) in air if t_air and t_air < t < stop_t and not a]
    check(not gap, 'stayed in flight through tow, thermal and cruise (%d polls on the ground)' % len(gap))
    t_gnd = next((t for (t, a) in air if not a and t > stop_t), None)
    check(t_gnd and 55 <= t_gnd - stop_t <= 80,
          'on the ground %s s after stopping' % (round(t_gnd - stop_t) if t_gnd else '-'))

    # 4. App commands.
    g, f, l = probes.get('ground', {}), probes.get('flight', {}), probes.get('landed', {})
    check(g and all(g.values()), 'on the ground: all three commands reach the FLARM')
    check(f and not f['PFLAC,S,PRIV,0'] and not f['PFLAR,0'] and f['PFLAC,R,RADIOID'],
          'in flight: setting and restart refused, query passed')
    check(l and all(l.values()), 'after landing: all three commands reach the FLARM')

    # 5. App stream.
    pflaa = [t for (t, x) in app_lines if x.startswith('$PFLAA')]
    rmc = [t for (t, x) in app_lines if x.startswith('$GPRMC')]
    check(len(pflaa) > 100, 'app on TCP 2000 got %d traffic lines and %d positions' % (len(pflaa), len(rmc)))

    # 6. Health.
    ups = [s['uptime_s'] for (t, s) in status_log]
    check(all(b >= a for a, b in zip(ups, ups[1:])) and ups[0] >= st0['uptime_s'],
          'no restart (uptime %d -> %d s)' % (ups[0], ups[-1]))
    mins = [s['mem']['int_min'] for (t, s) in status_log]
    frees = [s['mem']['int_free'] for (t, s) in status_log]
    check(min(mins) >= 40000, 'internal RAM free %d..%d, low point %d (target >= 40000)' % (min(frees), max(frees), min(mins)))
    perr = []
    for (t, s) in status_log:
        c = pos_before(t, 3.0)
        if c and s['gps']['fix']:
            perr.append(min(dist_m((x[1], x[2]), (s['gps']['lat'], s['gps']['lon'])) for x in c))
    check(perr and max(perr) < 100, '/api/status position within %.0f m of the simulated one' % (max(perr) if perr else -1))

    print('RESULT:', 'PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
