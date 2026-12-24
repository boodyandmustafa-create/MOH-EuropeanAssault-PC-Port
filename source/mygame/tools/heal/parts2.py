"""Second batch of sprites: the syrette, the left forearm (bandage scene), the dressing roll and its wraps."""
import math
import numpy as np
from art import Sheet, S, box_blur
from parts import SKIN, SKIN_SH, OD, OD_DARK, STEEL, GAUZE, KHAKI, cyl, _band


def syr_tube():
    """The collapsible aluminium-lead tube of a WWII morphine syrette. Local origin = its FRONT end (the hub side), the tube extends to -x,
    so scaling x about the origin squeezes it toward the needle."""
    W, H = 200, 80
    ox, oy = 190, 40
    sh = Sheet(W, H)
    body = sh.poly([(ox - 150, oy - 20), (ox - 100, oy - 23), (ox - 40, oy - 21), (ox - 4, oy - 12), (ox, oy), (ox - 4, oy + 12), (ox - 40, oy + 21), (ox - 100, oy + 23),
                    (ox - 150, oy + 20), (ox - 168, oy + 8), (ox - 168, oy - 8)], spline=True, n=8)
    metal = np.array((0.80, 0.82, 0.85), np.float32)[None, None, :]
    sh.lit(body, metal, blur=14, relief=1.3, ambient=0.40, spec=0.55, spec_pow=26, rim=0.12)
    cyl(sh, body, oy, 22, top=0.45, lo=0.55, hi=1.25)
    # crimped back end and the lead-tin colour band
    sh.darken(sh.line([(ox - 166, oy - 10), (ox - 160, oy), (ox - 166, oy + 10)], 2.0) * body, 0.35, blur=1)
    for k in range(6):
        sh.darken(sh.line([(ox - 164 + k * 2.4, oy - 13), (ox - 164 + k * 2.4, oy + 13)], 1.2) * body, 0.22, blur=0)
    band = sh.poly([(ox - 120, oy - 24), (ox - 98, oy - 24), (ox - 98, oy + 24), (ox - 120, oy + 24)]) * body
    sh.paint(band, (0.80, 0.18, 0.12), 0.92)
    sh.darken(sh.line([(ox - 119, oy - 22), (ox - 119, oy + 22)], 1.5) * band, 0.3, blur=1)
    return sh, ox, oy


def syr_needle():
    """Hub + needle + wire loop. Local origin = where the tube meets the hub (the back of the hub), +x = toward the needle tip."""
    W, H = 150, 60
    ox, oy = 12, 30
    sh = Sheet(W, H)
    hub = sh.poly([(ox, oy - 12), (ox + 20, oy - 8), (ox + 26, oy - 4), (ox + 26, oy + 4), (ox + 20, oy + 8), (ox, oy + 12)], spline=False)
    sh.lit(hub, np.array((0.70, 0.72, 0.76), np.float32)[None, None, :], blur=5, relief=1.3, ambient=0.40, spec=0.5, spec_pow=20)
    nd = sh.poly([(ox + 24, oy - 3.6), (ox + 96, oy - 2.2), (ox + 110, oy + 0.4), (ox + 96, oy + 2.8), (ox + 24, oy + 3.6)])
    sh.lit(nd, np.array((0.86, 0.88, 0.92), np.float32)[None, None, :], blur=2, relief=1.2, ambient=0.55, spec=0.8, spec_pow=18)
    sh.lighten(sh.line([(ox + 30, oy - 1.4), (ox + 98, oy - 0.8)], 1.2) * nd, 0.35, blur=0)
    return sh, ox, oy


def droplet():
    """A bright drop at the needle tip."""
    W, H = 40, 40
    sh = Sheet(W, H)
    g = sh.ellipse(20, 20, 8, 8)
    sh.lit(g, np.array((0.95, 0.97, 1.0), np.float32)[None, None, :], blur=4, relief=1.0, ambient=0.8, spec=0.8, spec_pow=10)
    halo = box_blur(sh.ellipse(20, 20, 14, 14), 5 * S)
    sh.paint(halo, (0.85, 0.95, 1.0), 0.35)
    return sh, 20, 20


def forearm_left():
    """Left forearm held out across the view for the bandage: elbow at x=0 (off screen), the sleeve rolled, bare forearm and an open hand at the right end.
    The wrapped dressing is a separate sprite of the same size that is revealed from left to right."""
    W, H = 900, 320
    cy = 160
    sh = Sheet(W, H)
    skin = _band(sh, 300, 700, [(300, 70), (520, 60), (700, 50)], [(300, 76), (520, 66), (700, 54)], cy, wob=0.4)
    tex = sh.noise(2.2, 33, 0.05)
    sh.lit(skin, np.array(SKIN, np.float32)[None, None, :] * tex, blur=24, relief=1.25, ambient=0.50, spec=0.10, spec_pow=14, shadow_tint=SKIN_SH)
    cyl(sh, skin, cy, 62)
    for dy, a in ((-16, 0.10), (8, 0.12), (26, 0.08)):
        sh.darken(sh.line([(340, cy + dy * 1.05), (520, cy + dy * 0.9), (690, cy + dy * 0.66)], 2.0) * skin, a, blur=2)
    # the open hand: palm up, fingers slightly curled, thumb out
    palm = sh.poly([(690, cy - 48), (740, cy - 62), (790, cy - 66), (816, cy - 50), (820, cy), (816, cy + 54), (790, cy + 70), (740, cy + 66), (690, cy + 50)], spline=True, n=9)
    sh.lit(palm, np.array(SKIN, np.float32)[None, None, :] * tex, blur=20, relief=1.2, ambient=0.50, spec=0.08, shadow_tint=SKIN_SH)
    for i, fy in enumerate((-44, -15, 14, 42)):
        L = (74, 90, 86, 70)[i]
        f = sh.capsule((804, cy + fy), (804 + L, cy + fy + 3 + i * 2), 16, 13)
        sh.lit(f, np.array(SKIN, np.float32)[None, None, :] * tex, blur=7, relief=1.4, ambient=0.48, spec=0.10, spec_pow=16, shadow_tint=SKIN_SH)
        sh.darken(sh.line([(804 + L * 0.5, cy + fy - 11), (804 + L * 0.5 - 3, cy + fy), (804 + L * 0.5, cy + fy + 11)], 1.8) * f, 0.25, blur=1)
    thumb = sh.capsule((728, cy - 58), (800, cy - 96), 19, 13)
    sh.lit(thumb, np.array(SKIN, np.float32)[None, None, :] * tex, blur=8, relief=1.4, ambient=0.48, spec=0.12, spec_pow=18, shadow_tint=SKIN_SH)
    # sleeve rolled up above the elbow side
    slv = _band(sh, 0, 330, [(0, 120), (160, 108), (330, 92)], [(0, 126), (160, 112), (330, 96)], cy, wob=0.6, seed=9)
    wool = sh.noise(1.4, 12, 0.06) * sh.weave(2.6, 0.12, 0.6)
    sh.lit(slv, np.array(OD, np.float32)[None, None, :] * wool, blur=34, relief=1.05, ambient=0.46, spec=0.03, shadow_tint=OD_DARK, edge_dark=0.22)
    cyl(sh, slv, cy, 108, lo=0.70, hi=1.12)
    rng = np.random.RandomState(17)
    for i in range(10):
        x = 30 + i * 28 + rng.randn() * 4
        b = rng.randn() * 9
        pts = [(x, cy - 118), (x + 10 + b, cy - 40), (x + 20 + b * 1.4, cy + 30), (x + 8, cy + 122)]
        sh.darken(sh.line(pts, 3.2 + rng.rand() * 2) * slv, 0.30 + rng.rand() * 0.15, blur=4)
    cuff = sh.poly([(296, cy - 94), (334, cy - 98), (350, cy - 66), (354, cy), (350, cy + 70), (334, cy + 100), (296, cy + 96), (304, cy)], spline=True)
    sh.lit(cuff, np.array(OD, np.float32)[None, None, :] * (wool * 1.12), blur=14, relief=1.5, ambient=0.40, shadow_tint=OD_DARK)
    sh.darken(sh.line([(326, cy - 96), (340, cy), (326, cy + 98)], 2.2) * cuff, 0.45, blur=2)
    sh.darken(sh.poly([(352, cy - 66), (382, cy - 62), (382, cy + 66), (352, cy + 68)]) * skin, 0.40, blur=7)
    return sh, 0, cy


def wrap_overlay():
    """The dressing as wrapped on the forearm: diagonal bands from x=330 to x=700 on the forearm of forearm_left. Revealed left to right in the shader."""
    W, H = 900, 320
    cy = 160
    sh = Sheet(W, H)
    x0, x1 = 360, 706
    hw = lambda x: float(np.interp(x, [300, 520, 700], [76, 66, 54])) + 3.0
    # a single rounded sleeve of cloth: top and bottom edges follow the arm
    xs = np.linspace(x0, x1, 40)
    top = [(x, cy - hw(x)) for x in xs]
    bot = [(x, cy + hw(x)) for x in xs[::-1]]
    shape = sh.poly(top + bot)
    gauze = np.array(GAUZE, np.float32)[None, None, :] * sh.weave(1.8, 0.16, 0.0) * sh.weave(1.8, 0.10, 1.5707) * sh.noise(1.2, 41, 0.035)
    sh.lit(shape, gauze, blur=20, relief=0.8, ambient=0.62, spec=0.02, shadow_tint=(0.55, 0.50, 0.42), edge_dark=0.12)
    cyl(sh, shape, cy, 66, lo=0.68, hi=1.10)
    # the turns: slanted dark creases where one layer overlaps the next, every ~34 px, slightly bending around the arm
    k = 0
    x = x0 + 4
    while x < x1:
        w = 34.0
        pts = [(x - 20, cy - hw(x) - 2), (x + 4, cy - hw(x) * 0.4), (x + 14, cy + hw(x) * 0.3), (x + 4, cy + hw(x) + 2)]
        sh.darken(sh.line(pts, 3.0) * shape, 0.34, blur=2)
        sh.lighten(sh.line([(p[0] + 5, p[1]) for p in pts], 2.2) * shape, 0.09, blur=2)
        x += w
        k += 1
    # one faint stain of red on the wound side, so it reads as a dressing
    st = box_blur(sh.ellipse(560, cy + 10, 36, 24), 6 * S) * shape
    sh.paint(st, (0.62, 0.10, 0.08), 0.45)
    # the free end tucked at the right
    tuck = sh.poly([(690, cy - 54), (716, cy - 50), (720, cy + 46), (690, cy + 54)])
    sh.paint(tuck * 0.0, GAUZE)
    return sh, 0, cy


def roll_hand():
    """Right hand holding the roll of dressing from above. Local origin = the wrist, +x forward. The roll sits in the fingers."""
    W, H = 360, 320
    ox, oy = 50, 160
    sh = Sheet(W, H)
    P = lambda x, y: (ox + x, oy + y)
    # the roll: a cylinder seen end-on, a khaki wrapper and a white spiral of gauze
    cx, cyy, R = 172, 128, 62
    disc = sh.ellipse(*P(cx, cyy - 160 + 160 + 0), R, R)
    # (placed in sprite coords directly)
    disc = sh.ellipse(ox + 120, oy - 6, R, R)
    sh.lit(disc, np.array(GAUZE, np.float32)[None, None, :], blur=14, relief=0.9, ambient=0.60, spec=0.04, shadow_tint=(0.55, 0.50, 0.42))
    for k in range(7):
        r = R * (1.0 - k * 0.13)
        ring = sh.ellipse(ox + 120, oy - 6, r, r) - sh.ellipse(ox + 120, oy - 6, r - 2.2, r - 2.2)
        sh.darken(np.clip(ring, 0, 1) * disc, 0.28, blur=1)
    inner = sh.ellipse(ox + 120, oy - 6, 12, 12)
    sh.paint(inner, (0.35, 0.30, 0.22), 0.9)
    # khaki wrapper band across the middle
    band = sh.poly([P(88, -64), P(116, -66), P(116, 56), P(88, 58)]) * disc
    sh.paint(band * 0.0, KHAKI)
    # palm and fingers curl round the roll
    palm = sh.poly([P(-30, -44), P(40, -56), P(92, -58), P(100, -20), P(100, 30), P(92, 58), P(40, 56), P(-30, 44)], spline=True, n=9)
    tex = sh.noise(2.0, 23, 0.045)
    sh.lit(palm, np.array(SKIN, np.float32)[None, None, :] * tex, blur=18, relief=1.2, ambient=0.52, spec=0.08, shadow_tint=SKIN_SH)
    for i, fy in enumerate((-36, -12, 12, 36)):
        f = sh.capsule(P(88, fy), P(88 + 56 - i * 3, fy + 5), 15, 13)
        sh.lit(f, np.array(SKIN, np.float32)[None, None, :] * tex, blur=6, relief=1.4, ambient=0.46, spec=0.10, spec_pow=16, shadow_tint=SKIN_SH)
    thumb = sh.capsule(P(34, -62), P(150, -66), 19, 12)
    sh.lit(thumb, np.array(SKIN, np.float32)[None, None, :] * tex, blur=7, relief=1.4, ambient=0.48, spec=0.12, spec_pow=18, shadow_tint=SKIN_SH)
    sh.darken(sh.poly([P(-34, -50), P(12, -50), P(12, 50), P(-34, 50)]) * palm, 0.35, blur=9)
    return sh, ox, oy


def strip():
    """A taut band of gauze, 256 x 44, stretched between the roll and the arm."""
    W, H = 256, 44
    sh = Sheet(W, H)
    m = sh.poly([(0, 6), (256, 8), (256, 36), (0, 38)])
    g = np.array(GAUZE, np.float32)[None, None, :] * sh.weave(1.6, 0.18, 0.0) * sh.weave(1.6, 0.12, 1.5707) * sh.noise(1.0, 52, 0.03)
    sh.lit(m, g, blur=6, relief=0.8, ambient=0.66, shadow_tint=(0.55, 0.50, 0.42), edge_dark=0.15)
    return sh, 0, 22
