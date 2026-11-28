"""OpenSoaringBridge V3.2 enclosure — base, lid and a bolt-on mounting ear.

Frame = the EasyEDA board STEP frame, so the board drops straight in for
checks: board spans X 0..70, Y -55..0, PCB top surface at Z = 1.59.
Connector openings are derived from the cached board parts
(board_cache/, made by cache_board.py), so a PCB revision only needs a
re-export + re-run.

Assembly: base (floor + walls up to the PCB top) <- PCB on 4 standoffs
<- lid (walls + top) whose 4 pillars clamp the PCB; 4x M2x10 pan-head
screws, sunk deep into the pillars from the top, into brass heat-set inserts
in the standoff tops (the PCB traps them). Optional ears: 2 identical plates under the floor, 2x M3x8
Torx round-head each, counterbored into the ear, into heat-set inserts pressed
into the floor from below. All screws and inserts come from two assortments
(see README "Hardware").

Run: python enclosure.py   -> out/*.step, out/*.stl, interference report
     python enclosure.py --fuzzy   -> out/fuzzy/: the fuzzy-skin test box (README "Fuzzy skin")
"""
import json
import sys
from pathlib import Path

from build123d import (Align, Axis, Box, Color, Compound, Cylinder, FontStyle, GeomType,
                       Plane, Pos, Rectangle, RectangleRounded, Rot, SlotCenterToCenter,
                       Text, export_step, export_stl, extrude, fillet, import_brep, import_step, loft)
from build123d import Location, Mesher

HERE = Path(__file__).parent
CACHE = HERE / "board_cache"
# Fuzzy-skin variant. The slicer moves every outer contour up to ±FUZZ, and that includes
# faces nobody sees: the inner face of a wall cut by an opening, the base rim, standoffs and
# pillars. So the clearances there grow by FUZZ, and the wall text moves to the lid top.
FUZZY = "--fuzzy" in sys.argv
FUZZ = 0.12 if FUZZY else 0.0          # = fuzzy_skin_thickness in bambu_plates.py
OUT = HERE / "out" / "fuzzy" if FUZZY else HERE / "out"

# ---------------------------------------------------------------- board facts
PCB_T = 1.59
BOARD = dict(x0=0.0, x1=70.0, y0=-55.0, y1=0.0)
MOUNT_HOLES = [(2.4, -2.4), (67.6, -2.4), (2.4, -52.6), (67.6, -52.6)]  # Ø2.3, M2
LOWEST_Z = -2.91        # P2/P3 THT pins below the board
TALLEST_Z = 15.59       # P1/P2/P3 terminal screw tops
WIRE_ENTRY_Z = (3.6, 7.1)   # terminal clamp opening (ASCII section of P1/P2)
SD_MOUTH_Z = (4.3, 5.3)     # card mouth under the J_SD1 shield
SW4_PLUNGER_Z = 5.8         # recovery button plunger axis (right-angle, points -Y)
# Pin functions in ascending board X (netlist + PCB pad numbers, 2026-10-28):
# P1 pad2 GND / pad1 P1_IN; P2/P3 pad3 GND / pad2 TX / pad1 RX (RS-232, bridge's view)
PIN_NAMES = {"P1": ["−", "+"], "P2": ["GND", "TX", "RX"], "P3": ["GND", "TX", "RX"]}
# LED1 red = status, LED2 yellow-green = WiFi. Not labelled on the box: at the 4.2 mm the lid
# top needs, the names collide with the P1 holes and a lid screw. The manual describes them.

# ---------------------------------------------------------------- process (ASA on FDM; also suits PA12 SLS/MJF)
WALL = 2.0
FLOOR = 2.0
TOP = 2.0
GAP = 0.5               # board edge to inner wall
FIT = 0.3 + FUZZ        # clearance around connector openings
# ESP32 antenna tip to inner wall. Espressif asks 15 mm of housing clearance all round;
# plastic this close detunes the antenna a little. 6 mm is the compromise for size, no openings
# (sides already 18 mm). Check with the RF test page on the real board in the box.
ANTENNA_GAP = 6.0
CORNER_R = 3.0
EDGE_R = 1.0
LIP_H = 2.0             # stepped joint: base outer rim around a lid inner skirt
RIM_T = 0.9             # base rim thickness (outer part of the wall)
LIP_CLR = 0.2 + FUZZ    # rim to skirt clearance (fuzzy: the rim is fuzzed, the skirt is not)
JOINT_GAP = 0.25        # walls never touch, so the pillars always clamp the PCB (1.6 ±0.16)
NAME_SIZE, NAME_Z = 4.2, 14.0   # port names on the walls
PIN_SIZE, PIN_Z = 3.0, 9.8      # second text line on a wall ("keep clear of metal")
# Pin names are on the lid top, beside the screwdriver holes. P2/P3 names run away from the
# hole (5.08 pitch). The lid top prints on the bed. Text tile, 2026-11-22 (ASA, 0.4 nozzle,
# textured plate): on that face only Verdana Bold at 4.2 mm was readable; 3 mm failed in every
# font and the heavier fonts (Arial Black, Segoe UI Black, Impact) closed up. So everything
# on the lid top is Verdana Bold, 4.2 mm or larger, 1.0 mm deep.
PIN_TOP_SIZE, PIN_TOP_GAP = 5.0, 1.0
TOP_FONT, TOP_MIN_SIZE, TOP_TEXT_DEPTH = "Verdana", 4.2, 1.0
# Walls stay Arial Bold: it printed readable on the first lid, and Verdana is 10-25 % wider,
# which makes INSTR1/INSTR2 and FLARM/DISPLAY run into each other.
WALL_FONT = "Arial"
TEXT_DEPTH = 0.6

# ---------------------------------------------------------------- hardware
M2_CLEAR_D, M2_HEAD_D = 2.6, 4.4            # pan head up to Ø4.0 (DIN 7985 Phillips, or Torx Ø3.5)
# M2x10 from the top: the head sits deep in the pillar, on a seat at M2_SEAT_Z, so the
# tip ends at Z -3.0, the bottom of the insert. Above the seat the pillar is wider.
# For another length change M2_SCREW_L only (12 for the Torx assortment's M2x12).
M2_SCREW_L = 10.0
M2_SEAT_Z = M2_SCREW_L - 3.0
PILLAR_HEAD_D = 5.8                         # 0.7 mm wall round the head bore; J1 limits it
# The lid prints top-down, so the seat is a ring printed over the open head bore. As a plain
# ring it sagged into the screw hole and the screw would not pass (Sunlu ASA, 2026-11-28).
# Now it is bridged in two layers: a slot as wide as the screw hole, then a square, then the
# round hole. Each layer bridges straight between solid edges.
SEAT_LAYER = 0.2                            # = the slicer's layer height
# Heat-set inserts (brass, knurled): M2 x L3 x OD3.2 and M3 x L3 x OD4.2. Hole = OD - 0.3,
# 1 mm deeper than the insert for the displaced plastic. Tune the diameters on a test piece.
M2_INSERT_D, M2_INSERT_DEPTH = 2.9, 4.3     # 1 mm of room under the screw tip
STANDOFF_D = 5.8                            # 1.45 mm wall round the insert (J1 limits it)
# Lid pillar below the seat. It was Ø4.4 everywhere (1.0 mm wall) and one snapped when a screw
# was forced. P1, J_SD1 and USB1 leave room for Ø6.0, so those three are straight Ø6.0 from
# the PCB to the top, merged 0.1 mm into the side wall. (Ø5.8 would touch the wall exactly,
# which makes an invalid mesh.) At J1 the jack is 2.7 mm from the screw axis below Z 7: Ø4.8.
PILLAR_D = 6.0
PILLAR_D_J1 = round(4.8 - 2 * FUZZ, 2)      # 0.27 mm from J1, also at the worst of the fuzz
# Blind hole with a 0.7 mm cap under the PCB, so a screw that is too long stops on plastic and
# cannot press on the board. M3x8 leaves 4 mm of ear under its head -> 4.0 mm in, 0.7 mm spare.
M3_INSERT_D, M3_INSERT_DEPTH = 3.9, 4.7
# Lead-in at the mouth of each insert hole: just over the insert OD, so it stands straight
# before the iron pushes it in.
M2_LEAD_D, M3_LEAD_D, LEAD_H = 3.3, 4.3, 0.6
M3_HEAD_D, M3_HEAD_H = 6.4, 2.0             # counterbore for the round head (ISO 7380: Ø5.7 x 1.65)
EAR_BOSS_D, EAR_BOSS_TOP = 7.0, -0.6        # caps the insert hole; stays below the RJ45 pegs (-0.31)
SCREWDRIVER_D = 3.8     # one hole per screw; 1.2 mm web at the 5.0 mm pitch (4.6 left 0.4 mm, which broke)
# LED1/LED2 are side-view (lens faces the -Y board edge, Z 1.6..2.2): flared wall windows,
# inner w x h -> outer w x h, bottom just above the PCB top so the board edge isn't seen
# (outer width kept <= 3.5 mm LED pitch - 1 mm web)
LED_WIN_Z0 = PCB_T + 0.05
LED_WIN_IN, LED_WIN_OUT = (2.0, 1.3), (2.5, 2.0)

EAR_T, EAR_IN, EAR_OUT, EAR_W = 6.0, 12.0, 14.0, 50.0   # 2 mm head counterbore + 4 mm under the head
MOUNT_SLOT_D, MOUNT_SLOT_LEN = 4.3, 4.0     # M4 / #8 into the panel bracket


def load(ref):
    return import_brep(str(CACHE / f"{ref}.brep"))


def bb(ref):
    return load(ref).bounding_box()


def block(x0, x1, y0, y1, z0, z1):
    return Pos(x0, y0, z0) * Box(x1 - x0, y1 - y0, z1 - z0, align=Align.MIN)


def vcyl(x, y, d, z0, z1):
    return Pos(x, y, z0) * Cylinder(d / 2, z1 - z0, align=(Align.CENTER, Align.CENTER, Align.MIN))


def front_face(ref, axis):
    """Bbox of the connector's first mm or two behind its mating face (the -X / -Y end):
    the outline a wall opening has to clear, without rear pegs or legs."""
    s = load(ref)
    b = s.bounding_box()
    if axis == "x":
        slab = Pos(b.min.X, -100, -10) * Box(2.0, 200, 40, align=Align.MIN)
    else:
        slab = Pos(-100, b.min.Y, -10) * Box(200, 1.0, 40, align=Align.MIN)
    return (s & slab).bounding_box()


def screw_axes(ref):
    """Terminal-block screw axes: per pin, the highest ring of Ø3-4.2 cylinders
    (P2/P3 screws stand proud at Z 15.5, P1's sit recessed at Z 13.1)."""
    groups = {}
    for f in load(ref).faces().filter_by(GeomType.CYLINDER):
        c = f.center()
        if 1.5 < f.radius < 2.1 and c.Z > 10:
            groups.setdefault(round(c.X, 1), []).append((round(c.Z, 1), c.Y))
    axes = []
    for x, rings in sorted(groups.items()):
        top = max(z for z, _ in rings)
        ys = [y for z, y in rings if z == top]
        axes.append((x, sum(ys) / len(ys)))
    return axes


def engrave(plane, text, size, align=Align.CENTER, depth=None):
    """Text cut `depth` into the face that `plane` sits on (plane normal = outward)."""
    on_top = plane.z_dir.Z > 0.99          # the lid top prints on the bed: see TOP_FONT
    if depth is None:
        depth = TOP_TEXT_DEPTH if on_top else TEXT_DEPTH
    assert not on_top or size >= TOP_MIN_SIZE, (text, size)
    sk = plane.offset(0.05) * Text(text, font_size=size, font_style=FontStyle.BOLD,
                                   font=TOP_FONT if on_top else WALL_FONT,
                                   align=(align, Align.CENTER))
    return extrude(sk, amount=depth + 0.05, dir=-plane.z_dir)


def ring(inset_out, inset_in, z0, z1):
    """Prism between two insets of the rounded outer footprint (inset 0 = outer face)."""
    def fp(inset):
        return Pos(CX, CY) * RectangleRounded(X1 - X0 - 2 * inset, Y1 - Y0 - 2 * inset, CORNER_R - inset)
    return Pos(0, 0, z0) * extrude(fp(inset_out) - fp(inset_in), z1 - z0)


# ---------------------------------------------------------------- envelope
j1, j2, usb, sd, sw4, u4 = (bb(r) for r in ("J1", "J2", "USB1", "J_SD1", "SW4", "U4"))
X0 = min(j1.min.X, j2.min.X)            # outer left face flush with the RJ45 fronts
X1 = u4.max.X + ANTENNA_GAP + WALL
Y0 = BOARD["y0"] - GAP - WALL
Y1 = BOARD["y1"] + GAP + WALL
Z_FLOOR_TOP = round(LOWEST_Z - 1.1, 2)  # -4.0
Z0 = Z_FLOOR_TOP - FLOOR
Z_SPLIT = PCB_T                          # base walls end at the PCB top surface
Z_CEIL = TALLEST_Z + 0.6
Z1 = Z_CEIL + TOP
CX, CY = (X0 + X1) / 2, (Y0 + Y1) / 2
ANT_Y = (u4.min.Y + u4.max.Y) / 2

EAR_INSERTS_LEFT = [(3.0, -7.0), (3.0, -48.0)]   # clear of P1 pins and the M2 insert holes
EAR_INSERTS = EAR_INSERTS_LEFT + [(2 * CX - x, 2 * CY - y) for x, y in EAR_INSERTS_LEFT]

TERMINAL_SCREWS = {r: screw_axes(r) for r in ("P1", "P2", "P3")}
J1_FACE, J2_FACE, USB_FACE = front_face("J1", "x"), front_face("J2", "x"), front_face("USB1", "y")
LEDS = [((b.min.X + b.max.X) / 2, (b.min.Y + b.max.Y) / 2, b.max.Z) for b in (bb("LED1"), bb("LED2"))]


def body():
    outer = block(X0, X1, Y0, Y1, Z0, Z1)
    outer = fillet(outer.edges().filter_by(Axis.Z), CORNER_R)
    outer = fillet(outer.edges().group_by(Axis.Z)[-1], EDGE_R)
    outer = fillet(outer.edges().group_by(Axis.Z)[0], EDGE_R)
    cavity = block(X0 + WALL, X1 - WALL, Y0 + WALL, Y1 - WALL, Z_FLOOR_TOP, Z_CEIL)
    cavity = fillet(cavity.edges().filter_by(Axis.Z), CORNER_R - WALL)
    part = outer - cavity

    for i, (x, y) in enumerate(MOUNT_HOLES):
        part += vcyl(x, y, STANDOFF_D, Z_FLOOR_TOP - 0.1, 0.0)
        d = PILLAR_D_J1 if i == 0 else PILLAR_D
        part += vcyl(x, y, d, Z_SPLIT, Z_CEIL + 0.1)
        if d < PILLAR_HEAD_D:   # a second cylinder of the same diameter makes an invalid mesh
            part += vcyl(x, y, PILLAR_HEAD_D, M2_SEAT_Z - 1.0, Z_CEIL + 0.1)
    for x, y in EAR_INSERTS:
        part += vcyl(x, y, EAR_BOSS_D, Z_FLOOR_TOP - 0.1, EAR_BOSS_TOP)

    # -- wall openings (each crosses or sits above Z_SPLIT, so the lid lifts off)
    cuts = []
    # One window for both RJ45s, hugging their front faces. It was one per jack, but the 1.2 mm
    # divider between them hung from the lid alone and broke off (Sunlu ASA, 2026-11-28).
    # The bottom dips below Z_SPLIT so the lid lifts over the jacks.
    lo, hi = sorted((J1_FACE, J2_FACE), key=lambda f: f.min.Y)
    cuts.append(block(X0 - 1, X0 + WALL + 0.1, lo.min.Y - FIT, hi.max.Y + FIT,
                      min(lo.min.Z, hi.min.Z) - 0.2, max(lo.max.Z, hi.max.Z) + FIT))
    # USB-A: hole hugs the receptacle front. The 87520 overhangs the board edge and its face
    # sits 0.1 mm behind the outer wall, so a plug's overmold stays outside: no relief needed.
    # The bottom drops into the joint so no sliver is left under it on the lid.
    ux = (usb.min.X + usb.max.X) / 2
    cuts.append(block(USB_FACE.min.X - FIT, USB_FACE.max.X + FIT, Y0 - 1, Y0 + WALL + 0.1,
                      min(USB_FACE.min.Z - FIT, Z_SPLIT + JOINT_GAP - 0.1), USB_FACE.max.Z + FIT))
    # microSD slot; the bottom drops into the joint so no sliver is left under it on the lid
    sd_z0 = min(SD_MOUTH_Z[0] - 0.4, Z_SPLIT + LIP_H - 0.1)
    cuts.append(block(sd.min.X + 0.2, sd.max.X + 0.2, Y1 - WALL - 0.1, Y1 + 1, sd_z0, SD_MOUTH_Z[1] + 0.5))
    # ...and the lid's inner skirt is cut away under the slot, so the lid lifts off with a card
    # in the socket. The base's outer rim stays: its top (Z_SPLIT + LIP_H) is below the card.
    cuts.append(block(sd.min.X + 0.2, sd.max.X + 0.2, Y1 - WALL - 0.1, Y1 - RIM_T,
                      Z_SPLIT, sd_z0 + 0.01))
    sw4_x = (sw4.min.X + sw4.max.X) / 2
    cuts.append(Pos(sw4_x, Y0 + WALL / 2, SW4_PLUNGER_Z) * Rot(90, 0, 0) * Cylinder(2.0, WALL + 2))  # recessed recovery hole
    # The hole's bottom is 0.04 mm from the lid's lower edge (Z 3.84), which printed as a
    # ragged, half-closed circle. In the outer band of the wall it is an arch, open to that edge.
    cuts.append(block(sw4_x - 2.0, sw4_x + 2.0, Y0 - 1, Y0 + RIM_T + LIP_CLR + 0.01,
                      Z_SPLIT + LIP_H, SW4_PLUNGER_Z))
    for ref, wall_y in (("P2", Y1), ("P3", Y1), ("P1", Y0)):   # one slot per block: per-pin
        xs = [x for x, _ in TERMINAL_SCREWS[ref]]                # notches leave 0.7 mm fingers
        cuts.append(block(min(xs) - 2.2, max(xs) + 2.2, wall_y - WALL - 0.1, wall_y + WALL + 0.1,
                          Z_SPLIT - 0.01, WIRE_ENTRY_Z[1] + 0.5))

    # -- holes through the top / floor
    for x, y in MOUNT_HOLES:
        cuts.append(vcyl(x, y, M2_CLEAR_D, Z_SPLIT - 0.01, Z1 + 1))
        cuts.append(vcyl(x, y, M2_HEAD_D, M2_SEAT_Z, Z1 + 1))
        # bridged seat: slot in the first layer, square in the second. 0.1 mm wider than the
        # screw hole: faces tangent to it make an invalid mesh.
        c, h = M2_CLEAR_D + 0.1, M2_HEAD_D
        cuts.append(vcyl(x, y, h, M2_SEAT_Z - SEAT_LAYER, M2_SEAT_Z + 0.01)
                    & block(x - h, x + h, y - c / 2, y + c / 2, M2_SEAT_Z - SEAT_LAYER, M2_SEAT_Z + 0.01))
        cuts.append(block(x - c / 2, x + c / 2, y - c / 2, y + c / 2,
                          M2_SEAT_Z - 2 * SEAT_LAYER, M2_SEAT_Z - SEAT_LAYER + 0.01))
        cuts.append(vcyl(x, y, M2_INSERT_D, -M2_INSERT_DEPTH, 0.01))
        cuts.append(vcyl(x, y, M2_LEAD_D, -LEAD_H, 0.01))
    for x, _, _ in LEDS:   # flared window straight out in front of each side-view LED
        inner = Plane(origin=(x, Y0 + WALL + 0.1, LED_WIN_Z0), x_dir=(1, 0, 0), z_dir=(0, -1, 0))
        outer = Plane(origin=(x, Y0 - 0.1, LED_WIN_Z0), x_dir=(1, 0, 0), z_dir=(0, -1, 0))
        bottom_up = (Align.CENTER, Align.MIN)   # plane local Y = world +Z
        cuts.append(loft([inner * Rectangle(*LED_WIN_IN, align=bottom_up),
                          outer * Rectangle(*LED_WIN_OUT, align=bottom_up)]))
    for screws in TERMINAL_SCREWS.values():
        for x, y in screws:
            cuts.append(vcyl(x, y, SCREWDRIVER_D, Z_CEIL - 0.5, Z1 + 1))
    for x, y in EAR_INSERTS:
        cuts.append(vcyl(x, y, M3_INSERT_D, Z0 - 0.01, Z0 + M3_INSERT_DEPTH))
        cuts.append(vcyl(x, y, M3_LEAD_D, Z0 - 0.01, Z0 + LEAD_H))

    # -- labels: port name over each opening, pin name over each wire, LED names on the lid
    def front(x, z): return Plane(origin=(x, Y0, z), x_dir=(1, 0, 0), z_dir=(0, -1, 0))   # read from -Y
    def back(x, z): return Plane(origin=(x, Y1, z), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))    # read from +Y
    def left(y, z): return Plane(origin=(X0, y, z), x_dir=(0, -1, 0), z_dir=(-1, 0, 0))   # read from -X
    def top(x, y): return Plane(origin=(x, y, Z1), x_dir=(1, 0, 0), z_dir=(0, 0, 1))
    def right(y, z): return Plane(origin=(X1, y, z), x_dir=(0, 1, 0), z_dir=(1, 0, 0))   # read from +X

    def mid(ref): return sum(x for x, _ in TERMINAL_SCREWS[ref]) / len(TERMINAL_SCREWS[ref])
    sd_x = (sd.min.X + sd.max.X) / 2
    if not FUZZY:
        labels = [
            (front(mid("P1"), NAME_Z), "12V IN", NAME_SIZE),
            (front(sw4_x, NAME_Z), "RECOVERY", NAME_SIZE),
            (front(ux, NAME_Z), "USB", NAME_SIZE),
            (back(mid("P2"), NAME_Z), "INSTR1", NAME_SIZE),
            (back(mid("P3"), NAME_Z), "INSTR2", NAME_SIZE),
            (back(sd_x, NAME_Z), "SD", NAME_SIZE),
            (top(CX, CY), "OpenSoaringBridge", 5.0),
            # The antenna end, so installers keep it off the panel, brackets and fuselage
            (right(ANT_Y, NAME_Z), "ANTENNA", NAME_SIZE),
            (right(ANT_Y, PIN_Z), "keep clear of metal", PIN_SIZE),
        ]
    else:
        # Fuzzy skin would blur text in a wall, so every name goes on the lid top, read from
        # the side its connector faces. The lid top prints on the bed, unfuzzed: TOP_MIN_SIZE.
        def top_back(x, y): return Plane(origin=(x, y, Z1), x_dir=(-1, 0, 0), z_dir=(0, 0, 1))
        def top_right(x, y): return Plane(origin=(x, y, Z1), x_dir=(0, 1, 0), z_dir=(0, 0, 1))
        s = TOP_MIN_SIZE
        p1_names_y = TERMINAL_SCREWS["P1"][0][1] + SCREWDRIVER_D / 2 + PIN_TOP_GAP + PIN_TOP_SIZE / 2
        labels = [
            # above the "− +", shifted right of DISPLAY
            (top(mid("P1") + 3.4, p1_names_y + 5.0), "12V IN", s),
            (top(sw4_x, Y0 + 6.5), "RECOVERY", s),
            (top(ux, Y0 + 6.5), "USB", s),
            # under the GND/TX/RX columns, pushed 2 mm apart so the two names do not run together
            (top_back(mid("P2") - 2.0, -24.0), "INSTR1", s),
            (top_back(mid("P3") + 2.0, -24.0), "INSTR2", s),
            (top_back(sd_x, -5.5), "SD", s),
            (top(CX, CY - 4.0), "OpenSoaringBridge", 5.0),
            # along the antenna end, read from that end
            (top_right(X1 - 10.5, ANT_Y), "ANTENNA", s),
            (top_right(X1 - 4.4, CY), "keep clear of metal", s),
        ]
    # RJ45 names on the lid top, along the left edge, read from the jack side. They start
    # below the lid screw hole and follow each other, so DISPLAY runs a little past J2.
    y = MOUNT_HOLES[0][1] - M2_HEAD_D / 2 - 1.2
    for name in ("FLARM", "DISPLAY"):
        plane = Plane(origin=(X0 + 4.3, y, Z1), x_dir=(0, -1, 0), z_dir=(0, 0, 1))
        labels.append((plane, name, TOP_MIN_SIZE, Align.MIN))
        y -= Text(name, font_size=TOP_MIN_SIZE, font=TOP_FONT, font_style=FontStyle.BOLD).bounding_box().size.X + 1.6
    off = SCREWDRIVER_D / 2 + PIN_TOP_GAP
    for (x, y), name in zip(TERMINAL_SCREWS["P1"], PIN_NAMES["P1"]):   # "−" / "+" read better large
        labels.append((top(x, y + off + PIN_TOP_SIZE / 2), name, PIN_TOP_SIZE))
    for ref in ("P2", "P3"):
        for (x, y), name in zip(TERMINAL_SCREWS[ref], PIN_NAMES[ref]):
            plane = Plane(origin=(x, y - off, Z1), x_dir=(0, -1, 0), z_dir=(0, 0, 1))
            labels.append((plane, name, PIN_TOP_SIZE, Align.MIN))
    cuts += [engrave(*lab) for lab in labels]

    for c in cuts:
        part -= c
    return part


def ear():
    """Left ear in assembly position; the right ear is the same part turned 180°."""
    xin = X0 + EAR_IN
    xout = X0 - EAR_OUT
    plate = block(xout, xin, CY - EAR_W / 2, CY + EAR_W / 2, Z0 - EAR_T, Z0)
    plate = fillet(plate.edges().filter_by(Axis.Z), 3.0)
    for x, y in EAR_INSERTS_LEFT:
        plate -= vcyl(x, y, 3.4, Z0 - EAR_T - 1, Z0 + 1)
        plate -= vcyl(x, y, M3_HEAD_D, Z0 - EAR_T - 1, Z0 - EAR_T + M3_HEAD_H)
    for _, y in EAR_INSERTS_LEFT:
        slot = extrude(SlotCenterToCenter(MOUNT_SLOT_LEN, MOUNT_SLOT_D), amount=EAR_T + 2)
        plate -= Pos((xout + X0) / 2 - 0.5, y, Z0 - EAR_T - 1) * slot
    return plate


def split(part):
    """Stepped joint: the base keeps the outer RIM_T of the wall up to Z_SPLIT + LIP_H,
    the lid skirt drops inside it. Pillars still meet the PCB exactly at Z_SPLIT."""
    big = 500
    base_zone = block(-big, big, -big, big, -big, Z_SPLIT) + ring(-1, RIM_T, Z_SPLIT, Z_SPLIT + LIP_H)
    lid_zone = (block(-big, big, -big, big, Z_SPLIT, big)
                - ring(-1, WALL, Z_SPLIT, Z_SPLIT + JOINT_GAP)
                - ring(-1, RIM_T + LIP_CLR, Z_SPLIT, Z_SPLIT + LIP_H + JOINT_GAP))
    return part & base_zone, part & lid_zone


def plate_3mf(path, parts, gap=6.0):
    """3MF for the slicer: each (name, part) dropped onto Z = 0 and set side by side in X,
    already in print orientation. Geometry only; print settings are chosen in the slicer."""
    mesher, x = Mesher(), 0.0
    for name, p in parts:
        b = p.bounding_box()
        placed = p.moved(Location((x - b.min.X, -(b.min.Y + b.max.Y) / 2, -b.min.Z)))
        # A STEP round trip bakes the placement in and heals the shape: the mesher rejects
        # the raw boolean results as invalid and ignores the location of some parts.
        tmp = OUT / f"_{name}.step"
        export_step(placed, str(tmp))
        mesher.add_shape(import_step(str(tmp)), part_number=name)
        tmp.unlink()
        x += b.max.X - b.min.X + gap
    mesher.write(str(path))


def flipped(p):
    return p.rotate(Axis.X, 180)


def interference(parts):
    """Every board part vs every enclosure part: overlaps and near-misses."""
    print("\n== interference / clearance vs board (STEP parts)")
    bad = 0
    for f in sorted(CACHE.glob("*.brep")):
        comp = import_brep(str(f))
        for name, p in parts.items():
            v = (p & comp).volume
            if v > 1e-3:
                bad += 1
                print(f"  OVERLAP  {f.stem:7s} x {name:9s} {v:8.3f} mm3")
            else:
                d = p.distance_to(comp)
                if d < 0.25 + FUZZ and not (f.stem == "Board" and d < 1e-3):
                    print(f"  close    {f.stem:7s} x {name:9s} gap {d:.2f} mm")
    print(f"  {bad} overlaps")
    return bad


if __name__ == "__main__":
    OUT.mkdir(parents=True, exist_ok=True)
    print(f"outer {X1 - X0:.1f} x {Y1 - Y0:.1f} x {Z1 - Z0:.1f} mm  (X {X0:.2f}..{X1:.2f}, Y {Y0:.2f}..{Y1:.2f}, Z {Z0:.2f}..{Z1:.2f})")
    print("terminal screws:", {k: [(round(x, 2), round(y, 2)) for x, y in v] for k, v in TERMINAL_SCREWS.items()})
    base, lid = split(body())
    if FUZZY:
        # Only the box; the ears do not change. Heights in print orientation (mm above the bed)
        # where bambu_plates.py turns fuzzy skin off:
        # - the first EDGE_R of both parts: the rounded edge, and on the lid the engraved text,
        #   whose small islands (inside O, D, A...) would be fuzzed out. The fuzz starts where
        #   the edge round meets the flat side, so there is no step on a flat face.
        # - the lid's skirt, below the lid's outer wall: hidden inside the base rim, and it has
        #   to slide into the rim.
        print(f"base x lid overlap {(base & lid).volume:.4f} mm3 (must be 0)")
        for name, p in (("base", base), ("lid", lid)):
            export_step(p, str(OUT / f"{name}.step"))
            export_stl(p, str(OUT / f"{name}.stl"))
        plate_3mf(OUT / "enclosure_plate.3mf", [("base", base), ("lid", flipped(lid))])
        lid_h = Z1 - Z_SPLIT
        ranges = {"fuzzy_skin_thickness": FUZZ,
                  "no_fuzz": {"base": [[0.0, EDGE_R]],
                              "lid": [[0.0, EDGE_R], [Z1 - (Z_SPLIT + LIP_H + JOINT_GAP), lid_h]]}}
        (OUT / "fuzzy_ranges.json").write_text(json.dumps(ranges, indent=1))
        interference({"base": base, "lid": lid})
        sys.exit()
    ear_l = ear()
    ear_r = Pos(CX, CY, 0) * Rot(0, 0, 180) * Pos(-CX, -CY, 0) * ear_l
    print(f"base x lid overlap {(base & lid).volume:.4f} mm3 (must be 0)")
    for name, p in (("base", base), ("lid", lid), ("ear", ear_l)):
        export_step(p, str(OUT / f"{name}.step"))
        export_stl(p, str(OUT / f"{name}.stl"))
        print(f"{name:5s} volume {p.volume / 1000:6.2f} cm3")
    export_step(base + lid + ear_l + ear_r, str(OUT / "enclosure_assembly.step"))
    # Print plates: base floor-down, lid top-down, ears with the counterbores up.
    plate_3mf(OUT / "enclosure_plate.3mf", [("base", base), ("lid", flipped(lid))])
    plate_3mf(OUT / "lid_plate.3mf", [("lid", flipped(lid))])     # a new lid on a printed base
    plate_3mf(OUT / "ears_plate.3mf", [("ear_1", flipped(ear_l)), ("ear_2", flipped(ear_l))])
    # Test piece: the corner at J1 with one standoff, one floor boss and one lid pillar,
    # to try the inserts and both screws before printing a whole box.
    corner = block(X0 - 1, 9.0, -13.0, Y1 + 1, Z0 - 10, Z1 + 10)
    ear_corner = block(X0 - 20, 9.0, -13.0, Y1 + 1, Z0 - 10, Z0 + 1)
    plate_3mf(OUT / "test_corner.3mf", [("base_corner", base & corner), ("lid_corner", flipped(lid & corner)),
                                        ("ear_corner", flipped(ear_l & ear_corner))])
    # Fit check in Fusion: enclosure + board parts, each a named, coloured body. R*/C*
    # passives are left out (<1.3 mm tall, ~3x file size); interference() covers them.
    parts = []
    for name, p, color in (("base", base, "SLATEGRAY"), ("lid", lid, "LIGHTGRAY"),
                           ("ear_left", ear_l, "DIMGRAY"), ("ear_right", ear_r, "DIMGRAY")):
        p.label, p.color = name, Color(color)
        parts.append(p)
    board = []
    for f in sorted(CACHE.glob("*.brep")):
        if f.stem[0] in "RC" and f.stem[1].isdigit():
            continue
        comp = import_brep(str(f))
        comp.label = f.stem
        if f.stem == "Board":
            comp.color = Color("FORESTGREEN")
        board.append(comp)
    parts.append(Compound(children=board, label="OpenSoaringBridge_V3.2_PCB"))
    export_step(Compound(children=parts, label="OpenSoaringBridge_enclosure"),
                str(OUT / "enclosure_with_board.step"))
    interference({"base": base, "lid": lid, "ear_left": ear_l, "ear_right": ear_r})
