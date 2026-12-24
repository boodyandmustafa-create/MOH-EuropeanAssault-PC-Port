"""Makes mods/recomp/heal/bandage.png: dirty WWII field-dressing gauze. Our own drawing.

Layout (must equal BND_* in nv2a_pb_exec.c): 1024 x 768, six bands of 128 rows.
  band k = 0..4 : the strip's turn k (one band = one turn of the wrap, u along the strip 0..1, v across it); the stains get heavier with k
  band 5        : the left square of 128 x 128 is the end of the rolled bandage (a spiral of layers); the rest is a plain roll surface
Usage: python make_bandage.py [out.png]
"""
import sys
import numpy as np
from PIL import Image, ImageFilter

TW, TH, BH = 1024, 768, 128
rng = np.random.default_rng(1945)


def noise(h, w, scale):
    s = max(2, scale)
    small = rng.random((h // s + 2, w // s + 2)).astype(np.float32)
    im = Image.fromarray((small * 255).astype(np.uint8)).resize((w + 2 * s, h + 2 * s), Image.BICUBIC)
    return np.asarray(im, np.float32)[:h, :w] / 255.0


def fbm(h, w, scale):
    return 0.55 * noise(h, w, scale) + 0.30 * noise(h, w, max(2, scale // 2)) + 0.15 * noise(h, w, max(2, scale // 4))


def weave(h, w):
    ys, xs = np.mgrid[0:h, 0:w].astype(np.float32)
    # open-weave gauze: threads every 4 px, slightly irregular, with gaps between them
    jx = noise(h, w, 24) * 1.2
    jy = noise(h, w, 24) * 1.2
    a = 0.5 + 0.5 * np.cos((xs + jx * 3) * 2 * np.pi / 4.0)
    b = 0.5 + 0.5 * np.cos((ys + jy * 3) * 2 * np.pi / 4.0)
    return 0.62 + 0.38 * np.maximum(a, b) * (0.85 + 0.15 * np.minimum(a, b))


def blood(h, w, amount, bandh):
    """dark red-brown stains: a few big soaked patches and spatters"""
    m = np.zeros((h, w), np.float32)
    n = fbm(h, w, 40)
    for _ in range(int(amount)):
        cx, cy = rng.uniform(0, w), rng.uniform(0.15 * h, 0.85 * h)
        rx, ry = rng.uniform(25, 110), rng.uniform(14, 50)
        ys, xs = np.mgrid[0:h, 0:w].astype(np.float32)
        d = ((xs - cx) / rx) ** 2 + ((ys - cy) / ry) ** 2
        m = np.maximum(m, np.clip(1.15 - d + (n - 0.5) * 0.9, 0, 1))
    for _ in range(int(amount * 6)):
        cx, cy, r = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(1.5, 5)
        ys, xs = np.mgrid[0:h, 0:w].astype(np.float32)
        m = np.maximum(m, np.clip(1.0 - ((xs - cx) ** 2 + (ys - cy) ** 2) / (r * r), 0, 1) * 0.9)
    return np.clip(m, 0, 1)


def band(amount, fresh):
    h, w = BH, TW
    base = np.array((207, 198, 174), np.float32)
    img = np.zeros((h, w, 3), np.float32)
    img[:] = base
    wv = weave(h, w)
    fib = fbm(h, w, 14)
    grime = fbm(h, w, 60)
    img *= (0.80 + 0.30 * fib)[..., None]
    img *= (0.72 + 0.34 * (1 - grime))[..., None]
    img *= wv[..., None]
    # dirt: brown smudges, finger marks
    d = np.clip(fbm(h, w, 36) * 1.8 - 0.85, 0, 1)
    img = img * (1 - 0.55 * d[..., None]) + np.array((96, 74, 52), np.float32) * 0.55 * d[..., None]
    for _ in range(5):
        cx, cy = rng.uniform(0, w), rng.uniform(10, h - 10)
        ys, xs = np.mgrid[0:h, 0:w].astype(np.float32)
        f = np.clip(1.0 - (((xs - cx) / 22.0) ** 2 + ((ys - cy) / 11.0) ** 2), 0, 1) * 0.35
        img = img * (1 - f[..., None]) + np.array((90, 68, 46), np.float32) * f[..., None]
    # blood: soaked dark red-brown with a brighter fresh edge on some
    bm = blood(h, w, amount, h)
    dark = np.array((92, 22, 18), np.float32)
    fr = np.array((150, 28, 24), np.float32)
    col = dark * (1 - fresh) + fr * fresh
    k = (bm ** 0.8 * 0.92)[..., None]
    img = img * (1 - k) + col * k * (0.75 + 0.35 * wv[..., None])
    # selvage: the two long edges are darker and frayed, with a few loose threads
    ys = np.arange(h, dtype=np.float32)[:, None]
    edge = np.clip(1.0 - np.minimum(ys, h - 1 - ys) / 7.0, 0, 1) * (0.55 + 0.45 * noise(h, w, 6))
    img *= (1 - 0.35 * edge)[..., None]
    return img


def spiral_end(size=128):
    ys, xs = np.mgrid[0:size, 0:size].astype(np.float32)
    cx = cy = size / 2
    r = np.hypot(xs - cx + 0.5, ys - cy + 0.5)
    a = np.arctan2(ys - cy, xs - cx)
    ph = (r + a * 1.6) % 4.6
    layer = 0.62 + 0.38 * np.clip(np.sin(ph / 4.6 * 2 * np.pi) * 0.5 + 0.5, 0, 1)
    img = np.zeros((size, size, 3), np.float32)
    img[:] = (205, 196, 172)
    img *= layer[..., None] * (0.82 + 0.28 * fbm(size, size, 10))[..., None]
    img[r > size / 2 - 3] = (170, 150, 118)
    hole = r < 5
    img[hole] = (60, 50, 40)
    return img


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "bandage.png"
    full = np.zeros((TH, TW, 3), np.float32)
    # turn 0 is the cleanest (the first layer against the sleeve), the later ones are soaked
    for k, (amt, fresh) in enumerate(((1, 0.0), (2, 0.1), (3, 0.2), (4, 0.3), (5, 0.45))):
        full[k * BH:(k + 1) * BH] = band(amt, fresh)
    # band 5: the roll's own surface (clean-ish layers) + the end spiral on the left
    roll = band(1, 0.0)
    full[5 * BH:6 * BH] = roll
    full[5 * BH:6 * BH, 0:BH] = spiral_end()
    img = Image.fromarray(np.clip(full, 0, 255).astype(np.uint8), 'RGB')
    img = img.filter(ImageFilter.GaussianBlur(0.5))
    img.save(out)
    print('wrote', out, img.size)


main()
