"""Makes mods/recomp/heal/syringe.png: a WWII morphine SYRETTE (the little aluminium tube with a paper label and a needle), old, dirty, worn. Our own drawing.

The executor (nv2a_pb_exec.c, hh_syr_lathe) turns it into a lathe mesh and maps it like an orthographic side view:
  u = 0.5 + x / W        (x = the point's distance from the axis along the bind x axis, metres)
  v = (z - Z0) / H       (z = along the syrette, the needle tip is the biggest z = the BOTTOM of this picture: on screen the needle points down)
so the picture and the profile in nv2a_pb_exec.c (s_syr_prof) MUST stay in step. W_M, Z0, Z1 below = SYR_TEX_W / SYR_TEX_Z0 / SYR_TEX_H there.
Usage: python make_syringe.py [out.png] [preview.png]
"""
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

W_M, Z0, Z1 = 0.024, -0.062, 0.106          # picture width, bottom (crimped end), top (needle tip) z in metres
PW = 192
PH = int(round(PW * (Z1 - Z0) / W_M))        # 1344: the same pixels per metre both ways
rng = np.random.default_rng(1944)

# the mesh profile (z, half width in x, half width in y) -- keep equal to s_syr_prof in nv2a_pb_exec.c
PROF = [(0.098, .0002, .0002), (0.050, .0009, .0009), (0.050, .0042, .0042), (0.044, .0046, .0046), (0.036, .0040, .0040), (0.027, .0078, .0078),
        (0.024, .0080, .0080), (-0.030, .0086, .0086), (-0.046, .0105, .0016), (-0.056, .0105, .0011)]


def fbm(scale, octaves=4):
    out = np.zeros((PH, PW), np.float32)
    amp, tot = 1.0, 0.0
    for o in range(octaves):
        s = max(2, int(scale / (2 ** o)))
        small = rng.random((PH // s + 2, PW // s + 2)).astype(np.float32)
        im = Image.fromarray((small * 255).astype(np.uint8)).resize((PW + s * 2, PH + s * 2), Image.BICUBIC)
        out += np.asarray(im, np.float32)[:PH, :PW] / 255.0 * amp
        tot += amp
        amp *= 0.5
    return out / tot


def Y(z):                                    # picture row of a z
    return (z - Z0) / (Z1 - Z0) * PH


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "syringe.png"
    prev = sys.argv[2] if len(sys.argv) > 2 else None
    ys, xs = np.mgrid[0:PH, 0:PW].astype(np.float32)
    z = Z0 + (ys + 0.5) / PH * (Z1 - Z0)
    x = (xs + 0.5) / PW * W_M - W_M / 2
    n1, n2, n3 = fbm(28, 4), fbm(10, 3), fbm(60, 3)
    # which part is this row of: shading half width R per part
    part = np.full((PH, PW), 4, np.int32)    # 0 needle, 1 neck, 2 shoulder, 3 label, 4 crimp
    R = np.full((PH, PW), 0.0105, np.float32)
    for lo, hi, p, r in ((0.050, 1.0, 0, 0.0010), (0.027, 0.050, 1, 0.0046), (0.024, 0.027, 2, 0.0080), (-0.030, 0.024, 3, 0.0086)):
        m = (z >= lo) & (z < hi)
        part[m] = p
        R[m] = r
    t = np.clip(x / R, -1, 1)
    cyl = np.sqrt(1 - t * t)
    light = 0.60 + 0.40 * np.clip(0.55 * cyl - 0.30 * t + 0.25, 0, 1.2)
    img = np.zeros((PH, PW, 3), np.float32)
    alu = np.array((168, 168, 164), np.float32)
    img[:] = alu
    # dull aluminium: broad blotches light/dark, pitting
    blot = (0.78 + 0.45 * n3 + 0.25 * n2)[..., None]
    img = img * blot
    # crimped tail: flat serrations
    tail = z < -0.044
    img[tail] *= (0.82 + 0.22 * np.sin(z[tail] * 2600.0))[:, None]
    # needle: steel with a highlight, thin
    nd = part == 0
    img[nd] = np.array((176, 178, 178), np.float32) * (0.55 + 0.7 * np.clip(1.2 - np.abs(t[nd] + 0.3) * 2.0, 0, 1))[:, None]
    # --- the label: paper, yellowed, wrapped round the body
    lab = part == 3
    paper = np.array((226, 214, 186), np.float32)
    img[lab] = paper
    red = np.array((168, 40, 34), np.float32)
    redm = lab & (z > -0.022) & (z < 0.011) & (np.abs(t) < 1.0)
    img[redm] = red * (0.85 + 0.25 * n3[redm])[:, None]
    # the text (white on the red block, red on the paper), drawn upright; the mesh shows it as seen from the front
    lbl = Image.new("L", (PW, PH), 0)
    ld = ImageDraw.Draw(lbl)
    try:
        fb = ImageFont.truetype(r"C:\Windows\Fonts\arialbd.ttf", 24)
        fs = ImageFont.truetype(r"C:\Windows\Fonts\arialbd.ttf", 17)
    except Exception:
        fb = fs = ImageFont.load_default()

    def line(txt, zc, font, fill):
        w = ld.textlength(txt, font=font)
        ld.text((PW / 2 - w / 2, Y(zc)), txt, font=font, fill=fill, anchor="lm")

    for txt, zc in (("SOLUTION", -0.0170), ("MORPHINE", -0.0095), ("TARTRATE", -0.0020), ("1/2 GR.", 0.0055)):
        line(txt, zc, fb if txt != "1/2 GR." else fb, 255)
    lw = np.asarray(lbl, np.float32) / 255.0
    img[redm] = img[redm] * (1 - lw[redm][:, None] * 0.92) + lw[redm][:, None] * 0.92 * np.array((236, 226, 206), np.float32)
    rp = Image.new("L", (PW, PH), 0)
    ld = ImageDraw.Draw(rp)
    for txt, zc, f in (("1.5 cc.", -0.0262, fs), ("NARCOTIC", 0.0182, fs)):
        w = ld.textlength(txt, font=f)
        ld.text((PW / 2 - w / 2, Y(zc)), txt, font=f, fill=255, anchor="lm")
    rp = np.asarray(rp, np.float32) / 255.0
    pm = lab & ~redm
    img[pm] = img[pm] * (1 - rp[pm][:, None] * 0.85) + rp[pm][:, None] * 0.85 * red
    # the label is torn and worn at its edges: the metal shows through
    edge = np.minimum(np.abs(z - 0.024), np.abs(z + 0.030))
    worn = lab & (edge < 0.0035) & (n2 < 0.30 + edge * 90)
    img[worn] = alu * blot[worn] * 0.85
    # --- shading
    img *= light[..., None]
    # metal gleam on the neck / shoulder / tail
    met = (part == 1) | (part == 2) | (part == 4)
    gl = np.clip(1 - np.abs(t + 0.5) * 3.5, 0, 1) * 0.22
    img[met] = img[met] * (1 - gl[met][:, None]) + gl[met][:, None] * 235
    # --- dirt
    grime = np.clip(1.0 - 0.80 * (n1 ** 1.2) - 0.30 * n2, 0.15, 1.0)
    grime *= 1 - 0.45 * np.clip(np.abs(t) ** 3, 0, 1)
    brown = np.array((70, 48, 28), np.float32)
    amt = (1 - grime)[..., None]
    img = img * (1 - 0.8 * amt) + brown * 0.8 * amt * (0.35 + 0.65 * light[..., None])
    # greasy fingerprints
    fp = Image.new("L", (PW, PH), 0)
    dr = ImageDraw.Draw(fp)
    for _ in range(10):
        cx = int(rng.integers(PW // 2 - 40, PW // 2 + 40)); cy = int(rng.integers(int(Y(-0.05)), int(Y(0.045))))
        rx, ry = int(rng.integers(8, 16)), int(rng.integers(12, 26))
        dr.ellipse((cx - rx, cy - ry, cx + rx, cy + ry), fill=int(rng.integers(70, 150)))
    fp = np.asarray(fp.filter(ImageFilter.GaussianBlur(3)), np.float32) / 255.0
    img = img * (1 - 0.35 * fp[..., None]) + 0.35 * fp[..., None] * np.array((88, 66, 40), np.float32)
    # dried blood: streaks from the neck down the label and splashes
    st = Image.new("L", (PW, PH), 0)
    dr = ImageDraw.Draw(st)
    for _ in range(14):
        cx = int(rng.integers(PW // 2 - 36, PW // 2 + 36)); y0 = int(Y(rng.uniform(0.020, 0.048)))
        dr.line((cx, y0, cx + int(rng.integers(-5, 6)), y0 + int(rng.integers(40, 260))), fill=int(rng.integers(120, 230)), width=int(rng.integers(2, 6)))
    for _ in range(30):
        cx = int(rng.integers(PW // 2 - 44, PW // 2 + 44)); cy = int(rng.integers(int(Y(-0.06)), int(Y(0.05)))); r = int(rng.integers(2, 8))
        dr.ellipse((cx - r, cy - r, cx + r, cy + r), fill=int(rng.integers(150, 255)))
    st = np.asarray(st.filter(ImageFilter.GaussianBlur(1.3)), np.float32) / 255.0
    st *= (n2 > 0.30)
    img = img * (1 - 0.85 * st[..., None]) + np.array((66, 10, 8), np.float32) * 0.85 * st[..., None]
    # rust flecks on the needle, neck and tail
    ru = np.clip((fbm(6, 3) - 0.60) * 9.0, 0, 1) * ((part <= 1) | tail)
    img = img * (1 - 0.45 * ru[..., None]) + np.array((96, 52, 26), np.float32) * 0.45 * ru[..., None]
    # dents and scuffs on the metal: dark pits and pale scrapes
    sc = Image.new("L", (PW, PH), 0)
    dr = ImageDraw.Draw(sc)
    for _ in range(90):
        cx = int(rng.integers(PW // 2 - 44, PW // 2 + 44)); cy = int(rng.integers(0, PH - 5)); ln = int(rng.integers(8, 60))
        ang = rng.uniform(-0.5, 0.5) + (1.5708 if rng.random() < 0.7 else 0)
        dr.line((cx, cy, cx + int(np.cos(ang) * ln), cy + int(np.sin(ang) * ln)), fill=int(rng.integers(60, 150)), width=1)
    sc = np.asarray(sc, np.float32) / 255.0
    img = img * (1 - 0.5 * sc[..., None]) + 0.5 * sc[..., None] * np.array((220, 210, 180), np.float32)
    img *= (0.9 + 0.2 * rng.random((PH, PW, 1)).astype(np.float32))
    img = np.clip(img, 0, 255).astype(np.uint8)
    Image.fromarray(img, "RGB").save(out)
    print("wrote", out, PW, "x", PH)
    if prev:                                                              # the silhouette (face on) over grey, next to the flat picture
        mask = Image.new("L", (PW, PH), 0)
        dm = ImageDraw.Draw(mask)
        pts = [(PW / 2 + rx / W_M * PW, Y(zz)) for zz, rx, ry in PROF]
        dm.polygon(pts + [(PW - px, py) for px, py in reversed(pts)], fill=255)
        bg = Image.new("RGB", (PW, PH), (70, 80, 90))
        bg.paste(Image.fromarray(img, "RGB"), (0, 0), mask)
        sheet = Image.new("RGB", (PW * 2 + 8, PH), (70, 80, 90))
        sheet.paste(bg, (0, 0))
        sheet.paste(Image.fromarray(img, "RGB"), (PW + 8, 0))
        sheet.save(prev)
        print("preview", prev)


main()
