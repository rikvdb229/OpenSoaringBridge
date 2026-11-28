for i in $(seq 1 60); do
  L=$(curl -s -m 3 http://192.168.4.1/api/status | python -c "import sys,json; print(json.load(sys.stdin)['link'])" 2>/dev/null)
  [ "$L" = OFFLINE ] && { echo ready; exit 0; }
  [ -z "$L" ] && netsh wlan connect name="OpenSoaringBridge-8D39" interface="Wi-Fi" >/dev/null
  sleep 4
done; echo "not ready: $L"; exit 1
