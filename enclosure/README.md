# OpenSoaringBridge enclosure

Parametric build123d model of the OSB V1.0 (spin V4.0) enclosure: base, lid, and an optional
bolt-on mounting ear (print 2). It is built in the EasyEDA board-STEP frame:
the board spans X 0..70 and Y −55..0, and the PCB top surface is at Z = 1.59.
Connector openings are computed from the board's own 3D models.

```powershell
cd enclosure
python -m venv .venv; .venv\Scripts\pip install -r requirements.txt
.venv\Scripts\python cache_board.py ..\EDA\OpenSoaringBridge_V1.0_2026-11-02.step   # once per board export
.venv\Scripts\python enclosure.py   # out/{base,lid,ear}.{step,stl}, assemblies, interference report
.venv\Scripts\python render.py      # out/render_*.png previews
```

To review in Fusion:
- `out/enclosure_with_board.step` (~85 MB): enclosure plus the PCB and its parts, each a named body. The R/C passives are left out to keep the file size down; the interference check covers them.
- `out/enclosure_assembly.step` (6 MB): the enclosure parts only. Insert the 45 MB board STEP from `EDA/` next to it to see every part; it lands in the same coordinates.
After a PCB change: export the 3D STEP again (EasyEDA → Export → 3D File → STEP),
then re-run `cache_board.py` and `enclosure.py`. The interference check must
report `0 overlaps`.

## Design

- 87.2 × 60 × 24.2 mm outside. Walls, floor and top are 2 mm, printed in ASA on an FDM printer (see "Printing"). It also suits PA12 SLS/MJF.
- The base and lid split at the PCB top surface. Every connector opening touches the split or sits wholly inside one wall, so the lid lifts straight off with the cables still attached.
- **Stepped joint.** The base keeps a 0.9 mm outer rim, 2 mm high, and the lid's inner skirt drops inside it with 0.2 mm clearance. This locates the lid and closes the seam.
- The lid pillars clamp the PCB onto the base standoffs. 4 screws do the whole job. The walls keep a 0.25 mm gap at the joint, so the pillars clamp the PCB whatever its thickness tolerance (1.6 ±0.16 mm).
- The left wall's outer face is flush with the J1/J2 RJ45 fronts.
- **Antenna end (right, +X).** The ESP32's PCB antenna overhangs the board edge. Espressif recommends 15 mm of clearance to the housing all round, and plastic close to the antenna detunes it a little. The box keeps 6 mm in front of the antenna tip (`ANTENNA_GAP`; it was 1.6 mm), 18 mm at the sides, about 12 mm to the lid and 5.6 mm to the floor. There are no openings. The end wall says ANTENNA and "keep clear of metal".
- **Reachable from outside:** the microSD (the card sticks out through a slot; the lid's inner skirt is open under it, so the lid lifts off with the card in) and the recovery button (SW4), through a recessed Ø4 opening (an arch, open to the lid's lower edge) you press with a pen tip, so it can't be pressed by accident in flight.
- **Internal:** SW1 PROG/RUN and RESET/BOOT. Take the lid off to reach them.
- **LEDs:** LED1 (red, STATUS) and LED2 (yellow-green, WIFI) are side-view parts that shine out of the front board edge. Each has a window in the front wall, 1.8 mm wide, 1.3 mm high inside and 2.0 mm outside, leaving a 1.7 mm divider between the two (3.5 mm LED pitch). No light pipes are needed. To seal a window, fill it with a drop of clear UV resin.
- **Lid holes:** a Ø3.8 mm screwdriver hole over each of the 8 terminal screws, for a blade up to 3.5 mm, plus the 4 assembly screws. The holes were Ø4.6 mm, which left a 0.4 mm web that broke on the first print; now it is 1.2 mm.
- **Labels,** engraved:
  - Port names over each opening, on the walls: Arial Bold, 0.6 mm deep.
  - FLARM and DISPLAY are on the lid top, along the left edge above the two RJ45 jacks, read from the jack side.
  - Pin names on the lid, beside each terminal's screwdriver hole: `− +` on 12V IN, `GND TX RX` on INSTR1/2. RX and TX are from the bridge's side, so the instrument's TX goes to RX.
  - The LEDs are not labelled: red is status, yellow-green is WiFi. The names do not fit beside the windows at a readable size.
  - Everything on the lid top is Verdana Bold, 4.2 mm or larger, 1.0 mm deep. The lid top prints on the bed, and the text tile (2026-11-22, ASA, textured plate) showed that only this reads there: 3 mm text failed in every font, and heavier fonts closed up.
  - For contrast, wipe paint-marker into the engraving and wipe the surface clean.
  - `text_test.py` writes `out/text_test.3mf`, a flat 2 mm tile that compares five fonts at 3 and 4.2 mm, engraved in the bed face 0.6 mm deep (left) and 1.0 mm deep (right). Print it to choose the font and technique before changing the labels.

## Printing

The material is **ASA**, light-coloured, on a Bambu P1S with the stock nozzle.

- **Not carbon-filled** (PA6-CF, PA12-CF, PETG-CF). Carbon fibre is conductive: it absorbs 2.4 GHz, detunes the antenna a few mm away, and makes the walls slightly conductive next to 12 V. Glass-filled nylon is fine for RF but needs a hardened nozzle.
- Not PETG: it softens at 70–80 °C, too low for a cockpit in the sun.
- Print the base floor-down and the lid top-down, so neither needs supports inside. Keep the door closed and the chamber warm against warping; a brim helps at the corners.
- **Smooth PEI plate, no glue.** The floor comes out flat and glossy, so the label sticks to it (see "Labels"). Wash the plate with dish soap and water first and do not touch the print area; the bed at 100 °C, the 5 mm brim and a closed door keep the corners down. The first box (Sunlu ASA, 2026-11-28) did not lift anywhere and its lid text reads well. On the smooth plate the first layer needs Bambu's full 0.5 mm line width: at 0.42 mm it showed gaps between the lines.
- `out/enclosure_plate.3mf` holds the base and the lid, already in print orientation (lid top-down). `out/enclosure_plate_x3.3mf` holds three boxes (about 4.5 h). `out/lid_plate.3mf` holds the lid alone, for a new lid on a base you already have. `out/ears_plate.3mf` holds the two optional ears, counterbore-up. All are geometry only: pick the printer, ASA and the settings in Bambu Studio.
- `python bambu_plates.py` turns those into ready Bambu Studio projects in `out/bambu/`, with the printer (P1S 0.4), Bambu ASA, the smooth PEI plate ("High Temp Plate" in Bambu Studio) and the print settings already set. The bed is at 100 °C and the part fan at no more than 35 %. (Projects made before 2026-11-28 heated the bed to only 45 °C, ran the fan up to 100 % and had a generic start G-code without the P1S nozzle wipe and bed levelling: the command-line slicer does not merge a profile's parents and templates, so the script now does it. Make those projects again.) The settings are "0.20mm Standard" plus the changes listed in `PROCESS` in that script: 4 walls, Arachne, a slower first layer, more elephant-foot compensation and a slower bridge, all for the text in the lid top, plus a 5 mm outer brim against warping. It runs Bambu Studio's command-line slicer, so Bambu Studio must be installed in `C:\Program Files\Bambu Studio`.
- **Sunlu ASA:** the first boxes had weak layers; a test fin snapped flat even at 280 °C. `python bambu_plates.py --sunlu` makes `<name>_sunlu.3mf` projects at 270 °C, with the flow ratio from Bambu Studio's flow-rate calibration (0.9775, against Bambu ASA's 0.95) and the flow capped at 10 mm³/s (the three boxes take about 5 h). Dry the spool and print from the running dryer: a fresh roll is not always dry. For another brand, run the flow-rate calibration (coarse and fine) once and put its ratio in `SUNLU`.
- Before the full print, print `out/test_corner.3mf`: the corner at J1 with one standoff, one floor boss, one lid pillar and a piece of ear. Set the real inserts and drive both screws (see "Hardware" for adjusting the holes).
- To compare the layer strength of two filaments, run `python test_bar.py`, then print `out/bambu/test_bar.3mf` (or `test_bar_sunlu.3mf`) once in each. It makes two 2 mm fins, as thick as the walls, that print standing up. Break them sideways by hand: a fin that bends before it snaps has good layer bonding.

## Labels

The underside has a flat area of about 63 × 58 mm between the ears: X 9.2 to 72.4 in the
board frame (the board spans X 0 to 70), clear of the M3 insert holes, which sit under the
ears. The outer 1 mm is the rounded edge. Wipe it clean before applying a label.

- **WiFi label**: the unit's WiFi name and password, and a QR code that joins the network.
  `tools/labels/wifi_label.py` reads the units over USB, one after another, and prints two
  labels per unit on HERMA 5076 sheets (99.1 × 38.1 mm): one for the box, one for its papers.
  The content stays in the left 56 mm; cut the box copy at the dashed line, to 58 × 38 mm.
- With the ears mounted, the underside faces the panel bracket and cannot be read in the
  cockpit. Keep a copy of the password elsewhere too.

## Installing

Point the antenna end into the cockpit, towards where the phone is. Keep it clear of metal: not against the instrument panel, a metal bracket or the fuselage, and not in a closed carbon compartment. The ear on the antenna end puts its screws and the panel bracket about 10 mm from the antenna, so use a non-metal bracket there if you can.

## Hardware

| Qty | Part | Where |
|---|---|---|
| 4 | M2×10 pan head, head up to Ø4.0 (Phillips DIN 7985, or Torx) | lid → PCB → base |
| 4 | Heat-set insert M2, 3 mm long, Ø3.2 | standoff tops |
| 4 | M3×8 Torx round head (T10) | ears → base (optional) |
| 4 | Heat-set insert M3, 3 mm long, Ø4.2 | floor, from below (optional, with the ears) |

The ears take M4 / #8 screws to the panel bracket (Ø4.3 slots).

The inserts and the M3 screws are common sizes from heat-set insert and Torx screw assortments.

- **Lid screws.** M2×10 pan-head Phillips. Each
  head sits 11 mm down a Ø4.4 bore in its pillar (seat at Z 7.0) and the tip ends at the
  bottom of the insert. Use a PH0 driver with a shaft under 4 mm. For M2×12 screws set
  `M2_SCREW_L = 12`. Countersunk heads do not suit the flat seat.
  - The screw hole is Ø2.6. The screw must drop through it by hand: if it does not, clear
    the hole with a 2.5 mm drill. Never force the screw, or the pillar splits along its layers.
  - The seat prints over the open head bore (the lid prints top-down). It is bridged in two
    layers, a slot and then a square, so it does not sag into the hole. A plain ring did,
    on the first Sunlu ASA lid (2026-11-28).
  - Three pillars are a straight Ø6.0, merged into the side wall. The one at J1 is Ø4.8
    below the seat and Ø5.8 above it, 0.2 mm from the jack. All four were Ø4.4 below the
    seat, and one snapped.
- **Inserts.** The M2 inserts are pressed into the standoff tops and the PCB sits on them,
  so a screw cannot pull one out. The M3 inserts are pressed into the floor from below,
  flush, and the ear plate holds them the same way. The holes are Ø2.9 mm (M2) and
  Ø3.9 mm (M3), 0.3 mm under the insert diameter. Each hole starts with a 0.6 mm deep
  lead-in just over the insert diameter (Ø3.3 / Ø4.3), so the insert stands straight before
  you push it in. Set each insert flush: stop the iron just
  short and press the last bit home with a flat piece of metal across the surface. If in doubt,
  leave it a hair proud, never sunk: a sunk insert gets pulled up out of the plastic when the
  screw is tightened. If an insert goes in too hard or sits
  loose on the print, change `M2_INSERT_D` / `M3_INSERT_D` by 0.1 mm. The standoff is
  Ø5.8 mm; J1 stops it from growing further (0.2 mm gap).
- **Ears** are 6 mm thick: a Ø6.4 × 2.0 mm counterbore sinks the round M3 head and the
  underside stays flat. Use M3×8. The insert holes in the floor are blind, with a 0.7 mm
  plastic cap under the PCB, so a screw that is too long stops on the cap and does not
  press on the board. The cap stops a careless screw, not a forced one.

## Check on the first print

- **microSD:** J_SD1 is a short-body socket. A 15 mm card seats against the back stop at Y −6.55, so it ends at Y +8.45, about 6 mm past the wall face. Check this with a real card in the bare board.
- **USB-A:** the hole hugs the front of the 87520 receptacle, whose face sits 0.1 mm behind the outer wall. Check that a real plug seats fully with the lid on and that the shell clears the hole.
- **RJ45:** one window for both jacks, fitted to their front faces (+0.3 mm). The jack fronts are flush with the outer wall. It was one window per jack, but the 1.2 mm divider between them hung from the lid alone and broke off.
- **Heat:** the box has no vents. PSRAM ECC is enabled in the firmware, which puts the ESP32 module's limit at 85 °C ambient. Mount the box in the shade and pick a light colour (white or light grey ASA, not black).
- **Antenna:** with the real board in the box, run the RF test page (Settings > RF test) with the lid on and off. If the lid costs more than a few dB, enlarge `ANTENNA_GAP`.
- **LED windows:** 1.8 mm wide, leaving a 1.7 mm divider between them (it was 1.0 mm on the outside before 2026-11-29). Check how bright the LEDs look from the front; if they are too faint, widen `LED_WIN_OUT`, keeping the divider at least 1.5 mm.

## Print files

`print/` holds a copy of the files needed to print the box without running the model:
`enclosure_plate.3mf` (base and lid, in print orientation), `lid_plate.3mf` (the lid alone),
`ears_plate.3mf` (two ears) and `base.step`, `lid.step`, `ear.step`. The box files were
generated on 2026-11-29, the ears on 2026-11-23. After a change to `enclosure.py`, run it and
copy the same files from `out/` again.
