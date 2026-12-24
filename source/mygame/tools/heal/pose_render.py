# renders a mods\recomp\heal\pose_dump_*.txt / hand_pose.txt: python -I pose_render.py pose.txt out.png [syr ox oy oz size]
import sys, numpy as np
sys.path.insert(0, r'C:\moh-port\mygame\tools\heal')
import hand_preview as h
def readpose(fn):
    hdr = {}; B = {}
    for l in open(fn):
        t = l.split()
        if not t or t[0] == '#': continue
        if t[0] == 'B': B[(int(t[1]), int(t[2]))] = np.array(t[3:15], float).reshape(3, 4)
        else: hdr[t[0]] = np.array(t[1:], float)
    return hdr, B
MESH = {706: ('m897f256c_706v_1979t.bin', (205,150,120)), 234: ('m09e1222c_234v_600t.bin', (190,140,110)), 343: ('m34bf502a_343v_1092t.bin', (95,100,60))}
def cams(B):
    out = []
    for nv, (fn, col) in MESH.items():
        m = h.load(fn); p = m['vd'][:, 0, :3]; rows = (m['vd'][:, 4, 0] + 96.5).astype(int)
        cam = np.zeros_like(p); ok = np.zeros(len(p), bool)
        for r in np.unique(rows):
            M = B.get((nv, r))
            if M is None: continue
            s = rows == r
            cam[s] = p[s] @ M[:, :3].T + M[:, 3]; ok[s] = True
        out.append((nv, m, cam, ok, col))
    return out
if __name__ == '__main__':
    hdr, B = readpose(sys.argv[1])
    print({k: v.round(3) for k, v in hdr.items()}, len(B))
    syr = [float(x) for x in sys.argv[3:7]] if len(sys.argv) > 6 else None
    draws = []
    P = None
    for nv, m, cam, ok, col in cams(B):
        T = m['idx']; keep = ok[T].all(axis=1)
        draws.append((cam, T[keep], col))
        if nv == 706:
            rows = (m['vd'][:, 4, 0] + 96.5).astype(int); u, n = np.unique(rows, return_counts=True); prow = u[np.argmax(n)]
            pbind = m['vd'][rows == prow, 0, :3].mean(axis=0); PM = B[(706, prow)]
            print('palm row', prow, 'pbind', pbind.round(3))
    if syr:
        c = pbind + np.array(syr[:3])
        for V, T, col in h.syringe(c, syr[3]):
            draws.append((V @ PM[:, :3].T + PM[:, 3], T, col))
    # view from camera, plus a side view (x<->z) for inspection
    img = h.render(draws, 640, 360)
    d2 = [((np.stack([c[:, 2] * 0 + (c[:, 0] * 0 + 1) * 0, c[:, 1], c[:, 0] * 0], 1)), T, col) for c, T, col in []]
    img.save(sys.argv[2])
