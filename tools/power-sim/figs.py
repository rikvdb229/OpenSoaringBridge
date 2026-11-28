import glob, numpy as np, matplotlib
matplotlib.use("Agg"); import matplotlib.pyplot as plt
from simlib import board, run
def L(p): return np.load(max(glob.glob(p), key=__import__("os").path.getmtime))
def fig(series, title, fn, xs=1e3, xl="ms", xlim=None, ylim=None, d=None):
    f, ax = plt.subplots(figsize=(9, 3.8))
    for k, lab in series: ax.plot(d["time"]*xs, d[k], label=lab, lw=1.1)
    ax.set_title(title, fontsize=10); ax.set_xlabel(xl); ax.set_ylabel("V  (A where noted)")
    if xlim: ax.set_xlim(*xlim)
    if ylim: ax.set_ylim(*ylim)
    ax.grid(alpha=.3); ax.legend(fontsize=8); f.tight_layout(); f.savefig(f"out/fig_{fn}.png", dpi=110); plt.close(f)
d = L("out/cache/fs_13p0_1_0p05_*.npz")
fig([("v(v12)", "+12V"), ("v(v5)", "+5V"), ("v(v33)", "+3V3"), ("i(VIf2)", "F2 current [A]")],
    "FLARM cable short at 40 ms on a running board (13 V, 1 m lead, 50 mohm battery+switch)", "flarm_short", xlim=(35, 90), d=d)
d = L("out/cache/weak_7p6_0p3_1_*.npz")
fig([("v(p1in)", "P1"), ("v(v12)", "+12V"), ("v(v5)", "+5V"), ("v(v33)", "+3V3"), ("v(vbus)", "USB_VBUS")],
    "Weak source 7.6 V / 0.3 ohm with a phone charging: 12->5 V stage cycles on UVLO", "weak_cycling", xlim=(0, 120), d=d)
d = L("out/cache/prog_1_*.npz")
fig([("v(vbus)", "USB_VBUS (laptop)"), ("v(v5l)", "+5V_LOGIC"), ("v(v33)", "+3V3"), ("v(v5)", "+5V (leakage)"),
     ("v(v12)", "+12V (leakage)"), ("v(en)", "U1 EN")], "PROG: laptop on USB-A, no 12 V, hot D5 leakage, WiFi bursts", "prog", xs=1, xl="s", d=d)
d = L("out/cache/ramp_1_*.npz")
fig([("v(p1in)", "P1"), ("v(v12)", "+12V"), ("v(v5)", "+5V"), ("v(v33)", "+3V3"), ("v(vbus)", "USB_VBUS (phone)")],
    "Slow input ramp 0 -> 14 -> 0 V (2 s each way) with a phone charging", "ramp", xs=1, xl="s", d=d)
d = run("startseq", board(dict(vsrc="PWL(0 0 0.5m 0 0.5001m 13.0)", tstop="30m", tstep="1u")))
fig([("v(v12)", "+12V"), ("v(v5)", "+5V"), ("v(v5l)", "+5V_LOGIC"), ("v(v33)", "+3V3"), ("v(rst)", "ESP32 EN (R11/C17)")],
    "Power-up sequence, 13 V hot-plug at 0.5 ms", "startup", xlim=(0, 30), d=d)
t = d["time"]
print("t 3V3>3.0:", t[np.argmax(d["v(v33)"] > 3.0)]*1e3, "ms; t 3V3>3.2:", t[np.argmax(d["v(v33)"] > 3.2)]*1e3,
      "ms; t EN>0.75*VDD:", t[np.argmax(d["v(rst)"] > 2.47)]*1e3, "ms; +5V>4.9:", t[np.argmax(d["v(v5)"] > 4.9)]*1e3)
# Bode
r = np.load("out/bode_tr.npy", allow_pickle=True).item()
f, ax = plt.subplots(2, 1, figsize=(9, 6), sharex=True)
for k, v in r.items():
    c = eval(k)
    if c[1] != 1.2: continue
    fr, T = v[0], v[1]
    lab = f"{c[0]} V, {c[2]*1e6:.0f} uF"
    ax[0].semilogx(fr, 20*np.log10(np.abs(T)), label=lab); ax[1].semilogx(fr, np.degrees(np.unwrap(np.angle(T))), label=lab)
ax[0].axhline(0, color="k", lw=.6); ax[1].axhline(-180, color="r", lw=.6)
ax[0].set_ylabel("|T| dB"); ax[1].set_ylabel("phase deg"); ax[1].set_xlabel("Hz")
ax[0].set_title("TPS54302 loop gain at 1.2 A (averaged CM model from TI's internals; injection across R1)", fontsize=10)
ax[0].legend(fontsize=7, ncol=3); ax[0].grid(alpha=.3, which="both"); ax[1].grid(alpha=.3, which="both")
f.tight_layout(); f.savefig("out/fig_bode.png", dpi=110)
