"""FLARM scenario simulator for app tests (updater on a crossover cable).
usage: flarmscene.py <COM> <baud> <seconds>

Own glider flies north from 51.0 N 4.5 E at 25 m/s, 800 m.
A 90 s cycle repeats:
   0-30 s  three gliders around, no alarm
  30-60 s  glider DDA001 comes head-on from 1500 m; alarm level 1, 2, 3
  60-90 s  it has passed; alarm clears
Prints one line per phase change and whatever the bridge sends."""
import datetime, math, sys, time
import serial

com, baud, secs = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])


def nmea(body):
    cs = 0
    for ch in body:
        cs ^= ord(ch)
    return ("$%s*%02X\r\n" % (body, cs)).encode()


def dm(v, lat):
    a = abs(v)
    d = int(a)
    m = (a - d) * 60
    return ("%02d%07.4f" if lat else "%03d%07.4f") % (d, m)


s = serial.Serial(com, baud, timeout=0)
t0 = time.time()
tick = 0
lat0, lon0 = 51.0, 4.5
phase_prev = ""
rx = b""
while time.time() - t0 < secs:
    now = datetime.datetime.now(datetime.timezone.utc)
    hms = now.strftime("%H%M%S") + ".00"
    dmy = now.strftime("%d%m%y")
    lat = lat0 + (25.0 * tick) / 111320.0
    c = tick % 90
    out = [
        nmea("GPRMC,%s,A,%s,N,%s,E,48.6,0.0,%s,,,A" % (hms, dm(lat, True), dm(lon0, False), dmy)),
        nmea("GPGGA,%s,%s,N,%s,E,1,09,1.0,800.0,M,47.0,M,," % (hms, dm(lat, True), dm(lon0, False))),
        nmea("PGRMZ,2625,F,2"),
    ]
    # background traffic: three gliders circling at fixed relative spots
    traffic = []
    for i, (rn, re, rv) in enumerate(((1800, -1200, 150), (-900, 2100, -80), (2600, 900, 320))):
        ang = (tick * 12 + i * 120) % 360
        traffic.append((0, rn + int(120 * math.cos(math.radians(ang))),
                        re + int(120 * math.sin(math.radians(ang))), rv, "DDB%03d" % (i + 1), (ang + 90) % 360, 28, 1.4))
    alarm, bearing, vert, dist, aid = 0, "", "", "", ""
    phase = "quiet"
    if 30 <= c < 60:
        d = max(60, 1500 - (c - 30) * 50)          # closing at 50 m/s
        tts = d / 50.0
        alarm = 3 if tts <= 8 else 2 if tts <= 13 else 1 if tts <= 18 else 0
        traffic.append((alarm, d, 10, 15, "DDA001", 180, 25, 0.0))
        if alarm:
            bearing, vert, dist, aid = "0", "15", str(d), "DDA001"
        phase = "approach, alarm level %d" % alarm
    elif 60 <= c < 70:
        traffic.append((0, -(c - 60) * 50 - 60, 10, 15, "DDA001", 180, 25, 0.0))
        phase = "passed"
    out.append(nmea("PFLAU,%d,1,2,1,%d,%s,%d,%s,%s,%s" % (
        len(traffic), alarm, bearing, 2 if alarm else 0, vert, dist, aid)))
    for (al, rn, re, rv, fid, trk, gs, climb) in traffic:
        out.append(nmea("PFLAA,%d,%d,%d,%d,2,%s,%d,,%d,%.1f,1" % (al, rn, re, rv, fid, trk, gs, climb)))
    s.write(b"".join(out))
    if phase != phase_prev:
        print("%s  %s" % (now.strftime("%H:%M:%S"), phase), flush=True)
        phase_prev = phase
    tick += 1
    nxt = t0 + tick
    while time.time() < nxt:
        d = s.read(4096)
        if d:
            rx += d
            while b"\n" in rx:
                line, rx = rx.split(b"\n", 1)
                txt = line.decode("ascii", "replace").strip()
                if txt:
                    print("   bridge -> FLARM: %s" % txt[:100], flush=True)
        time.sleep(0.01)
s.close()
print("scene ended", flush=True)
