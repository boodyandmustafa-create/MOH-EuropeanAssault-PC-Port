"""holds.bin: how the multiplayer soldier holds each kind of weapon (third person body), from his own idle clips.
   python tools/mpbody/export_holds.py      (run in mygame)
   MPH1, n, then per clip: type (0 rifle/smg, 1 side magazine, 2 bazooka, 3 pistol one-handed), stance, aim (0 relaxed 1 sights), frames, rate;
   frames x 12 x 3x4: bones 0..10 of mpanim.bin (S * G * invBind), then the weapon socket (S * G of JO_object_R: grip origin, barrel +y, up z)."""
import json, os, struct, numpy as np
D = 'char_test/mp_clips/'; S = 1.092
SK = json.load(open(D + 'skeletons/9f23b760.json'))['joints']
NAME = [j['name'] for j in SK]; PAR = [j['parent'] for j in SK]
LOC = [np.array(j['local_matrix']).reshape(4, 4).T for j in SK]
INV = np.linalg.inv(np.array([np.array(j['global_bind_matrix']).reshape(4, 4).T for j in SK]))
JI = [NAME.index(n) for n in ['JO_pelvis', 'JO_thoracic', 'JO_head', 'JO_clavicleScapula_L', 'JO_shoulder_L', 'JO_elbow_L', 'JO_wrist_L',
                              'JO_clavicleScapula_R', 'JO_shoulder_R', 'JO_elbow_R', 'JO_wrist_R']]
OBJ = NAME.index('JO_object_R')
H = {0: [('7da18784', '1267c6a6'), ('d161c5f5', 'b99eeda0'), ('de206c7a', 'de206c7a')],
     1: [('7c17020a', '4c0a217f'), ('d0d7407b', 'd4f266c5'), ('f1c04db1', 'f1c04db1')],
     2: [('b19668a2', '7682567f'), ('1d562ad3', '46f56240'), ('de206c7a', 'de206c7a')],
     3: [('e50e9cc5', '877ac82d'), ('49cedeb4', '304c280d'), ('3ab0a4e3', '3ab0a4e3')]}

def qm(q):
    x, y, z, w = q
    return np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)], [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)], [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])

def load(clip):
    c = json.load(open(D + 'animations/73584a12/%s.json' % clip)); tr = {t['joint_name']: t for t in c['tracks']}
    tk = np.array(c['times']); fr = []
    for f in range(len(tk)):
        G = []
        for i, nm in enumerate(NAME):
            M = LOC[i].copy()
            if nm in tr:
                M = np.eye(4); M[:3, :3] = qm(tr[nm]['rotations'][f]); M[:3, 3] = tr[nm]['translations'][f]
                if i == 0: M[:3, 3] = 0
            G.append(M if PAR[i] < 0 else G[PAR[i]] @ M)
        fr.append([S * (G[j] @ INV[j])[:3] for j in JI] + [S * G[OBJ][:3]])
    fr = np.array(fr); m = max(1, int(round(c['duration'] * 30))); out = np.zeros((m,) + fr.shape[1:], '<f4')
    for k in range(m):
        t = k / 30; i = min(max(int(np.searchsorted(tk, t, side='right')) - 1, 0), len(tk) - 1); j = min(i + 1, len(tk) - 1)
        u = (t - tk[i]) / (tk[j] - tk[i]) if tk[j] > tk[i] else 0
        out[k] = fr[i] + (fr[j] - fr[i]) * u
    return out

if __name__ == '__main__':
    R = [(ty, st, aim, load(c)) for ty in H for st in range(3) for aim, c in enumerate(H[ty][st])]
    with open('mods/recomp/fpbody/holds.bin', 'wb') as f:
        f.write(struct.pack('<4sI', b'MPH1', len(R)))
        for ty, st, aim, a in R:
            f.write(struct.pack('<IIIIf', ty, st, aim, len(a), 30.0)); f.write(a.tobytes())
            print(ty, st, aim, len(a), 'gun', a[0, 11, :, 3].round(2), 'barrel', (a[0, 11, :, 1] / S).round(2))
