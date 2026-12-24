# Offline preview of the heal hand: renders the game's own arm meshes (mesh_dump) with the same transform heal_hand_edit (nv2a_pb_exec.c) applies.
# python -I hand_preview.py out.png  -> a contact sheet of poses.   Everything is in camera metres (x right, y up, z forward).
import os, struct, sys
import numpy as np
from PIL import Image, ImageDraw

DUMP = r'C:\moh-port\mygame\mesh_dump'
HAND = 0xa4b822166fde094f
TANH, TANV = 1.12, 0.63


def load(fn):
    b = open(os.path.join(DUMP, fn), 'rb').read()
    magic, nv, nt, mask, nins, nattr = struct.unpack('<6I', b[:24])
    th, tw, tH = struct.unpack('<QII', b[24:40])
    cst = np.frombuffer(b[40:40 + 192 * 16], dtype='<f4').reshape(192, 4).astype(np.float64)
    off = 40 + 192 * 16
    vd = np.frombuffer(b[off:off + nv * nattr * 16], dtype='<f4').reshape(nv, nattr, 4).astype(np.float64)
    off += nv * nattr * 16
    idx = np.frombuffer(b[off:off + nt * 12], dtype='<u4').reshape(nt, 3).astype(np.int64)
    return dict(name=fn, nv=nv, th=th, cst=cst, vd=vd, idx=idx)


def frame(cst):
    """camera frame from K = c[164..167]: returns F (columns right, up, fwd in object space), eye, scale"""
    rows = [cst[164], cst[165], cst[167]]
    n = [r[:3] for r in rows]
    w = [r[3] for r in rows]
    ln = [np.linalg.norm(x) for x in n]
    d = [n[i] / ln[i] for i in range(3)]
    d[0] = d[0] - d[2] * d[0].dot(d[2]); d[0] /= np.linalg.norm(d[0])
    d[1] = d[1] - d[2] * d[1].dot(d[2]); d[1] = d[1] - d[0] * d[1].dot(d[0]); d[1] /= np.linalg.norm(d[1])
    eye = np.linalg.solve(np.array(n), -np.array(w))
    F = np.stack(d, axis=1)
    return F, eye, ln[2]


def skin(m):
    """bind positions -> camera metres, via the bone rows"""
    cst = m['cst']
    p = m['vd'][:, 0, :3]
    rows = (m['vd'][:, 4, 0] + 96.5).astype(int)
    ph = np.concatenate([p, np.ones((len(p), 1))], axis=1)
    o = np.stack([np.einsum('ij,ij->i', cst[rows + a], ph) for a in range(3)], axis=1)
    F, eye, s = frame(cst)
    cam = s * (o - eye) @ F
    return cam, rows, F, eye, s


def bone_mat(cst, row):
    return cst[row:row + 3]          # 3x4: object = M @ (x,y,z,1)


def rot_between(a, b, f=1.0):
    ax = np.cross(a, b); sn = np.linalg.norm(ax); cs = a.dot(b)
    if sn < 1e-6:
        return np.eye(3)
    ax /= sn; th = np.arctan2(sn, cs) * f
    K = np.array([[0, -ax[2], ax[1]], [ax[2], 0, -ax[0]], [-ax[1], ax[0], 0]])
    return np.eye(3) + np.sin(th) * K + (1 - np.cos(th)) * K @ K


def rot_axis(ax, ang):
    ax = ax / np.linalg.norm(ax)
    K = np.array([[0, -ax[2], ax[1]], [ax[2], 0, -ax[0]], [-ax[1], ax[0], 0]])
    return np.eye(3) + np.sin(ang) * K + (1 - np.cos(ang)) * K @ K


def syringe(c, k, uv=(0, 0)):
    """the syringe pieces in bind coordinates (same numbers as hh_syr_build): list of (verts, tris, colour)"""
    parts = [(-0.050, 0.020, 0.0105, 0.0105, (150, 150, 140), True), (-0.064, -0.050, 0.0140, 0.0140, (210, 210, 200), True),
             (0.020, 0.034, 0.0070, 0.0040, (210, 210, 200), False), (0.034, 0.100, 0.0024, 0.0004, (235, 235, 235), False)]
    out = []
    SEG = 10
    for z0, z1, r0, r1, col, caps in parts:
        V = []
        for z, r in ((z0, r0), (z1, r1)):
            for i in range(SEG):
                a = 2 * np.pi * i / SEG
                V.append([c[0] + np.cos(a) * r * k, c[1] + np.sin(a) * r * k, c[2] + z * k])
        T = []
        for i in range(SEG):
            a, b, c2, d = i, (i + 1) % SEG, SEG + i, SEG + (i + 1) % SEG
            T += [(a, b, c2), (b, d, c2)]
        V = np.array(V)
        out.append((V, np.array(T), col))
    return out


def render(draws, W=640, H=360, bg=(30, 32, 36)):
    """draws: list of (cam verts Nx3, tris Mx3, colour). painter's algorithm."""
    img = Image.new('RGB', (W, H), bg)
    dr = ImageDraw.Draw(img)
    tris = []
    for V, T, col in draws:
        for t in T:
            P = V[t]
            z = P[:, 2]
            if (z < 0.05).any():
                continue
            nrm = np.cross(P[1] - P[0], P[2] - P[0])
            ln = np.linalg.norm(nrm)
            sh = 0.55 + 0.45 * abs(nrm[1] / ln if ln > 0 else 0)
            tris.append((z.mean(), P, tuple(int(c * sh) for c in col)))
    tris.sort(key=lambda x: -x[0])
    for _, P, col in tris:
        pts = [(W / 2 + (p[0] / p[2]) / TANH * W / 2, H / 2 - (p[1] / p[2]) / TANV * H / 2) for p in P]
        dr.polygon(pts, fill=col)
    # screen bottom marker
    dr.rectangle([0, H - 2, W, H], fill=(80, 0, 0))
    return img


class Arm:
    def __init__(self):
        self.parts = []
        for fn, col in (('m897f256c_706v_1979t.bin', (205, 150, 120)), ('m09e1222c_234v_600t.bin', (190, 140, 110)), ('m34bf502a_343v_1092t.bin', (95, 100, 60))):
            m = load(fn)
            cam, rows, F, eye, s = skin(m)
            m['cam'] = cam; m['col'] = col
            self.parts.append(m)
        h = self.parts[0]
        self.F, self.eye, self.s = h['cam'], None, None
        # palm: biggest bone of the hand batch
        rows = (h['vd'][:, 4, 0] + 96.5).astype(int)
        u, n = np.unique(rows, return_counts=True)
        self.prow = u[np.argmax(n)]
        sel = rows == self.prow
        self.pbind = h['vd'][sel, 0, :3].mean(axis=0)
        self.cst = h['cst']
        self.Fm, self.e, self.sc = frame(self.cst)
        self.p = np.mean(np.vstack([m['cam'] for m in self.parts[:1]]), axis=0)
        M = bone_mat(self.cst, self.prow)
        lin = M[:, :3]
        self.n0 = self.cam_dir(lin[:, 2])           # bind +z
        self.f0 = self.cam_dir(lin[:, 0])           # bind +x (towards the elbow of the left arm)
        self.pn0 = self.cam_dir(-lin[:, 1])         # bind -y (palm side)

    def cam_dir(self, od):
        v = self.Fm.T @ od
        return v / np.linalg.norm(v)

    def pose(self, d, R):
        """camera -> camera: c' = R (c - p) + p + d"""
        return lambda c: (c - self.p) @ R.T + self.p + d

    def draws(self, d, R, syr=(-0.035, -0.045, 0.0, 1.0), roll=0.0):
        f = self.pose(np.asarray(d, float), R)
        out = []
        for m in self.parts:
            out.append((f(m['cam']), m['idx'], m['col']))
        M = bone_mat(self.cst, self.prow)
        c = self.pbind + np.array(syr[:3])
        for V, T, col in syringe(c, syr[3]):
            o = (M @ np.concatenate([V.T, np.ones((1, len(V)))], axis=0)).T
            cam = self.sc * (o - self.e) @ self.Fm
            out.append((f(cam), T, col))
        return out


def orient(arm, N, Fd=None):
    """rotation that takes the hand's (needle n0, elbow f0) to (N, Fd); Fd optional (None: turn n0 to N only)"""
    N = np.asarray(N, float); N /= np.linalg.norm(N)
    if Fd is None:
        return rot_between(arm.n0, N)
    Fd = np.asarray(Fd, float); Fd = Fd - N * Fd.dot(N); Fd /= np.linalg.norm(Fd)
    f0 = arm.f0 - arm.n0 * arm.f0.dot(arm.n0); f0 /= np.linalg.norm(f0)
    B0 = np.stack([arm.n0, f0, np.cross(arm.n0, f0)], axis=1)
    B1 = np.stack([N, Fd, np.cross(N, Fd)], axis=1)
    return B1 @ B0.T


if __name__ == '__main__':
    arm = Arm()
    print('hand centre (cam) %s  expect ~ 0.064 -0.115 0.619' % np.round(arm.p, 3))
    print('needle axis n0', np.round(arm.n0, 3), 'expect ~ 0.113 -0.925 0.362')
    print('elbow axis f0', np.round(arm.f0, 3), 'palm normal', np.round(arm.pn0, 3), 'expect ~0.808 -0.127 -0.575')
    out = sys.argv[1] if len(sys.argv) > 1 else 'preview.png'
    img = render(arm.draws((0, 0, 0), np.eye(3)))
    img.save(out)
