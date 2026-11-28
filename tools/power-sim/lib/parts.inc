* ---------------------------------------------------------------------------
* OpenSoaringBridge V1.0 (spin V4.0) - discrete part models for ngspice
* Values from the V4.0 netlist (regpass 2026-11-02) and part datasheets.
* ---------------------------------------------------------------------------

* SS34 Schottky (D1, D3, D5, D6). Fit: Vf ~0.27 V @ 0.1 A, ~0.45 V @ 3 A
* (datasheet max 0.55 V @ 3 A), Cj ~300 pF @ 0 V, VR 40 V.
.model SS34 D(IS=5u N=1.05 RS=0.03 CJO=300p M=0.5 VJ=0.4 BV=40 IBV=0.5m)
* Same diode, leakage scaled to the datasheet 85-100 C figure (mA range at VR).
.model SS34HOT D(IS=2m N=1.05 RS=0.03 CJO=300p M=0.5 VJ=0.4 BV=40 IBV=20m)

* SMAJ15A TVS (D2), unidirectional, K on +12V.
* VBR 16.7..18.5 V @ 1 mA, VC 24.4 V @ 16.4 A -> dynamic R ~0.36 ohm.
.model SMAJ15A_TYP D(IS=1e-12 N=1.3 RS=0.36 CJO=1.2n M=0.4 VJ=0.7 BV=17.6 IBV=1m)
.model SMAJ15A_MAX D(IS=1e-12 N=1.3 RS=0.36 CJO=1.2n M=0.4 VJ=0.7 BV=18.5 IBV=1m)

* F2 1812L110/33MR PTC: hold 1.1 A, trip 1.95 A, R 60 m..200 m,
* max trip time 0.5 s @ 8 A. Electro-thermal: node t = temperature (V = degC).
* Rth 350 K/W (trips between 1.1 and 1.95 A at 25 C), Cth 0.03 J/K (~0.47 s @ 8 A).
.subckt PTC_1812L110 a b t
Bptc a b I = v(a,b)/(0.1*(1+1e4/(1+exp(-(v(t)-125)/3))))
Bth 0 t I = v(a,b)*v(a,b)/(0.1*(1+1e4/(1+exp(-(v(t)-125)/3))))
Cth t 0 0.03 IC=25
Rth t amb 350
Vamb amb 0 25
.ends

* Ceramic capacitor with ESR/ESL. Use effective (DC-bias-derated) C.
.subckt CCER a b PARAMS: C=10u ESR=5m ESL=1n
L1 a n1 {ESL}
R1 n1 n2 {ESR}
C1 n2 b {C}
.ends

* Ceramic capacitor, ESR only (for decks with ideal switch models: no ESL)
.subckt CRC a b PARAMS: C=10u ESR=5m ESL=0
R1 a n2 {ESR}
C1 n2 b {C}
.ends
