r"""Build the packed material map used by the first-person weapon shader.

The game has no normal/PBR maps.  This script derives a plausible one from a
texmod screenshot of the weapon:

    R = roughness       (wood high, bare metal lower)
    G = metallic        (grey/blue metal high, brown wood and skin low)
    B = normal.x * 0.5 + 0.5
    A = normal.y * 0.5 + 0.5

Save the result under mygame\mods\recomp\weaponmat\ and the GPU shader will bind it
to t5/s5 for weapon draws.  RECOMP_WPN_MAT can name a different file.

Usage:
    python tools\make_weapon_pbr.py <source.png> <output.png> [size] [strength]
"""

import os
import sys

import numpy as np
from PIL import Image, ImageFilter


def build(src, dst, size=1024, strength=0.85):
    im = Image.open(src).convert("RGB")
    if im.size != (size, size):
        im = im.resize((size, size), Image.Resampling.LANCZOS)
    rgb = np.asarray(im, dtype=np.float32) / 255.0

    r, g, b = rgb[:, :, 0], rgb[:, :, 1], rgb[:, :, 2]
    lum = r * 0.299 + g * 0.587 + b * 0.114
    top = np.maximum(np.maximum(r, g), b)
    bot = np.minimum(np.minimum(r, g), b)
    sat = (top - bot) / (top + 0.02)

    # A slightly blurred height: the raw palette edges are too sharp to use as
    # a normal map and would sparkle when the viewmodel sways.
    h_img = Image.fromarray(np.uint8(np.clip(lum, 0, 1) * 255.0))
    h_img = h_img.filter(ImageFilter.GaussianBlur(0.8))
    h = np.asarray(h_img, dtype=np.float32) / 255.0
    rng = np.random.default_rng(20261122)
    grain = np.asarray(
        Image.fromarray(np.uint8(rng.normal(128, 9, (size, size)).clip(0, 255)))
        .filter(ImageFilter.GaussianBlur(0.6)),
        dtype=np.float32,
    ) / 255.0
    h = np.clip(h + (grain - 0.5) * 0.035, 0, 1)

    gx = np.roll(h, -1, axis=1) - np.roll(h, 1, axis=1)
    gy = np.roll(h, -1, axis=0) - np.roll(h, 1, axis=0)

    # Colour tells us what is probably blued steel versus the wooden stock and
    # the hands.  It is only a starting point: edit the PNG afterwards if a
    # part looks wrong.
    metal = np.clip((0.30 - sat) * 4.0, 0, 1) * np.clip((lum - 0.10) * 3.0, 0, 1)
    wood = ((r > g * 1.05) & (g > b * 1.12) & (sat > 0.10)).astype(np.float32)
    rough = 0.70 * (1 - metal) + 0.34 * metal + 0.08 * wood - 0.05 * h
    rough = np.clip(rough, 0.18, 0.95)

    nx = -gx * strength * (0.75 + 0.35 * wood)
    ny = -gy * strength * (0.75 + 0.35 * wood)
    nz = np.ones_like(nx)
    ln = np.sqrt(nx * nx + ny * ny + nz * nz)
    nx, ny, nz = nx / ln, ny / ln, nz / ln

    out = np.stack([rough, metal, nx * 0.5 + 0.5, ny * 0.5 + 0.5], axis=-1)
    Image.fromarray(np.uint8(np.clip(out, 0, 1) * 255.0 + 0.5), "RGBA").save(dst)
    print(
        "wrote %s (%dx%d) rough %.2f..%.2f metal %.2f..%.2f"
        % (dst, size, size, rough.min(), rough.max(), metal.min(), metal.max())
    )


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print(__doc__)
        raise SystemExit(2)
    size = int(sys.argv[3]) if len(sys.argv) > 3 else 1024
    strength = float(sys.argv[4]) if len(sys.argv) > 4 else 0.85
    build(sys.argv[1], sys.argv[2], size, strength)
