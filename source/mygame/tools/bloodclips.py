"""Bake the reference blood clips into thickness flipbooks for blood_flow.c (mods\\recomp\\bloodclips\\clipN.bin).
Usage: python bloodclips.py            (reads the 5 mp4 files from Downloads, writes mods\\recomp\\bloodclips\\*.bin + a preview sheet)
File: 'BFC1', u16 w, u16 h, u16 nframes, u16 fps, f32 cx, f32 cy (impact centre in the crop), then nframes * w*h bytes (255 = thickness 4.0).
"""
import os, struct, subprocess, sys, tempfile, shutil
import numpy as np
from PIL import Image, ImageFilter

DL = os.path.expanduser('~/Downloads')
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'mods', 'bloodclips')
CLIPS = [  # file, key (green / black), start s, max length s
    ('bloodsplatter (online-video-cutter.com).mp4', 'green', 0.0, 6.0),
    ('bloodsplatter (online-video-cutter.com) (1).mp4', 'green', 0.0, 6.0),
    ('bloodsplatter (online-video-cutter.com) (2).mp4', 'green', 0.0, 6.0),
    ('bloodanim3.mp4', 'black', 0.0, 6.0),
    ('bloodanim.mp4', 'black', 0.0, 6.0),
]
FPS = 10
MAXSIDE = 224


def alpha_of(a, key):
    a = a.astype(np.float32)
    if key == 'green':
        r = np.clip((255.0 - a[..., 1]) / 215.0, 0, 1)
    else:
        r = np.clip((a[..., 0] - np.maximum(a[..., 1], a[..., 2]) * 1.0) / 55.0, 0, 1)
    return r


def thickness(m):
    img = Image.fromarray((m * 255).astype(np.uint8))
    b1 = np.asarray(img.filter(ImageFilter.GaussianBlur(1.0)), np.float32) / 255.0
    b10 = np.asarray(img.filter(ImageFilter.GaussianBlur(9.0)), np.float32) / 255.0
    h = b1 * 1.0 + b10 * 1.25 * (b1 > 0.3)               # a rounded dome inside, nothing outside the edge
    return np.clip(h, 0, 2.3)


def main():
    os.makedirs(OUT, exist_ok=True)
    sheets = []
    for ci, (fn, key, t0, tl) in enumerate(CLIPS):
        tmp = tempfile.mkdtemp()
        subprocess.check_call(['ffmpeg', '-v', 'error', '-y', '-ss', str(t0), '-t', str(tl), '-i', os.path.join(DL, fn),
                               '-vf', 'fps=%d' % FPS, os.path.join(tmp, 'f%04d.png')])
        names = sorted(os.listdir(tmp))
        ms = [alpha_of(np.asarray(Image.open(os.path.join(tmp, n)).convert('RGB')), key) for n in names]
        shutil.rmtree(tmp)
        if key == 'black':                                   # the background is not exactly black: ignore the faint noise
            ms = [np.where(m > 0.12, m, 0.0) for m in ms]
        fin = ms[-1]
        tot = [float(m.sum()) for m in ms]
        first = next((i for i, t in enumerate(tot) if t > 30), 0)
        last = len(ms) - 1
        for i in range(len(ms) - 1, first, -1):               # the end: when the picture stops changing
            if float(np.abs(ms[i] - fin).sum()) > 0.012 * max(tot[-1], 1):
                last = min(i + 2, len(ms) - 1)
                break
        ms = ms[first:last + 1]
        if len(ms) < 3:
            ms = ms + [fin]
        un = np.max(np.stack(ms), axis=0)
        ys, xs = np.where(un > 0.3)
        x0, x1, y0, y1 = xs.min() - 3, xs.max() + 4, ys.min() - 3, ys.max() + 4
        H, W = un.shape
        x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, W), min(y1, H)
        sc = min(1.0, MAXSIDE / float(max(x1 - x0, y1 - y0)))
        w, h = int((x1 - x0) * sc), int((y1 - y0) * sc)
        fr = []
        for m in ms:
            c = Image.fromarray((m[y0:y1, x0:x1] * 255).astype(np.uint8)).resize((w, h), Image.LANCZOS)
            fr.append(thickness(np.asarray(c, np.float32) / 255.0))
        # the impact centre: the centre of mass of the first solid frame
        f1 = fr[min(2, len(fr) - 1)]
        yy, xx = np.mgrid[0:h, 0:w]
        tw = float(f1.sum()) + 1e-6
        cx, cy = w / 2.0, float((yy * f1).sum() / tw)
        path = os.path.join(OUT, 'clip%d.bin' % (ci + 1))
        with open(path, 'wb') as f:
            f.write(b'BFC1' + struct.pack('<HHHHff', w, h, len(fr), FPS, cx, cy))
            for a in fr:
                f.write(np.clip(a * (255.0 / 4.0), 0, 255).astype(np.uint8).tobytes())
        print(path, w, h, len(fr), 'frames', 'centre %.0f %.0f' % (cx, cy), os.path.getsize(path) // 1024, 'KB')
        pick = [0, len(fr) // 4, len(fr) // 2, 3 * len(fr) // 4, len(fr) - 1]
        row = np.concatenate([np.pad(np.clip(fr[i] * (255.0 / 2.7), 0, 255).astype(np.uint8), ((0, MAXSIDE - h), (0, MAXSIDE - w))) for i in pick], axis=1)
        sheets.append(row)
    Image.fromarray(np.concatenate(sheets, axis=0)).save(os.path.join(tempfile.gettempdir(), 'bloodclips_sheet.png'))
    print('sheet', os.path.join(tempfile.gettempdir(), 'bloodclips_sheet.png'))


main()
