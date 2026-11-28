"""Netlist builder + ngspice runner for the OSB V1.0 power-path simulations."""
import os, subprocess, numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")
os.makedirs(OUT, exist_ok=True)

# Effective (DC-bias derated) ceramic values, Samsung CL-series curves, rough.
CEFF = dict(
    C5=6e-6,     # 10u 50V X5R 1206 @ 12 V   (worst case for hot-plug: 4u)
    C1=15e-6, C2=15e-6,   # 22u 25V X5R 1206 @ 5 V
    C8=6e-6,     # 10u 25V X5R 0805 @ 5 V
    C11=15e-6,   # 22u 25V X5R 1206 @ 5 V
    C3V3=27e-6,  # C7 10u 0805 + C15 22u 0603 10V + C20 10u 0805 @ 3.3 V
)


def board(o):
    """Averaged board deck. o: dict of scenario options."""
    g = dict(vsrc="DC 0", rsrc=0.03, lcab=1.6e-6, rcab=0.13, c5=CEFF["C5"],
             tvs="SMAJ15A_TYP", flarm=True, short_at=None, phone=False,
             chg_en=True, usb_host=False, esp_avg=0.08, esp_burst=0.0,
             p12_connected=True, d5model="SS34", tstop="50m", tstep="2u", tps="avg", ptc=True,
             extra="", vecs="")
    g.update(o)
    rs = g["rsrc"] + g["rcab"] if g["p12_connected"] else 1e9
    L = []
    a = L.append
    a("* OSB V1.0 averaged power path")
    a(".include lib/parts.inc")
    a(".include lib/avg.inc")
    a(".include lib/cm.inc")
    # 12 V source, battery + cable (series R, L)
    a(f"Vsrc src 0 {g['vsrc']}")
    a(f"Rsrc src s1 {rs}")
    a(f"Lcab s1 p1in {g['lcab']}")
    a("Cp1 p1in 0 10p")
    # P1 -> F1 (0452005, ~15 mohm cold) -> P1_FUSED -> D1 -> +12V
    a("VIf1 p1in f1a 0")
    a("Rf1 f1a f1b 15m")
    a("Lf1 f1b p1f 2n")
    a("D1 p1f v12 SS34")
    a("VItvs v12 tvsk 0")
    a(f"D2 0 tvsk {g['tvs']}")
    a(f"XC5 v12 0 CCER PARAMS: C={g['c5']} ESR=5m ESL=1n")
    a("C6 v12 0 100n")
    a("R4 v12 en 100k")
    a("R2 en 0 20k")
    if g["tps"] == "cm":
        a("X1 v12 en v5 fb TPS54302_CM")
        a("R1 v5 nfb 49.9")
        a("R3 nfb fb 75k")
        a("C4 nfb fb 100p")
        a("R5 fb 0 10k")
    else:
        a("X1 v12 en v5 TPS54302_AVG")
    # PROG back-feed path: +5V -> L1 -> SW -> high-side FET body diode -> VIN (+12V)
    a("Dbody v5 v12 DBODY")
    a(".model DBODY D(IS=1e-12 N=1.0 RS=0.1)")
    # +5V
    a(f"XC1 v5 0 CCER PARAMS: C={CEFF['C1']+CEFF['C2']} ESR=3m ESL=0.5n")
    a("C12 v5 0 100n")
    if g["tps"] != "cm":
        a("Rfb v5 0 85k")
    a(f"D5 v5 v5l {g['d5model']}")
    a("D3 vbus v5l SS34")
    a(f"C8 v5l 0 {CEFF['C8']}")
    a("X2 v5l v33 TLV62569_AVG")
    a(f"C3v3 v33 0 {CEFF['C3V3']}")
    # ESP32 load: avg + bursts (burst node 0/1)
    a(f"Besp v33 0 I = min(max(v(v33),0)/20, {g['esp_avg']} + {g['esp_burst']}*v(burst))")
    a("Vburst burst 0 PULSE(0 1 20m 1u 1u 2m 10m)")
    # ESP32 EN RC: R11 10k, C17 1u + C13 100n
    a("R11 v33 rst 10k")
    a("C17 rst 0 1.1u")
    # U3 AP22653 -> USB_VBUS
    a(f"Bchg chgen 0 V = {'v(v33)' if g['chg_en'] else '0'}")
    a("X3 v5 vbus chgen AP22653_AVG")
    a(f"C11 vbus 0 {CEFF['C11']}")
    a("C10 vbus 0 100n")
    a("Rvs vbus 0 200k")
    if g["phone"]:
        a("XPH vbus PHONE")
    if g["usb_host"]:
        a("Vhost host 0 PWL(0 0 1m 0 1.05m 5.0)")
        a("Rhost host vbus 0.25")
    # F2 -> D6 -> +12V_FLARM -> cable -> FLARM
    a("VIf2 v12 f2a 0")
    if g["ptc"]:
        a("XF2 f2a fptc tptc PTC_1812L110")
    else:
        a("RF2 f2a fptc 0.1")
        a("Vtp tptc 0 25")
    a("D6 fptc v12f SS34")
    if g["flarm"]:
        a("Lfc v12f fc1 1.6u")
        a("Rfc fc1 fc2 0.13")
        a("Cfl fc2 0 10u")
        a("Rfl fc2 0 130")
    if g["short_at"] is not None:
        ts = float(str(g['short_at']).replace('m', 'e-3'))
        a(f"Vsh shc 0 PWL(0 0 {ts:.9g} 0 {ts+1e-6:.9g} 1)")
        a("Ssh v12f 0 shc 0 SWSH")
        a(".model SWSH SW(VT=0.5 VH=0.01 RON=0.02 ROFF=1e9)")
    # I^2t integrators for F1 and F2 (V = A^2 s)
    a("Bi2f1 0 i2f1 I = i(VIf1)*i(VIf1)")
    a("Ci2f1 i2f1 0 1 IC=0")
    a("Bi2f2 0 i2f2 I = i(VIf2)*i(VIf2)")
    a("Ci2f2 i2f2 0 1 IC=0")
    a(g["extra"])
    a(f".tran {g['tstep']} {g['tstop']} 0 {g['tstep']} UIC")
    return "\n".join(L)


DEFAULT_VECS = ("v(src) v(p1in) v(p1f) v(v12) v(en) v(v5) v(v5l) v(v33) v(rst) "
                "v(vbus) v(v12f) i(VIf1) i(VIf2) v(i2f1) v(i2f2) v(tptc) "
                "v(x1.on) v(x2.on)")


def run(name, deck, vecs=DEFAULT_VECS, timeout=1800):
    import hashlib
    key = hashlib.sha1((deck + vecs).encode()).hexdigest()[:12]
    cache = os.path.join(OUT, "cache", f"{name}_{key}.npz")
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    if os.path.exists(cache):
        z = np.load(cache)
        return {k: z[k] for k in z.files}
    cir = os.path.join(HERE, f"{name}.cir")
    dat = f"out/{name}.txt"
    deck += f"""
.control
set wr_singlescale
set wr_vecnames
option numdgt=7
run
wrdata {dat} {vecs}
quit
.endc
.end
"""
    with open(cir, "w") as f:
        f.write(deck)
    r = subprocess.run(["ngspice_con", f"{name}.cir"], cwd=HERE, capture_output=True,
                       text=True, timeout=timeout)
    path = os.path.join(HERE, dat)
    if not os.path.exists(path):
        raise RuntimeError(f"{name}: no output\n{r.stdout[-3000:]}\n{r.stderr[-3000:]}")
    with open(path) as f:
        hdr = f.readline().split()
    d = np.loadtxt(path, skiprows=1)
    os.remove(path)
    res = {h: d[:, i] for i, h in enumerate(hdr)}
    res["_aborted"] = np.array([any(s in (r.stdout + r.stderr) for s in ("aborted", "too small"))])
    np.savez_compressed(cache, **res)
    return res
