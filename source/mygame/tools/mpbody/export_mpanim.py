# python export_mpanim.py <mp_clips dir> <out mpanim.bin>
# The multiplayer avatar's own locomotion clips (bank 73584a12, skeleton 9f23b760, extracted with the community Asset Studio)
# turned into the 19 bone matrices the own body (body.bin / soldier.hib) is skinned with:
#   palette = S * G_joint(t) * invBind_joint   (checked exact against the recorded body.bin palettes, S = 1.092)
# Root motion (character_root translation) is dropped: the game moves the player. Each clip is turned about z so its hips face +Y
# (the MP rifle stance turns the legs ~70 deg to the right: his "feet point right" complaint).
# File MPA1: u32 magic, nclip, nbone | per clip: u32 stance (0 stand 1 crouch 2 prone), u32 dir (0 idle 1 fwd 2 back 3 right 4 left),
#   f32 speed m/s, u32 nframes, f32 rate (frames/s; frame n-1 wraps to frame 0), then nframes x nbone x 12 floats (3x4 rows, object space).
import json, os, struct, sys
import numpy as np

SRC, DST = sys.argv[1], sys.argv[2]
TURN = len(sys.argv) > 3 and sys.argv[3] == 'turn'   # 2026-12-16 his test: the turn broke clips -> off by default (body as recorded)
S = 1.092
SK = json.load(open(os.path.join(SRC, 'skeletons', '9f23b760.json')))['joints']
NAME = [j['name'] for j in SK]
PAR = [j['parent'] for j in SK]
LOC = [np.array(j['local_matrix']).reshape(4, 4).T for j in SK]
BIND = np.array([np.array(j['global_bind_matrix']).reshape(4, 4).T for j in SK])
INV = np.linalg.inv(BIND)
# the own body's 19 bones (export_hib.py BONES order) -> skeleton joint
JOINT = ['JO_pelvis', 'JO_thoracic', 'JO_head', 'JO_clavicleScapula_L', 'JO_shoulder_L', 'JO_elbow_L', 'JO_wrist_L',
         'JO_clavicleScapula_R', 'JO_shoulder_R', 'JO_elbow_R', 'JO_wrist_R',
         'JO_hip_L', 'JO_knee_L', 'JO_ankle_L', 'JO_ball_L', 'JO_hip_R', 'JO_knee_R', 'JO_ankle_R', 'JO_ball_R']
JI = [NAME.index(n) for n in JOINT]

CLIPS = [  # name, stance, dir, comment
    ('1267c6a6', 0, 0, 'stand idle'),
    ('004d684c', 0, 1, 'stand walk forward'),
    ('0720ac55', 0, 2, 'stand walk back'),
    ('003d6815', 0, 1, 'stand jog forward'),
    ('0750ac0c', 0, 2, 'stand jog back'),
    # ('328f33ce', 0, 1, 'stand sprint forward'),   # 2026-12-16 his test: sprint moved the body sideways; the jog at up to 2x plays instead
    ('b99eeda0', 1, 0, 'crouch idle'),
    ('06357ab3', 1, 1, 'crouch walk forward'),
    ('0158beaa', 1, 2, 'crouch walk back'),
    ('de206c7a', 2, 0, 'prone idle'),
    ('8531b37e', 2, 1, 'prone crawl forward'),
    ('825c7767', 2, 2, 'prone crawl back'),
    ('8f604940', 2, 3, 'prone crawl right'),
    ('2434da59', 2, 4, 'prone crawl left'),
]


def qm(q):
    x, y, z, w = q
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                     [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                     [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


def fk(clip):
    c = json.load(open(os.path.join(SRC, 'animations', '73584a12', clip + '.json')))
    tr = {t['joint_name']: t for t in c['tracks']}
    n = len(c['times'])
    out = np.zeros((n, len(SK), 4, 4))
    for f in range(n):
        for i, nm in enumerate(NAME):
            M = LOC[i].copy()
            t = tr.get(nm)
            if t:
                M = np.eye(4)
                M[:3, :3] = qm(t['rotations'][f])
                M[:3, 3] = t['translations'][f]
                if i == 0:
                    M[:3, 3] = 0.0                     # root motion off
            out[f, i] = M if PAR[i] < 0 else out[f, PAR[i]] @ M
    return out, c['duration'], n


recs = []
for clip, stance, dr, what in CLIPS:
    W, dur, n = fk(clip)
    P = W[:, :, :3, 3]
    hp = (P[:, NAME.index('JO_hip_L')] - P[:, NAME.index('JO_hip_R')])[:, :2].mean(0)
    face = np.degrees(np.arctan2(hp[1], hp[0])) - 90.0    # hips L->R vector points to -x when facing +y
    a = np.radians(90.0 - face) if TURN else 0.0
    R = np.eye(4)
    R[0, 0], R[0, 1], R[1, 0], R[1, 1] = np.cos(a), -np.sin(a), np.sin(a), np.cos(a)
    # travel speed from the dropped root motion (pelvis start -> end before the drop is the root translation)
    c = json.load(open(os.path.join(SRC, 'animations', '73584a12', clip + '.json')))
    rt = np.array(c['tracks'][0]['translations'])
    speed = float(np.hypot(*(rt[-1, :2] - rt[0, :2])) / dur) if dur > 0 else 0.0
    frames = np.zeros((n, len(JI), 3, 4), np.float32)
    for f in range(n):
        for b, j in enumerate(JI):
            M = S * (R @ W[f, j] @ INV[j])
            frames[f, b] = M[:3]
    loop = float(np.abs(frames[0] - frames[-1]).max())
    # keys sit at uneven times (the codec drops keys): resample to 30/s over [0, dur); the last key is the first pose again
    tk = np.array(c['times'], np.float64)
    m = max(1, int(round(dur * 30.0)))
    rs = np.zeros((m, len(JI), 3, 4), np.float32)
    for k in range(m):
        t = k / 30.0
        i = int(np.searchsorted(tk, t, side='right')) - 1
        i = min(max(i, 0), n - 1)
        if i >= n - 1 or tk[i + 1] <= tk[i]:
            rs[k] = frames[i]
        else:
            u = (t - tk[i]) / (tk[i + 1] - tk[i])
            rs[k] = frames[i] + (frames[i + 1] - frames[i]) * u
    frames, n = rs, m
    print('%s %-22s stance %d dir %d frames %3d %.2fs speed %.2f m/s turned %+5.0f deg loop gap %.3f' % (clip, what, stance, dr, n, dur, speed, np.degrees(a), loop))
    recs.append((stance, dr, speed, n, 30.0, frames))

with open(DST, 'wb') as f:
    f.write(struct.pack('<4sII', b'MPA1', len(recs), len(JI)))
    for stance, dr, speed, n, rate, frames in recs:
        f.write(struct.pack('<IIfIf', stance, dr, speed, n, rate))
        f.write(frames.astype('<f4').tobytes())
print('wrote', DST, os.path.getsize(DST), 'bytes')
