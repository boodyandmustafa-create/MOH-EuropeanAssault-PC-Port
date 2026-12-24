"""Bake his 9 wall-blood screen recordings (2026-12-18) into whole-clip "arrival" maps for blood_flow.c (mods\\recomp\\bloodclips\\clipN.bin, N = 6..14).
The videos: red blood on a grey checkerboard, a "Recording has started" popup top right, the player's dark bar at the bottom.
Blood only ever adds up on the wall, so a clip is stored as two pictures: the blood's final thickness and the time each pixel first got blood.
The game stamps the pixels as their time comes (the impact in ~0.15 s, then the drips running down, exactly as recorded).
File: 'BFC2', u16 w, u16 h, f32 cx, cy (impact centre), f32 impw (impact width, px), f32 tunit (s per arrival step),
      then w*h bytes thickness (255 = 4.0), then w*h bytes arrival step (255 = never).
Usage: python bloodclips2.py   (writes the 9 clips + a preview sheet in %TEMP%)
"""
import os, struct, subprocess, sys, tempfile, shutil
import numpy as np
from PIL import Image, ImageFilter

SRC = os.path.expanduser('~/Videos/NVIDIA/Desktop')
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'mods', 'recomp', 'bloodclips')
VIDS = ['Desktop 2026.12.18 - 01.54.48.01.mp4', 'Desktop 2026.12.18 - 01.57.25.02.mp4', 'Desktop 2026.12.18 - 01.57.46.03.mp4',
        'Desktop 2026.12.18 - 01.58.09.04.mp4', 'Desktop 2026.12.18 - 01.58.41.05.mp4', 'Desktop 2026.12.18 - 01.58.58.06.mp4',
        'Desktop 2026.12.18 - 01.59.19.07.mp4', 'Desktop 2026.12.18 - 01.59.43.08.mp4', 'Desktop 2026.12.18 - 02.00.08.09.mp4']
FIRST = 6            # clip numbers 6..14 (1..5 are the old flipbooks)
SCALE = 0.5          # of the 1080p recording: ~1 px per 2 mm cell in the game
FPS = 60
GREY = 145.0         # the checkerboard's mean grey away from the bar
FULL = 118.0         # redness (R - max(G, B)) of solid blood on that grey


def frames(path, crop=None, scale=1.0):
    tmp = tempfile.mkdtemp()
    vf = 'fps=%d' % FPS
    if crop:
        x0, y0, x1, y1 = crop
        vf += ',crop=%d:%d:%d:%d' % (x1 - x0, y1 - y0, x0, y0)
    if scale != 1.0:
        vf += ',scale=iw*%g:ih*%g:flags=area' % (scale, scale)
    subprocess.check_call(['ffmpeg', '-v', 'error', '-y', '-i', path, '-vf', vf, os.path.join(tmp, 'f%04d.png')])
    names = sorted(os.listdir(tmp))
    for n in names:
        yield np.asarray(Image.open(os.path.join(tmp, n)).convert('RGB')).astype(np.float32)
    shutil.rmtree(tmp)


def alpha_full(a, y0=0, scale=1.0):
    """blood cover 0..1 of a frame (full or cropped); the bar's darkening is undone row by row from the grey of the checkerboard"""
    H = a.shape[0]
    red = a[..., 0] - np.maximum(a[..., 1], a[..., 2])
    rows_y = y0 + (np.arange(H) + 0.5) / scale                  # the row in the 1080p recording
    nonred = np.abs(red) < 6
    g = np.ones(H, np.float32)
    for i in range(H):
        if rows_y[i] > 880:
            v = a[i, nonred[i], 1]
            if v.size > 8:
                g[i] = max(0.08, float(np.median(v)) / GREY)
            else:
                g[i] = max(0.08, g[i - 1] if i else 1.0)
    al = np.clip((red / g[:, None] - 9.0) / (FULL - 9.0), 0, 1)
    # thin drips are DARK red: little redness, but strongly saturated (measured by redness alone they came out broken). Cover = the larger of both
    mx = np.maximum(a[..., 1], a[..., 2])
    al = np.maximum(al, np.clip(((a[..., 0] - mx) / np.maximum(a[..., 0], 24.0) - 0.10) / 0.35, 0, 1))
    al[rows_y > 1028, :] = 0                                     # the player's controls
    return al


def thickness(m):
    img = Image.fromarray((m * 255).astype(np.uint8))
    b1 = np.asarray(img.filter(ImageFilter.GaussianBlur(0.8)), np.float32) / 255.0
    b10 = np.asarray(img.filter(ImageFilter.GaussianBlur(7.0)), np.float32) / 255.0
    h = b1 * 1.0 + b10 * 1.25 * (b1 > 0.3)
    return np.clip(h, 0, 2.3)


def c_w(a):
    return a.shape[1]


def trim_bottom(keep, row, seed):
    """the recording ends at the player's bar: drips that reach it would all stop on one straight line. Each gets an end of its own, 4..75 px higher"""
    keep = keep.copy()
    row = min(row, keep.shape[0] - 1)
    while row > 0 and not keep[row].any():
        row -= 1
    rng = np.random.RandomState(100 + seed)
    xs = np.where(keep[max(0, row - 3):row + 1].any(0))[0]
    if not len(xs):
        return keep
    for run in np.split(xs, np.where(np.diff(xs) > 1)[0] + 1):
        a, b = int(run[0]), int(run[-1])
        n = int(rng.randint(4, 76))
        for y in range(row, max(0, row - n), -1):                  # up along the drip, following its lean
            lo, hi = max(0, a - 1), min(keep.shape[1], b + 2)
            on = np.where(keep[y, lo:hi])[0]
            if len(on):
                a, b = lo + int(on[0]), lo + int(on[-1])
                if b - a > 14:
                    break                                          # a blob, not a drip
                keep[y, a:b + 1] = False
    keep[row + 1:] = False
    return keep


MAXW, MINL = 10, 24                                              # a drip: at most this wide, at least this long (1080p px)


def find_drips(al):
    """thin vertical runs linked row by row: every drip of the recording as a list of (row, first column, end column)"""
    m = al > 0.5
    live, done = [], []
    for y in range(m.shape[0]):
        d = np.diff(np.concatenate([[0], m[y].astype(np.int8), [0]]))
        runs = [(int(p), int(q)) for p, q in zip(np.where(d == 1)[0], np.where(d == -1)[0]) if q - p <= MAXW]
        used, nxt = set(), []
        for c in live:
            k = next((r for r in runs if r not in used and r[0] <= c[-1][2] and r[1] >= c[-1][1]), None)
            if k:
                used.add(k); c.append((y, k[0], k[1])); nxt.append(c)
            else:
                done.append(c)
        live = nxt + [[(y, r[0], r[1])] for r in runs if r not in used]
    return [c for c in done + live if len(c) >= MINL and len(c) > 3.0 * np.median([r[2] - r[1] for r in c])]


def bake(ci, fn):
    path = os.path.join(SRC, fn)
    # 1. where the blood is: the last frames at full size, popup and bar cut away, lone specks ignored
    last = None
    for a in frames(path):
        last = a
    al = alpha_full(last)
    al[:240, 1540:] = 0                                          # the "Recording has started" popup
    m = al > 0.15

    def walk(cnt, c0, gap, need):                                # from the middle outwards while blood goes on (a gap wider than gap ends it)
        lo = hi = c0
        while lo > 0 and cnt[max(0, lo - gap):lo].max(initial=0) >= need:
            lo -= 1
            while lo > 0 and cnt[lo] < need and cnt[max(0, lo - gap):lo].max(initial=0) >= need:
                lo -= 1
        while hi < len(cnt) - 1 and cnt[hi + 1:hi + 1 + gap].max(initial=0) >= need:
            hi += 1
            while hi < len(cnt) - 1 and cnt[hi] < need and cnt[hi + 1:hi + 1 + gap].max(initial=0) >= need:
                hi += 1
        return lo, hi

    colc = m.sum(0)
    cm = np.cumsum(colc) / max(1, colc.sum())
    xa, xb = walk(colc, int(np.searchsorted(cm, 0.5)), 40, 2)
    rowc = m[:, xa:xb + 1].sum(1)
    rm = np.cumsum(rowc) / max(1, rowc.sum())
    ya, yb = walk(rowc, int(np.searchsorted(rm, 0.5)), 40, 1)
    x0, x1 = max(0, xa - 14), min(1920, xb + 15)
    y0, y1 = max(0, ya - 14), min(1040, yb + 15)
    x0 -= x0 % 2; y0 -= y0 % 2; x1 -= (x1 - x0) % 2; y1 -= (y1 - y0) % 2
    # 2. the cropped, scaled frames. Blood on the wall stays: a pixel's time is the frame after the last one it was bare (blood still in
    #    the air crosses pixels and leaves them; compression noise flickers), and only what is there at the end counts
    off = None
    for fi, a in enumerate(frames(path, (x0, y0, x1, y1), SCALE)):
        c = alpha_full(a, y0, SCALE)
        if x1 > 1540 and y0 < 240:                                # the popup inside the crop
            px0 = int(max(0, (1540 - x0) * SCALE)); py1 = int(max(0, (240 - y0) * SCALE))
            c[:py1, px0:] = 0
        if off is None:
            off = np.zeros(c.shape, np.int32)
        off[c < 0.10] = fi
    endc = c
    # 3. the drips leave the picture: the game draws them as smooth lines of its own (his pick 2026-12-18: the mixed kind), from these traces
    full = al[y0:y1, x0:x1].copy()
    dr = find_drips(full)
    width = [float(np.median([full[r[0], max(0, r[1] - 2):r[2] + 2].sum() for r in c])) for c in dr]
    for c in dr:
        for y, p0, p1 in c[3:]:
            full[y, max(0, p0 - 2):p1 + 2] = 0
    endc = np.asarray(Image.fromarray((full * 255).astype(np.uint8)).resize((c_w(off), off.shape[0]), Image.BOX), np.float32) / 255.0
    keep = endc > 0.10
    keep = trim_bottom(keep, int((1028 - y0) * SCALE) - 2, ci)
    th = thickness(np.where(keep, endc, 0.0))
    th = np.maximum(th, np.where(keep, 0.28 + endc, 0.0))         # a thin drip is solid blood too: not paler than its cover
    arr = np.where(keep, off + 1, -1)
    t0 = int(arr[keep].min()) if keep.any() else 0
    arr = np.where(keep, arr - t0, -1)
    n = int(arr.max()) + 1
    # the dome spills a pixel past the cover: those pixels take the earliest time round them
    big = 10 ** 6
    a2 = np.where(arr >= 0, arr, big).astype(np.float32)
    amin = np.asarray(Image.fromarray(a2).filter(ImageFilter.MinFilter(5)), np.float32)
    arr2 = np.where(arr >= 0, arr, np.where((th > 0.05) & (amin < big), amin, -1)).astype(np.int32)
    th = np.where(arr2 >= 0, th, 0.0)
    span = max(1, int(arr2.max()))
    tunit = max(span / float(FPS) / 254.0, 1.0 / FPS / 4.0)
    step = np.where(arr2 >= 0, np.clip(np.round(arr2 / float(FPS) / tunit), 0, 254), 255).astype(np.uint8)
    # the impact: what is there in the first 0.25 s; its middle half by mass across = its width
    early = (arr2 >= 0) & (arr2 <= int(0.25 * FPS))
    w8 = np.where(early, th, 0.0)
    h, w = th.shape
    tot = float(w8.sum()) + 1e-6
    yy, xx = np.mgrid[0:h, 0:w]
    cx, cy = float((xx * w8).sum() / tot), float((yy * w8).sum() / tot)
    colm = np.cumsum(w8.sum(0)) / tot
    impw = float(np.searchsorted(colm, 0.92) - np.searchsorted(colm, 0.08))
    os.makedirs(OUT, exist_ok=True)
    out = os.path.join(OUT, 'clip%d.bin' % (FIRST + ci))
    with open(out, 'wb') as f:
        f.write(b'BFC2' + struct.pack('<HHffff', w, h, cx, cy, impw, tunit))
        f.write(np.clip(th * (255.0 / 4.0), 0, 255).astype(np.uint8).tobytes())
        f.write(step.tobytes())
        f.write(b'DRPS' + struct.pack('<HH', len(dr), 0))          # the drips, in this picture's pixels and seconds after the first blood
        for c, wd in zip(dr, width):
            ys = np.array([r[0] for r in c]); xc = np.array([(r[1] + r[2]) / 2.0 for r in c])
            xs = np.convolve(np.pad(xc, 2, 'edge'), np.ones(5) / 5, 'valid')

            def when(i):
                yy, xx = min(h - 1, int(ys[i] * SCALE)), min(w - 1, int(xc[i] * SCALE))
                return max(0.0, float(off[max(0, yy - 1):yy + 2, max(0, xx - 1):xx + 2].max() + 1 - t0) / FPS)
            a0, a1 = when(2), when(-3)
            xs = np.interp(np.linspace(0, len(xs) - 1, 24), np.arange(len(xs)), xs)
            f.write(struct.pack('<5f24f', ys[0] * SCALE, ys[-1] * SCALE, wd * SCALE, a0, max(a1, a0 + 0.25), *(xs * SCALE)))
    print('%s  %dx%d  crop %d..%d x %d..%d  %d frames (%.2f s)  impact centre %.0f %.0f width %.0f px  %d KB' % (
        os.path.basename(out), w, h, x0, x1, y0, y1, n, span / float(FPS), cx, cy, impw, os.path.getsize(out) // 1024))
    print('    %d drips, longest %d px of the recording' % (len(dr), max([c[-1][0] - c[0][0] for c in dr] + [0])))
    return th, step, tunit, cx, cy


def bake_impacts():
    """the 12 impacts of his picture (tools/blood_ref/impacts12.png) -> clip15..clip26: no drips, spreading from the centre in 0.16 s"""
    s = np.asarray(Image.open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'blood_ref', 'impacts12.png')).convert('RGB')).astype(np.float32)
    for k in range(12):
        X, Y = 20 + 248 * (k % 6), 14 + 248 * (k // 6)
        t = s[Y:Y + 232, X:X + 232]
        cov = np.clip((250.0 - np.minimum(t[..., 1], t[..., 2])) / 175.0, 0, 1)
        cov[:25, :140] = 0                                       # the name label
        if k == 5:
            cov[198:, 180:] = 0                                  # the "Free" badge
        cov[:4] = cov[-4:] = 0; cov[:, :4] = cov[:, -4:] = 0
        cov[cov < 0.06] = 0
        im = Image.fromarray((cov * 255).astype(np.uint8)).resize((464, 464), Image.LANCZOS).filter(ImageFilter.UnsharpMask(2, 130, 2))
        cov = np.asarray(im, np.float32) / 255.0
        yy, xx = np.where(cov > 0.6)
        cx, cy = float(np.median(xx)), float(np.median(yy))
        yy, xx = np.where(cov > 0.15)
        x0, x1, y0, y1 = max(0, xx.min() - 3), xx.max() + 4, max(0, yy.min() - 3), yy.max() + 4
        cov = cov[y0:y1, x0:x1]; cx -= x0; cy -= y0
        h, w = cov.shape
        th = np.where(cov > 0.05, np.maximum(1.3 * np.power(np.maximum(cov, 1e-4), 0.7), thickness(cov) * (cov > 0.3)), 0.0)
        yy, xx = np.mgrid[0:h, 0:w]
        d = np.hypot(xx - cx, yy - cy) / 300.0
        tunit = 0.16 / 254.0
        step = np.where(th > 0.02, np.clip(254.0 * (1.0 - np.sqrt(np.clip(1.0 - d, 0, 1))), 0, 254), 255).astype(np.uint8)
        fn = os.path.join(OUT, 'clip%d.bin' % (15 + k))
        with open(fn, 'wb') as f:
            f.write(b'BFC2' + struct.pack('<HHffff', w, h, cx, cy, 100.0, tunit))
            f.write(np.clip(th * (255.0 / 4.0), 0, 255).astype(np.uint8).tobytes())
            f.write(step.tobytes())
        print('clip%d.bin  impact %d  %dx%d  centre %.0f %.0f' % (15 + k, k + 1, w, h, cx, cy))


def main():
    bake_impacts()
    rows = []
    T = 300
    for ci, fn in enumerate(VIDS):
        th, step, tunit, cx, cy = bake(ci, fn)
        tiles = []
        for t in (0.05, 0.15, 0.6, 1.5, 99.0):                     # what the wall shows at these seconds
            vis = (step != 255) & (step.astype(np.float32) * tunit <= t)
            k = np.clip(np.where(vis, th, 0.0) / 1.6, 0, 1)[..., None]
            rgb = (np.array([200, 200, 200]) * (1 - k) + np.array([110, 8, 8]) * k).astype(np.uint8)
            im = Image.fromarray(rgb)
            s = T / float(max(im.size))
            im = im.resize((max(1, int(im.size[0] * s)), max(1, int(im.size[1] * s))), Image.LANCZOS)
            tile = Image.new('RGB', (T, T), (255, 255, 255))
            tile.paste(im, ((T - im.size[0]) // 2, 0))
            tiles.append(np.asarray(tile))
        rows.append(np.concatenate(tiles, axis=1))
    sheet = os.path.join(tempfile.gettempdir(), 'bloodclips2_sheet.png')
    Image.fromarray(np.concatenate(rows, axis=0)).save(sheet)
    print('sheet', sheet)


if __name__ == '__main__':
    main()
