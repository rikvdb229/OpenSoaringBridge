import json, itertools, numpy as np
from concurrent.futures import ThreadPoolExecutor
import scenarios as S  # cable() and fshort()
from simlib import board, run
# power-on into an existing FLARM short (what the buggy batch actually simulated)
def poshort(case):
    vbat, m, rint = case
    c = S.cable(m); c["rsrc"] = rint
    o = dict(vsrc="PWL(0 0 1m 0 1.0001m %g)" % vbat, short_at=0, tstop="0.3", tstep="5u", **c)
    d = run(f"pos_{vbat}_{m}_{rint}".replace(".", "p"), board(o), vecs="v(v12) v(v5) v(v33) i(VIf1) i(VIf2) v(tptc) v(x1.on)")
    return case, d
def met(d, ts):
    t = d["time"]; i2 = d["i(VIf2)"]; i1 = d["i(VIf1)"]
    idx = np.where((t > ts + 1e-4) & (np.abs(i2) < 1.1))[0]
    tt = t[idx[0]] if len(idx) else t[-1]
    w = (t >= ts) & (t <= tt)
    return dict(ipk=float(np.abs(i2[t >= ts]).max()), trip_ms=float((tt-ts)*1e3),
                f1_i2t=float(np.trapezoid(i1[w]**2, t[w])), d6_i2t=float(np.trapezoid(i2[w]**2, t[w])),
                v12_min=float(d["v(v12)"][w].min()), u1_off=bool((d["v(x1.on)"][(t > ts)] < 0.5).any()),
                v33_min=float(d["v(v33)"][t > ts].min()), aborted=float(t[-1]))
pool = ThreadPoolExecutor(14)
cases = list(itertools.product([13.0, 14.4], [0.3, 1, 3], [0.02, 0.05, 0.15]))
F = [pool.submit(S.fshort, c) for c in cases]
P = [pool.submit(poshort, c) for c in cases]
W = pool.submit(S.weak, (8.0, 1.0, True))
out = dict(fs=[], pos=[])
for c, f in zip(cases, F):
    _, _, d = f.result(); out["fs"].append(dict(case=c, **met(d, 0.04)))
for c, f in zip(cases, P):
    _, d = f.result(); out["pos"].append(dict(case=c, **met(d, 0.001)))
out["weak_8_1_phone"] = W.result()[1]
json.dump(out, open("out/results2.json", "w"), indent=1)
for k in ("fs", "pos"):
    print("==", k)
    for r in out[k]: print({a: (round(b, 3) if isinstance(b, float) else b) for a, b in r.items()})
print("weak", out["weak_8_1_phone"])
