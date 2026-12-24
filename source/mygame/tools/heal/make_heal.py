"""Builds the heal animation: the sprite atlas (mods/recomp/heal/heal_atlas.png), the baked animation data (src/heal_data.h) and preview sheets.

  py -3 make_heal.py [preview_dir]

The choreography lives here (Python); the game only plays back the baked samples: per sample and per sprite instance
  x, y (screen position of the sprite's pivot, 1920 x 1080 reference), rot (radians, clockwise), sx, sy, alpha, reveal (0..1 of the sprite's width)
and one 0..1 "weapon lowered" value. The game lerps between samples (HEAL_RATE per second).
"""
import math
import os
import sys
import numpy as np
from PIL import Image

import parts, parts2, parts3

HERE = os.path.dirname(os.path.abspath(__file__))
MYGAME = os.path.dirname(os.path.dirname(HERE))
RATE = 60
RW, RH = 1920.0, 1080.0
E = parts3.E

# ----------------------------------------------------------------------------------------------- sprites
BUILD = [
    ("forearm_r", parts3.forearm_right),
    ("hand_syr", parts.hand_syrette),
    ("syr_tube", parts2.syr_tube),
    ("syr_needle", parts2.syr_needle),
    ("droplet", parts2.droplet),
    ("forearm_l", parts3.forearm_left),
    ("wrap", parts3.wrap_overlay),
    ("hand_roll", parts3.roll_hand),
    ("strip", parts2.strip),
]


def build_sprites():
    spr = {}
    for name, fn in BUILD:
        sh, px, py = fn()
        spr[name] = (sh.final(), px, py)
        print("sprite", name, sh.w, sh.h)
    return spr


def pack(spr, width=2048, pad=2):
    """Shelf packing, tallest first. Returns rects {name: (x, y, w, h)} and the atlas size."""
    order = sorted(spr, key=lambda n: -spr[n][0].shape[0])
    x = y = rowh = 0
    rects = {}
    for n in order:
        h, w = spr[n][0].shape[:2]
        if x + w + pad > width:
            x, y, rowh = 0, y + rowh + pad, 0
        rects[n] = (x, y, w, h)
        x += w + pad
        rowh = max(rowh, h)
    H = 1
    while H < y + rowh + pad:
        H *= 2
    return rects, (width, H)


# ----------------------------------------------------------------------------------------------- math helpers
def smooth(u):
    u = min(1.0, max(0.0, u))
    return u * u * (3 - 2 * u)


def back_out(u, k=1.4):
    u = min(1.0, max(0.0, u)) - 1.0
    return 1.0 + u * u * ((k + 1) * u + k)


def ease_in(u):
    u = min(1.0, max(0.0, u))
    return u * u * u


def track(keys, t):
    """keys = [(t, value, ease)], value float or tuple; ease of the segment that STARTS at this key: 's' smooth, 'l' linear, 'b' back-out, 'i' ease-in."""
    if t <= keys[0][0]:
        return keys[0][1]
    for (t0, v0, e), (t1, v1, _) in zip(keys, keys[1:]):
        if t <= t1:
            u = (t - t0) / max(t1 - t0, 1e-6)
            f = {"s": smooth, "l": lambda q: q, "b": back_out, "i": ease_in}[e](u)
            if isinstance(v0, tuple):
                return tuple(a + (b - a) * f for a, b in zip(v0, v1))
            return v0 + (v1 - v0) * f
    return keys[-1][1]


class Xf:
    """A 2D transform: position, rotation (degrees, clockwise on screen), uniform scale."""

    def __init__(self, x=0.0, y=0.0, rot=0.0, s=1.0):
        self.x, self.y, self.rot, self.s = x, y, rot, s

    def point(self, lx, ly):
        c, sn = math.cos(math.radians(self.rot)), math.sin(math.radians(self.rot))
        return (self.x + self.s * (c * lx - sn * ly), self.y + self.s * (sn * lx + c * ly))

    def child(self, lx, ly, lrot=0.0, ls=1.0):
        x, y = self.point(lx, ly)
        return Xf(x, y, self.rot + lrot, self.s * ls)


def arm_from_wrist(wrist, rot, s, wrist_local):
    """Pivot placement for an arm sprite whose wrist is at sprite-local `wrist_local` (relative to the pivot): the wrist lands on `wrist`."""
    c, sn = math.cos(math.radians(rot)), math.sin(math.radians(rot))
    return Xf(wrist[0] - s * (c * wrist_local[0] - sn * wrist_local[1]), wrist[1] - s * (sn * wrist_local[0] + c * wrist_local[1]), rot, s)


# ----------------------------------------------------------------------------------------------- scenarios
# every scenario: duration, list of instances (sprite name), a function (t) -> ([ (x,y,rot_rad,sx,sy,a,rv) per instance ], weapon_lowered)
WR_LOCAL = (E + 640.0, 0.0)           # right forearm: the wrist relative to the pivot (pivot = (0, cy))
AS = 1.05                              # arm scale
HS = 1.2                               # the hand (and the syrette) is bigger than the arm's own scale: first person, close to the camera
NEEDLE_LEN = 84.0                      # see parts2.syr_needle


def morphine(t):
    """A WWII syrette into the chest. t in seconds; ends at 3.0."""
    wr = track([(0.00, (1820, 1200, 238, -8), "s"), (0.50, (1400, 860, 232, 0), "b"), (0.90, (1360, 830, 230, -7), "s"),
                (1.30, (1030, 560, 190, -88), "s"), (1.52, (1030, 540, 190, -90), "i"), (1.62, (1028, 604, 190, -90), "l"),
                (2.32, (1030, 608, 190, -90), "s"), (2.62, (1030, 544, 190, -88), "s"), (3.00, (1560, 1200, 238, -8), "s")], t)
    wx, wy, arot, rel = wr
    fore = arm_from_wrist((wx, wy), arot, AS, WR_LOCAL)
    # tremor while squeezing and a tiny breathing sway while the hand is up
    if 1.64 < t < 2.4:
        wy += 1.6 * math.sin(t * 38.0)
        fore = arm_from_wrist((wx, wy), arot, AS, WR_LOCAL)
    wrist = fore.child(WR_LOCAL[0], WR_LOCAL[1])
    hand = fore.child(WR_LOCAL[0], WR_LOCAL[1], rel, HS)
    # sprite-local layout: tube front (hub) at hand-local (232, -14); needle starts there
    hub = (268.0, -14.0)
    squeeze = track([(1.70, 1.0, "s"), (2.28, 0.34, "s"), (3.0, 0.34, "l")], t)
    tube = hand.child(hub[0] + (1.0 - squeeze) * 0.0, hub[1])
    nd = hand.child(hub[0], hub[1])
    drop_a = track([(1.20, 0.0, "s"), (1.42, 1.0, "s"), (1.60, 1.0, "l"), (1.70, 0.0, "s"), (3.0, 0.0, "l")], t)
    tip = hand.child(hub[0] + 26.0 + NEEDLE_LEN, hub[1])
    pulse = 0.85 + 0.15 * math.sin(t * 24)
    inst = [
        (fore.x, fore.y, fore.rot, fore.s, fore.s, 1, 1.0),
        (tube.x, tube.y, tube.rot, tube.s * squeeze, tube.s, 1, 1.0),
        (nd.x, nd.y, nd.rot, nd.s, nd.s, 1, 1.0),
        (tip.x, tip.y, 0.0, 1.0, 1.0, drop_a * pulse, 1.0),
        (hand.x, hand.y, hand.rot, hand.s, hand.s, 1, 1.0),
    ]
    weapon = track([(0.0, 0.0, "s"), (0.30, 1.0, "s"), (2.70, 1.0, "s"), (3.0, 0.0, "s")], t)
    return inst, weapon


MORPH_SPR = ["forearm_r", "syr_tube", "syr_needle", "droplet", "hand_syr"]
MORPH_DUR = 3.0

# ---- bandage
LS = 0.88
LPIV = (E + 0.0, 0.0)                  # unused, left arm pivot is the sprite origin


def bandage(t):
    """The left forearm held across the view; the right hand winds a dressing round it. Ends at 3.8."""
    DUR = 3.8
    # left arm slides in from the left, stays, slides out
    lp = track([(0.00, (-1240, 900), "s"), (0.55, (-250, 880), "b"), (3.25, (-250, 880), "s"), (3.80, (-1240, 900), "s")], t)
    lrot = -13.0
    larm = Xf(lp[0] + 360, lp[1], lrot, LS)
    # wrap reveal: from x0 to x1 of the sprite
    x0, x1 = E + 352.0, E + 708.0
    W_L = E + 960.0
    r = track([(0.95, 0.0, "l"), (2.95, 1.0, "l"), (3.8, 1.0, "l")], t)
    rv = (x0 + r * (x1 - x0)) / W_L if t > 0.95 else 0.0
    # centre line of the forearm skin at the reveal edge, in world space
    edge_world = larm.point(x0 + r * (x1 - x0), 0.0)
    wrap_a = 1.0 if t >= 0.95 else 0.0
    # the winding hand: orbits the arm (3 turns) while it travels along it
    on = track([(0.0, 0.0, "s"), (0.45, 1.0, "b"), (3.1, 1.0, "s"), (3.7, 0.0, "s")], t)
    phase = track([(0.95, 0.0, "l"), (2.95, 6 * math.pi, "l"), (3.8, 6 * math.pi, "l")], t)
    ex, ey = edge_world
    orb = 92.0 * (1.0 if t > 0.9 else 0.0)
    hx = ex + 40.0 * math.sin(phase * 0.5) + 10
    hy = ey + orb * math.sin(phase) * 0.9 - 30.0 + 0.0
    # approach / leave: the hand comes from the bottom right
    app = track([(0.0, 1.0, "s"), (0.55, 0.0, "s"), (3.0, 0.0, "s"), (3.7, 1.0, "s")], t)
    if t < 0.95:
        hx, hy = ex + 40.0, ey - 120.0
    hx = hx + app * 900.0
    hy = hy + app * 520.0
    hrot = 205.0 + 22.0 * math.sin(phase * 1.0) * (1 if t > 0.9 else 0)
    hand = Xf(hx, hy, hrot, 1.1)
    roll_c = hand.point(150, -2.0)                  # roll centre in hand-local (relative to the wrist) = (150, -2)
    # the right forearm, attached to the hand's wrist (long sleeve behind)
    fore = arm_from_wrist((hand.x, hand.y), hand.rot, 1.0, WR_LOCAL)
    # the taut strip: from the roll centre to the arm's opposite side at the edge
    side = -math.sin(phase) * 0.8
    tgt = (ex + 6, ey + side * 70.0)
    dx, dy = tgt[0] - roll_c[0], tgt[1] - roll_c[1]
    dist = math.hypot(dx, dy)
    strip_a = 1.0 if 0.95 < t < 3.1 and on > 0.5 else 0.0
    if t > 2.95:
        strip_a = max(0.0, 1.0 - (t - 2.95) / 0.15)
    inst = [
        (fore.x, fore.y, fore.rot, fore.s, fore.s, 1, 1.0),                               # forearm_r (under the left arm, so the dressing stays visible)
        (larm.x, larm.y, larm.rot, LS, LS, 1, 1.0),                                       # forearm_l
        (larm.x, larm.y, larm.rot, LS, LS, wrap_a, rv),                                   # wrap
        (roll_c[0], roll_c[1], math.degrees(math.atan2(dy, dx)), dist / 256.0, 1.0, strip_a, 1.0),   # strip (rot in degrees like all the others)
        (hand.x, hand.y, hand.rot, hand.s, hand.s, 1, 1.0),                               # hand_roll
    ]
    weapon = track([(0.0, 0.0, "s"), (0.30, 1.0, "s"), (3.4, 1.0, "s"), (3.8, 0.0, "s")], t)
    return inst, weapon


BAND_SPR = ["forearm_r", "forearm_l", "wrap", "strip", "hand_roll"]
BAND_DUR = 3.8

SCENARIOS = [("morphine", MORPH_SPR, MORPH_DUR, morphine), ("bandage", BAND_SPR, BAND_DUR, bandage)]


def bake(spr_names, dur, fn):
    n = int(round(dur * RATE)) + 1
    out = []
    for i in range(n):
        inst, weapon = fn(i / RATE)
        out.append((inst, weapon))
    # unwrap rotations (instances 'rot' are degrees here; convert to radians and keep continuity)
    return out


# ----------------------------------------------------------------------------------------------- output
def write_atlas(spr, rects, size):
    atlas = np.zeros((size[1], size[0], 4), np.uint8)
    for n, (x, y, w, h) in rects.items():
        atlas[y:y + h, x:x + w] = spr[n][0]
    path = os.path.join(MYGAME, "mods", "recomp", "heal", "heal_atlas.png")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    Image.fromarray(atlas, "RGBA").save(path, optimize=True)
    print("atlas", size, os.path.getsize(path), "bytes ->", path)


def fmt(v):
    return ("%.4ff" % v)


def write_header(spr, rects, size):
    names = [n for n, _ in BUILD]
    lines = ["/* GENERATED by tools/heal/make_heal.py - do not edit. The heal animation: sprite rectangles in mods/recomp/heal/heal_atlas.png and baked samples. */",
             "#define HEAL_RATE %d" % RATE, "#define HEAL_ATLAS_W %d" % size[0], "#define HEAL_ATLAS_H %d" % size[1],
             "/* sprite: x, y, w, h in the atlas, pivot x, pivot y (in the sprite) */",
             "static const float k_heal_spr[%d][6] = {" % len(names)]
    for n in names:
        x, y, w, h = rects[n]
        lines.append("    { %d, %d, %d, %d, %d, %d }, /* %s */" % (x, y, w, h, spr[n][1], spr[n][2], n))
    lines.append("};")
    for si, (sn, sprs, dur, fn) in enumerate(SCENARIOS):
        data = bake(sprs, dur, fn)
        ni = len(sprs)
        lines.append("#define HEAL_N%d %d            /* samples of %s */" % (si, len(data), sn))
        lines.append("#define HEAL_I%d %d            /* instances */" % (si, ni))
        lines.append("static const unsigned char k_heal_inst%d[%d] = { %s };" % (si, ni, ", ".join(str(names.index(s)) for s in sprs)))
        lines.append("static const float k_heal_w%d[%d] = {" % (si, len(data)))
        lines.append("    " + ", ".join(fmt(w) for _, w in data))
        lines.append("};")
        lines.append("/* per sample, per instance: x y rot(rad) sx sy alpha reveal */")
        lines.append("static const float k_heal_d%d[%d][%d][7] = {" % (si, len(data), ni))
        prev = [None] * ni
        for inst, _ in data:
            row = []
            for k, (x, y, rot, sx, sy, a, rv) in enumerate(inst):
                r = math.radians(rot)
                if prev[k] is not None:                      # keep the angle continuous
                    while r - prev[k] > math.pi:
                        r -= 2 * math.pi
                    while r - prev[k] < -math.pi:
                        r += 2 * math.pi
                prev[k] = r
                row.append("{ %s,%s,%s,%s,%s,%s,%s }" % (fmt(x), fmt(y), fmt(r), fmt(sx), fmt(sy), fmt(a), fmt(rv)))
            lines.append("    { " + ", ".join(row) + " },")
        lines.append("};")
    path = os.path.join(MYGAME, "src", "heal_data.h")
    open(path, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print("header ->", path, os.path.getsize(path), "bytes")


# ----------------------------------------------------------------------------------------------- preview
def render_frame(spr, sprs, inst, weapon=0.0, scale=0.5):
    W, H = int(RW * scale), int(RH * scale)
    bg = np.zeros((H, W, 3), np.float32)
    yy = np.linspace(0, 1, H)[:, None, None]
    bg[:] = np.array((0.20, 0.23, 0.20), np.float32) * (1 - yy) + np.array((0.10, 0.11, 0.09), np.float32) * yy
    img = Image.fromarray((bg * 255).astype(np.uint8), "RGB").convert("RGBA")
    for name, (x, y, rot, sx, sy, a, rv) in zip(sprs, inst):
        if a <= 0.001 or rv <= 0.0:
            continue
        arr, px, py = spr[name]
        h, w = arr.shape[:2]
        im = Image.fromarray(arr, "RGBA")
        if rv < 1.0:
            cut = max(1, int(w * rv))
            a2 = np.array(arr)
            a2[:, cut:, 3] = 0
            im = Image.fromarray(a2, "RGBA")
        # world->sprite inverse
        r = math.radians(rot)
        c, s = math.cos(r), math.sin(r)
        X0, Y0 = x * scale, y * scale
        isx, isy = 1.0 / max(sx * scale, 1e-4), 1.0 / max(sy * scale, 1e-4)
        # sprite coords u = px + ( c*dx + s*dy)/sx , v = py + (-s*dx + c*dy)/sy   with d = world - pos
        A, B = c * isx, s * isx
        Cc = px - (c * X0 + s * Y0) * isx
        D, Ee = -s * isy, c * isy
        F = py - (-s * X0 + c * Y0) * isy
        layer = im.transform((W, H), Image.AFFINE, (A, B, Cc, D, Ee, F), resample=Image.BILINEAR)
        if a < 0.999:
            al = np.array(layer)
            al[..., 3] = (al[..., 3] * a).astype(np.uint8)
            layer = Image.fromarray(al, "RGBA")
        img = Image.alpha_composite(img, layer)
    return img.convert("RGB")


def previews(spr, outdir):
    os.makedirs(outdir, exist_ok=True)
    for si, (sn, sprs, dur, fn) in enumerate(SCENARIOS):
        times = np.linspace(0.0, dur, 12)
        frames = []
        for t in times:
            inst, w = fn(float(t))
            im = render_frame(spr, sprs, inst, w, 0.30)
            frames.append(im)
        fw, fh = frames[0].size
        sheet = Image.new("RGB", (fw * 3, fh * 4), (0, 0, 0))
        for i, f in enumerate(frames):
            sheet.paste(f, ((i % 3) * fw, (i // 3) * fh))
        sheet.save(os.path.join(outdir, "anim_%s.png" % sn))
        print("preview", sn)


if __name__ == "__main__":
    spr = build_sprites()
    rects, size = pack(spr)
    write_atlas(spr, rects, size)
    write_header(spr, rects, size)
    if len(sys.argv) > 1:
        previews(spr, sys.argv[1])
