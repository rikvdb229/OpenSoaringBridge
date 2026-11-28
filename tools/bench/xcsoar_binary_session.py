"""Play XCSoar's part on TCP 2000: NMEA query, $PFLAX, binary pings, then
count the flights (SELECTRECORD until NACK), then EXIT, and time how long
NMEA takes to come back. usage: xcsim.py [noexit]"""
import socket, sys, time

H = ("192.168.4.1", 2000)
START, ESC = 0x73, 0x78
PING, EXIT, SELECT, RECINFO, ACK, NACK = 0x01, 0x12, 0x20, 0x21, 0xA0, 0xB7


def crc16(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def frame(mtype, seq, payload=b""):
    hdr = bytes([(8 + len(payload)) & 0xFF, (8 + len(payload)) >> 8, 1, seq & 0xFF, seq >> 8, mtype])
    c = crc16(hdr + payload)
    body = hdr + bytes([c & 0xFF, c >> 8]) + payload
    out = bytearray([START])
    for b in body:
        if b == ESC:
            out += bytes([ESC, 0x55])
        elif b == START:
            out += bytes([ESC, 0x31])
        else:
            out.append(b)
    return bytes(out)


def nmea(b):
    c = 0
    for ch in b:
        c ^= ord(ch)
    return ("$%s*%02X\r\n" % (b, c)).encode()


class Rx:
    def __init__(self, s):
        self.s, self.buf = s, b""

    def read(self, secs):
        t = time.time()
        while time.time() - t < secs:
            try:
                d = self.s.recv(4096)
                if d:
                    self.buf += d
            except socket.timeout:
                pass

    def frames(self):
        """Parse and remove complete frames from the buffer."""
        out = []
        while True:
            i = self.buf.find(bytes([START]))
            if i < 0:
                return out
            raw = bytearray()
            j = i + 1
            need = None
            while j < len(self.buf):
                b = self.buf[j]
                if b == START:
                    break
                if b == ESC and j + 1 < len(self.buf):
                    b = {0x55: ESC, 0x31: START}.get(self.buf[j + 1], self.buf[j + 1])
                    j += 1
                raw.append(b)
                j += 1
                if need is None and len(raw) >= 2:
                    need = raw[0] | (raw[1] << 8)
                if need is not None and len(raw) >= need:
                    break
            if need is None or len(raw) < need:
                if j < len(self.buf) and self.buf[j] == START:
                    self.buf = self.buf[j:]
                    continue
                return out
            out.append((raw[5], bytes(raw[8:need])))
            self.buf = self.buf[j:]


s = socket.create_connection(H, timeout=5)
s.settimeout(0.1)
rx = Rx(s)
t0 = time.time()


def log(msg):
    print("%6.1f s  %s" % (time.time() - t0, msg), flush=True)


rx.read(2.5)
n_lines = rx.buf.count(b"\n")
log("connected; %d NMEA lines in 2.5 s" % n_lines)
s.sendall(nmea("PFLAE,R") + nmea("PFLAV,R"))
rx.read(1.5)
log("version answer: %s" % [l for l in rx.buf.decode("ascii", "replace").splitlines() if "PFLAV" in l][-1:])
rx.buf = b""
s.sendall(nmea("PFLAX"))
log("sent $PFLAX")
seq = 1
ok = False
for i in range(10):
    s.sendall(frame(PING, seq))
    seq += 1
    rx.read(0.5)
    fr = rx.frames()
    if any(t == ACK for t, _ in fr):
        log("binary ping acknowledged on try %d" % (i + 1))
        ok = True
        break
if not ok:
    log("NO ping acknowledgement in 10 tries; leftover bytes: %r" % rx.buf[:80])
else:
    count = 0
    for idx in range(64):
        s.sendall(frame(SELECT, seq, bytes([idx])))
        seq += 1
        got = None
        for _ in range(20):
            rx.read(0.1)
            fr = rx.frames()
            if fr:
                got = fr[-1][0]
                break
        if got != ACK:
            log("flight %d: %s -> end of list" % (idx, "NACK" if got == NACK else "no answer"))
            break
        s.sendall(frame(RECINFO, seq))
        seq += 1
        info = b""
        for _ in range(20):
            rx.read(0.1)
            fr = rx.frames()
            if fr:
                info = fr[-1][1]
                break
        count += 1
        if idx < 3:
            log("flight %d: %s" % (idx, info[2:].decode("ascii", "replace").strip("\x00")[:70]))
    log("flights on the FLARM: %d" % count)
hold = [int(a[5:]) for a in sys.argv if a.startswith("hold=")]
if hold and ok:
    log("holding the binary session idle for %d s (a ping every 5 s)" % hold[0])
    t_h = time.time()
    acks = 0
    while time.time() - t_h < hold[0]:
        s.sendall(frame(PING, seq))
        seq += 1
        rx.read(5.0)
        acks += sum(1 for t, _ in rx.frames() if t == ACK)
    log("hold done, %d pings acknowledged" % acks)
if "noexit" in sys.argv:
    log("leaving WITHOUT sending EXIT (closing the socket)")
    s.close()
    sys.exit(0)
s.sendall(frame(EXIT, seq))
t_exit = time.time()
log("sent EXIT")
rx.buf = b""
back = None
while time.time() - t_exit < 130:
    rx.read(1.0)
    if b"$GP" in rx.buf or b"$PFLAU" in rx.buf:
        back = time.time() - t_exit
        break
log("NMEA back %.0f s after EXIT" % back if back else "NMEA did NOT come back within 130 s")
s.close()
