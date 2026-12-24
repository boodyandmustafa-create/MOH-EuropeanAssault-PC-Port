# hold pose from the template with the bandage on the forearm: python -I hold_render3.py out.png progress [dx dy dz]
import sys, numpy as np
sys.path.insert(0, '.')
import pose_render as pr, hand_preview as h, bnd_mesh as bm
hdr, B = pr.readpose(r'..\..\mods\recomp\heal\hand_pose.txt')
prog = float(sys.argv[2])
hold = np.array([-0.164, 0.035, -0.119])
if len(sys.argv) > 5: hold = np.array([float(x) for x in sys.argv[3:6]])
N = np.array([0, -0.95, -0.25]); Fd = np.array([-0.95, -0.2, -0.2])
class A: pass
a = A(); n0 = hdr['NEEDLE'] * -1; a.n0 = n0 / np.linalg.norm(n0); a.f0 = hdr['FOREARM'] / np.linalg.norm(hdr['FOREARM'])
R = h.orient(a, N, Fd)
p = hdr['PIVOT']; tgt = np.array([0.064, -0.115, 0.619]) + hold
f = lambda c: (c - p) @ R.T + tgt
dr = [(f(cam), m['idx'][ok[m['idx']].all(axis=1)], col) for nv, m, cam, ok, col in pr.cams(B)]
PM = B[(343, 12)]
meshes, C = bm.mesh(prog)
for V, T, col in meshes:
    dr.append((f(V @ PM[:, :3].T + PM[:, 3]), T, col))
print('roll centre camera', f(C @ PM[:, :3].T + PM[:, 3]).round(3))
img = h.render(dr, 1280, 720); img.save(sys.argv[1])
