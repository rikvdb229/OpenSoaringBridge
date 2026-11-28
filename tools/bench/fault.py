"""Plant a deliberate fault in app_main.cpp to build a throwaway image. argv: hang | crash | unhealthy | clean

Always finish with `clean`, and never commit a tree with BENCHFAULT in it.
"""
import os, sys

P = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "firmware", "main", "app_main.cpp")
mode = sys.argv[1]
raw = open(P, "rb").read()
crlf = raw.count(b"\r\n") > raw.count(b"\n") / 2
t = raw.decode("utf-8").replace("\r\n", "\n")

LOOP = "        esp_task_wdt_reset();\n        // Refresh the bridge-computed $GPRMB"
HANG = ("        esp_task_wdt_reset();\n"
        "        if (esp_timer_get_time() > 60000000LL) { for (;;) vTaskDelay(1000); } /*BENCHFAULT*/\n"
        "        // Refresh the bridge-computed $GPRMB")
# Crashes before the 30 s health check, so the image is still unconfirmed.
CRASH = ("        esp_task_wdt_reset();\n"
         "        if (esp_timer_get_time() > 10000000LL) { abort(); } /*BENCHFAULT*/\n"
         "        // Refresh the bridge-computed $GPRMB")
GATE = "if (!wifi_ap::started() || ram < kOtaMinInternalRam) {"
BAD = "if (true /*BENCHFAULT*/ || !wifi_ap::started() || ram < kOtaMinInternalRam) {"

if mode == "hang":
    assert t.count(LOOP) == 1
    t = t.replace(LOOP, HANG)
elif mode == "crash":
    assert t.count(LOOP) == 1
    t = t.replace(LOOP, CRASH)
elif mode == "unhealthy":
    assert t.count(GATE) == 1
    t = t.replace(GATE, BAD)
elif mode == "clean":
    t = t.replace(HANG, LOOP).replace(CRASH, LOOP).replace(BAD, GATE)
    assert "BENCHFAULT" not in t
else:
    sys.exit("hang | crash | unhealthy | clean")
open(P, "wb").write((t.replace("\n", "\r\n") if crlf else t).encode("utf-8"))
print("mode", mode)
