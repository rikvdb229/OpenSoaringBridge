"""A TCP client vanishes with no NMEA flowing: keepalive must free its slot."""
import os, socket, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bridge_bench as b

b.rejoin()
held = [socket.create_connection((b.HOST, 2000), timeout=4) for _ in range(3)]
time.sleep(1)
n0 = b.status()["tcp_clients"]
print("clients before", n0, flush=True)
subprocess.run(["netsh", "wlan", "disconnect", "interface=Wi-Fi"], capture_output=True)
time.sleep(70)  # peer silent for longer than keepalive needs
b.rejoin()
time.sleep(2)
st = b.status()
print("clients after 70 s away", st["tcp_clients"], st["mem"], flush=True)
b.check("keepalive freed dead clients", n0 == 3 and st["tcp_clients"] == 0, st["tcp_clients"])
for s in held:
    s.close()
print("failed", b.fails)
