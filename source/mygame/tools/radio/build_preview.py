# Builds tools\radio\radio_preview.html: an interactive preview of Holt raising the handie-talkie with his left hand,
# with every finger joint and the wrist adjustable.
# Uses the game's own left arm meshes (mesh_dump) and the saved hand poses (mods\recomp\heal\pose_dump_*.txt).
# The page skins the meshes itself, bone by bone, so what it exports (window.exportPose()) is the same
# "B <vertex count> <row> 3x4" text the game's hand template loader reads.
#   python build_preview.py
import base64, json, os, sys, wave
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'heal'))
from pose_render import readpose, MESH  # noqa: E402
import hand_preview as h  # noqa: E402

HEAL = os.path.join(ROOT, 'mods', 'recomp', 'heal')
VOICE = os.path.join(ROOT, 'mods', 'recomp', 'holt_voice')
# (file, name shown)  -- the first one is the rifle grip (the hand before and after the radio)
POSES = [('hand_pose', 'قبضة ضيقة (يد البندقية)'),
         ('pose_dump_1796985749', 'قبضة واسعة (مقترحة)'),
         ('pose_dump_1796835494', 'قبضة متوسطة'),
         ('pose_dump_1796834033', 'يد مفتوحة (ابنِ من الصفر)')]
SYR = [-0.035, 0.030, -0.027]   # heal_anim.c: a point through the fist, in the palm bone's bind space
COLS = [(196, 144, 116), (182, 132, 106), (94, 100, 62)]


def clip(name, text):
    p = os.path.join(VOICE, name)
    with wave.open(p, 'rb') as w:
        sec = w.getnframes() / float(w.getframerate())
    return dict(sec=round(sec, 3), text=text, b64=base64.b64encode(open(p, 'rb').read()).decode('ascii'))


def rnd(a, n=6):
    return [round(float(x), n) for x in np.asarray(a).ravel()]


def main():
    read = [readpose(os.path.join(HEAL, fn + '.txt')) for fn, _ in POSES]
    bones = []   # the logical bones: the (vertex count, row) pairs that are one joint (same matrix in the rifle grip and the open hand)
    slots = []   # one per (vertex count, row): (nv, row, logical bone); each keeps its own recorded matrix

    def slot_id(k):
        for i, ks in enumerate(bones):
            a = ks[0]
            if all(np.allclose(B[a], B[k], atol=2e-4) for _, B in (read[0], read[3])):
                ks.append(k)
                break
        else:
            i = len(bones)
            bones.append([k])
        slots.append((k[0], k[1], i))
        return len(slots) - 1

    verts, vbone, tris, pts, base = [], [], [], {}, 0
    for ci, (nv, (fn, _)) in enumerate(MESH.items()):
        m = h.load(fn)
        p = m['vd'][:, 0, :3]
        rows = (m['vd'][:, 4, 0] + 96.5).astype(int)
        ids = np.full(len(p), -1)
        for r in np.unique(rows):
            k = (nv, int(r))
            if any(k not in B for _, B in read):
                continue
            s = slot_id(k)
            ids[rows == r] = s
            pts.setdefault(slots[s][2], []).append(p[rows == r])
        ok = ids >= 0
        for t in m['idx'][ok[m['idx']].all(axis=1)]:
            tris.extend([int(t[0]) + base, int(t[1]) + base, int(t[2]) + base, ci])
        verts.append(p)
        vbone.extend(int(x) for x in ids)
        base += len(p)
    assert len(bones) == 57, 'the rig table in the page is written for 57 bones, got %d' % len(bones)

    palm = 26
    pnv, prow = bones[palm][0]
    m = h.load(MESH[pnv][0])
    rows = (m['vd'][:, 4, 0] + 96.5).astype(int)
    grip_bind = m['vd'][rows == prow, 0, :3].mean(axis=0) + np.array(SYR)

    poses = []
    for (fn, label), (hdr, B) in zip(POSES, read):
        poses.append(dict(name=label, M=rnd([B[(nv, row)] for nv, row, _ in slots]),
                          pivot=rnd(hdr['PIVOT'], 5), needle=rnd(hdr['NEEDLE'], 5),
                          forearm=rnd(hdr['FOREARM'], 5), palmn=rnd(hdr['PALMN'], 5)))
    data = dict(bind=[int(x) for x in np.round(np.vstack(verts) * 10000).astype(int).ravel()], vb=vbone, tris=tris,
                cols=COLS, slots=slots, cent=[rnd(np.vstack(pts[i]).mean(axis=0), 5) for i in range(len(bones))],
                palm=palm, grip=rnd(grip_bind, 5), poses=poses,
                clips=dict(holt=clip('air_request_1.wav', 'طلب الدعم الجوي'),
                           hq=clip('hq_coming_1.wav', 'الدعم في الطريق')))
    html = open(os.path.join(HERE, 'preview_template.html'), encoding='utf-8').read()
    html = html.replace('__DATA__', json.dumps(data, separators=(',', ':'), ensure_ascii=False))
    out = os.path.join(HERE, 'radio_preview.html')
    open(out, 'w', encoding='utf-8').write(html)
    print(out, len(html) // 1024, 'KB')


if __name__ == '__main__':
    main()
