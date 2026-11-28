"""TPS54302 loop gain by time-domain injection across R1 (as at bring-up, D15),
on the averaged current-mode model. T = -V(v5)/V(ninj) at the injection frequency."""
import os, subprocess, itertools, uuid, numpy as np
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__))
FREQS = np.logspace(np.log10(500), np.log10(100e3), 20)
TSETTLE = 7e-3


def deck(vin, iload, cout, f, amp, tag):
    ncyc = max(8, int(np.ceil(f*1e-3)))
    tstop = TSETTLE + ncyc/f
    tmax = min(1e-6, 1/(f*100))
    return f"""* loop gain vin={vin} iload={iload} cout={cout} f={f}
.include lib/parts.inc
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
Vinj v5 ninj SIN(0 {amp} {f} 0)
R1 ninj nfb 49.9
R3 nfb fb 75k
C4 nfb fb 100p
R5 fb 0 10k
Bload v5 0 I = v(v5) > 1 ? {iload} : {iload}*v(v5)
.tran {tmax} {tstop} 0 {tmax} UIC
.control
set wr_singlescale
set wr_vecnames
option numdgt=9
run
linearize v(v5) v(ninj)
wrdata out/{tag}.txt v(v5) v(ninj)
quit
.endc
.end
""", ncyc


def point(args):
    vin, iload, cout, f = args
    tag = "bt_" + uuid.uuid4().hex[:8]
    txt, ncyc = deck(vin, iload, cout, f, 0.01, tag)
    cir = os.path.join(HERE, tag + ".cir")
    open(cir, "w").write(txt)
    try:
        subprocess.run(["ngspice_con", tag + ".cir"], cwd=HERE, capture_output=True, text=True, timeout=60)
        d = np.loadtxt(os.path.join(HERE, "out", tag + ".txt"), skiprows=1)
    except Exception:
        subprocess.run(["taskkill", "/F", "/FI", f"WINDOWTITLE eq {tag}*"], capture_output=True)
        try: os.remove(cir)
        except OSError: pass
        return f, np.nan+0j, np.nan
    os.remove(cir); os.remove(os.path.join(HERE, "out", tag + ".txt"))
    t, y, x = d[:, 0], d[:, 1], d[:, 2]
    m = t >= t[-1] - ncyc/f          # integer number of cycles at the end
    t, y, x = t[m], y[m], x[m]
    e = np.exp(-2j*np.pi*f*t)
    Y = np.trapezoid((y - y.mean())*e, t); X = np.trapezoid((x - x.mean())*e, t)
    return f, -Y/X, y.mean()


def sweep(vin, iload, cout, pool):
    res = list(pool.map(point, [(vin, iload, cout, f) for f in FREQS]))
    res = [r for r in res if np.isfinite(r[1])]
    f = np.array([r[0] for r in res]); T = np.array([r[1] for r in res])
    return f, T, np.nanmean([r[2] for r in res])


def margins(f, T):
    mag = 20*np.log10(np.abs(T)); ph = np.degrees(np.unwrap(np.angle(T)))
    i = np.where((mag[:-1] > 0) & (mag[1:] <= 0))[0]
    if not len(i):
        return None, None, None
    i = i[0]
    lf = np.log10(f)
    fc = 10**np.interp(0, [mag[i+1], mag[i]], [lf[i+1], lf[i]])
    pm = 180 + np.interp(np.log10(fc), lf, ph)
    pm = (pm + 180) % 360 - 180
    # gain margin: |T| where phase crosses -180 (above fc)
    php = (ph + 180)
    gm = None
    for k in range(len(f)-1):
        if f[k] > fc and php[k] > 0 >= php[k+1]:
            gm = -np.interp(0, [php[k+1], php[k]], [mag[k+1], mag[k]]); break
    return fc, pm, gm


if __name__ == "__main__":
    import sys
    cases = list(itertools.product([9, 13, 24], [0.3, 1.2, 1.6], [20e-6, 30e-6, 40e-6]))
    if len(sys.argv) > 1 and sys.argv[1] == "quick":
        cases = [(13, 1.2, 30e-6)]
    out = {}
    with ThreadPoolExecutor(15) as pool:
        print(f"{'Vin':>4} {'Iload':>5} {'Cout':>5} {'Vout':>7} {'fc kHz':>7} {'PM':>6} {'GM dB':>6}")
        futs = {c: [pool.submit(point, (*c, f)) for f in FREQS] for c in cases}
        for c in cases:
            res = [x.result() for x in futs[c]]
            res = [r for r in res if np.isfinite(r[1])]
            f = np.array([r[0] for r in res]); T = np.array([r[1] for r in res]); vo = np.nanmean([r[2] for r in res])
            fc, pm, gm = margins(f, T)
            out[c] = (f, T, vo, fc, pm, gm)
            print(f"{c[0]:4} {c[1]:5} {c[2]*1e6:5.0f} {vo:7.3f} {fc/1e3 if fc else float('nan'):7.2f} "
                  f"{pm if pm is not None else float('nan'):6.1f} {gm if gm is not None else float('nan'):6.1f}", flush=True)
    np.save("out/bode_tr.npy", {str(k): v for k, v in out.items()}, allow_pickle=True)
