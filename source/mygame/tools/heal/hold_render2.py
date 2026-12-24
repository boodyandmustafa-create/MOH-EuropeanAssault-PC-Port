# the hold pose from the template with the SYRETTE (same profile as nv2a_pb_exec.c s_syr_prof):
#   python -I hold_render2.py out.png ox oy oz size [dx dy dz of the hand's hold, default -0.064 -0.015 -0.17]
import sys, numpy as np
sys.path.insert(0, '.')
import pose_render as pr, hand_preview as h
from PIL import Image

PROF = [(0.098, .0002, .0002), (0.050, .0009, .0009), (0.050, .0042, .0042), (0.044, .0046, .0046), (0.036, .0040, .0040), (0.027, .0078, .0078),
        (0.024, .0080, .0080), (-0.030, .0086, .0086), (-0.046, .0105, .0016), (-0.056, .0105, .0011)]
COL = [(200, 200, 200), (200, 200, 200), (150, 150, 150), (150, 150, 150), (150, 150, 150), (150, 150, 150), (222, 210, 190), (222, 210, 190), (150, 150, 150)]


def syrette(c, k, SEG=12):
    out = []
    for i in range(len(PROF) - 1):
        V = []
        for z, rx, ry in (PROF[i], PROF[i + 1]):
            for j in range(SEG):
                a = 2 * np.pi * j / SEG
                V.append([c[0] + np.cos(a) * rx * k, c[1] + np.sin(a) * ry * k, c[2] + z * k])
        T = []
        for j in range(SEG):
            a, b, c2, d = j, (j + 1) % SEG, SEG + j, SEG + (j + 1) % SEG
            T += [(a, b, c2), (b, d, c2)]
        out.append((np.array(V), np.array(T), COL[i]))
    return out


hdr, B = pr.readpose(r'..\..\mods\recomp\heal\hand_pose.txt')
ox, oy, oz, sz = [float(x) for x in sys.argv[2:6]]
hold = np.array([-0.064, -0.015, -0.17])
if len(sys.argv) > 8:
    hold = np.array([float(x) for x in sys.argv[6:9]])
N = np.array([0, -0.95, -0.25]); Fd = np.array([-0.95, -0.2, -0.2])


class A: pass


a = A(); n0 = hdr['NEEDLE'] * (-1 if sz < 0 else 1); a.n0 = n0 / np.linalg.norm(n0); a.f0 = hdr['FOREARM'] / np.linalg.norm(hdr['FOREARM'])
R = h.orient(a, N, Fd)
p = hdr['PIVOT']; tgt = np.array([0.064, -0.115, 0.619]) + hold
f = lambda c: (c - p) @ R.T + tgt
dr = [(f(cam), m['idx'][ok[m['idx']].all(axis=1)], col) for nv, m, cam, ok, col in pr.cams(B)]
for nv, m, cam, ok, col in pr.cams(B):
    if nv == 706:
        rows = (m['vd'][:, 4, 0] + 96.5).astype(int); u, n = np.unique(rows, return_counts=True); prow = u[np.argmax(n)]
        pb = m['vd'][rows == prow, 0, :3].mean(axis=0); PM = B[(706, prow)]
c = pb + np.array([ox, oy, oz])
for V, T, col in syrette(c, sz):
    dr.append((f(V @ PM[:, :3].T + PM[:, 3]), T, col))
img = h.render(dr, 1280, 720); img.save(sys.argv[1])
