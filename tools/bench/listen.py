"""Log the COM3 console without resetting the board. argv: SECONDS FILE"""
import sys, time, serial
s = serial.Serial()
s.port, s.baudrate, s.timeout = "COM3", 115200, 0.2
s.dtr = False; s.rts = False
s.open()
t0 = time.time()
with open(sys.argv[2], "wb") as f:
    while time.time() - t0 < float(sys.argv[1]):
        d = s.read(4096)
        if d: f.write(d); f.flush()
s.close()
