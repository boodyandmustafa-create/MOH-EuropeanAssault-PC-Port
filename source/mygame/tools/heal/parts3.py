"""Arms with a long sleeve (so the elbow end is always off screen) + the fixed roll hand. Replaces forearm_right / forearm_left / roll_hand."""
import numpy as np
from art import Sheet, S, box_blur
from parts import SKIN, SKIN_SH, OD, OD_DARK, GAUZE, KHAKI, cyl, _band

E = 520           # extra sleeve length


def _arm(side):
    """side 'r': bare forearm 320 long, ends at the wrist (x = E+640), no hand.  side 'l': longer forearm + open hand at the end."""
    left = side == "l"
    W = E + (960 if left else 700)
    H = 340
    cy = 170
    sh = Sheet(W, H)
    X = lambda x: x + E
    skin_end = 700 if left else 640
    skin_hw0, skin_hw1 = (70, 50) if left else (66, 47)
    skin = _band(sh, X(320), X(skin_end), [(X(320), skin_hw0), (X(skin_end), skin_hw1)], [(X(320), skin_hw0 + 5), (X(skin_end), skin_hw1 + 4)], cy, wob=0.4)
    tex = sh.noise(2.2, 33 if left else 3, 0.05)
    sh.lit(skin, np.array(SKIN, np.float32)[None, None, :] * tex, blur=24, relief=1.25, ambient=0.50, spec=0.10, spec_pow=14, shadow_tint=SKIN_SH)
    cyl(sh, skin, cy, 58)
    for dy, a in ((-16, 0.10), (8, 0.12), (26, 0.08)):
        sh.darken(sh.line([(X(340), cy + dy * 1.05), (X(520), cy + dy * 0.9), (X(skin_end - 10), cy + dy * 0.66)], 2.0) * skin, a, blur=2)
    sh.lighten(sh.line([(X(360), cy - 30), (X(520), cy - 22), (X(skin_end - 20), cy - 16)], 5) * skin, 0.07, blur=4)
    if left:    # open hand, palm toward the camera, fingers a little curled
        palm = sh.poly([(X(690), cy - 48), (X(740), cy - 62), (X(790), cy - 66), (X(816), cy - 50), (X(820), cy), (X(816), cy + 54), (X(790), cy + 70), (X(740), cy + 66), (X(690), cy + 50)], spline=True, n=9)
        sh.lit(palm, np.array(SKIN, np.float32)[None, None, :] * tex, blur=20, relief=1.2, ambient=0.50, spec=0.08, shadow_tint=SKIN_SH)
        for i, fy in enumerate((-44, -15, 14, 42)):
            L = (74, 90, 86, 70)[i]
            f = sh.capsule((X(804), cy + fy), (X(804 + L), cy + fy + 3 + i * 2), 16, 13)
            sh.lit(f, np.array(SKIN, np.float32)[None, None, :] * tex, blur=7, relief=1.4, ambient=0.48, spec=0.10, spec_pow=16, shadow_tint=SKIN_SH)
            sh.darken(sh.line([(X(804 + L * 0.5), cy + fy - 11), (X(804 + L * 0.5 - 3), cy + fy), (X(804 + L * 0.5), cy + fy + 11)], 1.8) * f, 0.25, blur=1)
        thumb = sh.capsule((X(728), cy - 58), (X(800), cy - 96), 19, 13)
        sh.lit(thumb, np.array(SKIN, np.float32)[None, None, :] * tex, blur=8, relief=1.4, ambient=0.48, spec=0.12, spec_pow=18, shadow_tint=SKIN_SH)
    # sleeve: from far off screen to the rolled cuff
    slv = _band(sh, 0, X(350), [(0, 124), (X(0), 120), (X(170), 108), (X(330), 96), (X(350), 94)], [(0, 130), (X(0), 126), (X(170), 112), (X(330), 98), (X(350), 96)], cy, n=70, wob=0.6, seed=5)
    wool = sh.noise(1.4, 11, 0.06) * sh.weave(2.6, 0.12, 0.6)
    sh.lit(slv, np.array(OD, np.float32)[None, None, :] * wool, blur=34, relief=1.05, ambient=0.46, spec=0.03, shadow_tint=OD_DARK, edge_dark=0.22)
    cyl(sh, slv, cy, 108, lo=0.70, hi=1.12)
    rng = np.random.RandomState(7)
    n_f = int((E + 330) / 28)
    for i in range(n_f):
        x = 30 + i * 28 + rng.randn() * 4
        bend = rng.randn() * 10
        pts = [(x, cy - 120), (x + 10 + bend, cy - 40), (x + 22 + bend * 1.5, cy + 30), (x + 8, cy + 124)]
        sh.darken(sh.line(pts, 3.2 + rng.rand() * 2) * slv, 0.30 + rng.rand() * 0.15, blur=4)
        sh.lighten(sh.line([(p[0] + 7, p[1]) for p in pts], 3) * slv, 0.05, blur=3)
    sh.darken(sh.line([(X(268), cy - 100), (X(272), cy + 102)], 2.0) * slv, 0.40, blur=1)
    cuff = sh.poly([(X(318), cy - 102), (X(356), cy - 106), (X(372), cy - 72), (X(376), cy), (X(372), cy + 74), (X(356), cy + 108), (X(318), cy + 104), (X(326), cy)], spline=True)
    sh.lit(cuff, np.array(OD, np.float32)[None, None, :] * (wool * 1.12), blur=14, relief=1.5, ambient=0.40, spec=0.05, shadow_tint=OD_DARK)
    sh.darken(sh.line([(X(348), cy - 104), (X(362), cy), (X(348), cy + 106)], 2.2) * cuff, 0.45, blur=2)
    sh.darken(sh.line([(X(332), cy - 98), (X(340), cy), (X(332), cy + 100)], 2.0) * cuff, 0.30, blur=2)
    sh.darken(sh.poly([(X(374), cy - 72), (X(404), cy - 68), (X(404), cy + 72), (X(374), cy + 74)]) * skin, 0.40, blur=7)
    return sh, 0, cy


def forearm_right():
    return _arm("r")


def forearm_left():
    return _arm("l")


def wrap_overlay():
    """The dressing as wrapped on the left forearm (same size and origin as forearm_left): revealed left to right in the shader."""
    left_sh, _, cy = _arm("l") if False else (None, 0, 170)
    W, H = E + 960, 340
    sh = Sheet(W, H)
    X = lambda x: x + E
    x0, x1 = X(352), X(708)
    hw = lambda x: float(np.interp(x - E, [300, 520, 700], [76, 66, 54])) + 4.0
    xs = np.linspace(x0, x1, 40)
    shape = sh.poly([(x, cy - hw(x)) for x in xs] + [(x, cy + hw(x)) for x in xs[::-1]])
    gauze = np.array(GAUZE, np.float32)[None, None, :] * sh.weave(1.8, 0.16, 0.0) * sh.weave(1.8, 0.10, 1.5707) * sh.noise(1.2, 41, 0.035)
    sh.lit(shape, gauze, blur=20, relief=0.8, ambient=0.62, spec=0.02, shadow_tint=(0.55, 0.50, 0.42), edge_dark=0.12)
    cyl(sh, shape, cy, 70, lo=0.68, hi=1.10)
    x = x0 + 4
    while x < x1:
        pts = [(x - 20, cy - hw(x) - 2), (x + 4, cy - hw(x) * 0.4), (x + 14, cy + hw(x) * 0.3), (x + 4, cy + hw(x) + 2)]
        sh.darken(sh.line(pts, 3.0) * shape, 0.34, blur=2)
        sh.lighten(sh.line([(p[0] + 5, p[1]) for p in pts], 2.2) * shape, 0.09, blur=2)
        x += 34.0
    st = box_blur(sh.ellipse(X(560), cy + 10, 36, 24), 6 * S) * shape
    sh.paint(st, (0.62, 0.10, 0.08), 0.45)
    return sh, 0, cy


def roll_hand():
    """Right hand holding the roll of dressing, roll in front. Local origin = the wrist, +x = forward."""
    W, H = 380, 320
    ox, oy = 50, 160
    sh = Sheet(W, H)
    P = lambda x, y: (ox + x, oy + y)
    tex = sh.noise(2.0, 23, 0.045)
    palm = sh.poly([P(-30, -44), P(40, -56), P(92, -58), P(100, -20), P(100, 30), P(92, 58), P(40, 56), P(-30, 44)], spline=True, n=9)
    sh.lit(palm, np.array(SKIN, np.float32)[None, None, :] * tex, blur=18, relief=1.2, ambient=0.52, spec=0.08, shadow_tint=SKIN_SH)
    cx, cyy, R = ox + 150, oy - 2, 60
    disc = sh.ellipse(cx, cyy, R, R)
    sh.lit(disc, np.array(GAUZE, np.float32)[None, None, :], blur=14, relief=0.9, ambient=0.60, spec=0.04, shadow_tint=(0.55, 0.50, 0.42))
    for k in range(7):
        r = R * (1.0 - k * 0.13)
        ring = np.clip(sh.ellipse(cx, cyy, r, r) - sh.ellipse(cx, cyy, r - 2.2, r - 2.2), 0, 1)
        sh.darken(ring * disc, 0.28, blur=1)
    sh.paint(sh.ellipse(cx, cyy, 11, 11), (0.35, 0.30, 0.22), 0.9)
    for i, fy in enumerate((-38, -13, 12, 37)):
        f = sh.capsule(P(84, fy), P(84 + 66 - i * 4, fy + 5), 15, 13)
        sh.lit(f, np.array(SKIN, np.float32)[None, None, :] * tex, blur=6, relief=1.4, ambient=0.46, spec=0.10, spec_pow=16, shadow_tint=SKIN_SH)
    thumb = sh.capsule(P(34, -62), P(142, -58), 19, 12)
    sh.lit(thumb, np.array(SKIN, np.float32)[None, None, :] * tex, blur=7, relief=1.4, ambient=0.48, spec=0.12, spec_pow=18, shadow_tint=SKIN_SH)
    sh.darken(sh.poly([P(-34, -50), P(12, -50), P(12, 50), P(-34, 50)]) * palm, 0.35, blur=9)
    return sh, ox, oy
