"""Render the sprites one by one on a grey checker for a look. usage: py -3 preview_parts.py out_dir [names...]"""
import os
import sys
import numpy as np
from PIL import Image
import parts, parts2
for _m in (parts2,):
    for _n in dir(_m):
        if not _n.startswith("_") and not hasattr(parts, _n):
            setattr(parts, _n, getattr(_m, _n))

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
names = sys.argv[2:] or [n for n in dir(parts) if not n.startswith("_") and callable(getattr(parts, n)) and n.islower() and n not in ("box_blur", "Sheet")]
for n in names:
    fn = getattr(parts, n)
    try:
        sh, px, py = fn()
    except TypeError:
        continue
    a = sh.final()
    h, w = a.shape[:2]
    bg = np.zeros((h, w, 3), np.float32)
    yy, xx = np.mgrid[0:h, 0:w]
    bg[:] = (0.30 + 0.06 * (((xx // 20) + (yy // 20)) % 2))[..., None]
    al = a[..., 3:4] / 255.0
    rgb = a[..., :3] / 255.0 * al + bg * (1 - al)
    im = Image.fromarray((rgb * 255).astype(np.uint8), "RGB")
    im.save(os.path.join(out, n + ".png"))
    print(n, w, h, px, py)
