# Building an OpenSoaringBridge

This guide takes you from the files in this repository to a working unit: order the
board, print the enclosure, assemble, flash the firmware, label and check. Installing it in
a glider is in the [Installation and Operating Manual](manual/OpenSoaringBridge-V1.0-manual.md).

**Units are not sold.** The OpenSoaringBridge is radio equipment without CE marking, so it is
offered only as an open design that you build for your own use. Pilots can pool one board
order (see [Group orders](#group-orders)). Read the manual's notices and limitations before
you start.

Time: about an hour for one unit, plus about three weeks for the board order and a few hours
of printing.

## 1. What you need

| Item | Notes |
|---|---|
| Assembled board, OSB V1.0 | Ordered from JLCPCB, section 2. The minimum order is 5 boards. |
| Enclosure | Printed in ASA, section 3 |
| 4 × heat-set insert M2, 3 mm long, Ø3.2 | Standoffs of the base |
| 4 × M2×10 pan-head screw, head up to Ø4.0 | Lid to base. Not countersunk. |
| Optional: 2 mounting ears, 4 × insert M3 × 3 × Ø4.2, 4 × M3×8 round-head screw | For a panel bracket |
| USB-A to USB-A cable | For the first firmware installation only |
| Computer with Chrome or Edge | For the web installer, section 5 |
| Label printer or printable label sheet | WiFi label, section 6 |
| microSD card | Optional: flight copies and firmware files |
| For the bench check | A 12 V supply (a bench supply set to 12 V and 0.5 A, or a battery), and a FLARM with its RJ45 cable if you have one |

Tools: a soldering iron with a heat-set insert tip, a PH0 screwdriver with a shaft under
4 mm, a 2.5 mm drill bit to clear a tight screw hole.

## 2. Ordering the board at JLCPCB

The files are in [EDA/](../EDA/), dated 2026-11-10. These are the files the first five
boards were made from.

1. On jlcpcb.com, start a quote and upload `EDA/Gerber_OSB_V1.0_2026-11-10.zip`. Layers (4)
   and size (70 × 55 mm) are read from the file.
2. PCB options, as used for the first order:

   | Option | Setting |
   |---|---|
   | Thickness | 1.6 mm |
   | Surface finish | LeadFree HASL |
   | Outer / inner copper | 1 oz / 0.5 oz |
   | Impedance stack-up | JLC04161H-7628 |
   | Via covering | Plugged |
   | Mark on PCB | Remove mark |

3. Switch on **PCB Assembly**: Standard PCBA, top side, the quantity you want assembled.
   Set **Confirm Parts Placement** to **Yes**, so production waits for your approval.
4. Upload `EDA/BOM_OSB_V1.0_2026-11-10.csv` as the BOM and
   `EDA/PickAndPlace_OSB_V1.0_2026-11-10.csv` as the placement (CPL) file.
5. Check that every BOM line is matched and in stock. If a part is out of stock, the
   design notes list tested alternatives with the same footprint
   ([spin plan](plans/2026-11-01-v4.0-spin-plan.md), decisions D1 to D14). Choose only a
   listed alternative.
6. In the placement preview, check the polarity of every diode and LED, and pin 1 of every
   chip. On the first order the preview matched the board everywhere.
7. After payment, JLCPCB reviews the placement and asks for confirmation in the order
   history. On the first order its only change was **U2 rotated by 90°**, which is correct:
   their part model is drawn at a different zero angle. Accept that; question anything else.

Cost of the first order, 5 assembled boards delivered to Belgium with duties paid:
USD 247.81, about €50 a board. Larger orders cost less per board, because the setup fees
are shared.

## 3. Printing the enclosure

Print files are in [enclosure/print/](../enclosure/print/):

- `enclosure_plate.3mf`: base and lid, already in print orientation.
- `ears_plate.3mf`: two optional mounting ears.
- STEP files of each part, to edit or to use with another slicer.

Material: **ASA, light colour**, on the **smooth PEI plate** with a thin layer of glue stick
as a release agent. The smooth underside takes the WiFi label. Do not use carbon-filled
filament: it detunes the antenna. Ready Bambu Studio projects for a P1S and the reasons
behind each setting are in [enclosure/README.md](../enclosure/README.md).

Before the first full print, check the fit with `out/test_corner.3mf` (made by the enclosure
scripts): one standoff, one insert, one lid pillar.

## 4. Assembly

1. Press the four M2 inserts into the standoff tops of the base, flush with the top. Stop
   the iron just short and press the last bit home with a flat piece of metal. Never sink an
   insert below the surface.
2. Optional: press the four M3 inserts into the floor from below, flush.
3. Do not close the lid yet: the first firmware installation (section 5) needs the PROG/RUN
   switch, which sits inside.
4. Lay the board on the standoffs.

## 5. Installing the firmware

No software is needed on the computer. The web installer runs in Chrome or Edge on a
desktop computer; other browsers and phones do not support it.

1. Slide the switch **SW1** on the board to **P** (PROG). In this position the USB socket
   connects to the processor, and the computer powers the logic. No 12 V supply is needed.
2. Connect the unit's USB-A socket to the computer with the A-to-A cable.
3. Open the [web installer](https://rikvdb229.github.io/OpenSoaringBridge/flasher/) and
   click **Connect**, then **Install**. Choose the port, usually named "USB JTAG/serial debug unit".
4. For a new board, allow it to **erase the device**. The unit then makes its own WiFi
   password on its first start.
5. When the installation is done, open **Logs & console** in the installer and wait for the
   line `WiFi: this unit's own password is ....`. Note the network name
   (`OpenSoaringBridge-XXXX`, on the line `ssid=`) and the password.
6. Disconnect the cable and slide SW1 back to **R** (RUN). In R the USB socket is a charging
   socket only.

If the installer cannot connect: hold the **BOOT** button on the board, press and release
**RST**, release BOOT, and try again.

Later updates do not need the cable: install them from the portal under Settings, Firmware.
Only signed releases are accepted. To build the firmware yourself, see the
[README](../README.md#firmware).

## 6. Closing and labelling

1. Fit the lid and drive the four M2×10 screws by hand. Each screw must drop through its
   hole: if it does not, clear the hole with the 2.5 mm drill. Never force a screw, or the
   pillar splits along its layers.
2. Print the WiFi label. Power the unit with 12 V, join its network with the noted
   password, open the portal in Safari or Chrome (not the sign-in window) and go to
   Settings, Wi-Fi, **Print label**. It prints 45 × 22 mm: the network name, the password
   and a QR code that phones scan to join. Choose the label size in the print dialog, or
   print on A4 and cut it out. Any other label tool works too: the QR code holds the text
   `WIFI:T:WPA;S:OpenSoaringBridge-XXXX;P:XXXX-XXXX-XXXX;;` with your unit's values.
   For several units at once, for example a club's, `tools/labels/wifi_label.py` reads each
   unit over USB (PROG switch on) and prints two labels per unit, one for the box and one for
   its papers, on A4 HERMA 5076 sheets. Its first lines explain how.
3. Clean the underside with water and stick the label in the flat area between the ears.
4. Keep a copy of the password elsewhere, for example in your password manager. With the
   ears mounted the underside faces the bracket and cannot be read.

The password stays the same after firmware updates, a factory reset and the recovery
button. Only a full erase of the board (as in step 5.4) makes a new one.

## 7. Check before installation

About ten minutes on the bench, with a 12 V supply.

| Check | Expected |
|---|---|
| 12 V on the 12V IN terminals, + and − as marked | The green indicator flashes slowly within a few seconds |
| Join the WiFi with your phone, by the QR code | The portal opens, or open `http://192.168.4.1` |
| Portal, Settings, Wi-Fi | "This unit's own password" matches your label |
| Portal, Settings, Firmware | The version you installed |
| FLARM on the FLARM socket, wait one minute | The red indicator goes off. Portal, Status: FLARM "Streaming" |
| A phone on the USB socket | It charges. Portal, Status: charging on |
| An app (XCSoar by WiFi on TCP port 2000, or SeeYou Navigator by Bluetooth) | Shows the FLARM data |
| Hold RECOVERY for 10 seconds with a pen tip | Both indicators steady; after the restart the network and password are those on the label |

Without a FLARM, the red indicator keeps flashing slowly; that is correct.

If everything passes, the unit is ready to install as described in the manual, sections 3 to 5.

## Group orders

The minimum board order is five, so pilots often pool one order. To keep it a private
group of builders and not a sale:

- One person places the order and coordinates; everyone pays their share, agreed before the order.
- Everyone gets a board and builds, flashes, labels and checks their own unit, alone or
  together on a club evening.
- Everyone knows and accepts that the unit is an experimental device without CE marking, for
  their own use, without warranty.

Use [GitHub Discussions](https://github.com/rikvdb229/OpenSoaringBridge/discussions) to find
other builders and to ask for help.
