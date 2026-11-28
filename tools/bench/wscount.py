"""How many WebSocket clients the bridge counts. Run it with no portal tab open: more than 1 means someone else holds a slot."""
import base64, os, re, socket, time
H="192.168.4.1"
s=socket.create_connection((H,80),timeout=4); k=base64.b64encode(os.urandom(16)).decode()
s.sendall(f"GET /ws HTTP/1.1\r\nHost: {H}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {k}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
s.settimeout(0.4); b=b""; t0=time.time()
while time.time()-t0<2.5:
    try: b+=s.recv(8192)
    except socket.timeout: pass
s.close()
print("bridge counts WebSocket clients (including this one):", re.findall(rb'"clients":(\d+)', b)[-3:])
