"""FLARM simulator on a serial port (the USB updater on a crossover cable).
usage: flarmsim.py <COM> <baud> <seconds> <n_traffic> [other_per_s]
Every second: GGA, RMC, GSA, PGRMZ, PFLAU, n PFLAA, and `other` unknown
telegrams. Prints what the bridge sends back."""
import sys, time, datetime
import serial

com, baud, secs, ntr = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]), int(sys.argv[4])
nother = int(sys.argv[5]) if len(sys.argv) > 5 else 1


def nmea(body):
    cs = 0
    for ch in body:
        cs ^= ord(ch)
    return ("$%s*%02X\r\n" % (body, cs)).encode()


s = serial.Serial(com, baud, timeout=0)
rx = b""
t0 = time.time()
tick = 0
sent_lines = 0
sent_bytes = 0
late = 0
while time.time() - t0 < secs:
    now = datetime.datetime.now(datetime.timezone.utc)
    hms = now.strftime("%H%M%S") + ".00"
    dmy = now.strftime("%d%m%y")
    out = [
        nmea("GPRMC,%s,A,5100.0000,N,00430.0000,E,0.0,0.0,%s,,,A" % (hms, dmy)),
        nmea("GPGGA,%s,5100.0000,N,00430.0000,E,1,09,1.0,120.0,M,47.0,M,," % hms),
        nmea("GPGSA,A,3,02,05,07,09,12,15,18,21,24,,,,1.8,1.0,1.5"),
        nmea("PGRMZ,410,F,2"),
        nmea("PFLAU,%d,1,2,1,0,,0,,," % ntr),
    ]
    for i in range(ntr):
        out.append(nmea("PFLAA,0,%d,%d,%d,2,DD%04X,%d,,25,1.2,1" % (
            500 + 137 * i, -800 + 91 * i, 20 * i - 100, 0x1000 + i, (i * 37) % 360)))
    for i in range(nother):
        out.append(nmea("PFLAE,A,0,0"))
    blob = b"".join(out)
    s.write(blob)
    sent_lines += len(out)
    sent_bytes += len(blob)
    tick += 1
    nxt = t0 + tick
    if time.time() > nxt:
        late += 1
    while time.time() < nxt:
        d = s.read(4096)
        if d:
            rx += d
        time.sleep(0.01)
s.close()
print("sim: %d s, %d lines, %d bytes sent (%.0f bytes/s of %d possible), late ticks %d" % (
    tick, sent_lines, sent_bytes, sent_bytes / max(tick, 1), baud // 10, late))
txt = rx.decode("ascii", "replace")
lines = [l for l in txt.replace("\r", "\n").split("\n") if l.strip()]
print("sim: bridge sent %d bytes, %d lines" % (len(rx), len(lines)))
seen = {}
for l in lines:
    k = l.split(",")[0][:14] if l.startswith("$") else "(binary)"
    seen[k] = seen.get(k, 0) + 1
print("sim: from bridge:", seen)
for l in lines[:6]:
    print("   ", repr(l[:80]))
