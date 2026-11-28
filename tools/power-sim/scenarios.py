"""OSB V1.0 power-path scenarios on the averaged board model.
Writes out/results.json and PNG plots in out/."""
import json, itertools, numpy as np
from concurrent.futures import ThreadPoolExecutor
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
from simlib import board, run, CEFF

RES = {}
LOOP_L = 0.7e-6     # H per metre of supply cable (two-wire loop, loosely routed)
LOOP_R = 0.066      # ohm per metre loop (2 x 0.5 mm^2 copper)
RFIX = 0.03 + 0.02  # battery internal + master switch / breaker / connectors


def cable(m):
    return dict(lcab=max(LOOP_L*m, 0.05e-6), rcab=LOOP_R*m, rsrc=RFIX)


def tcross(t, v, th, rising=True, after=0.0):
    m = t >= after
    tt, vv = t[m], v[m]
    idx = np.where(vv > th)[0] if rising else np.where(vv < th)[0]
    return float(tt[idx[0]]) if len(idx) else None


# ---------------------------------------------------------------- A. hot-plug
def hotplug(case):
    vbat, m, c5, tvs, flarm = case
    o = dict(vsrc=f"PWL(0 0 0.2m 0 0.2001m {vbat})", c5=c5, tvs=tvs, flarm=flarm,
             tstop="1.5m", tstep="5n", **cable(m))
    name = f"hp_{vbat}_{m}_{int(c5*1e7)}_{tvs[-3:]}_{int(flarm)}".replace(".", "p").replace("-", "n")
    vecs = "v(p1in) v(p1f) v(v12) i(VIf1) i(VIf2) v(i2f1) v(v12f) v(en) i(VItvs)"
    d = run(name, board(o), vecs=vecs)
    t = d["time"]
    itvs = d["i(VItvs)"]
    p_tvs = np.clip(d["v(v12)"]*np.clip(itvs, 0, None), 0, None)
    return case, dict(
        v12_peak=float(d["v(v12)"].max()),
        v12_end=float(d["v(v12)"][-1]),
        vd1_rev_max=float((d["v(v12)"] - d["v(p1f)"]).max()),
        inrush_peak=float(np.abs(d["i(VIf1)"]).max()),
        f1_i2t=float(d["v(i2f1)"][-1]),
        flarm_pin_peak=float(d["v(v12f)"].max()),
        tvs_peak_a=float(itvs.max()),
        tvs_energy_mj=float(np.trapezoid(p_tvs, t)*1e3),
        en_peak=float(d["v(en)"].max()),
    ), d


def reverse(case):
    vbat, m = case
    o = dict(vsrc=f"PWL(0 0 0.2m 0 0.2001m {-vbat})", tstop="1.5m", tstep="5n", **cable(m))
    name = f"rev_{vbat}_{m}".replace(".", "p")
    d = run(name, board(o), vecs="v(p1in) v(p1f) v(v12) i(VIf1)")
    return case, dict(p1f_min=float(d["v(p1f)"].min()),
                      d1_reverse_peak=float((d["v(v12)"] - d["v(p1f)"]).max()),
                      v12_min=float(d["v(v12)"].min()),
                      v12_max=float(d["v(v12)"].max())), d


# ------------------------------------------------------- B. slow input ramp
def ramp(phone):
    o = dict(vsrc="PWL(0 0 2 14 2.5 14 4.5 0)", tstop="4.5", tstep="200u", phone=phone,
             esp_avg=0.1, **cable(2))
    d = run(f"ramp_{int(phone)}", board(o), vecs="v(src) v(p1in) v(v12) v(en) v(v5) v(v33) v(rst) v(vbus) v(x1.on)")
    t, on = d["time"], d["v(x1.on)"]
    edges = np.where(np.diff((on > 0.5).astype(int)) != 0)[0]
    ev = [dict(t=float(t[i]), dir="on" if on[i+1] > 0.5 else "off",
               v_p1=float(d["v(p1in)"][i]), v_12=float(d["v(v12)"][i])) for i in edges]
    return phone, dict(events=ev, n_on=sum(e["dir"] == "on" for e in ev)), d


# --------------------------------------------- C. weak / high-impedance source
def weak(case):
    vbat, rint, phone = case
    o = dict(vsrc=f"PWL(0 0 1m 0 1.0001m {vbat})", rsrc=rint, rcab=0.13, lcab=1.4e-6,
             tstop="0.6", tstep="5u", phone=phone, esp_avg=0.1, esp_burst=0.3)
    name = f"weak_{vbat}_{rint}_{int(phone)}".replace(".", "p")
    d = run(name, board(o), vecs="v(p1in) v(v12) v(v5) v(v33) v(vbus) v(x1.on) v(rst)")
    t, on = d["time"], d["v(x1.on)"]
    if t[-1] < 0.59:
        return case, dict(aborted_at=float(t[-1])), d
    n_on = int(np.sum(np.diff((on > 0.5).astype(int)) == 1))
    m = t > 0.3
    return case, dict(n_on=n_on, v12_min_late=float(d["v(v12)"][m].min()),
                      v5_min_late=float(d["v(v5)"][m].min()),
                      v33_min_late=float(d["v(v33)"][m].min()),
                      vbus_min_late=float(d["v(vbus)"][m].min())), d


# ------------------------------------------------------- D. FLARM cable short
def fshort(case):
    vbat, m, rint = case
    c = cable(m); c["rsrc"] = rint
    o = dict(vsrc="PWL(0 0 1m 0 1.0001m %g)" % vbat, short_at="40m", tstop="0.4",
             tstep="10u", esp_avg=0.1, **c)
    name = f"fs_{vbat}_{m}_{rint}".replace(".", "p")
    d = run(name, board(o), vecs="v(p1in) v(v12) v(v12f) v(en) v(v5) v(v33) v(rst) i(VIf1) i(VIf2) v(i2f1) v(i2f2) v(tptc) v(x1.on)")
    t = d["time"]
    if t[-1] < 0.39:
        return case, dict(aborted_at=float(t[-1])), d
    # F2 has tripped once its current falls back under the 1.1 A hold current
    idx = np.where((t > 0.04 + 1e-4) & (np.abs(d["i(VIf2)"]) < 1.1))[0]
    ttrip = float(t[idx[0]]) if len(idx) else None
    w = (t >= 0.04) & (t <= (ttrip if ttrip else t[-1]))
    return case, dict(
        i_short_peak=float(np.abs(d["i(VIf2)"][t >= 0.04]).max()),
        f2_trip_ms=(ttrip - 0.04)*1e3 if ttrip else None,
        f1_i2t_during_short=float(np.trapezoid(d["i(VIf1)"][w]**2, t[w])),
        d6_i2t_during_short=float(np.trapezoid(d["i(VIf2)"][w]**2, t[w])),
        v12_min_during=float(d["v(v12)"][w].min()),
        u1_dropped=bool((d["v(x1.on)"][w] < 0.5).any()),
        v33_min=float(d["v(v33)"][t > 0.04].min()),
        esp_reset=bool((d["v(v33)"][t > 0.04] < 2.9).any()),
        v33_after=float(d["v(v33)"][-1]),
    ), d


# ---------------------------------------------------------------- E. PROG
def prog(hot):
    o = dict(p12_connected=False, usb_host=True, d5model="SS34HOT" if hot else "SS34",
             tstop="3", tstep="200u", esp_avg=0.1, esp_burst=0.35)
    d = run(f"prog_{int(hot)}", board(o), vecs="v(vbus) v(v5l) v(v5) v(v12) v(en) v(v12f) v(v33) v(rst) v(x1.on)")
    t = d["time"]; m = t > 2.5
    return hot, dict(v5=float(d["v(v5)"][m].mean()), v12=float(d["v(v12)"][m].mean()),
                     en=float(d["v(en)"].max()), flarm_pins=float(d["v(v12f)"][m].mean()),
                     v5l_min=float(d["v(v5l)"][t > 0.01].min()), v33_min=float(d["v(v33)"][t > 0.01].min()),
                     u1_ever_on=bool((d["v(x1.on)"] > 0.5).any())), d


def plot(d, keys, fname, title, xs=1e3, xl="ms", ylabel="V"):
    fig, ax = plt.subplots(figsize=(9, 4.2))
    for k, lab in keys:
        ax.plot(d["time"]*xs, d[k], label=lab, lw=1.1)
    ax.set_xlabel(xl); ax.set_ylabel(ylabel); ax.set_title(title, fontsize=10)
    ax.grid(alpha=.3); ax.legend(fontsize=8, loc="best")
    fig.tight_layout(); fig.savefig(f"out/{fname}.png", dpi=110); plt.close(fig)


if __name__ == "__main__":
    pool = ThreadPoolExecutor(14)
    hp_cases = list(itertools.product([13.0, 14.4], [0.3, 1, 3, 6], [6e-6, 3.5e-6],
                                      ["SMAJ15A_TYP", "SMAJ15A_MAX"], [True, False]))
    jobs = dict(
        hp=[pool.submit(hotplug, c) for c in hp_cases],
        rev=[pool.submit(reverse, c) for c in itertools.product([14.4], [0.3, 1, 3, 6])],
        ramp=[pool.submit(ramp, p) for p in (False, True)],
        weak=[pool.submit(weak, c) for c in itertools.product([9.0, 8.0, 7.6], [0.3, 0.6, 1.0], [True, False])],
        fs=[pool.submit(fshort, c) for c in itertools.product([13.0, 14.4], [0.3, 1, 3], [0.02, 0.05, 0.15])],
        prog=[pool.submit(prog, h) for h in (False, True)],
    )
    keep = {}
    for k, fl in jobs.items():
        RES[k] = []
        for f in fl:
            case, met, d = f.result()
            RES[k].append(dict(case=case, **met))
            keep[(k, json.dumps(case))] = d
        print(k, "done", flush=True)
    json.dump(RES, open("out/results.json", "w"), indent=1)

    # representative plots
    d = keep[("hp", json.dumps(hp_cases[hp_cases.index((14.4, 3, 3.5e-6, 'SMAJ15A_MAX', False))]))]
    plot(d, [("v(p1in)", "P1 terminal"), ("v(p1f)", "P1_FUSED"), ("v(v12)", "+12V (U1 VIN)"), ("v(v12f)", "+12V_FLARM")],
         "hotplug_worst", "Hot-plug 14.4 V, 3 m lead, C5 derated to 3.5 uF, SMAJ15A at max VBR, no FLARM")
    d = keep[("ramp", json.dumps(True))]
    plot(d, [("v(p1in)", "P1"), ("v(v12)", "+12V"), ("v(v5)", "+5V"), ("v(v33)", "+3V3"), ("v(vbus)", "USB_VBUS (phone)")],
         "slow_ramp_phone", "Input ramp 0-14-0 V (2 s each way), phone charging", xs=1, xl="s")
    d = keep[("fs", json.dumps((13.0, 1, 0.02)))]
    plot(d, [("v(v12)", "+12V"), ("v(v5)", "+5V"), ("v(v33)", "+3V3"), ("i(VIf2)", "F2 current [A]")],
         "flarm_short", "FLARM cable short at 40 ms (13 V, 1 m lead, stiff battery)", xs=1e3, xl="ms")
    d = keep[("weak", json.dumps((7.6, 1.0, True)))]
    plot(d, [("v(p1in)", "P1"), ("v(v12)", "+12V"), ("v(v5)", "+5V"), ("v(v33)", "+3V3")],
         "weak_battery", "Weak source 7.6 V / 1.0 ohm with phone charging", xs=1e3, xl="ms")
    d = keep[("prog", json.dumps(True))]
    plot(d, [("v(vbus)", "USB_VBUS (laptop)"), ("v(v5l)", "+5V_LOGIC"), ("v(v5)", "+5V"), ("v(v12)", "+12V"),
             ("v(en)", "U1 EN"), ("v(v33)", "+3V3")], "prog_hot", "PROG mode, hot D5 leakage", xs=1, xl="s")
    print("all done")
