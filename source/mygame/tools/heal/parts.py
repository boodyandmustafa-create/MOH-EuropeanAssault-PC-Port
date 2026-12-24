"""The sprites of the heal animation. Every function returns (Sheet, pivot_x, pivot_y). Local frame of arm parts: +x points from the elbow
to the fingers, the sprite is drawn as seen from above and behind (the player's own arm), light from the upper left."""
import math
import numpy as np
from art import Sheet, S, box_blur

SKIN = (0.90, 0.69, 0.55)
SKIN_SH = (0.62, 0.28, 0.24)
OD = (0.36, 0.37, 0.22)            # olive drab wool
OD_DARK = (0.22, 0.23, 0.13)
LEATHER = (0.30, 0.20, 0.12)
STEEL = (0.78, 0.80, 0.84)
GAUZE = (0.93, 0.91, 0.83)
KHAKI = (0.62, 0.55, 0.36)


def _hw_curve(xs, ctrl):
    """half-width along x from control points [(x, hw)...]"""
    cx = [c[0] for c in ctrl]
    cy = [c[1] for c in ctrl]
    return np.interp(xs, cx, cy)


def cyl(sh, mask, cy, hw, top=0.30, lo=0.62, hi=1.18):
    """Round an arm-like band: brighter near the lit (upper) side, darker toward the lower edge. hw = half width in sprite px."""
    yy = (np.arange(sh.h * S, dtype=np.float32) / S)[:, None]
    t = (yy - (cy - top * hw)) / (1.12 * hw)
    f = lo + (hi - lo) * np.clip(1.0 - t * t, 0, 1)
    sh.px[..., :3] = np.clip(sh.px[..., :3] * np.where(mask > 0.01, f, 1.0)[..., None], 0, 1)


def _band(sheet, x0, x1, top_ctrl, bot_ctrl, cy, n=40, wob=0.0, seed=1):
    xs = np.linspace(x0, x1, n)
    rng = np.random.RandomState(seed)
    top = [(x, cy - _hw_curve(x, top_ctrl) + wob * rng.randn()) for x in xs]
    bot = [(x, cy + _hw_curve(x, bot_ctrl) + wob * rng.randn()) for x in xs[::-1]]
    return sheet.poly(top + bot)


def forearm_right():
    W, H = 700, 330
    cy = 165
    sh = Sheet(W, H)
    # bare forearm (under the cuff): x 330 .. 640
    skin = _band(sh, 320, 640, [(320, 66), (640, 47)], [(320, 70), (640, 50)], cy, wob=0.4)
    tex = sh.noise(2.2, 3, 0.05)
    sh.lit(skin, np.array(SKIN, np.float32)[None, None, :] * tex, blur=22, relief=1.25, ambient=0.50, spec=0.10, spec_pow=14, shadow_tint=SKIN_SH)
    cyl(sh, skin, cy, 56)
    # wrist tendons / muscle highlight lines
    for dy, a in ((-14, 0.10), (6, 0.12), (22, 0.08)):
        sh.darken(sh.line([(380, cy + dy * 1.05), (500, cy + dy * 0.86), (610, cy + dy * 0.62)], 2.0) * skin, a, blur=2)
    sh.lighten(sh.line([(360, cy - 30), (520, cy - 22), (620, cy - 16)], 5) * skin, 0.07, blur=4)
    # sleeve: x 0 .. 345, wool
    slv = _band(sh, 0, 350, [(0, 118), (170, 108), (330, 96), (350, 94)], [(0, 124), (170, 112), (330, 98), (350, 96)], cy, wob=0.6, seed=5)
    wool = sh.noise(1.4, 11, 0.06) * sh.weave(2.6, 0.12, 0.6)
    sh.lit(slv, np.array(OD, np.float32)[None, None, :] * wool, blur=34, relief=1.05, ambient=0.46, spec=0.03, shadow_tint=OD_DARK, edge_dark=0.22)
    cyl(sh, slv, cy, 104, lo=0.70, hi=1.12)
    # folds
    rng = np.random.RandomState(7)
    for i in range(11):
        x = 40 + i * 28 + rng.randn() * 4
        bend = rng.randn() * 10
        pts = [(x, cy - 112), (x + 10 + bend, cy - 40), (x + 22 + bend * 1.5, cy + 30), (x + 8, cy + 115)]
        sh.darken(sh.line(pts, 3.2 + rng.rand() * 2) * slv, 0.30 + rng.rand() * 0.15, blur=4)
        sh.lighten(sh.line([(p[0] + 7, p[1]) for p in pts], 3) * slv, 0.05, blur=3)
    # pocket seam / stitching near the cuff
    sh.darken(sh.line([(268, cy - 98), (272, cy + 100)], 2.0) * slv, 0.40, blur=1)
    # rolled cuff: a thick tube across the sleeve end
    cuff = sh.poly([(318, cy - 100), (356, cy - 104), (372, cy - 70), (376, cy), (372, cy + 72), (356, cy + 106), (318, cy + 102), (326, cy), ], spline=True)
    sh.lit(cuff, np.array(OD, np.float32)[None, None, :] * (wool * 1.12), blur=14, relief=1.5, ambient=0.40, spec=0.05, shadow_tint=OD_DARK)
    sh.darken(sh.line([(348, cy - 102), (362, cy), (348, cy + 104)], 2.2) * cuff, 0.45, blur=2)
    sh.darken(sh.line([(332, cy - 96), (340, cy), (332, cy + 98)], 2.0) * cuff, 0.30, blur=2)
    # shadow the cuff throws on the skin
    sh.darken(sh.poly([(374, cy - 70), (404, cy - 66), (404, cy + 70), (374, cy + 72)]) * skin, 0.40, blur=7)
    return sh, 0, cy


def hand_syrette():
    """Right hand gripping a syrette (the syrette is its own sprite, drawn UNDER this one). Local origin = the wrist, +x = forward."""
    W, H = 340, 280
    ox, oy = 50, 140                        # the wrist inside the sprite
    sh = Sheet(W, H)
    P = lambda x, y: (ox + x, oy + y)

    # back of the hand: from the wrist, wider toward the knuckles
    palm = sh.poly([P(-30, -44), P(40, -56), P(112, -62), P(138, -46), P(142, 10), P(138, 52), P(104, 64), P(40, 58), P(-30, 44)], spline=True, n=10)
    tex = sh.noise(2.0, 21, 0.045)
    # fingers curled around the tube (seen from behind: four knuckle-bumps pointing forward and down)
    fing = []
    for i, (fy, fl, fr) in enumerate(((-34, 84, 17), (-10, 100, 18), (14, 98, 17), (38, 84, 15))):
        fing.append(sh.capsule(P(112, fy), P(112 + fl * 0.78, fy + 4 + i * 1.2), fr, fr * 0.88))
    # thumb along the tube, on top
    thumb = sh.capsule(P(30, -66), P(168, -42), 20, 14)
    sh.lit(palm, np.array(SKIN, np.float32)[None, None, :] * tex, blur=18, relief=1.2, ambient=0.52, spec=0.08, shadow_tint=SKIN_SH)
    for f in fing:
        sh.lit(f, np.array(SKIN, np.float32)[None, None, :] * tex, blur=7, relief=1.4, ambient=0.46, spec=0.10, spec_pow=18, shadow_tint=SKIN_SH)
    sh.lit(thumb, np.array(SKIN, np.float32)[None, None, :] * tex, blur=8, relief=1.4, ambient=0.48, spec=0.12, spec_pow=18, shadow_tint=SKIN_SH)
    # knuckle creases and nails
    for i, fy in enumerate((-34, -10, 14, 38)):
        sh.darken(sh.line([P(108, fy - 11), P(114, fy), P(108, fy + 11)], 2.2) * palm, 0.35, blur=1)
    nail = sh.capsule(P(150, -44), P(160, -42), 7, 5)
    sh.lit(nail, (0.95, 0.80, 0.72), blur=3, relief=1.0, ambient=0.7, spec=0.35, spec_pow=10)
    # a vein and a shadow where the sleeve cuff covers the wrist
    sh.darken(sh.line([P(10, -20), P(60, -14), P(100, -8)], 3.0) * palm, 0.10, blur=3)
    sh.darken(sh.poly([P(-34, -50), P(14, -50), P(14, 50), P(-34, 50)]) * (palm + 0 * thumb).clip(0, 1), 0.35, blur=9)
    return sh, ox, oy
