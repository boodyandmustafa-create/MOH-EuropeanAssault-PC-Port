"""The detailed SC-536 / BC-611: mesh with UVs and normals, and its texture atlas (drawn from the user's photo of the set).

  python make_radio.py             writes the mesh; paints sc536.png only when there is none (an edited one is never overwritten)
  python make_radio.py --repaint   paints sc536.png again (the previous one is kept as sc536_before.png)

Radio space (metres): x width, y up, z front (the earpiece face). The envelope, the earpiece / mouthpiece and the
push-to-talk button stay where the first model had them: the saved hand pose was tuned around them.
Outputs: mods/recomp/radio/sc536_hd.mesh, mods/recomp/radio/sc536.png,
         tools/radio/{radio_mesh.json, sc536_original.png, sc536_uv_guide.png}
Mesh line: F <tag 0 body, 1 button, 2 long antenna, 3 stub> then 3 x (x y z  u v  nx ny nz); v = 0 is the top row of the picture.
"""
import json, math, os, shutil, sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, "..", "..", "mods", "recomp", "radio"))
SIZE = 1024

# atlas rectangles (x0, y0, x1, y1) in pixels
R = dict(front=(0, 0, 256, 832), back=(256, 0, 512, 832), left=(512, 0, 704, 832), right=(704, 0, 896, 832),
         strap=(896, 0, 976, 832), ant=(976, 0, 1024, 832),
         ear=(0, 832, 192, 1024), mouth=(192, 832, 384, 1024), plate=(384, 832, 640, 1024),
         band=(640, 832, 1024, 896), top=(640, 896, 768, 1024), black=(768, 896, 896, 1024), screw=(896, 896, 1024, 1024))

W, D, BEV = 0.0425, 0.035, 0.006
Y0, Y1 = -0.125, 0.165                     # the case between the two caps
TRIS = []                                  # (tag, [(p, uv, n) x3])


# ---------------------------------------------------------------- small helpers
def v(*a):
    return np.array(a, float)


def unit(a):
    l = np.linalg.norm(a)
    return a / l if l > 1e-12 else a


def uvr(region, s, t):
    """(s, t) in 0..1 inside a region -> atlas coordinates, half a texel inside its borders."""
    x0, y0, x1, y1 = R[region]
    s, t = min(1.0, max(0.0, s)), min(1.0, max(0.0, t))
    return ((x0 + 1.0 + s * (x1 - x0 - 2)) / SIZE, (y0 + 1.0 + t * (y1 - y0 - 2)) / SIZE)


def tri(tag, a, b, c):
    TRIS.append((tag, [a, b, c]))


def patch(tag, P, U, N, nu=1, nv=1):
    """A bilinear patch: P / U / N take (s, t) in 0..1 and give the position, texture coordinate and normal."""
    g = [[(P(i / nu, j / nv), U(i / nu, j / nv), N(i / nu, j / nv)) for j in range(nv + 1)] for i in range(nu + 1)]
    for i in range(nu):
        for j in range(nv):
            a, b, c, d = g[i][j], g[i + 1][j], g[i + 1][j + 1], g[i][j + 1]
            if np.linalg.norm(a[0] - b[0]) > 1e-9 or np.linalg.norm(a[0] - c[0]) > 1e-9:
                tri(tag, a, b, c)
                tri(tag, a, c, d)


def steps(length, cell=0.012):
    return max(1, int(round(abs(length) / cell)))


def lerp(a, b, t):
    return a + (b - a) * t


def face_uv(p):
    """The planar mapping of the case's four side faces, chosen by the face."""
    h = lambda y: (Y1 - y) / (Y1 - Y0)
    return dict(front=lambda q: uvr("front", (q[0] + W) / (2 * W), h(q[1])),
                back=lambda q: uvr("back", (W - q[0]) / (2 * W), h(q[1])),
                left=lambda q: uvr("left", (q[2] + D) / (2 * D), h(q[1])),
                right=lambda q: uvr("right", (D - q[2]) / (2 * D), h(q[1])))[p]


def octagon(w, d, c):
    """Counter-clockwise (seen from above) outline: (point a, point b, normal a, normal b, face name)."""
    f, b, l, r = v(0, 0, 1), v(0, 0, -1), v(-1, 0, 0), v(1, 0, 0)
    P = lambda x, z: v(x, 0, z)
    return [(P(-w + c, d), P(w - c, d), f, f, "front"), (P(w - c, d), P(w, d - c), f, r, "front"),
            (P(w, d - c), P(w, -d + c), r, r, "right"), (P(w, -d + c), P(w - c, -d), r, b, "right"),
            (P(w - c, -d), P(-w + c, -d), b, b, "back"), (P(-w + c, -d), P(-w, -d + c), b, l, "back"),
            (P(-w, -d + c), P(-w, d - c), l, l, "left"), (P(-w, d - c), P(-w + c, d), l, f, "left")]


def prism(tag, w, d, c, y0, y1, uvf, ny=None, cell=True):
    """Side walls of an octagonal prism. uvf(face name, point, distance along the outline 0..1, height 0..1)."""
    sides = octagon(w, d, c)
    total = sum(np.linalg.norm(b - a) for a, b, *_ in sides)
    run = 0.0
    for a, b, na, nb, face in sides:
        ln = np.linalg.norm(b - a)
        nu = steps(ln) if cell else 1
        nv = ny or steps(y1 - y0)
        P = lambda s, t, a=a, b=b: lerp(a, b, s) + v(0, lerp(y0, y1, t), 0)
        U = lambda s, t, P=P, face=face, run=run, ln=ln: uvf(face, P(s, t), (run + ln * s) / total, t)
        N = lambda s, t, na=na, nb=nb: unit(lerp(na, nb, s))
        patch(tag, P, U, N, nu, nv)
        run += ln


def cap(tag, w, d, c, y, up, region):
    """The flat lid of an octagonal prism."""
    pts = [a + v(0, y, 0) for a, *_ in octagon(w, d, c)]
    mid = v(0, y, 0)
    n = v(0, 1 if up else -1, 0)
    U = lambda p: uvr(region, (p[0] + w) / (2 * w), (p[2] + d) / (2 * d))
    for i in range(8):
        a, b = pts[i], pts[(i + 1) % 8]
        tri(tag, (mid, U(mid), n), (a, U(a), n), (b, U(b), n))


def chamfer(tag, w0, d0, c0, y0, w1, d1, c1, y1, uvf):
    """A sloping ring between two octagons."""
    A, B = octagon(w0, d0, c0), octagon(w1, d1, c1)
    up = 1 if y1 > y0 else -1
    run, total = 0.0, sum(np.linalg.norm(s[1] - s[0]) for s in A)
    for (a0, b0, na, nb, face), (a1, b1, *_) in zip(A, B):
        ln = np.linalg.norm(b0 - a0)
        P = lambda s, t, a0=a0, b0=b0, a1=a1, b1=b1: lerp(lerp(a0, b0, s) + v(0, y0, 0), lerp(a1, b1, s) + v(0, y1, 0), t)
        U = lambda s, t, run=run, ln=ln: uvf(face, None, (run + ln * s) / total, t)
        N = lambda s, t, na=na, nb=nb: unit(unit(lerp(na, nb, s)) + v(0, up, 0))
        patch(tag, P, U, N, steps(ln), 1)
        run += ln


def box(tag, x0, x1, y0, y1, z0, z1, region, skip=(), cell=True):
    """A box; each face takes the whole region."""
    faces = dict(px=((x1, y0, z1), (0, 0, z0 - z1), (0, y1 - y0, 0), (1, 0, 0)),
                 nx=((x0, y0, z0), (0, 0, z1 - z0), (0, y1 - y0, 0), (-1, 0, 0)),
                 pz=((x0, y0, z1), (x1 - x0, 0, 0), (0, y1 - y0, 0), (0, 0, 1)),
                 nz=((x1, y0, z0), (x0 - x1, 0, 0), (0, y1 - y0, 0), (0, 0, -1)),
                 py=((x0, y1, z1), (x1 - x0, 0, 0), (0, 0, z0 - z1), (0, 1, 0)),
                 ny=((x0, y0, z0), (x1 - x0, 0, 0), (0, 0, z1 - z0), (0, -1, 0)))
    for k, (o, du, dv, n) in faces.items():
        if k in skip:
            continue
        o, du, dv, n = v(*o), v(*du), v(*dv), v(*n)
        P = lambda s, t, o=o, du=du, dv=dv: o + du * s + dv * t
        U = region if callable(region) else (lambda s, t: uvr(region, s, 1 - t))
        Uf = (lambda s, t, P=P: region(P(s, t))) if callable(region) else U
        patch(tag, P, Uf, lambda s, t, n=n: n, steps(np.linalg.norm(du)) if cell else 1, steps(np.linalg.norm(dv)) if cell else 1)


def frame(axis):
    ax = unit(v(*axis))
    s = unit(np.cross(v(0, 0, 1) if abs(ax[2]) < 0.9 else v(0, 1, 0), ax))
    return ax, s, np.cross(ax, s)


def lathe(tag, origin, axis, profile, seg, uvf):
    """profile = [(radius, height)]; uvf(k, angle 0..1, t 0..1, point) for profile segment k."""
    ax, s, t = frame(axis)
    o = v(*origin)
    for k in range(len(profile) - 1):
        (r0, h0), (r1, h1) = profile[k], profile[k + 1]
        nr, nh = unit(v(h1 - h0, -(r1 - r0)))
        rad = lambda a: s * math.cos(a * 2 * math.pi) + t * math.sin(a * 2 * math.pi)
        P = lambda a, q, r0=r0, r1=r1, h0=h0, h1=h1: o + ax * lerp(h0, h1, q) + rad(a) * lerp(r0, r1, q)
        U = lambda a, q, P=P, k=k: uvf(k, a, q, P(a, q))
        N = lambda a, q, nr=nr, nh=nh: unit(rad(a) * nr + ax * nh)
        patch(tag, P, U, N, seg, 1)


def sweep(tag, path, r, seg, region):
    """A round cord along a path of points."""
    pts = [v(*p) for p in path]
    rings = []
    for i, p in enumerate(pts):
        d = unit(pts[min(i + 1, len(pts) - 1)] - pts[max(i - 1, 0)])
        _, s, t = frame(d)
        rings.append([(p + (s * math.cos(j / seg * 2 * math.pi) + t * math.sin(j / seg * 2 * math.pi)) * r,
                       uvr(region, j / seg, i / (len(pts) - 1)),
                       s * math.cos(j / seg * 2 * math.pi) + t * math.sin(j / seg * 2 * math.pi)) for j in range(seg + 1)])
    for i in range(len(pts) - 1):
        for j in range(seg):
            a, b, c, d = rings[i][j], rings[i][j + 1], rings[i + 1][j + 1], rings[i + 1][j]
            tri(tag, a, b, c)
            tri(tag, a, c, d)


# ---------------------------------------------------------------- the model
def earpiece(y, region):
    Rm = 0.0295
    face = lambda k, a, q, p: uvr(region, 0.5 + p[0] / (2 * Rm), 0.5 - (p[1] - y) / (2 * Rm))
    wall = lambda k, a, q, p: uvr("black", a, q)
    olive = lambda k, a, q, p: uvr("band", a, q)
    lathe(0, (0, y, D), (0, 0, 1), [(0.0325, 0.0), (0.0318, 0.0026), (0.0295, 0.0030)], 32, olive)
    lathe(0, (0, y, D), (0, 0, 1), [(0.0295, 0.0030), (0.0285, 0.0055), (0.0262, 0.0065), (0.0262, 0.0130), (0.0248, 0.0160)], 32, wall)
    lathe(0, (0, y, D), (0, 0, 1), [(0.0248, 0.0160), (0.0215, 0.0175), (0.0192, 0.0172), (0.0178, 0.0148), (0.0090, 0.0164), (0.0, 0.0170)], 32, face)


def screw(origin, axis, r=0.0042):
    o, (ax, s, t) = v(*origin), frame(axis)
    U = lambda k, a, q, p: uvr("screw", 0.5 + float(np.dot(p - o, s)) / (2.1 * r), 0.5 - float(np.dot(p - o, t)) / (2.1 * r))
    lathe(0, origin, axis, [(r, 0.0), (r * 0.92, 0.0017), (r * 0.6, 0.0023), (0.0, 0.0024)], 12, U)


def build():
    TRIS.clear()
    wall_uv = lambda face, p, s, t: face_uv(face)(p)
    prism(0, W, D, BEV, Y0, Y1, wall_uv)

    band = lambda lo, hi: (lambda face, p, s, t: uvr("band", s, lo + (hi - lo) * (1 - t)))
    cw, cd, cc = W + 0.003, D + 0.003, BEV + 0.001
    # top cap, a lip over the case, chamfered
    chamfer(0, W, D, BEV, 0.165, cw, cd, cc, 0.167, band(0.85, 1.0))
    prism(0, cw, cd, cc, 0.167, 0.185, band(0.12, 0.85), ny=1)
    chamfer(0, cw, cd, cc, 0.185, cw - 0.003, cd - 0.003, cc, 0.188, band(0.12, 0.0))
    cap(0, cw - 0.003, cd - 0.003, cc, 0.188, True, "top")
    # bottom cap
    chamfer(0, W, D, BEV, -0.125, cw, cd, cc, -0.127, band(0.0, 0.15))
    prism(0, cw, cd, cc, -0.143, -0.127, band(0.15, 0.85), ny=1)
    chamfer(0, cw, cd, cc, -0.143, cw - 0.003, cd - 0.003, cc, -0.146, band(0.85, 1.0))
    cap(0, cw - 0.003, cd - 0.003, cc, -0.146, False, "top")
    box(0, -0.013, 0.013, -0.151, -0.146, -0.008, 0.008, "black")                  # battery latch
    for s in (-1, 1):                                                                # catches on the sides of the bottom cap
        x0, x1 = sorted((s * (cw - 0.001), s * (cw + 0.0025)))
        box(0, x0, x1, -0.140, -0.118, -0.009, 0.009, "screw")

    earpiece(0.122, "ear")
    earpiece(-0.078, "mouth")

    # data plate with four rivets
    PW, PH0, PH1 = 0.0265, 0.001, 0.0475
    box(0, -PW, PW, PH0, PH1, D, D + 0.0012,
        lambda p: uvr("plate", (p[0] + PW) / (2 * PW), (PH1 - p[1]) / (PH1 - PH0)), skip=("nz",))
    for x in (-PW + 0.004, PW - 0.004):
        for y in (PH0 + 0.004, PH1 - 0.004):
            screw((x, y, D + 0.0012), (0, 0, 1), 0.0017)

    # push-to-talk: the bar (tag 1) inside its raised guard, on the -x side
    xo, xi = -W - 0.011, -W - 0.001
    zz, c = 0.012, 0.003
    outline = [(xi, -zz), (xo + c, -zz), (xo, -zz + c), (xo, zz - c), (xo + c, zz), (xi, zz)]
    for i in range(len(outline) - 1):
        (ax_, az), (bx, bz) = outline[i], outline[i + 1]
        n = unit(v(-(bz - az), 0, bx - ax_))
        if np.dot(n, v((ax_ + bx) / 2 - (xi + 0.004), 0, (az + bz) / 2)) < 0:
            n = -n
        P = lambda s, t, a=v(ax_, 0, az), b=v(bx, 0, bz): lerp(a, b, s) + v(0, lerp(0.005, 0.085, t), 0)
        patch(1, P, lambda s, t, i=i: uvr("black", (i + s) / 5.0, 1 - t), lambda s, t, n=n: n, 1, 7)
    for y, up in ((0.005, -1), (0.085, 1)):
        pts = [v(x, y, z) for x, z in outline]
        for i in range(1, len(pts) - 1):
            n = v(0, up, 0)
            tri(1, *[(p, uvr("black", (p[0] - xo) / 0.012, (p[2] + zz) / 0.024), n) for p in (pts[0], pts[i], pts[i + 1])])
    for k in range(5):                                                               # grip ribs on the bar
        y = 0.019 + k * 0.013
        box(1, xo - 0.0014, xo, y, y + 0.004, -0.009, 0.009, "black", skip=("px",), cell=False)
    gx0, gx1 = -W - 0.0055, -W + 0.0005
    lf = face_uv("left")
    box(0, gx0, gx1, -0.002, 0.004, -0.018, 0.018, lf)
    box(0, gx0, gx1, 0.086, 0.092, -0.018, 0.018, lf)
    box(0, gx0, gx1, 0.004, 0.086, -0.018, -0.0135, lf)
    box(0, gx0, gx1, 0.004, 0.086, 0.0135, 0.018, lf)

    # screws
    for x in (-0.031, 0.031):
        for y in (0.155, -0.117):
            screw((x, y, D), (0, 0, 1))
            screw((x, y, -D), (0, 0, -1))
    for y in (0.150, -0.108):
        for z in (-0.021, 0.021):
            screw((-W, y, z), (-1, 0, 0))
            screw((W, y, z), (1, 0, 0))

    # two pressed ribs on the back
    bf = face_uv("back")
    for x in (-0.020, 0.020):
        box(0, x - 0.0035, x + 0.0035, -0.098, 0.138, -D - 0.0017, -D + 0.0002, bf, skip=("pz",))

    antenna()
    strap()


def antenna():
    base = (-0.022, 0.188, 0.0)
    cord = lambda k, a, q, p: uvr("band", a * 0.5, q)
    knurl = lambda k, a, q, p: uvr("black", a, q)
    metal = lambda k, a, q, p: uvr("ant", a, (p[1] - 0.188) / 0.62)
    lathe(0, base, (0, 1, 0), [(0.0112, 0.0), (0.0112, 0.0050), (0.0095, 0.0070)], 24, knurl)
    lathe(0, base, (0, 1, 0), [(0.0095, 0.0070), (0.0092, 0.0190), (0.0078, 0.0225), (0.0, 0.0225)], 24, cord)
    # the short rubber-covered antenna of the photo
    lathe(3, base, (0, 1, 0), [(0.0078, 0.0225), (0.0074, 0.028), (0.0058, 0.064), (0.0048, 0.069), (0.0026, 0.0725), (0.0, 0.0735)], 18, cord)
    # the pulled-out telescopic whip
    whip = [(0.0046, 0.0225)]
    for r, h0, h1 in ((0.0040, 0.026, 0.205), (0.0031, 0.205, 0.405), (0.0023, 0.405, 0.600)):
        whip += [(r, h0), (r, h1 - 0.007), (r + 0.0009, h1 - 0.006), (r + 0.0009, h1), (r - 0.0008, h1)]
    whip += [(0.0016, 0.601), (0.0046, 0.606), (0.0046, 0.612), (0.0, 0.616)]
    lathe(2, base, (0, 1, 0), whip, 10, metal)
    # the little black cord loop by the antenna
    loop = [(-0.010 + 0.013 * math.cos(a), 0.196 + 0.0085 * math.sin(a), 0.006 * math.cos(a)) for a in np.linspace(math.pi * 1.05, -math.pi * 0.25, 18)]
    sweep(0, loop, 0.0017, 7, "black")


def strap():
    path = [v(-W - 0.003, 0.155, 0), v(-W - 0.042, 0.09, 0.004), v(-W - 0.056, 0.0, 0.006), v(-W - 0.038, -0.085, 0.004), v(-W - 0.003, -0.115, 0)]
    # a smooth curve through the same points as before
    pts = []
    for i in range(len(path) - 1):
        p0, p1, p2, p3 = path[max(i - 1, 0)], path[i], path[i + 1], path[min(i + 2, len(path) - 1)]
        for k in range(7):
            t = k / 7.0
            pts.append(0.5 * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (3 * p1 - p0 - 3 * p2 + p3) * t ** 3))
    pts.append(path[-1])
    n = len(pts)
    nrm = []
    for i in range(n):
        d = unit(pts[min(i + 1, n - 1)] - pts[max(i - 1, 0)])
        out = unit(np.cross(v(0, 0, 1), d))
        nrm.append(out if out[0] < 0 else -out)
    hw, th, z = 0.011, 0.0012, v(0, 0, 1)
    corner = lambda i, side, face: pts[i] + z * (hw * side) + nrm[i] * (th * face)
    for i in range(n - 1):
        a, b = i / (n - 1), (i + 1) / (n - 1)
        for face in (1, -1):
            q = [(corner(i, -1, face), uvr("strap", 0, a), nrm[i] * face), (corner(i, 1, face), uvr("strap", 1, a), nrm[i] * face),
                 (corner(i + 1, 1, face), uvr("strap", 1, b), nrm[i + 1] * face), (corner(i + 1, -1, face), uvr("strap", 0, b), nrm[i + 1] * face)]
            tri(0, q[0], q[1], q[2])
            tri(0, q[0], q[2], q[3])
        for side in (-1, 1):
            q = [(corner(i, side, -1), uvr("strap", 0.02, a), z * side), (corner(i, side, 1), uvr("strap", 0.06, a), z * side),
                 (corner(i + 1, side, 1), uvr("strap", 0.06, b), z * side), (corner(i + 1, side, -1), uvr("strap", 0.02, b), z * side)]
            tri(0, q[0], q[1], q[2])
            tri(0, q[0], q[2], q[3])
    # buckle and the two end fittings
    m = pts[8]
    for dy in (-0.009, 0.009):
        box(0, m[0] - 0.0035, m[0] + 0.0035, m[1] + dy - 0.0015, m[1] + dy + 0.0015, m[2] - 0.0145, m[2] + 0.0145, "screw")
    for dz in (-0.013, 0.013):
        box(0, m[0] - 0.0035, m[0] + 0.0035, m[1] - 0.009, m[1] + 0.009, m[2] + dz - 0.0015, m[2] + dz + 0.0015, "screw")
    for p in (path[0], path[-1]):
        box(0, p[0] - 0.002, p[0] + 0.004, p[1] - 0.006, p[1] + 0.006, -0.0135, 0.0135, "screw")


# ---------------------------------------------------------------- the picture
rng = np.random.default_rng(611)


def noise(w, h, cell):
    """Smooth noise 0..1, feature size about `cell` pixels."""
    a = rng.random((max(2, h // cell + 2), max(2, w // cell + 2))).astype(np.float32)
    im = Image.fromarray(a, "F").resize((w, h), Image.BICUBIC)
    return np.clip(np.asarray(im), 0, 1)


def mix(img, col, m):
    m = m[..., None]
    return img * (1 - m) + np.array(col, np.float32) * m


def step(a, lo, hi):
    t = np.clip((a - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def paint_metal(w, h, base, mud=1.0, wear=1.0, edges="lrtb", low_mud=True):
    """Weathered olive paint: grain, tone patches, dust, mud (more low down), rain streaks, chips and scratches."""
    img = np.zeros((h, w, 3), np.float32) + np.array(base, np.float32)
    img += ((noise(w, h, 2) - 0.5) * 16 + (noise(w, h, 24) - 0.5) * 20 + (noise(w, h, 90) - 0.5) * 16)[..., None]
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    low = step(yy / max(1, h - 1), 0.45, 1.0) if low_mud else np.full((h, w), 0.35, np.float32)
    img = mix(img, (146, 128, 92), step(noise(w, h, 46), 0.50, 0.90) * 0.45 * mud)
    m = step(noise(w, h, 30) * 0.6 + noise(w, h, 7) * 0.4 + low * 0.30, 0.76, 0.98) * mud
    img = mix(img, (78, 58, 36), m * 0.85)
    img = mix(img, (50, 37, 24), step(noise(w, h, 5), 0.72, 0.9) * m * 0.8)
    streak = Image.fromarray(rng.random((4, max(2, w // 3))).astype(np.float32), "F").resize((w, h), Image.BICUBIC)
    img = mix(img, (48, 44, 30), step(np.asarray(streak), 0.62, 0.95) * noise(w, h, 60) * 0.35 * mud)
    # chipped paint on the edges
    far = np.full((h, w), 1e9, np.float32)
    for k, dist in (("l", xx), ("r", w - 1 - xx), ("t", yy), ("b", h - 1 - yy)):
        if k in edges:
            far = np.minimum(far, dist)
    near = 1 - step(far, 1.0, 13.0)
    chip = step(near * 0.55 + noise(w, h, 6) * 0.65, 0.86, 0.97) * near * wear
    img = mix(img, (196, 190, 164), step(near * 0.6 + noise(w, h, 3) * 0.6, 0.72, 0.95) * near * 0.35 * wear)
    img = mix(img, (92, 80, 66), np.clip(chip * 2, 0, 1))
    img = mix(img, (128, 76, 40), step(noise(w, h, 4), 0.62, 0.8) * np.clip(chip * 2, 0, 1))
    pic = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGB")
    d = ImageDraw.Draw(pic, "RGBA")
    for _ in range(int(w * h / 2600 * wear)):
        x, y = rng.random() * w, rng.random() * h
        a, ln = rng.random() * 6.283, 3 + rng.random() ** 3 * 34
        d.line((x, y, x + math.cos(a) * ln, y + math.sin(a) * ln), fill=(188, 184, 158, int(50 + rng.random() * 110)), width=1)
    for _ in range(int(w * h / 1500 * mud)):
        x, y, r = rng.random() * w, rng.random() * h, rng.random() ** 2 * 2.6
        d.ellipse((x - r, y - r, x + r, y + r), fill=(52, 40, 26, int(90 + rng.random() * 130)))
    return pic


def font(size, bold=True):
    name = "arialbd.ttf" if bold else "arial.ttf"
    try:
        return ImageFont.truetype(os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts", name), size)
    except OSError:
        return ImageFont.load_default()


def grime(pic, amount=1.0):
    w, h = pic.size
    a = np.asarray(pic).astype(np.float32)
    a += ((noise(w, h, 2) - 0.5) * 14)[..., None]
    a = mix(a, (84, 64, 40), step(noise(w, h, 22) * 0.6 + noise(w, h, 6) * 0.4, 0.60, 0.86) * 0.6 * amount)
    a = mix(a, (150, 132, 98), step(noise(w, h, 40), 0.55, 0.95) * 0.28 * amount)
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8), "RGB")


def groove(d, p0, p1, width=2):
    d.line((p0, p1), fill=(26, 24, 16, 215), width=width)
    d.line(((p0[0], p0[1] + width), (p1[0], p1[1] + width)), fill=(190, 186, 150, 90), width=1)


def paint_case(region, base):
    x0, y0, x1, y1 = R[region]
    w, h = x1 - x0, y1 - y0
    pic = paint_metal(w, h, base)
    d = ImageDraw.Draw(pic, "RGBA")
    Yp = lambda y: (Y1 - y) / (Y1 - Y0) * h                    # radio height -> row
    groove(d, (4, 9), (w - 5, 9))
    groove(d, (4, h - 12), (w - 5, h - 12))
    if region == "front":
        for y in (0.122, -0.078):                               # shadow and dirt collected round the two round parts
            cx, cy, r = w / 2, Yp(y), 0.0342 / (2 * W) * w
            ring = Image.new("L", (w, h), 0)
            ImageDraw.Draw(ring).ellipse((cx - r, cy - r * 1.02, cx + r, cy + r * 1.02), outline=255, width=9)
            pic.paste(Image.new("RGB", (w, h), (32, 27, 16)), (0, 0), ring.filter(ImageFilter.GaussianBlur(4)).point(lambda a: int(a * 0.75)))
    elif region == "back":
        groove(d, (10, Yp(-0.045)), (w - 11, Yp(-0.045)), 3)    # battery door
        d.rectangle((w / 2 - 14, Yp(-0.052), w / 2 + 14, Yp(-0.062)), outline=(28, 26, 18, 220), width=2)
        t = Image.new("L", (w, h), 0)
        td = ImageDraw.Draw(t)
        td.text((w / 2, Yp(0.075)), "U.S.", font=font(44), fill=200, anchor="mm")
        td.text((w / 2, Yp(0.040)), "BC-611-F", font=font(30), fill=190, anchor="mm")
        worn = (np.asarray(t).astype(np.float32) * step(noise(w, h, 5), 0.2, 0.55)).astype(np.uint8)
        pic.paste(Image.new("RGB", (w, h), (208, 198, 160)), (0, 0), Image.fromarray(worn))
    elif region == "left":
        lab = Image.new("RGB", (118, 62), (206, 200, 178))
        ld = ImageDraw.Draw(lab)
        ld.rectangle((2, 2, 115, 59), outline=(60, 56, 46), width=1)
        for i, s in enumerate(("PRESS TO TALK", "RELEASE TO LISTEN")):
            ld.text((59, 17 + i * 26), s, font=font(11), fill=(34, 32, 26), anchor="mm")
        pic.paste(grime(lab, 0.9), (w // 2 - 59, int(Yp(-0.062))))
    else:
        groove(d, (w * 0.5, 14), (w * 0.5, h - 16))
    return pic


def paint_round(region, holes_radius):
    """Black bakelite earpiece / mouthpiece seen from the front."""
    w = h = 192 * 2
    pic = Image.new("RGB", (w, h), (27, 26, 24))
    d = ImageDraw.Draw(pic, "RGBA")
    c = w / 2
    full = lambda r: (c - r * w / 2, c - r * w / 2, c + r * w / 2, c + r * w / 2)
    for r, col, width in ((0.97, (86, 82, 72), 5), (0.84, (8, 8, 7), 9), (0.80, (112, 108, 96), 4), (0.66, (12, 12, 11), 12), (0.60, (70, 66, 58), 3)):
        d.ellipse(full(r), outline=col + (255,), width=width)
    step_px = 24
    for j in range(-9, 10):
        for i in range(-9, 10):
            x = c + i * step_px + (step_px / 2 if j % 2 else 0)
            y = c + j * step_px * 0.87
            if math.hypot(x - c, y - c) <= holes_radius * w / 2:
                d.ellipse((x - 6.5, y - 6.5, x + 6.5, y + 6.5), fill=(3, 3, 3, 255))
                d.arc((x - 7.5, y - 7.5, x + 7.5, y + 7.5), 20, 160, fill=(120, 114, 100, 200), width=2)
    pic = grime(pic, 0.55).resize((192, 192), Image.LANCZOS)
    return pic


def paint_plate():
    w, h = 440, 384
    pic = Image.new("RGB", (w, h), (166, 162, 146))
    a = np.asarray(pic).astype(np.float32) + ((noise(w, h, 2) - 0.5) * 22 + (noise(w, h, 50) - 0.5) * 30)[..., None]
    pic = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))
    d = ImageDraw.Draw(pic)
    d.rectangle((10, 10, w - 11, h - 11), outline=(38, 36, 30), width=5)
    ink = (26, 25, 20)
    for y, s, size in ((60, "SIGNAL CORPS  U.S. ARMY", 30), (108, "RADIO RECEIVER", 36), (150, "AND TRANSMITTER", 36),
                       (212, "BC-611-F", 56), (270, "SERIAL  10482", 30), (318, "ORDER  No. 21609-PHILA-44", 24)):
        d.text((w / 2, y), s, font=font(size), fill=ink, anchor="mm")
    d.line((40, 180, w - 40, 180), fill=ink, width=3)
    d.line((40, 344, w - 40, 344), fill=ink, width=2)
    return grime(pic, 0.6).resize((256, 192), Image.LANCZOS)


def paint_strap():
    x0, y0, x1, y1 = R["strap"]
    w, h = x1 - x0, y1 - y0
    img = np.zeros((h, w, 3), np.float32) + np.array((146, 130, 88), np.float32)
    yy, xx = np.mgrid[0:h, 0:w]
    img += (np.where(((xx // 3) + (yy // 3)) % 2 == 0, 13.0, -13.0) + np.where(xx % 9 < 2, -10.0, 0.0))[..., None]
    img += ((noise(w, h, 2) - 0.5) * 24 + (noise(w, h, 30) - 0.5) * 30)[..., None]
    pic = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8))
    d = ImageDraw.Draw(pic)
    for x in (8, w - 9):
        for y in range(0, h, 14):
            d.line((x, y, x, y + 9), fill=(212, 198, 150), width=2)
    for x in (1, w - 2):
        d.line((x, 0, x, h), fill=(72, 62, 40), width=3)
    return grime(pic, 1.1)


def paint_ant():
    x0, y0, x1, y1 = R["ant"]
    w, h = x1 - x0, y1 - y0
    xs = np.arange(w) / w * 2 * math.pi
    tone = 122 + 62 * np.clip(np.cos(xs - 1.2), 0, 1) ** 4 + 34 * np.clip(np.cos(xs - 4.1), 0, 1) ** 6
    img = np.repeat((tone[None, :, None] * np.array((1.0, 0.98, 0.90))[None, None, :]), h, axis=0).astype(np.float32)
    img += ((noise(w, h, 2) - 0.5) * 18 + (noise(w, h, 40) - 0.5) * 30)[..., None]
    return grime(Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)), 0.5)


def paint_black():
    pic = paint_metal(128, 128, (30, 29, 26), mud=0.55, wear=0.5, low_mud=False, edges="tb")
    d = ImageDraw.Draw(pic, "RGBA")
    for x in range(0, 128, 6):                                  # knurling
        d.line((x, 0, x, 127), fill=(0, 0, 0, 110), width=2)
        d.line((x + 2, 0, x + 2, 127), fill=(120, 114, 100, 55), width=1)
    return pic


def paint_screw():
    pic = paint_metal(128, 128, (122, 118, 102), mud=0.8, wear=0.6, low_mud=False)
    d = ImageDraw.Draw(pic, "RGBA")
    d.ellipse((6, 6, 121, 121), outline=(34, 30, 20, 220), width=7)
    d.ellipse((16, 16, 111, 111), outline=(212, 208, 186, 110), width=4)
    d.line((30, 94, 98, 34), fill=(22, 20, 14, 245), width=15)
    d.line((34, 102, 102, 42), fill=(206, 200, 176, 120), width=4)
    return pic


def paint():
    base = (94, 101, 65)                                        # olive drab, as in the photo
    pic = Image.new("RGB", (SIZE, SIZE), base)
    put = lambda name, im: pic.paste(im.resize((R[name][2] - R[name][0], R[name][3] - R[name][1]), Image.LANCZOS) if im.size != (R[name][2] - R[name][0], R[name][3] - R[name][1]) else im, R[name][:2])
    for name in ("front", "back", "left", "right"):
        put(name, paint_case(name, base))
    put("strap", paint_strap())
    put("ant", paint_ant())
    put("ear", paint_round("ear", 0.50))
    put("mouth", paint_round("mouth", 0.36))
    put("plate", paint_plate())
    put("band", paint_metal(384, 64, (84, 90, 58), edges="tb", low_mud=False))
    put("top", paint_metal(128, 128, (86, 92, 60), low_mud=False))
    put("black", paint_black())
    put("screw", paint_screw())
    return pic


def guide(pic):
    g = Image.blend(pic.convert("RGB"), Image.new("RGB", pic.size, (255, 255, 255)), 0.45)
    d = ImageDraw.Draw(g, "RGBA")
    names = dict(front="FRONT face", back="BACK face", left="PTT side", right="other side", strap="strap", ant="antenna",
                 ear="earpiece", mouth="mouthpiece", plate="data plate", band="cap rims", top="top / bottom", black="black parts", screw="screws / steel")
    for k, (x0, y0, x1, y1) in R.items():
        d.rectangle((x0, y0, x1 - 1, y1 - 1), outline=(220, 0, 90, 255), width=2)
        t = names[k]
        if x1 - x0 < 100:
            im = Image.new("RGBA", (200, 24), (0, 0, 0, 0))
            ImageDraw.Draw(im).text((100, 12), t, font=font(18), fill=(120, 0, 50), anchor="mm")
            im = im.rotate(90, expand=True)
            g.paste(im, ((x0 + x1) // 2 - 12, y0 + 60), im)
        else:
            d.text(((x0 + x1) / 2, y0 + 20), t, font=font(18), fill=(120, 0, 50), anchor="mm")
    return g


# ---------------------------------------------------------------- write
def main():
    os.makedirs(GAME, exist_ok=True)
    build()
    lines = ["# SC-536 / BC-611, detailed, from tools\\radio\\make_radio.py"]
    flat = []
    for tag, vs in TRIS:
        nums = []
        for p, uv, n in vs:
            nums += [round(float(p[0]), 5), round(float(p[1]), 5), round(float(p[2]), 5),
                     round(float(uv[0]), 5), round(float(uv[1]), 5),
                     round(float(n[0]), 3), round(float(n[1]), 3), round(float(n[2]), 3)]
        lines.append("F %d " % tag + " ".join(repr(x) for x in nums))
        flat.append([tag] + nums)
    open(os.path.join(GAME, "sc536_hd.mesh"), "w").write("\n".join(lines) + "\n")

    old = []                                                    # the first model, for the side by side view
    op = os.path.join(GAME, "sc536.mesh")
    if os.path.isfile(op):
        for ln in open(op):
            s = ln.split()
            if s and s[0] == "T":
                old.append([int(x) for x in s[1:5]] + [float(x) for x in s[5:14]])
    json.dump(dict(hd=flat, old=old), open(os.path.join(HERE, "radio_mesh.json"), "w"), separators=(",", ":"))

    pic = paint()
    pic.save(os.path.join(HERE, "sc536_original.png"))
    guide(pic).save(os.path.join(HERE, "sc536_uv_guide.png"))
    out = os.path.join(GAME, "sc536.png")
    if not os.path.isfile(out):
        pic.save(out)
        print("texture written:", out)
    elif "--repaint" in sys.argv:
        shutil.copyfile(out, os.path.join(GAME, "sc536_before.png"))
        pic.save(out)
        print("texture repainted (previous: sc536_before.png)")
    else:
        print("texture kept:", out)
    nbtn = sum(1 for t, _ in TRIS if t == 1) * 3
    print("%d triangles (button vertices %d, long antenna %d)" % (len(TRIS), nbtn, sum(1 for t, _ in TRIS if t == 2)))


if __name__ == "__main__":
    main()
