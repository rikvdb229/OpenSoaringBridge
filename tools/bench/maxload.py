"""Every slot full with healthy clients: does everything still work, and what is left?"""
import base64, json, os, socket, sys, threading, time, urllib.request

H = "192.168.4.1"


def status():
    with urllib.request.urlopen(f"http://{H}/api/status", timeout=6) as r:
        return json.load(r)


def post(path, body):
    urllib.request.urlopen(urllib.request.Request(f"http://{H}{path}", body, {"Content-Type": "application/json"}), timeout=6).read()


def ws():
    s = socket.create_connection((H, 80), timeout=4)
    k = base64.b64encode(os.urandom(16)).decode()
    s.sendall(f"GET /ws HTTP/1.1\r\nHost: {H}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
              f"Sec-WebSocket-Key: {k}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
    return s


got = {}
stop = False


def reader(name, s):
    s.settimeout(0.5)
    got[name] = 0
    while not stop:
        try:
            d = s.recv(8192)
            if not d:
                got[name] = -abs(got[name]) - 1
                return
            got[name] += len(d)
        except socket.timeout:
            pass
        except OSError:
            got[name] = -abs(got[name]) - 1
            return


m0 = status()
print("start", m0["uptime_s"], m0["mem"], flush=True)
ports = [p["tcp_port"] for p in json.load(urllib.request.urlopen(f"http://{H}/api/ports", timeout=5))]
post("/api/rf/stream", b'{"enabled":true}')
socks = []
n_tcp = int(sys.argv[1]) if len(sys.argv) > 1 else 4
for p, cap in zip(ports, (3, 1, 1)):
    for i in range(cap):
        s = socket.create_connection((H, p), timeout=4)
        socks.append((f"tcp{p}.{i}", s))
        time.sleep(0.15)
    print(f"  after :{p}", status()["mem"], flush=True)
for i in range(4):
    socks.append((f"ws{i}", ws()))
    time.sleep(0.15)
ts = [threading.Thread(target=reader, args=x, daemon=True) for x in socks]
for t in ts:
    t.start()
time.sleep(3)
print("  all connected", status()["mem"], flush=True)
worst = 0
for i in range(10):
    t0 = time.time()
    for p in ("/api/waypoints", "/"):
        urllib.request.urlopen(f"http://{H}{p}", timeout=15).read()
    worst = max(worst, time.time() - t0)
print(f"  portal page + waypoints x10 under load: worst {worst*1000:.0f} ms", flush=True)
time.sleep(5)
st = status()
print("  end of load", st["uptime_s"], st["mem"], flush=True)
stop = True
time.sleep(1)
dead = [k for k, v in got.items() if v < 0]
quiet = [k for k, v in got.items() if v == 0]
print("  closed by bridge:", dead, " no data:", quiet)
print("  bytes:", {k: abs(v) for k, v in list(got.items())[:3]}, "...", {k: abs(v) for k, v in list(got.items())[-2:]})
for _, s in socks:
    s.close()
post("/api/rf/stream", b'{"enabled":false}')
time.sleep(8)
print("after close", status()["mem"], flush=True)
