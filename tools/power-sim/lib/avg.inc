* ---------------------------------------------------------------------------
* Averaged (non-switching) regulator models for long-time-scale scenarios.
* Switching detail comes from the TI transient models in separate decks.
* ---------------------------------------------------------------------------

* TPS54302 averaged. Pins: vin en out
* EN: 0.7 uA pull-up + 1.55 uA hysteresis current when enabled (datasheet 6a),
* thresholds 1.23 V rising / 1.16 V falling; VIN UVLO ~4.1 V.
* 5 ms fixed soft start, Vout 0.596*(1+75/10) = 5.07 V, no sink (Eco-mode),
* current limit ~4.5 A, efficiency 0.88, Iq 0.5 mA.
.subckt TPS54302_AVG vin en out PARAMS: VOUT=5.07 TSS=5m EFF=0.88
Bpu vin en I = v(vin)>4.1 ? (0.7u + 1.55u*(v(on)>0.5 ? 1 : 0)) : 0
Bonr onr 0 V = (v(vin)>4.1) && (v(en) > (v(on)>0.5 ? 1.16 : 1.23)) ? 1 : 0
Ron onr on 1k
Con on 0 1n
Bss 0 ss I = v(on)>0.5 ? 1n/{TSS}*min(1,max(0,(1.05-v(ss))/0.05)) : -v(ss)/1k
Css ss 0 1n
Bio io 0 V = v(on)>0.5 ? max(0, min(4.5, 10*({VOUT}*min(v(ss),1) - v(out)))) : 0
Bout 0 out I = v(io)
Bin vin 0 I = v(on)>0.5 ? (v(out)*v(io)/{EFF} + 0.5m)/max(v(vin),2) : 2u
.ends

* TLV62569 averaged. Pins: vin out  (EN tied to VIN on the board)
* UVLO 2.45 V rising / 2.3 V falling, ~1 ms soft start, 100 % duty dropout
* (Rdson HS ~0.1 ohm + L2 DCR 0.03 ohm), current limit 2.5 A, eff 0.9.
.subckt TLV62569_AVG vin out PARAMS: VOUT=3.33 TSS=1m EFF=0.90
Bonr onr 0 V = v(vin) > (v(on)>0.5 ? 2.3 : 2.45) ? 1 : 0
Ron onr on 1k
Con on 0 1n
Bss 0 ss I = v(on)>0.5 ? 1n/{TSS}*min(1,max(0,(1.05-v(ss))/0.05)) : -v(ss)/1k
Css ss 0 1n
* dropout: fixed 50 mV allowance (0.13 ohm x ~0.4 A); avoids an algebraic loop through io
Bvt vtg 0 V = min({VOUT}*min(v(ss),1), v(vin) - 0.05)
Bio io 0 V = v(on)>0.5 ? max(0, min(2.5, 10*(v(vtg) - v(out)))) : 0
Bout 0 out I = v(io)
Bin vin 0 I = v(on)>0.5 ? (v(out)*v(io)/{EFF} + 0.1m)/max(v(vin),1) : 1u
.ends

* AP22653 (U3) averaged current-limit switch. Pins: in out en
* ~1.0 A limit (R9 25.5 k), ~0.1 ohm on, reverse blocking, EN active high.
.subckt AP22653_AVG in out en PARAMS: ILIM=1.0
Bsw in out I = min(1,max(0,(v(en)-1.0)/0.4))*min(1,max(0,(v(in)-2.3)/0.4))*max(0, min({ILIM}, (v(in)-v(out))/0.1))
.ends

* Phone on USB-A: input cap + AICL-style charger, wants up to 1.2 A,
* backs off as VBUS falls from 4.7 V to 4.4 V.
.subckt PHONE vbus PARAMS: IMAX=1.2
Cph vbus 0 10u
Bph vbus 0 I = {IMAX}*min(1, max(0, (v(vbus)-4.4)/0.3))
.ends

* ESP32-S3 module load on +3V3: iavg plus WiFi TX bursts (pulse source in deck).
