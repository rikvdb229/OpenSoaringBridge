"""Listen-only tap on the FLARM's transmit line (updater on J2, straight cable).
Logs everything except the routine once-a-second lines; notes binary data.
usage: flarmtap.py <COM> <baud> <seconds>"""
import sys, time, datetime
import serial

com, baud, secs = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
ROUTINE = ("$GPGGA", "$GPRMC", "$PGRMZ", "$PFLAU", "$PFLAA", "$GPGSA")
s = serial.Serial(com, baud, timeout=0)
buf = b""
t0 = time.time()
routine = 0
last_note = time.time()
binbytes = 0


def stamp():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%H:%M:%S")


while time.time() - t0 < secs:
    d = s.read(4096)
    if d:
        buf += d
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            printable = sum(1 for c in raw if 32 <= c < 127 or c == 13)
            if len(raw) and printable < len(raw) * 0.9:
                binbytes += len(raw) + 1
                continue
            l = raw.decode("ascii", "replace").strip()
            if not l:
                continue
            if l.startswith(ROUTINE):
                routine += 1
                continue
            print("%s  FLARM: %s" % (stamp(), l[:140]), flush=True)
        if len(buf) > 600:                      # binary without line ends
            binbytes += len(buf)
            buf = b""
    if time.time() - last_note > 30:
        print("%s  ... %d routine lines, %d binary bytes in the last 30 s" % (stamp(), routine, binbytes), flush=True)
        routine = 0
        binbytes = 0
        last_note = time.time()
    time.sleep(0.02)
s.close()
