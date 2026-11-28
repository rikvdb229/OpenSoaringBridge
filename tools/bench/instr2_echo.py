"""Does the Dtech (COM2) receive its own transmission? Send 20 test lines
from COM2 and dump everything COM2 reads meanwhile."""
import sys, time, serial
from instr2_baud import line

baud = int(sys.argv[1]) if len(sys.argv) > 1 else 9600
ser = serial.Serial('COM2', baud, timeout=0.05)
ser.reset_input_buffer()
got = bytearray()
t_end = time.time() + 0.5
while time.time() < t_end:
    got.extend(ser.read(4096))
print('idle 0.5 s:', bytes(got)[:200])
got.clear()
for i in range(20):
    ser.write(line('I', i).encode())
    t = time.time() + 0.15
    while time.time() < t:
        got.extend(ser.read(4096))
t = time.time() + 1
while time.time() < t:
    got.extend(ser.read(4096))
text = bytes(got)
print('bytes read while sending:', len(text))
print('own I-lines heard back:', text.count(b'$PTEST,I,'))
print('other $ lines:', [l[:20] for l in text.split(b'\n') if l.startswith(b'$') and b'PTEST' not in l][:6])
print('sample:', text[:300])
