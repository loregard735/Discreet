# Discreet Case V8 - FreeCAD (headless) script.  V7A + relay held by pins and snap hooks.
#   Case widened on -Y; the relay module sits in its own bay, separated from the board by a tall divider.
# Relay module: 1-channel 3.3 V module, 50 x 25 x 18 mm, 4 holes 3 mm from the corners (checked with a printed
#   test plate). Screw terminals at the -X end (the wall with the cable slots).
# Relay retention (V8): 4 posts with locating pins through the holes (no screws: the terminal blocks sit right
#   next to the holes, no room for screw heads), and 2 horizontal spring hooks at the middle of the long edges.
#   Press the module down: the 45 deg ramps push the hooks out and they snap over the PCB edge.
#   To remove it, pull the two tabs outward and lift.
# Based on V6:
# Board (PID-V5, 82.58 x 89.92) mounts on an open base plate; a cover (top + 3 walls) slides on from the front.
# Frame: plate top at z=0. -X = back (terminal side, back wall with open-top cable slots).
#        +Y = KiCad top edge (ESP32 overhangs ~3 mm there).
# Retention (V6):
#   +-Y: rigid side walls at the board width (0.25 clearance each side); the cover groove is cut in them.
#   -X (back): fixed ledge + lip ("channel") segments in the free gaps between the terminal blocks.
#   +X (front): 2 springs with ramp + hook. Tuck the back edge under the back lips, press the front down.
import FreeCAD as App, Part, Mesh, os, re
V = App.Vector
OUT = os.path.dirname(os.path.abspath(__file__))
VARIANT = 'A'
TAG = 'V8'

P = dict(
    board_x=82.58, board_y=89.92, board_t=1.6,
    esp_over=3.0,           # ESP32 overhang past +Y edge
    total_h=18.0, pin_len=1.8,   # board height incl. pins below; pin protrusion below the board
    fl=2.0,                 # plate thickness
    bw=3.0,                 # back wall thickness
    ledge_z=2.2,            # board bottom above plate
    top_clear=0.8,
    # side walls
    ws=3.0, yc=0.25,        # side wall thickness, board clearance to each side wall
    # back channel (lip segments), board-frame y ranges in the gaps between terminals
    # terminals: blue 4.4-19.4, dark green 23.5-37.6, green 47-90.7
    back_lips=((0.3, 3.6), (39.0, 45.5)),
    lip_t=1.6, lip_gap=0.3, lip_over=1.0, post_d=2.5, ledge_d=2.0,
    # front hook springs: head y0, y1, root y0 (board frame); root 3 mm long; beam from root to the head
    # front edge copper-free above x 81.3 except the corners; 7-pin header at y 17.5-35.3
    fheads=((38.0, 44.0, 14.0), (60.0, 66.0, 86.0)),
    sp_t=1.8, sp_pre=0.7, hook=0.8, hook_gap=0.2, hook_t=0.6, ramp_out=0.5, tab_h=4.0, tab_t=1.6, slot_c=0.4,
    front_margin=1.0,       # plate beyond the spring slots
    # cover
    cw=2.0, ct=1.4, cc=0.2,
    # cover groove in the side walls: flat floor, short inner wall, 45 deg ceiling
    gr_zf=0.4, gr_h=0.6, gr_d=1.2,
    det_L=25.0, det_w=3.2, det_slot=1.0, det_bump=0.8,
    slots=((47.0, 90.7, None),), slot_below=0.5,
    cable_slots=((30.5, 6.0, 7.2), (11.9, 8.0, 7.2)),
    # relay module (module frame: x along its length, terminals at x=0)
    rl_x=50.0, rl_y=25.0, rl_t=1.6, rl_h=16.4, rl_pins=1.8,   # measured 50 x 25 x 18 mm total (PCB + relay)
    rl_holes=((3.0, 3.0), (3.0, 22.0), (47.0, 3.0), (47.0, 22.0)),   # assumed: 3 mm from the corners
    rl_post=2.2, rl_post_d=5.5,                 # posts under the holes (room for the solder pins below)
    rl_pin_d=2.6, rl_pin_ch=0.4,                # locating pins: top 0.2 under the PCB top face, chamfered
    rl_c=0.6,               # clearance at the module ends
    rl_cs=2.9,              # clearance at the long edges: room for the hooks to flex
    rl_wire=30.0,           # room between the cable wall and the terminal end of the module (for bending wires)
    rh_L=18.0, rh_t=1.6, rh_w=6.0, rh_hook=0.7, rh_gap=0.2, rh_hook_t=0.6, rh_ramp=0.5, rh_c=0.15, rh_slot=0.4,
    rh_tab_t=1.2, rh_tab_h=4.0,
    sig_notch=(-1.0, 7.0),  # divider notch for IN / VCC / GND, x range relative to the module's far end
    rl_slot=(8.0, 6.0),     # AC cable slot (width, bottom z) for button + solenoid wires
)
P['comp_h'] = P['total_h'] - P['pin_len']
P['slots'] = tuple((a, b, (P['ledge_z'] + P['board_t'] - P['slot_below']) if z is None else z) for a, b, z in P['slots'])
p = type('P', (), P)

# ---- layout ----
bx0 = 7.0
bx1 = bx0 + p.board_x
rl_in = p.rl_y + 2 * p.rl_cs                 # relay bay inner width
Y0 = p.ws + rl_in                            # -Y outer wall at 0..ws, bay, divider at Y0..Y0+ws
by0 = Y0 + p.ws + p.yc
by1 = by0 + p.board_y
Yp = by1 + p.yc + p.ws
bz0 = p.ledge_z; bz1 = bz0 + p.board_t
Hi_board = p.ledge_z + p.comp_h + p.top_clear
Hi_relay = p.rl_post + p.rl_t + p.rl_h + 0.5
Hi = max(Hi_board, Hi_relay)
Hw = bz1 - 0.3                               # side wall height (stays under the overhanging terminals/ESP)
sz1 = bz1 - 0.2                              # spring beam top
facex = bx1 - p.sp_pre                       # unstressed pusher face
tipx = facex - p.hook
c0x = bx1 + p.ramp_out; c1x = c0x + p.sp_t
slot_back = c1x + p.sp_pre + p.hook + p.slot_c
Xf = slot_back + p.front_margin

def box(x0, x1, y0, y1, z0, z1):
    return Part.makeBox(x1 - x0, y1 - y0, z1 - z0, V(x0, y0, z0))

def prism(pts2d, z0, z1):
    w = Part.makePolygon([V(a, b, 0) for a, b in pts2d] + [V(*pts2d[0], 0)])
    return Part.Face(w).extrude(V(0, 0, z1 - z0)).translate(V(0, 0, z0))

def yz_prism(pts, x0, x1):
    w = Part.makePolygon([V(0, a, b) for a, b in pts] + [V(0, pts[0][0], pts[0][1])])
    return Part.Face(w).extrude(V(x1 - x0, 0, 0)).translate(V(x0, 0, 0))

def xz_prism(pts, y0, y1):
    w = Part.makePolygon([V(a, 0, b) for a, b in pts] + [V(pts[0][0], 0, pts[0][1])])
    return Part.Face(w).extrude(V(0, y1 - y0, 0)).translate(V(0, y0, 0))

def mirror_y(pts):
    return [(Yp - a, b) for a, b in pts]

def groove_cut(side):
    zf, h, d = p.gr_zf, p.gr_h, p.gr_d
    pts = [(-1, zf), (d, zf), (d, zf + h), (0, zf + h + d), (-1, zf + h + d + 1)]
    if side == 1:
        pts = mirror_y(pts)
    return yz_prism(pts, -p.bw - 5, Xf + 5)

# ---------- base ----------
base = box(-p.bw, Xf, 0, Yp, -p.fl, 0)
bwall = box(-p.bw, 0, 0, Yp, 0, Hi)
for (y0, y1, zb) in p.slots:
    bwall = bwall.cut(box(-p.bw - 1, 1, by0 + y0, by0 + y1, zb, Hi + 1))
for (yc, w, zb) in p.cable_slots:
    r_ = w / 2
    bwall = bwall.cut(box(-p.bw - 1, 1, by0 + yc - r_, by0 + yc + r_, zb + r_, Hi + 1))
    bwall = bwall.cut(Part.makeCylinder(r_, p.bw + 2, V(-p.bw - 1, by0 + yc, zb + r_), V(1, 0, 0)))
def u_slot(wall, yc, w, zb, x0, x1):
    r_ = w / 2
    wall = wall.cut(box(x0, x1, yc - r_, yc + r_, zb + r_, Hi + 1))
    return wall.cut(Part.makeCylinder(r_, x1 - x0, V(x0, yc, zb + r_), V(1, 0, 0)))

# relay module: posts + locating pins, spring hooks, mocks
def relay_parts(mx0, my0):
    """rigid (posts + pins), springs [(solid, plate slot)], hook heads, module mock, pins-below mock, beam lengths"""
    rigid = []
    z0 = p.rl_post; ztop_pcb = z0 + p.rl_t
    for hx, hy in p.rl_holes:
        cx, cy = mx0 + hx, my0 + hy
        rigid.append(Part.makeCylinder(p.rl_post_d / 2, p.rl_post + 0.01, V(cx, cy, -0.01)))
        ph = p.rl_t - 0.2
        rigid.append(Part.makeCylinder(p.rl_pin_d / 2, ph - p.rl_pin_ch + 0.01, V(cx, cy, z0 - 0.01)))
        rigid.append(Part.makeCone(p.rl_pin_d / 2, p.rl_pin_d / 2 - p.rl_pin_ch, p.rl_pin_ch, V(cx, cy, z0 + ph - p.rl_pin_ch)))
    springs, heads, info = [], [], []
    zc = ztop_pcb + p.rh_gap
    ztop = zc + p.rh_hook_t + p.rh_hook + p.rh_ramp
    hx0 = mx0 + p.rl_x / 2 - p.rh_w / 2; hx1 = hx0 + p.rh_w
    for o, edge in ((-1, my0), (1, my0 + p.rl_y)):        # o = outward direction in Y
        face = edge + o * p.rh_c
        def yz(pts):                                     # (u outward from the face, z) -> (y, z)
            return [(face + o * u, z) for u, z in pts]
        t = p.rh_t
        head = yz_prism(yz([(t, -p.fl), (0, -p.fl), (0, zc), (-p.rh_hook, zc), (-p.rh_hook, zc + p.rh_hook_t),
                            (p.rh_ramp, ztop), (t, ztop)]), hx0, hx1)
        tab = yz_prism(yz([(t - p.rh_tab_t, ztop - 0.01), (t, ztop - 0.01), (t, ztop + p.rh_tab_h), (t - p.rh_tab_t, ztop + p.rh_tab_h)]), hx0, hx1)
        ya, yb = sorted((face, face + o * t))
        beam = box(hx0 - p.rh_L, hx0 + 0.01, ya, yb, -p.fl, z0)
        root = box(hx0 - p.rh_L - 3.0, hx0 - p.rh_L + 0.01, ya, yb, -p.fl, z0)
        sa, sb = sorted((face - o * p.rh_slot, face + o * (t + p.rh_hook + 0.5)))
        slot = box(hx0 - p.rh_L, hx1 + p.rh_slot, sa, sb, -p.fl - 1, 0.01)
        springs.append((root.fuse([beam, head, tab]), slot)); heads.append(head.fuse(tab)); info.append(p.rh_L)
    holes = Part.makeCompound([Part.makeCylinder(1.6, p.rl_t + 2, V(mx0 + hx, my0 + hy, z0 - 1)) for hx, hy in p.rl_holes])
    pcb_m = box(mx0, mx0 + p.rl_x, my0, my0 + p.rl_y, z0, ztop_pcb).cut(holes)
    body = box(mx0, mx0 + p.rl_x, my0 + 1.0, my0 + p.rl_y - 1.0, ztop_pcb, ztop_pcb + p.rl_h)   # parts kept 1 mm off the long edges
    mod = pcb_m.fuse(body)
    pins = box(mx0 + 1, mx0 + p.rl_x - 1, my0 + 1, my0 + p.rl_y - 1, z0 - p.rl_pins, z0)
    pins = pins.cut(Part.makeCompound([Part.makeCylinder(p.rl_post_d / 2 + 0.3, 10, V(mx0 + hx, my0 + hy, -5)) for hx, hy in p.rl_holes]))
    return rigid, springs, heads, mod, pins, info

bwall = u_slot(bwall, p.ws + rl_in / 2, p.rl_slot[0], p.rl_slot[1], -p.bw - 1, 1)
rl_mx0, rl_my0 = p.rl_wire, p.ws + p.rl_cs
rl_rigid, rl_springs, rl_heads, rl_mod, rl_pinmock, rl_info = relay_parts(rl_mx0, rl_my0)
adds = [bwall]
# side walls (full length) + ledges under the side edges
adds.append(box(-0.01, Xf, 0, p.ws, 0, Hw))
adds.append(box(-0.01, Xf, Yp - p.ws, Yp, 0, Hw))
# divider between the relay bay (mains) and the board: rigid board-side wall, full height,
# with an open-top notch at the module's far end for the IN / VCC / GND jumpers
div = box(-0.01, Xf, Y0, Y0 + p.ws, 0, Hi - 0.3)
nx = rl_mx0 + p.rl_x
div = div.cut(box(nx + p.sig_notch[0], nx + p.sig_notch[1], Y0 - 1, Y0 + p.ws + 1, Hw + 4.0, Hi + 1))
adds.append(div)
adds.extend(rl_rigid)
lx0, lx1 = bx0 + 3, Xf - p.det_L - 7
adds.append(box(lx0, lx1, Y0, by0 + p.ledge_d, 0, bz0))
adds.append(box(lx0, lx1, by1 - p.ledge_d, Yp, 0, bz0))
# back wall reinforcement: gussets along both side edges, thicker post next to the plug slot
for side in (0, 1):
    pts = [(0, -0.01), (0, lx0 + 0.01), (bz1 + 1.9, lx0 + 0.01), (Hi, -0.01)]   # (z, x) pairs
    w_ = Part.makePolygon([V(x, 0, z) for z, x in pts] + [V(-0.01, 0, 0)])
    g = Part.Face(w_).extrude(V(0, 2.0, 0))
    adds.append(g if side == 0 else g.translate(V(0, Yp - 2.0, 0)))
post_y0 = by0 + max(y1 for _, y1, _ in p.slots)
adds.append(box(-0.01, 5.0, post_y0, Yp, 0, Hi))
w_ = Part.makePolygon([V(5.0, 0, 0), V(7.0, 0, 0), V(5.0, 0, 6.0), V(5.0, 0, 0)])
adds.append(Part.Face(w_).extrude(V(0, Yp - post_y0, 0)).translate(V(0, post_y0, 0)))
# back channel segments: ledge + stop post + lip
lip_z0, lip_z1 = bz1 + p.lip_gap, bz1 + p.lip_gap + p.lip_t
for y0, y1 in p.back_lips:
    ya, yb = by0 + y0, by0 + y1
    adds.append(box(bx0 - p.post_d, bx0 + p.ledge_d, ya, yb, 0, bz0))
    adds.append(box(bx0 - p.post_d, bx0, ya, yb, 0, lip_z1))
    adds.append(box(bx0 - p.post_d, bx0 + p.lip_over, ya, yb, lip_z0, lip_z1))
# support pads: under the back edge, and under the front edge clear of solder and springs
for y in (22.0, 62.0, 80.0):
    adds.append(box(bx0 + 1.0, bx0 + 4.0, by0 + y, by0 + y + 5, 0, bz0))
for y0, y1 in ((13.0, 16.5), (47.0, 55.0), (70.0, 80.0)):
    adds.append(box(bx1 - 2.6, bx1 - 1.4, by0 + y0, by0 + y1, 0, bz0))

# front springs: beam along Y outside the front edge, head = pusher + hook + 45 deg ramp + pull tab
zc = bz1 + p.hook_gap
ztop = zc + p.hook_t + ((bx1 + p.ramp_out) - tipx)
springs, heads, info = [], [], []
for hy0, hy1, ry0 in p.fheads:
    y0, y1, r0 = by0 + hy0, by0 + hy1, by0 + ry0
    root = box(c0x, Xf, r0, r0 + 3, -p.fl, sz1)
    if r0 < y0:      # root on the -Y side, beam runs +Y to the head
        beam = box(c0x, c1x, r0 + 3, y1, -p.fl, sz1); L = y1 - (r0 + 3)
        slot = box(facex - p.slot_c, slot_back, r0 + 3, y1 + p.slot_c, -p.fl - 1, 0.01)
    else:            # root on the +Y side, beam runs -Y to the head
        beam = box(c0x, c1x, y0, r0, -p.fl, sz1); L = r0 - y0
        slot = box(facex - p.slot_c, slot_back, y0 - p.slot_c, r0, -p.fl - 1, 0.01)
    head = xz_prism([(c1x, -p.fl), (facex, -p.fl), (facex, zc), (tipx, zc), (tipx, zc + p.hook_t),
                     (bx1 + p.ramp_out, ztop), (c1x, ztop)], y0, y1)
    tab = box(c1x - p.tab_t, c1x, y0, y1, ztop - 0.01, ztop + p.tab_h)
    springs.append((root.fuse([beam, head, tab]), slot)); heads.append(head.fuse(tab)); info.append(L)

# detent strips: side-wall + plate cantilevers near the front, bump in the cover groove
dets = []
xa, xb = Xf - p.det_L - 5, Xf - 5
bz_lo, bz_hi = p.gr_zf - 0.01, p.gr_zf + p.gr_h - 0.05
for side in (0, 1):
    cut = box(xa, xb + p.det_slot, p.det_w, p.det_w + p.det_slot, -p.fl - 1, Hw + 1).fuse(
          box(xb, xb + p.det_slot, -1, p.det_w + p.det_slot, -p.fl - 1, Hw + 1))
    pts = [(xb - 9, p.gr_d), (xb - 7, p.gr_d - p.det_bump), (xb - 4, p.gr_d - p.det_bump), (xb - 2, p.gr_d)]
    if side == 1:
        cut = cut.mirror(V(0, Yp / 2, 0), V(0, 1, 0))
        pts = [(a, Yp - b) for a, b in pts]
    dets.append((cut, prism(pts, bz_lo, bz_hi)))

for a in adds:
    base = base.fuse(a)
for _, slot in springs + rl_springs:
    base = base.cut(slot)
for cut, _ in dets:
    base = base.cut(cut)
base = base.cut(groove_cut(0)).cut(groove_cut(1))
base_rigid = base.copy()
for sol, _ in springs + rl_springs:
    base = base.fuse(sol)
for _, bmp in dets:
    base = base.fuse(bmp)
base = base.removeSplitter()

# ---------- cover (slides on from the front, toward -X) ----------
ci_y0, ci_y1 = -p.cc, Yp + p.cc
ci_x1 = Xf + p.cc
cover = box(-p.bw, ci_x1 + p.cw, ci_y0 - p.cw, ci_y1 + p.cw, -p.fl, Hi + p.ct)
cover = cover.cut(box(-p.bw - 1, ci_x1, ci_y0, ci_y1, -p.fl - 1, Hi))
lip_tip = p.gr_d - 0.2
zl0 = p.gr_zf + 0.2
def lip_top(y):
    return p.gr_zf + p.gr_h + (p.gr_d - y) - 0.2 * 2 ** 0.5
def lip_solid(side):
    pts = [(ci_y0 - 0.01, zl0), (lip_tip, zl0), (lip_tip, lip_top(lip_tip)), (ci_y0 - 0.01, lip_top(ci_y0 - 0.01))]
    if side == 1:
        pts = mirror_y(pts)
    return yz_prism(pts, -p.bw, ci_x1)
cover = cover.fuse(lip_solid(0)).fuse(lip_solid(1))
for y0, y1 in ((ci_y0 + 0.5, lip_tip + 0.1), (Yp - lip_tip - 0.1, ci_y1 - 0.5)):
    cover = cover.cut(box(xb - 9.4, xb - 1.6, y0, y1, zl0 - 0.1, lip_top(ci_y0) + 0.1))
cover = cover.removeSplitter()

# ---------- board mock ----------
pcb = box(bx0, bx1, by0, by1, bz0, bz1)
plugs = box(bx0 - 12, bx0 + 12, by0 + 48.5, by0 + 88.5, bz1, bz1 + 12)
esp = box(bx0 + 50.3, bx0 + 78.3, by1 - 48.5, by1 + p.esp_over, bz1 + 8, bz1 + 9.6)
comp = box(bx0 + 12.5, bx1 - 1.3, by0 + 1.5, by1 - 1.5, bz1, bz0 + p.comp_h)
terms = box(bx0 - 1.0, bx0 + 10, by0 + 4.4, by0 + 19.4, bz1, bz1 + 10).fuse(
        box(bx0 - 1.0, bx0 + 10, by0 + 23.5, by0 + 37.6, bz1, bz1 + 10))
green = box(bx0 - 1.0, bx0 + 10, by0 + 47.0, by0 + 90.7, bz1, bz1 + 10)     # green terminal bodies (to y 90.7)
header = box(bx1 - 3.9, bx1 - 1.3, by0 + 17.5, by0 + 35.3, bz1, bz1 + 8.5)   # 7-pin header near the front edge
_drl = open(os.path.join(os.environ['TEMP'], 'dcase', 'pcbzip', 'PID-V5.drl')).read()
_holes = [(float(a) * 25.4, -float(b) * 25.4) for a, b in re.findall(r'^X([\d.]+)Y(-[\d.]+)', _drl, re.M)]
KX0, KY1 = 50.0126, 140.716
# bare PCB from the fab files: Edge_Cuts rectangle (KiCad 50.0126..132.588 x -140.716..-50.8) and drilled holes
_tools = {t: float(d) * 25.4 for t, d in re.findall(r'^(T\d+)C([\d.]+)', _drl, re.M)}
_cur, _drills = None, []
for _ln in _drl.splitlines():
    _m = re.match(r'^(T\d+)$', _ln)
    if _m: _cur = _m.group(1); continue
    _m = re.match(r'^X([\d.]+)Y(-[\d.]+)', _ln)
    if _m: _drills.append((float(_m.group(1)) * 25.4, -float(_m.group(2)) * 25.4, _tools[_cur]))
pcb_bare = pcb.cut(Part.makeCompound([Part.makeCylinder(d / 2, p.board_t + 2, V(bx0 + (hx - KX0), by0 + (KY1 - hy), bz0 - 1)) for hx, hy, d in _drills]))
solder = Part.makeCompound([Part.makeCylinder(1.6, p.pin_len, V(bx0 + (hx - KX0), by0 + (KY1 - hy), bz0 - p.pin_len)) for hx, hy in _holes])

def report():
    bb = cover.BoundBox
    print('outer (cover) %.1f x %.1f x %.1f   plate X %.2f..%.2f Y 0..%.2f  Hi %.1f' % (bb.XLength, bb.YLength, bb.ZLength, -p.bw, Xf, Yp, Hi))
    print('base valid', base.isValid(), len(base.Solids), ' cover valid', cover.isValid(), len(cover.Solids))
    seated = [s.copy().translate(V(p.sp_pre, 0, 0)) for s, _ in springs]
    for name, sh in (('pcb', pcb), ('plugs', plugs), ('term', terms), ('green', green), ('header', header),
                     ('esp', esp), ('comp', comp), ('solder', solder)):
        for dy in (-p.yc, 0, p.yc):
            s = sh.copy().translate(V(0, dy, 0))
            ci = s.common(base).Volume; sp = sum(s.common(x).Volume for x, _ in springs)
            ss = sum(s.common(x).Volume for x in seated)
            print(f'{name:6s} dy={dy:+.2f} base={ci:.2f} (springs unstressed {sp:.2f}, rigid {ci - sp:.2f}) seated={ss:.3f} cover={s.common(cover).Volume:.2f}')
    for i, hd in enumerate(heads):
        hit = hd.copy().translate(V(p.sp_pre + p.hook, 0, 0)).common(base_rigid).Volume
        print('head %d: gap to rigid %.2f, overlap fully deflected %.2f mm3' % (i, hd.distToShape(base_rigid)[0], hit))
    print('back lip over board %.2f, front hook over board %.2f' % (p.lip_over, p.hook))
    print('cover vs base closed:', round(cover.common(base).Volume, 2),
          ' lifted 0.35:', round(cover.copy().translate(V(0, 0, 0.35)).common(base).Volume, 2),
          ' opened 4mm vs bumps:', round(sum(cover.copy().translate(V(4, 0, 0)).common(b).Volume for _, b in dets), 2))
    E = 2000; h = sz1 + p.fl
    for i, L in enumerate(info):
        for d, k in ((p.sp_pre, 'seated'), (p.sp_pre + p.hook, 'snap')):
            print(f'spring F{i} L={L:.1f} {k} d={d}: strain {1.5 * p.sp_t * d / L ** 2 * 100:.2f}%  force {3 * E * h * p.sp_t ** 3 / 12 * d / L ** 3:.2f} N')
    dd = p.det_bump - (p.gr_d - lip_tip)
    print('detent deflection %.2f strain %.2f%%' % (dd, 1.5 * p.det_w * dd / p.det_L ** 2 * 100))
    print('slot A bottom %.2f (board top %.2f), side wall h %.2f, groove top at edge %.2f' % (p.slots[0][2], bz1, Hw, p.gr_zf + p.gr_h + p.gr_d))

    # relay checks
    print('Hi %.2f (board needs %.2f, relay needs %.2f)' % (Hi, Hi_board, Hi_relay))
    print('relay bay: module x %.1f..%.1f (cable wall at x 0), bay width %.1f, notch x %.1f..%.1f' % (
          rl_mx0, rl_mx0 + p.rl_x, rl_in, rl_mx0 + p.rl_x + p.sig_notch[0], rl_mx0 + p.rl_x + p.sig_notch[1]))
    sp_only = Part.makeCompound([x for x, _ in rl_springs])
    print('relay module vs base %.3f (springs %.3f)  pins below vs base %.3f  module vs cover %.3f  top gap %.2f' % (
          rl_mod.common(base).Volume, rl_mod.common(sp_only).Volume, rl_pinmock.common(base).Volume,
          rl_mod.common(cover).Volume, Hi - rl_mod.BoundBox.ZMax))
    for i, hd in enumerate(rl_heads):
        o = -1 if i == 0 else 1
        defl = hd.copy().translate(V(0, o * p.rh_hook, 0))
        print('relay hook %d: gap to rigid %.2f, fully deflected vs rigid %.3f, vs module %.3f' % (
              i, hd.distToShape(base_rigid)[0], defl.common(base_rigid).Volume, defl.common(rl_mod).Volume))
    h = p.rl_post + p.fl
    for L in rl_info:
        d = p.rh_hook
        print(f'relay hook beam L={L:.1f} snap d={d}: strain {1.5 * p.rh_t * d / L ** 2 * 100:.2f}%  force {3 * E * h * p.rh_t ** 3 / 12 * d / L ** 3:.2f} N')

report()
T = os.path.join(os.environ['TEMP'], 'dcase')
cov_p = cover.copy(); cov_p.rotate(V(0, 0, 0), V(1, 0, 0), 180)
bb = cov_p.BoundBox; cov_p.translate(V(-bb.XMin, Yp + 15 - bb.YMin, -p.fl - bb.ZMin))
parts_print = [('base', base), ('tampa', cov_p)]
parts_asm = [('m_base', base), ('m_placa', pcb_bare), ('m_tampa', cover), ('m_rele', rl_mod)]
for n, s in parts_print:
    s.exportStl(os.path.join(OUT, f'Discreet-Case-{TAG}-{n}.stl'))
doc = App.newDocument('Discreet' + TAG)
for n, s in parts_print + [('tampa_montada', cover), ('placa_mock', pcb.fuse([plugs, esp, comp, terms, green, header])), ('rele_mock', rl_mod)]:
    o = doc.addObject('Part::Feature', n); o.Shape = s
asm = doc.addObject('App::Part', 'Montagem')
for n, s in parts_asm:
    o = doc.addObject('Part::Feature', n); o.Shape = s; asm.addObject(o)
doc.recompute()
doc.saveAs(os.path.join(OUT, f'Discreet-Case-{TAG}.FCStd'))
Mesh.export([doc.getObject(n) for n, _ in parts_print], os.path.join(OUT, f'Discreet-Case-{TAG}.3mf'))
Mesh.export([doc.getObject(n) for n, _ in parts_asm], os.path.join(OUT, f'Discreet-Case-{TAG}-montagem.3mf'))
os.makedirs(T, exist_ok=True)
for n, s in parts_asm:
    s.exportStl(os.path.join(T, f'{TAG}_{n}.stl'))
print('exported')
