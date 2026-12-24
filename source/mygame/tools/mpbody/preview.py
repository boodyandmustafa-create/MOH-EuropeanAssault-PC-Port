"""python preview.py body.bin out.png [speed_min]: side views of 6 samples (running by default) skinned on the CPU, textured flat."""
import struct, sys, numpy as np
from PIL import Image, ImageDraw


def load(path):
    d = open(path, 'rb').read()
    o = 0
    magic, nb, nt, ns, rate, nrows = struct.unpack_from('<4sIIIfI', d, o); o += 24
    texs = []
    for _ in range(nt):
        th, nlv, _z = struct.unpack_from('<QII', d, o); o += 16
        dims = [struct.unpack_from('<II', d, o + 8 * k) for k in range(nlv)]; o += 8 * nlv
        w, h = dims[0]
        texs.append(np.frombuffer(d, np.uint8, w * h * 4, o).reshape(h, w, 4))
        o += sum(a * b * 4 for a, b in dims)
    bats = []
    for _ in range(nb):
        hh, vn, nu, gn = struct.unpack_from('<QIII', d, o); o += 20
        slot = struct.unpack_from('<16I', d, o); o += 64
        ti, nins = struct.unpack_from('<II', d, o); o += 8 + nins * 16 + 768 * 4
        vin = np.frombuffer(d, np.float32, vn * nu * 4, o).reshape(vn, nu, 4); o += vn * nu * 16
        gi = np.frombuffer(d, np.uint32, gn, o); o += gn * 4
        bats.append((vin, gi, slot, ti))
    feat = np.frombuffer(d, np.float32, ns * 5, o).reshape(ns, 5); o += ns * 20
    pal = np.frombuffer(d, np.float32, ns * nb * 72 * 4, o).reshape(ns, nb, 72, 4)
    return texs, bats, feat, pal


def main():
    texs, bats, feat, pal = load(sys.argv[1])
    if len(sys.argv) > 3 and ',' in sys.argv[3]:            # a list of sample numbers
        pick = [int(x) for x in sys.argv[3].split(',')]
    else:
        smin = float(sys.argv[3]) if len(sys.argv) > 3 else 2.6
        sp = np.hypot(feat[:, 0], feat[:, 1])
        idx = np.where(sp >= smin)[0]
        i0 = idx[len(idx) // 2]
        pick = [i0 + k * 3 for k in range(6)]
    img = Image.new('RGB', (1200, 420), (40, 40, 48)); dr = ImageDraw.Draw(img)
    for k, i in enumerate(pick[:6]):
        tris = []
        for bi, (vin, gi, slot, ti) in enumerate(bats):
            P = pal[i, bi]; p = vin[:, slot[0], :3]; row = (vin[:, slot[4], 0] + 96.5).astype(int)
            W = np.stack([(P[row + j, :3] * p).sum(1) + P[row + j, 3] for j in range(3)], 1)
            uv = vin[:, slot[9], :2]; T = texs[ti]; th, tw = T.shape[:2]
            for t in range(0, len(gi), 3):
                a = gi[t:t + 3]; tri = W[a]; u, v = uv[a].mean(0)
                c = T[int((v % 1) * th) % th, int((u % 1) * tw) % tw]
                tris.append((tri[:, 0].mean(), tri, (int(c[2]), int(c[1]), int(c[0]))))
        tris.sort(key=lambda q: q[0])
        for _, tri, col in tris:     # side view: model y forward -> screen x
            dr.polygon([(100 + k * 200 + tri[j, 1] * 160, 390 - tri[j, 2] * 200) for j in range(3)], fill=col)
        dr.text((60 + k * 200, 5), 'sample %d v %.1f %.1f h %.2f' % (i, feat[i, 0], feat[i, 1], feat[i, 2]), fill=(255, 255, 255))
    img.save(sys.argv[2])


main()
