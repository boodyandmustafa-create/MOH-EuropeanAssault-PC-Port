"""The new weapon crate: model + painted textures + an interactive WebGL preview (preview.html).
Run: python -I tools/crate_model/make.py   (from mygame/). Metres, x = length, y = depth, z = up, origin on the floor."""
import base64, io, json, math, os, random, struct
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
rng = np.random.default_rng(11)
random.seed(11)
N = 1024


# ---------------------------------------------------------------- textures
def noise(sx, sy, octaves=4):
    """tileable value noise 0..1, sx / sy = cells across the picture"""
    out = np.zeros((N, N)); amp = 1; tot = 0
    for o in range(octaves):
        cx, cy = max(1, int(sx * 2 ** o)), max(1, int(sy * 2 ** o))
        g = rng.random((cy, cx))
        x = np.arange(N) * cx / N; y = np.arange(N) * cy / N
        x0, y0 = x.astype(int), y.astype(int)
        fx, fy = x - x0, y - y0
        fx, fy = fx * fx * (3 - 2 * fx), (fy * fy * (3 - 2 * fy))[:, None]
        a = g[np.ix_(y0 % cy, x0 % cx)]; b = g[np.ix_(y0 % cy, (x0 + 1) % cx)]
        c = g[np.ix_((y0 + 1) % cy, x0 % cx)]; d = g[np.ix_((y0 + 1) % cy, (x0 + 1) % cx)]
        out += amp * ((a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy)
        tot += amp; amp *= .55
    return out / tot


def mix(a, b, t):
    t = np.clip(t, 0, 1)[..., None]
    return a * (1 - t) + np.array(b, float) * t


def normal_from(h, k):
    dx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * k
    dy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) * k
    n = np.dstack((-dx, -dy, np.ones_like(h)))
    n /= np.linalg.norm(n, axis=2)[..., None]
    return (n * 127.5 + 127.5).astype(np.uint8)


def wood(paint):
    warp = noise(3, 6) * 60
    y = np.arange(N)[:, None] + warp
    rings = .5 + .5 * np.sin(y * 2 * math.pi / 23 + noise(2, 14) * 9)
    fine = noise(6, 320, 3)
    grain = rings * .45 + fine * .55
    col = mix(np.ones((N, N, 3)) * (96, 66, 40), (164, 123, 80), grain)
    col = mix(col, (60, 40, 24), (noise(5, 26) - .6) * 3)
    h = grain * .5
    rough = .72 - grain * .1
    for _ in range(9):                                   # knots
        cx, cy, r = random.randrange(N), random.randrange(N), random.uniform(8, 22)
        yy, xx = np.mgrid[0:N, 0:N]
        d = np.hypot((xx - cx) / 1.9, yy - cy) / r
        k = np.clip(1.25 - d, 0, 1)
        col = mix(col, (48, 29, 15), k * 1.2)
        h -= k * .25
    if paint:
        tone = mix(np.ones((N, N, 3)) * (68, 74, 44), (88, 92, 56), noise(4, 7))
        tone *= (.9 + grain * .2)[..., None]
        chips = noise(10, 34, 5) + noise(40, 120, 3) * .35 - .35 * 1
        wear = np.clip((chips - .585) * 16, 0, 1)
        col = col * wear[..., None] + tone * (1 - wear[..., None])
        h = h * .5 + (1 - wear) * .35
        rough = rough * wear + (.55 + noise(8, 8) * .2) * (1 - wear)
        col = mix(col, (42, 36, 24), (noise(3, 9) - .52) * 1.7)      # dirt
    scr = Image.new('L', (N, N), 0); d = ImageDraw.Draw(scr)
    for _ in range(260):
        x, yy = random.randrange(N), random.randrange(N); a = random.uniform(-.35, .35); ln = random.uniform(8, 90)
        d.line((x, yy, x + math.cos(a) * ln, yy + math.sin(a) * ln), fill=random.randrange(70, 220), width=1)
    s = np.array(scr) / 255
    col = mix(col, (176, 150, 112), s * .55)
    h -= s * .2
    return col, normal_from(h, 3.2), rough, np.zeros((N, N))


def iron():
    base = noise(7, 7, 5)
    col = mix(np.ones((N, N, 3)) * (46, 47, 45), (74, 74, 68), base)
    rust = np.clip((noise(14, 14, 6) - .6) * 4, 0, 1)
    col = mix(col, (104, 66, 40), rust * .7)
    col = mix(col, (150, 148, 138), (noise(60, 60, 2) - .72) * 5 * (1 - rust))
    h = base * .5 + noise(70, 70, 2) * .25 + rust * .3
    return col, normal_from(h, 2.4), .42 + rust * .45, .85 - rust * .7


def brass():
    base = noise(5, 5, 5)
    col = mix(np.ones((N, N, 3)) * (168, 126, 54), (210, 170, 86), base)
    tarn = np.clip((noise(8, 8, 5) - .52) * 3.5, 0, 1)
    col = mix(col, (88, 72, 38), tarn)
    brush = noise(3, 260, 2)
    col *= (.9 + brush * .2)[..., None]
    return col, normal_from(brush * .3 + base * .3, 1.5), .3 + tarn * .35, .9 - tarn * .3


def rope():
    yy, xx = np.mgrid[0:N, 0:N]
    tw = .5 + .5 * np.sin((xx / N * 46 + yy / N * 6) * 2 * math.pi)
    fib = noise(220, 40, 2)
    h = np.sqrt(tw) * .8 + fib * .25
    col = mix(np.ones((N, N, 3)) * (104, 84, 54), (190, 165, 118), tw * .7 + fib * .3)
    col = mix(col, (70, 56, 38), (noise(5, 5) - .5) * 2)
    return col, normal_from(h, 6), np.full((N, N), .9), np.zeros((N, N))


def straw():
    im = Image.new('RGB', (N, N), (70, 52, 26)); d = ImageDraw.Draw(im); hm = Image.new('L', (N, N), 0); e = ImageDraw.Draw(hm)
    for i in range(5200):
        x, y = random.randrange(N), random.randrange(N); a = random.uniform(0, math.pi); ln = random.uniform(40, 150)
        t = random.uniform(.55, 1.15); p = (x, y, x + math.cos(a) * ln, y + math.sin(a) * ln)
        d.line(p, fill=(int(190 * t), int(154 * t), int(82 * t)), width=3); e.line(p, fill=60 + i * 195 // 5200, width=3)
    return np.array(im, float), normal_from(np.array(hm) / 255, 4), np.full((N, N), .85), np.zeros((N, N))


def stencil():
    """alpha = paint: the markings stencilled on the front and lid"""
    im = Image.new('L', (1024, 256), 0); d = ImageDraw.Draw(im)
    def font(s):
        for f in ('STENCIL.TTF', 'impact.ttf', 'arialbd.ttf'):
            p = os.path.join(os.environ.get('WINDIR', 'C:/Windows'), 'Fonts', f)
            if os.path.exists(p):
                return ImageFont.truetype(p, s)
        return ImageFont.load_default()
    d.text((512, 66), 'SMALL ARMS', font=font(92), fill=235, anchor='mm')
    d.text((512, 154), 'CAL .30  ·  LOT 4417-B', font=font(52), fill=225, anchor='mm')
    d.text((512, 218), 'ORDNANCE DEPT.  1943', font=font(40), fill=215, anchor='mm')
    a = np.array(im, float) / 255
    worn = np.array(Image.fromarray((noise(40, 40, 4) * 255).astype(np.uint8)).resize((1024, 256)), float) / 255
    a *= .45 + .55 * np.clip((worn - .3) * 5, 0, 1)
    return Image.fromarray((a * 255).astype(np.uint8))


# ---------------------------------------------------------------- mesh
MATS = ['paint', 'wood', 'iron', 'brass', 'rope', 'straw']
mesh = {(p, m): [] for p in ('body', 'lid') for m in MATS}
for _m in MATS:
    mesh[('fill', _m)] = []
TILE = 1.35                                              # metres per texture


def add(part, mat, p, n, uv):
    mesh[(part, mat)].append((*p, *n, *uv))


def grid(part, mat, pts, nrm, uvs):
    """pts[j][i]: a surface strip"""
    for j in range(len(pts) - 1):
        for i in range(len(pts[0]) - 1):
            for a, b in ((j, i), (j, i + 1), (j + 1, i + 1), (j, i), (j + 1, i + 1), (j + 1, i)):
                add(part, mat, pts[a][b], nrm[a][b], uvs[a][b])


def rbox(part, mat, c, s, r=.004, grain=0, rot=0.0):
    """a box with rounded edges; grain = the axis the wood grain runs along"""
    c = np.array(c, float); h = np.array(s, float) / 2; r = min(r, h.min() * .9); inner = h - r
    off = (random.random(), random.random())
    cr, sr = math.cos(rot), math.sin(rot)
    def turn(v):                                         # about y (in the x-z plane)
        return np.array((v[0] * cr - v[2] * sr, v[1], v[0] * sr + v[2] * cr))
    def samples(a):
        e = [-h[a], -h[a] + r * .3, -inner[a], inner[a], h[a] - r * .3, h[a]]
        return e
    for axis in range(3):
        u, v = [k for k in range(3) if k != axis]
        for sign in (-1, 1):
            su, sv = samples(u), samples(v)
            if (sign > 0) != (axis == 1):
                su = su[::-1]
            P, Nn, U = [], [], []
            for tv in sv:
                pr, nr, ur = [], [], []
                for tu in su:
                    p = np.zeros(3); p[axis] = sign * h[axis]; p[u] = tu; p[v] = tv
                    q = np.clip(p, -inner, inner); d = p - q; L = np.linalg.norm(d)
                    n = d / L; p = q + n * r
                    g = grain if grain != axis else u
                    o = u if g != u else v
                    ur.append((p[g] / TILE + off[0], (p[o] + (p[axis] if o != axis else 0)) / TILE * 2.0 + off[1]))
                    pr.append(c + turn(p)); nr.append(turn(n))
                P.append(pr); Nn.append(nr); U.append(ur)
            grid(part, mat, P, Nn, U)


def tube(part, mat, path, rad, sides=14, ulen=.12):
    path = [np.array(p, float) for p in path]
    P, Nn, U = [], [], []; dist = 0; up = np.array((0.0, 0, 1))
    prev = None
    for i, p in enumerate(path):
        t = path[min(i + 1, len(path) - 1)] - path[max(i - 1, 0)]; t /= np.linalg.norm(t)
        if prev is None:
            a = np.cross(t, up)
            if np.linalg.norm(a) < .1:
                a = np.cross(t, (0, 1, 0))
        else:
            a = prev - t * prev.dot(t)
        a /= np.linalg.norm(a); b = np.cross(t, a); prev = a
        if i:
            dist += np.linalg.norm(p - path[i - 1])
        pr, nr, ur = [], [], []
        for k in range(sides + 1):
            w = k / sides * 2 * math.pi; n = a * math.cos(w) + b * math.sin(w)
            pr.append(p + n * rad); nr.append(n); ur.append((dist / ulen, k / sides))
        P.append(pr); Nn.append(nr); U.append(ur)
    grid(part, mat, P, Nn, U)


def dome(part, mat, c, axis, rad, height, sides=12, rings=4):
    axis = np.array(axis, float); a = np.cross(axis, (0, 0, 1) if abs(axis[2]) < .9 else (1, 0, 0)); a /= np.linalg.norm(a); b = np.cross(axis, a)
    P, Nn, U = [], [], []
    for j in range(rings + 1):
        el = j / rings * math.pi / 2
        pr, nr, ur = [], [], []
        for k in range(sides + 1):
            w = k / sides * 2 * math.pi; radial = a * math.cos(w) + b * math.sin(w)
            p = np.array(c, float) + radial * rad * math.cos(el) + axis * height * math.sin(el)
            n = radial * math.cos(el) / rad + axis * math.sin(el) / height; n /= np.linalg.norm(n)
            pr.append(p); nr.append(n); ur.append((k / sides * .2, j / rings * .1))
        P.append(pr); Nn.append(nr); U.append(ur)
    grid(part, mat, P, Nn, U)


def screw(part, c, axis):
    dome(part, 'iron', c, axis, .0085, .0048)


L, D, H = 1.238, .40, .30                                # outer body; the lid is .06 more
T = .026                                                  # plank thickness
X, Y = L / 2, D / 2
# --- body: floor, three planks a side with shadow gaps, inner lining
for j in range(3):
    w = (D - .02) / 3
    rbox('body', 'wood', (0, -(D - .02) / 2 + w * (j + .5), .03), (L - .05, w - .004, .024))
    ph = H / 3
    for s in (-1, 1):
        rbox('body', 'paint', (0, s * (Y - T / 2), ph * (j + .5) + .006), (L - .012, T, ph - .005), .006)
        rbox('body', 'paint', (s * (X - T / 2), 0, ph * (j + .5) + .006), (T, D - 2 * T - .004, ph - .005), .006, grain=1)
for s in (-1, 1):
    rbox('body', 'wood', (0, s * (Y - T - .006), H / 2), (L - 2 * T - .004, .012, H - .03), .002)
    rbox('body', 'wood', (s * (X - T - .006), 0, H / 2), (.012, D - 2 * T - .03, H - .03), .002, grain=1)
# end cleats (the thick battens the rope handles go through)
for s in (-1, 1):
    for z in (.052, H - .048):
        rbox('body', 'paint', (s * (X + .011), 0, z), (.026, D + .004, .052), .007, grain=1)
# corner irons with screws
for sx in (-1, 1):
    for sy in (-1, 1):
        rbox('body', 'iron', (sx * (X - .036), sy * (Y + .002), H / 2 + .006), (.082, .007, H - .004), .002)
        rbox('body', 'iron', (sx * (X + .002), sy * (Y - .036), H / 2 + .006), (.007, .082, H - .004), .002)
        for z in (.035, .15, H - .022):
            for dx in (.018, .058):
                screw('body', (sx * (X - dx), sy * (Y + .0055), z), (0, sy, 0))
            if z == .15:
                for dy in (.022, .056):
                    screw('body', (sx * (X + .0055), sy * (Y - dy), z), (sx, 0, 0))
# two straps round the body
for x in (-.34, .34):
    for sy in (-1, 1):
        rbox('body', 'iron', (x, sy * (Y + .0025), H / 2 + .006), (.046, .006, H - .002), .002)
        for z in (.04, .15, H - .035):
            screw('body', (x, sy * (Y + .0055), z), (0, sy, 0))
    rbox('body', 'iron', (x, 0, .004), (.046, D + .006, .008), .002)
# rope handles
for s in (-1, 1):
    pts = []
    for i in range(33):
        t = i / 32; a = t * math.pi
        pts.append((s * (X + .03 + .048 * math.sin(a) ** .8), -math.cos(a) * .105, H - .075 - .075 * math.sin(a) ** 1.5))
    tube('body', 'rope', pts, .0135)
    for y in (-.105, .105):
        rbox('body', 'iron', (s * (X + .028), y, H - .072), (.022, .048, .05), .008)
# packing straw and two wooden gun rests
rbox('fill', 'straw', (0, 0, .062), (L - 2 * T - .03, D - 2 * T - .03, .03), .012)
for x in (-.33, .3):
    rbox('fill', 'wood', (x, 0, .11), (.05, D - 2 * T - .03, .07), .006, grain=1)
for i in range(420):
    x, y = random.uniform(-X + .06, X - .06), random.uniform(-Y + .06, Y - .06); a = random.uniform(0, math.pi); ln = random.uniform(.025, .07)
    z = .078 + random.uniform(0, .02)
    tube('fill', 'straw', [(x, y, z), (x + math.cos(a) * ln / 2, y + math.sin(a) * ln / 2, z + random.uniform(-.006, .012)),
                           (x + math.cos(a) * ln, y + math.sin(a) * ln, z)], .0013, 4)
# --- lid: four planks, frame, battens
for j in range(4):
    w = (D + .012) / 4
    rbox('lid', 'paint', (0, -(D + .012) / 2 + w * (j + .5), H + .036), (L + .016, w - .0035, .03), .006)
for s in (-1, 1):
    rbox('lid', 'paint', (0, s * (Y - .006), H + .012), (L + .016, .028, .024), .005)
    rbox('lid', 'paint', (s * (X - .006), 0, H + .012), (.028, D - .04, .024), .005, grain=1)
    rbox('lid', 'paint', (s * .47, 0, H + .06), (.075, D + .016, .02), .006, grain=1)
    for y in (-.13, 0, .13):
        screw('lid', (s * .47, y, H + .07), (0, 0, 1))
for x in (-.34, .34):
    rbox('lid', 'iron', (x, 0, H + .054), (.046, D + .022, .006), .002)
    for sy in (-1, 1):
        rbox('lid', 'iron', (x, sy * (Y + .009), H + .027), (.046, .006, .06), .002)
        screw('lid', (x, sy * (Y + .012), H + .022), (0, sy, 0))
    for y in (-.14, -.05, .05, .14):
        screw('lid', (x, y, H + .057), (0, 0, 1))
for sx in (-1, 1):                                       # lid corner caps
    for sy in (-1, 1):
        rbox('lid', 'iron', (sx * (X - .02), sy * (Y - .012), H + .0525), (.064, .048, .006), .0025)
        rbox('lid', 'iron', (sx * (X - .02), sy * (Y + .0085), H + .026), (.064, .006, .058), .0025)
        screw('lid', (sx * (X - .022), sy * (Y - .016), H + .0555), (0, 0, 1))
# hinges at the back
for x in (-.42, 0, .42):
    tube('lid', 'iron', [(x - .045, Y + .016, H + .003), (x + .045, Y + .016, H + .003)], .0095)
    rbox('lid', 'iron', (x, Y + .0125, H + .028), (.085, .006, .05), .002)
    rbox('body', 'iron', (x, Y + .0055, H - .034), (.085, .006, .068), .002)
    for dx in (-.026, .026):
        screw('body', (x + dx, Y + .0085, H - .05), (0, 1, 0))
# hasp, staple and padlock at the front
F = -Y
rbox('lid', 'iron', (0, F - .011, H + .022), (.075, .008, .062), .002)
rbox('lid', 'iron', (0, F - .016, H - .028), (.056, .007, .075), .0025)
tube('lid', 'iron', [(-.03, F - .015, H + .002), (.03, F - .015, H + .002)], .0065)
for dx in (-.022, .022):
    screw('lid', (dx, F - .0155, H + .036), (0, -1, 0))
rbox('body', 'iron', (0, F - .004, H - .075), (.082, .008, .085), .002)
for dx in (-.028, .028):
    for dz in (-.03, .024):
        screw('body', (dx, F - .0085, H - .075 + dz), (0, -1, 0))
tube('body', 'iron', [(0, F - .006, H - .042), (0, F - .026, H - .042), (0, F - .03, H - .052), (0, F - .026, H - .062), (0, F - .006, H - .062)], .0058)
yk = F - .034
shack = [(-.028, yk, H - .118), (-.028, yk, H - .07)] + [(-.028 * math.cos(a), yk, H - .07 + .03 * math.sin(a)) for a in np.linspace(.15, math.pi - .15, 18)] + [(.028, yk, H - .07), (.028, yk, H - .118)]
tube('body', 'iron', shack, .0072)
rbox('body', 'brass', (0, yk, H - .146), (.096, .036, .078), .014)
rbox('body', 'brass', (0, yk - .019, H - .146), (.07, .004, .054), .0018)
dome('body', 'iron', (0, yk - .021, H - .14), (0, -1, 0), .0085, .002)
rbox('body', 'iron', (0, yk - .0222, H - .151), (.006, .002, .022), .0009)
for dx in (-.03, .03):
    for dz in (-.02, .02):
        dome('body', 'brass', (dx, yk - .021, H - .146 + dz), (0, -1, 0), .0035, .002)


# ---------------------------------------------------------------- the page
def uri(im, fmt='JPEG'):
    b = io.BytesIO(); im.save(b, fmt, quality=90) if fmt == 'JPEG' else im.save(b, fmt)
    return 'data:image/%s;base64,' % fmt.lower() + base64.b64encode(b.getvalue()).decode()


tex = {}
for name, fn in (('paint', lambda: wood(True)), ('wood', lambda: wood(False)), ('iron', iron), ('brass', brass), ('rope', rope), ('straw', straw)):
    col, nrm, rough, metal = fn()
    col = col * {'paint': .74, 'wood': .76, 'straw': .74, 'rope': .8}.get(name, .86)
    albedo = Image.fromarray(np.clip(col, 0, 255).astype(np.uint8))
    rm = np.dstack((np.clip(rough, 0, 1) * 255, np.clip(metal, 0, 1) * 255, np.zeros((N, N)))).astype(np.uint8)
    albedo.save(os.path.join(HERE, name + '.png'))
    Image.fromarray(nrm).save(os.path.join(HERE, name + '_n.png'))
    Image.fromarray(rm).save(os.path.join(HERE, name + '_rm.png'))
    tex[name] = [uri(albedo), uri(Image.fromarray(nrm)), uri(Image.fromarray(rm))]
st = stencil(); st.save(os.path.join(HERE, 'stencil.png'))
draws, blob, at = [], bytearray(), 0
for (part, mat), v in mesh.items():
    if not v:
        continue
    a = np.array(v, np.float32); blob += a.tobytes(); draws.append([part, mat, at, len(a)]); at += len(a)
open(os.path.join(HERE, 'crate.bin'), 'wb').write(bytes(blob))
json.dump(draws, open(os.path.join(HERE, 'crate.json'), 'w'))
page = open(os.path.join(HERE, 'page.html'), encoding='utf-8').read()
page = page.replace('__TEX__', json.dumps(tex)).replace('__ST__', json.dumps(uri(st, 'PNG'))).replace('__DRAWS__', json.dumps(draws))
page = page.replace('__MESH__', base64.b64encode(bytes(blob)).decode()).replace('__HINGE__', json.dumps([Y + .016, H + .003]))
open(os.path.join(HERE, 'preview.html'), 'w', encoding='utf-8').write(page)
print('triangles', at // 3, 'page MB', round(len(page) / 1e6, 1))


# ---------------------------------------------------------------- the game file: mods/recomp/crate/model.bin
def chain(im):
    out = b''; w, h = im.size
    while True:
        out += im.resize((w, h), Image.BOX).tobytes()
        if w == 1 and h == 1:
            return out
        w, h = max(1, w // 2), max(1, h // 2)


verts = []
for (part, mat), v in mesh.items():
    if not v:
        continue
    a = np.array(v, np.float32)                          # p, n, uv
    code = MATS.index(mat) + 8 * ('body', 'lid', 'fill').index(part)
    b = np.zeros((len(a), 8), np.float32)                # p, uv, n; z from the top rim, u carries the code
    b[:, :3] = a[:, :3]; b[:, 2] -= H
    b[:, 3] = 64 * code + 32 + a[:, 6]; b[:, 4] = a[:, 7]; b[:, 5:] = a[:, 3:6]
    verts.append(b)
verts = np.concatenate(verts)
out = os.path.join(HERE, '..', '..', 'mods', 'recomp', 'crate', 'model.bin')
with open(out, 'wb') as f:
    f.write(b'MCR1' + struct.pack('<I', len(verts)) + verts.tobytes())
    for suffix, size in (('', 1024), ('_n', 512), ('_rm', 512)):
        for name in MATS:
            f.write(chain(Image.open(os.path.join(HERE, name + suffix + '.png')).convert('RGBA').resize((size, size), Image.LANCZOS)))
    s = stencil_im = Image.open(os.path.join(HERE, 'stencil.png'))
    f.write(chain(Image.merge('RGBA', (s, s, s, s))))
print('model.bin', os.path.getsize(out), 'verts', len(verts))
