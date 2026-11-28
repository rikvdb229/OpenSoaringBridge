"""+5V load-step transients on the reduced deck (input chain + TPS54302 CM model +
real output/feedback network + logic load through D5). Phone 0.05 -> 0.95 A in 1 us."""
import os, subprocess, itertools, json, numpy as np
from concurrent.futures import ThreadPoolExecutor
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
HERE = os.path.dirname(os.path.abspath(__file__))
T_ON, T_OFF, TSTOP = 9e-3, 12e-3, 15e-3


def deck(vin, cout, tag):
    st = f"0.05 + 0.90*min(1,max(0,(time-{T_ON})/1u)) - 0.90*min(1,max(0,(time-{T_OFF})/1u))"
    return f"""* +5V phone step vin={vin} cout={cout}
.include lib/parts.inc
.include lib/avg.inc
.include lib/cm.inc
Vsrc src 0 DC {vin}
Rsrc src p1f 0.2
D1 p1f v12 SS34
XC5 v12 0 CRC PARAMS: C=6u ESR=5m
R4 v12 en 100k
R2 en 0 20k
X1 v12 en v5 fb TPS54302_CM
XC1 v5 0 CRC PARAMS: C={cout/2} ESR=3m
XC2 v5 0 CRC PARAMS: C={cout/2} ESR=3m
C12 v5 0 100n
R1 v5 nfb 49.9
R3 nfb fb 75k
C4 nfb fb 100p
R5 fb 0 10k
* logic: D5 -> +5V_LOGIC -> TLV62569 (averaged) -> ESP32 0.1 A
D5 v5 v5l SS34
C8 v5l 0 6u
X2 v5l v33 TLV62569_AVG
C3v3 v33 0 27u
Besp v33 0 I = min(max(v(v33),0)/20, 0.1)
* phone via U3 (1 A limit), USB_VBUS caps
Bchg chgen 0 V = 3.3
X3 v5 vbus chgen AP22653_AVG
XC11 vbus 0 CRC PARAMS: C=15u ESR=3m
Bstep vbus 0 I = ({st})*min(1,max(0,(v(vbus)-3.3)/0.4))
.tran 0.2u {TSTOP} 0 0.2u UIC
.control
set wr_singlescale
set wr_vecnames
run
wrdata out/{tag}.txt v(v5) v(vbus) v(v5l) v(v33) v(x1.il) v(v12)
quit
.endc
.end
"""


def one(case):
    vin, cout = case
    tag = f"d2_{vin}_{int(cout*1e6)}"
    open(os.path.join(HERE, tag + ".cir"), "w").write(deck(vin, cout, tag))
    subprocess.run(["ngspice_con", tag + ".cir"], cwd=HERE, capture_output=True, text=True, timeout=300)
    h = open(os.path.join(HERE, "out", tag + ".txt")).readline().split()
    a = np.loadtxt(os.path.join(HERE, "out", tag + ".txt"), skiprows=1)
    d = {k: a[:, i] for i, k in enumerate(h)}
    t, v5 = d["time"], d["v(v5)"]
    pre = (t > T_ON - 1e-3) & (t < T_ON); on = (t > T_ON) & (t < T_OFF); off = t > T_OFF
    v0 = v5[pre].mean(); vss = v5[on & (t > T_OFF - 0.5e-3)].mean()
    return case, dict(tend=float(t[-1]), v5_pre=float(v0), droop_mV=float((v0 - v5[on].min())*1e3),
                      v5_loaded=float(vss), overshoot_mV=float((v5[off].max() - vss)*1e3),
                      vbus_min=float(d["v(vbus)"][on].min()), v5l_min=float(d["v(v5l)"][t > T_ON].min()),
                      v33_min=float(d["v(v33)"][t > T_ON].min()), startup_v5_max=float(v5[t < T_ON].max())), d


if __name__ == "__main__":
    cases = list(itertools.product([9, 13, 24], [20e-6, 30e-6, 40e-6]))
    with ThreadPoolExecutor(9) as p:
        res = list(p.map(one, cases))
    out = []
    for c, m, d in res:
        out.append(dict(case=c, **m)); print(c, {k: round(v, 3) for k, v in m.items()})
    json.dump(out, open("out/dyn2.json", "w"), indent=1)
    d = dict((c, d) for c, m, d in res)[(13, 30e-6)]
    fig, ax = plt.subplots(2, 1, figsize=(9, 6), sharex=True)
    ax[0].plot(d["time"]*1e3, d["v(v5)"], label="+5V"); ax[0].plot(d["time"]*1e3, d["v(vbus)"], label="USB_VBUS")
    ax[0].plot(d["time"]*1e3, d["v(v5l)"], label="+5V_LOGIC")
    ax[0].set_ylim(4.4, 5.4); ax[0].legend(fontsize=8); ax[0].grid(alpha=.3)
    ax[0].set_title("Phone 0.05 -> 0.95 A (1 us edge) at 9 ms, off at 12 ms; 13 V in, 30 uF effective on +5V", fontsize=10)
    ax[1].plot(d["time"]*1e3, d["v(x1.il)"], label="TPS54302 average inductor current [A]")
    ax[1].plot(d["time"]*1e3, d["v(v33)"], label="+3V3"); ax[1].legend(fontsize=8); ax[1].grid(alpha=.3)
    ax[1].set_xlabel("ms"); fig.tight_layout(); fig.savefig("out/phone_step.png", dpi=110)
