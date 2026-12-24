#!/usr/bin/env python3
r"""
make_maps.py - make height / normal / rough maps for a texture of the port, from its picture.
صنع خرائط الارتفاع و Normal و Rough لأي texture من صورتها.

  python make_maps.py <picture> [<picture> ...] [--preset concrete|brick|dirt|wood] [--strength 1.0]
                      [--maps h,n,r] [--hash <16 hex>] [--install "<folder>"] [--no-open]

The picture's name must start with the texture's 16-character hash (the name you get from "Dump textures"),
e.g. 3c0f2af318ec8ed5_256x256_f0c.png. A picture without one needs --hash (one picture only).
اسم الصورة يبدأ بـ 16 حرفاً (الـ hash) كما في الـ dump، وإلا استعمل --hash.

Nothing is placed in the game: the maps and a preview sheet go to  maps_out\<hash>\  next to this script.
Copy the ones you like into mods\textures (or a level sub-folder) - or use --install "<folder>".
لا يُكتب شيء داخل اللعبة: الخرائط والمعاينة في maps_out\<hash>\ وتنسخ ما يعجبك إلى mods\textures.

Maps (names = <hash>_<letter>.png, see mods\\README_PBR.txt):
  h  height   grey, white = surface, black = grooves          (Parallax)
  n  normal   RGB, OpenGL style (green = up)                  (relief shading by the sun)
  r  rough    grey, white = rough / matte (kept 0.55-0.95)    (Specular surfaces)
Metallic (_m) and emissive (_e) are NOT made: the tool cannot know what is metal or what glows, and an
all-black file does nothing (an emissive file even costs frames). Paint those by hand.
"""
import os
import re
import shutil
import sys

try:
    import numpy as np
    from PIL import Image, ImageFilter
except ImportError:
    print("Needs Python packages Pillow and numpy:  pip install pillow numpy")
    print("يحتاج حزمتي Pillow و numpy:  pip install pillow numpy")
    sys.exit(1)

HERE = os.path.dirname(os.path.abspath(__file__))

# gain: groove depth, big/small: blur sizes in pixels of a 1024 picture (scaled for other sizes), post: final blur, mix: how much of the broad brightness (stains) is kept
PRESETS = {
    "concrete": dict(gain=3.2, big=9.0, small=2.0, post=1.2, mix=0.15),   # the one he approved in game (3c0f2af318ec8ed5)
    "brick":    dict(gain=4.0, big=12.0, small=2.2, post=1.2, mix=0.10),  # thick mortar lines
    "dirt":     dict(gain=2.0, big=6.0, small=1.5, post=1.5, mix=0.40),   # soft lumps, no hard lines
    "wood":     dict(gain=2.6, big=14.0, small=1.0, post=1.0, mix=0.20),  # long thin grain
}
NORMAL_TILT = 9.0      # slope of the normal at 1024 px; the game doubles it (RECOMP_PBR_NORMAL=2)
GAME_TILT = 2.0
ROUGH_LO, ROUGH_HI = 0.55, 0.95


def blur(x, r):
    return np.asarray(Image.fromarray((np.clip(x, 0, 1) * 255).astype("uint8")).filter(ImageFilter.GaussianBlur(r))).astype(float) / 255


def tblur(x, r):
    """blur that wraps around, so the map tiles without a seam"""
    h, w = x.shape
    p = int(r * 4) + 2
    t = np.pad(x, p, mode="wrap")
    return blur(t, r)[p:p + h, p:p + w]


def make_height(a, pr, strength, sc):
    big, small, post = max(pr["big"] * sc, 0.8), max(pr["small"] * sc, 0.5), max(pr["post"] * sc, 0.5)
    d = tblur(a, big) - tblur(a, small)                 # darker than around = a groove / crack
    h = 1 - np.clip(d * pr["gain"] * strength, 0, 1)    # grooves dark, the rest bright
    h = (1 - pr["mix"]) * h + pr["mix"] * np.clip(tblur(a, max(2.0 * sc, 0.5)) * 1.1, 0, 1)
    h = tblur(h, post)
    lo, hi = np.percentile(h, 0.5), np.percentile(h, 99.5)
    return np.clip((h - lo) / max(hi - lo, 1e-6), 0, 1)


def make_normal(h, strength, sc, size):
    """OpenGL normal (x right, y UP in the picture) from the height; np.roll = wrap-around, so the edges tile"""
    hs = tblur(h, max(1.0 * sc, 0.5))
    dx = (np.roll(hs, -1, axis=1) - np.roll(hs, 1, axis=1)) * 0.5
    dy_down = (np.roll(hs, -1, axis=0) - np.roll(hs, 1, axis=0)) * 0.5     # rows grow downward
    k = NORMAL_TILT * strength * size / 1024.0
    n = np.dstack([-dx * k, dy_down * k, np.ones_like(h)])              # green = up: tilts away from the higher side
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    return n


def make_rough(a, h, sc):
    """matte by default; darker (dirty) areas and grooves a little rougher; kept high so it never turns into a mirror"""
    local = tblur(a, max(6 * sc, 1.0))
    dark = np.clip(1.0 - local * 1.4, 0, 1)
    r = 0.62 + 0.18 * dark + 0.18 * (1 - h)
    r = tblur(r, max(1.0 * sc, 0.5))
    return np.clip(r, ROUGH_LO, ROUGH_HI)


def lit_preview(base, n, rough):
    """what the maps give: the picture lit by a sun from the upper left (relief, as the game doubles the tilt) + the sun glint that rough controls"""
    nn = n.copy()
    nn[..., :2] *= GAME_TILT
    nn /= np.linalg.norm(nn, axis=2, keepdims=True)
    L = np.array([-0.5, 0.5, 0.7]); L /= np.linalg.norm(L)         # upper left, y up
    V = np.array([0.0, 0.0, 1.0])
    Hh = L + V; Hh /= np.linalg.norm(Hh)
    diff = np.clip(nn @ L, 0, 1)[..., None]
    spec = (np.clip(nn @ Hh, 0, 1) ** 24)[..., None] * (1.0 - rough[..., None]) * 1.6
    return np.clip(base * (0.35 + 0.9 * diff) + spec, 0, 1)


def save_gray(x, path):
    Image.fromarray((np.clip(x, 0, 1) * 255).astype("uint8"), "L").save(path)   # truncated, exactly as the height map he approved in game


def save_normal(n, path):
    Image.fromarray(((n * 0.5 + 0.5) * 255 + 0.5).astype("uint8"), "RGB").save(path)


def find_hash(path, forced):
    if forced:
        m = re.fullmatch(r"[0-9a-fA-F]{16}", forced)
        if not m:
            raise SystemExit("--hash must be 16 hex characters / يجب أن يكون 16 حرفاً")
        return forced.lower()
    m = re.match(r"([0-9a-fA-F]{16})(?![0-9a-fA-F])", os.path.basename(path))
    if not m:
        raise SystemExit("The name of '%s' does not start with a 16-character hash. Rename it (e.g. 3c0f2af318ec8ed5.png) or use --hash.\n"
                         "اسم الصورة لا يبدأ بـ 16 حرفاً (hash). غيّر الاسم أو استعمل --hash." % os.path.basename(path))
    return m.group(1).lower()


def run(path, args):
    hsh = find_hash(path, args["hash"])
    im = Image.open(path).convert("RGB")
    w, hgt = im.size
    size = max(w, hgt)
    sc = size / 1024.0
    pr = PRESETS[args["preset"]]
    a = np.asarray(im.convert("L")).astype(float) / 255
    h = make_height(a, pr, args["strength"], sc)
    n = make_normal(h, args["strength"], sc, size)
    r = make_rough(a, h, sc)

    out = os.path.join(args["out"], hsh)
    os.makedirs(out, exist_ok=True)
    made = {}
    if "h" in args["maps"]:
        made["h"] = os.path.join(out, hsh + "_h.png"); save_gray(h, made["h"])
    if "n" in args["maps"]:
        made["n"] = os.path.join(out, hsh + "_n.png"); save_normal(n, made["n"])
    if "r" in args["maps"]:
        made["r"] = os.path.join(out, hsh + "_r.png"); save_gray(r, made["r"])

    # preview sheet: original | h | n | r | lit (sun from the upper left + glint)
    base = np.asarray(im).astype(float) / 255
    lit = lit_preview(base, n, r)
    P = 340
    def tile(x):
        if x.ndim == 2:
            x = np.dstack([x] * 3)
        return Image.fromarray((np.clip(x, 0, 1) * 255 + 0.5).astype("uint8")).resize((P, P), Image.LANCZOS)
    panels = [("original", im.resize((P, P), Image.LANCZOS)), ("h  height", tile(h)), ("n  normal", tile(n * 0.5 + 0.5)),
              ("r  rough", tile(r)), ("lit: sun + glint", tile(lit))]
    sheet = Image.new("RGB", (P * 5 + 40, P), (20, 20, 20))
    for i, (_, pnl) in enumerate(panels):
        sheet.paste(pnl, (i * (P + 10), 0))
    prev = os.path.join(out, "preview.png")
    sheet.save(prev)
    # tile check: the lit picture 2x2 - a seam at the joins would show here
    t = (np.clip(lit, 0, 1) * 255 + 0.5).astype("uint8")
    Image.fromarray(np.tile(t, (2, 2, 1))).resize((1024, 1024), Image.LANCZOS).save(os.path.join(out, "tiling_check.png"))

    if args["install"]:
        os.makedirs(args["install"], exist_ok=True)
        for p in made.values():
            shutil.copy2(p, os.path.join(args["install"], os.path.basename(p)))
    print("%s  (%dx%d, preset %s, strength %.2f) -> %s" % (hsh, w, hgt, args["preset"], args["strength"], out))
    for k in sorted(made):
        print("   %s" % os.path.basename(made[k]))
    if args["install"]:
        print("   copied into %s" % args["install"])
    return prev


def parse(argv):
    args = dict(files=[], preset="concrete", strength=1.0, maps="hnr", hash=None, out=os.path.join(HERE, "maps_out"), install=None, open=True)
    i = 0
    while i < len(argv):
        t = argv[i]
        def val():
            nonlocal i
            i += 1
            if i >= len(argv):
                raise SystemExit("missing value after " + t)
            return argv[i]
        if t == "--preset": args["preset"] = val().lower()
        elif t == "--strength": args["strength"] = float(val())
        elif t == "--maps": args["maps"] = val().lower().replace(",", "")
        elif t == "--hash": args["hash"] = val()
        elif t == "--out": args["out"] = val()
        elif t == "--install": args["install"] = val()
        elif t == "--no-open": args["open"] = False
        elif t in ("-h", "--help"):
            print(__doc__); sys.exit(0)
        elif t.startswith("--"):
            raise SystemExit("unknown option " + t)
        else:
            args["files"].append(t)
        i += 1
    if args["preset"] not in PRESETS:
        raise SystemExit("preset must be one of: " + ", ".join(PRESETS))
    if not args["files"]:
        print(__doc__); sys.exit(1)
    if args["hash"] and len(args["files"]) > 1:
        raise SystemExit("--hash works with one picture only / --hash لصورة واحدة فقط")
    if not set(args["maps"]) <= set("hnr") or not args["maps"]:
        raise SystemExit("--maps takes letters from h, n, r")
    return args


def main():
    args = parse(sys.argv[1:])
    previews = []
    for f in args["files"]:
        previews.append(run(f, args))
    if args["open"]:
        for p in previews:
            try:
                os.startfile(p)
            except Exception:
                pass


if __name__ == "__main__":
    main()
