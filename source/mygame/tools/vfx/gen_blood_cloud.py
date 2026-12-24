"""Soft blood-mist sprite for Blood style "Cloud" (video look: wispy red puff, no droplet fan).
RGB = light grey 215 (the game tints it), alpha = the cloud shape. Usage: python gen_blood_cloud.py out.png [size] [seed]"""
import sys
import numpy as np
from PIL import Image, ImageFilter

out = sys.argv[1]
S = int(sys.argv[2]) if len(sys.argv) > 2 else 256
seed = int(sys.argv[3]) if len(sys.argv) > 3 else 11
rng = np.random.default_rng(seed)


def fbm(n):
    acc = np.zeros((n, n), np.float32)
    amp, tot = 1.0, 0.0
    for o in range(6):
        g = 4 * 2 ** o
        base = rng.random((g, g)).astype(np.float32)
        im = Image.fromarray((base * 255).astype(np.uint8)).resize((n, n), Image.BICUBIC)
        acc += amp * np.asarray(im, np.float32) / 255.0
        tot += amp
        amp *= 0.55
    return acc / tot


y, x = np.mgrid[0:S, 0:S].astype(np.float32) / (S - 1)
a = np.zeros((S, S), np.float32)
# a few overlapping soft lobes, off-centre, so the puff is lumpy rather than round
for _ in range(7):
    cx, cy = 0.5 + rng.normal(0, 0.11), 0.5 + rng.normal(0, 0.11)
    r = rng.uniform(0.14, 0.26)
    d = np.sqrt((x - cx) ** 2 + (y - cy) ** 2) / r
    a = np.maximum(a, np.clip(1.0 - d, 0, 1) ** 1.2)
n = fbm(S)
a = a * (0.35 + 1.1 * n)                      # wisps: noise eats into the lobes
edge = np.clip(1.0 - np.sqrt((x - 0.5) ** 2 + (y - 0.5) ** 2) / 0.5, 0, 1)
a = np.clip(a * edge ** 0.6, 0, 1) ** 0.9
alpha = Image.fromarray((a * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(S / 128))
rgb = Image.new('RGB', (S, S), (215, 215, 215))
rgb.putalpha(alpha)
rgb.save(out)
print(out, S)
