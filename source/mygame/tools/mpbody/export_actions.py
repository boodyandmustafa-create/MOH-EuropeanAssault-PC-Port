"""actions.bin: the multiplayer soldier's one-shot actions for the third person body.
   python tools/mpbody/export_actions.py      (run in mygame)
   MPC1, n, then per clip: kind, type (hold type 0..3, 4 = any), stance, aim, frames, rate; frames x 20 x 3x4: the 19 bones of mpanim.bin
   (S * G * invBind), then the weapon socket. The root's motion and turn are taken out. Pelvis and legs are turned so that the first and the last
   frame face the walk, like mpa_face_clip does with the loops; the upper body is as recorded (the same space as holds.bin)."""
import json, struct, numpy as np, math, sys
sys.path.insert(0, 'tools/mpbody')
from export_holds import D, S, NAME, PAR, LOC, INV, OBJ, qm
J19 = ['JO_pelvis', 'JO_thoracic', 'JO_head', 'JO_clavicleScapula_L', 'JO_shoulder_L', 'JO_elbow_L', 'JO_wrist_L',
       'JO_clavicleScapula_R', 'JO_shoulder_R', 'JO_elbow_R', 'JO_wrist_R',
       'JO_hip_L', 'JO_knee_L', 'JO_ankle_L', 'JO_ball_L', 'JO_hip_R', 'JO_knee_R', 'JO_ankle_R', 'JO_ball_R']
JI = [NAME.index(n) for n in J19]
FIRE, RELOAD, MELEE, HIT, THROW, JUMP, S2C, C2S, C2P, P2C, S2P, P2S, TURNL, TURNR = range(14)
C = []
def add(kind, ty, *rows):                      # rows: one entry per stance: clip or (hip clip, aim clip)
    for st, r in enumerate(rows):
        for aim, c in enumerate(r if isinstance(r, tuple) else (r,)):
            if c: C.append((kind, ty, st, aim, c))
add(FIRE, 0, ('c5479c2e', 'ffd216c5'), ('ba2ce313', 'f4370b9c'), 'fd0c11e2')
add(FIRE, 1, ('1c88c186', 'c307f768'), ('0bd958fb', '17d71e8e'), 'b819758b')
add(FIRE, 2, ('1426d69f', 'c92043dd'), ('bad01254', '8e69b1f5'))
add(FIRE, 3, ('f8368f4e', 'd7db341c'), ('ef671633', '57345f32'), 'acc5b6ff')
add(RELOAD, 0, 'f4b260dc', 'f5c0e690', '1d5b5b6b')
add(RELOAD, 1, '411a8325', 'a73dbdbb', '68d237d7')
add(RELOAD, 2, '94909de9', '72b7a377')
add(RELOAD, 3, 'f19b40a9', '17bc7e37', 'd853f45b')
add(MELEE, 0, 'ce47cdfc', 'd9165481')
add(MELEE, 1, 'a32b4699', 'b47adfe4')
add(MELEE, 3, '47950851', '50c4912c')
add(HIT, 0, '5f6fe8c0', 'eb684e1a', 'e2a5840e')
add(HIT, 1, '708fc90b', 'c4886fd1', 'cd45a5c5')
add(HIT, 2, '7a5da110', 'ce5a07ca')
add(HIT, 3, 'bbff2059', '0ff88683', '06354c97')
add(THROW, 4, 'c0633345', 'd732aa38', '93f968c1')
for ty, l in ((0, ('8c55de31', '79bc8560', '0501f8c6', '83958a68', '21a22c48', 'fcfef555', '22742ed3')),
              (1, ('80cc2528', '8d61b735', 'f1dcca93', '7748b83d', 'd57f1e1d', '0823c700', 'd6a91c86')),
              (3, ('05626519', '3fa46a3c', '4319179a', 'c58d6534', '67bac314', 'bae61a09', '646cc18f'))):
    for k, c in enumerate(l): C.append((JUMP + k, ty, 0, 0, c))
add(TURNL, 0, '72ee92ae', '5c4dceb6', '98684fcc')
add(TURNR, 0, 'c228b202', 'ec8bee1a', '28ae6f60')

def load(clip):
    c = json.load(open(D + 'animations/73584a12/%s.json' % clip)); tr = {t['joint_name']: t for t in c['tracks']}
    tk = np.array(c['times']); fr = []
    for f in range(len(tk)):
        G = []
        for i, nm in enumerate(NAME):
            M = LOC[i].copy()
            if nm in tr:
                M = np.eye(4); M[:3, :3] = qm(tr[nm]['rotations'][f]); M[:3, 3] = tr[nm]['translations'][f]
                if i == 0:
                    if f == 0: R0 = M[:3, :3].copy()
                    M[:3, 3] = 0; M[:3, :3] = R0
            G.append(M if PAR[i] < 0 else G[PAR[i]] @ M)
        fr.append([S * (G[j] @ INV[j])[:3] for j in JI] + [S * G[OBJ][:3]])
    fr = np.array(fr); m = max(2, int(round(c['duration'] * 30)) + 1); out = np.zeros((m,) + fr.shape[1:])
    for k in range(m):
        t = min(k / 30, tk[-1]); i = min(max(int(np.searchsorted(tk, t, side='right')) - 1, 0), len(tk) - 1); j = min(i + 1, len(tk) - 1)
        u = (t - tk[i]) / (tk[j] - tk[i]) if tk[j] > tk[i] else 0
        out[k] = fr[i] + (fr[j] - fr[i]) * u
    return out

yaw = lambda m: math.atan2(m[1, 0], m[0, 0])
wrap = lambda a: (a + math.pi) % (2 * math.pi) - math.pi
def rot(m, a, c):
    r = np.array([[math.cos(a), -math.sin(a)], [math.sin(a), math.cos(a)]]); m = m.copy()
    t = m[..., :2, 3] - c; m[..., :2, :3] = r @ m[..., :2, :3]; m[..., :2, 3] = t @ r.T + c
    return m
def ly(x): a = yaw(x[11]); return a + .5 * wrap(yaw(x[15]) - a)
def face(F):
    n = len(F); p0, p1, l0, l1 = yaw(F[0][0]), yaw(F[-1][0]), ly(F[0]), ly(F[-1])
    for k, x in enumerate(F):
        u = k / (n - 1); c = x[0, :2, 2] * .96 + x[0, :2, 3]
        x[0] = rot(x[0], -(p0 + wrap(p1 - p0) * u), c); x[11:19] = rot(x[11:19], -(l0 + wrap(l1 - l0) * u), c)
    return F
ALL = {}
def build():
    for kind, ty, st, aim, c in C: ALL[kind, ty, st, aim] = face(load(c))
    return ALL
if __name__ == '__main__':
    build()
    with open('mods/recomp/fpbody/actions.bin', 'wb') as f:
        f.write(struct.pack('<4sI', b'MPC1', len(ALL)))
        for (k, ty, st, aim), a in ALL.items():
            f.write(struct.pack('<IIIIIf', k, ty, st, aim, len(a), 30.0)); f.write(a.astype('<f4').tobytes())
            z = a[:, 0, 2, 2] * .96 + a[:, 0, 2, 3]
            foot = np.minimum((a[:, 14, 2, :] @ [0.1, .1, 0, 1]), (a[:, 18, 2, :] @ [-.1, .1, 0, 1]))
            print(k, ty, st, aim, 'n', len(a), 'pelvis z %.2f>%.2f min %.2f max %.2f' % (z[0], z[-1], z.min(), z.max()), 'foot z %.2f..%.2f' % (foot.min(), foot.max()),
                  'barrel', (a[0, 19, :, 1] / S).round(2), 'hand travel L %.2f R %.2f' % tuple(np.ptp(a[:, b, :, :] @ [x, 0, 1.01, 1], axis=0).max() for b, x in ((6, -.54), (10, .54))))
    print(len(ALL), 'clips')
