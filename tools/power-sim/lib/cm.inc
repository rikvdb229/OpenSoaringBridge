* ---------------------------------------------------------------------------
* TPS54302 averaged peak-current-mode model.
* Control parameters lifted from TI's transient model (SLVMBL9, TPS54302_TRANS):
*   EA   G_U5_ABM2I1: gm 200 uA/V, +-40 uA, Ro 4 MEG (R_U5_Ro), 2 pF (C_U5_C8)
*   comp R_U5_R6 15k + capacitance multiplier (G_U5_ABM2I3 66 uS, R274 1.875 MEG,
*        C7 18 pF) = 15.15k in series with 2.23 nF  -> 30.15k + 2.23 nF total
*   clamps 0.439 V (low, D9) / 2.3 V (high, D10)
*   E_U6_ABM153: Ipk = 10.45 A/V * Vcomp - 3.458 A - slope
*   slope: RAMP 5 uA / 7.14 pF = 0.7 V/us, *7u*14*28000 -> 1.92 A/us; 400 kHz
* Sampling effect: Ridley He(s), wn = pi*fs, Qp = 1/(pi*(mc*(1-D)-0.5)),
* evaluated at the nominal point (13 V in, 5.07 V out): Qp ~ 0.2.
* VREF per datasheet 0.596 V (TI model uses 0.600 V).
* EN logic, UVLO and 5 ms soft start as in the datasheet (spin plan 6a).
* No sinking (Eco-mode, low-side off at 0 A). Pulse skipping not modelled.
* Pins: vin en out fb
* ---------------------------------------------------------------------------
.model DCLAMP D(IS=1e-14 N=1)
.subckt TPS54302_CM vin en out fb PARAMS: L=10u FS=400k VREF=0.596 TSS=5m QP=0.2 EFF=0.9 SSON=0
Bpu vin en I = v(vin)>4.1 ? (0.7u + 1.55u*(v(on)>0.5 ? 1 : 0)) : 0
Bonr onr 0 V = {SSON} > 0.5 ? 1 : (v(vin)>4.1) && (v(en) > (v(on)>0.5 ? 1.16 : 1.23)) ? 1 : 0
Ron onr on 1k
Con on 0 1n
Bss 0 ss I = v(on)>0.5 ? 1n/{TSS}*min(1,max(0,(1.05-v(ss))/0.05)) : -v(ss)/1k
Css ss 0 1n
Rss ss 0 1T
Bref ref 0 V = {SSON} > 0.5 ? {VREF} : {VREF}*min(max(v(ss),0),1)
* transconductance error amplifier + internal compensation
* EA: gm 200u, +-40u; sink current fades out between 0.50 and 0.44 V (low clamp, smooth)
Bea 0 comp I = v(on)>0.5 ? max(-40u*min(1,max(0,(v(comp)-0.439)/0.06)), min(40u, 200u*(v(ref)-v(fb)))) : -v(comp)/10k
Ro comp 0 4Meg
Cp comp 0 2p
Rc comp cz 30.15k
Cc cz 0 2.23n
Dch comp clh DCLAMP
Vch clh 0 1.73
* duty cycle and peak-current command -> average inductor current
Bd d 0 V = min(0.95, max(0.02, max(v(out),0)/max(v(vin), max(v(out),0)+0.3)))
Bic ic 0 V = 10.45*v(comp) - 3.458 - 1.92e6*v(d)/{FS} - min(2, max(0,v(vin)-max(v(out),0))*v(d)/({FS}*{L}))/2
* sampling-gain double pole at fs/2 (RLC on a voltage that stands for amps)
Ef1 f1 0 ic 0 1
Rf f1 f2 {sqrt(1/((3.14159*{FS})**2*1n)/1n)/{QP}}
Lf f2 f3 {1/((3.14159*{FS})**2*1n)}
Cf f3 0 1n
Bil il 0 V = v(on)>0.5 ? max(0, min(4.5, v(f3))) : 0
Bout 0 out I = v(il)
Bin vin 0 I = v(on)>0.5 ? (v(out)*v(il)/{EFF} + 0.5m)/max(v(vin),2) : 2u
.ends
