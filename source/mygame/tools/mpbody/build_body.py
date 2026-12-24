"""Build mods\\recomp\\coopbody\\body.bin (the co-op players' body, nv2a_pb_exec.c cpb_*) from a recording made with RECOMP_MPBODY_REC.

python build_body.py <mpbody_rec.bin> <out body.bin> [body batch hash prefix, default 68D587CF]

What goes in:
  - the body's batches (the multiplayer soldier: the full-body batch drawn most + the batches always drawn with it = head, hands),
    each with its vertices, indices, vertex program and the constants of its first draw;
  - their textures with a full mip chain;
  - after it 'IDL1' + 3 sample numbers: the pose a still player holds standing / crouched / prone;
  - a pose database at 30 samples a second from the body that moved most (player 2 in the recording): per sample the features the
    player's state is matched against (forward / side speed in the body's frame m/s, head top height m, turn rate rad/s) and the
    bone palette rows 0..71 of every batch (object space, rows 56..59 are the viewport and are not used).
The first recording kept rows 0..55 only: the right calf / foot / toe (rows 60, 64, 68 of the full-body batch) are then made from the
left leg, mirrored, at the moment its thigh matches the mirrored right thigh best (within 1.3 s).
"""
import struct
import sys
from collections import defaultdict

import numpy as np

import parse

RATE = 30.0


def main():
    src, dst = sys.argv[1], sys.argv[2]
    want = sys.argv[3].upper() if len(sys.argv) > 3 else '68D587CF'
    meshes, data, tex, gidx, poses = parse.load(src, keep={want, 'F847B078', '49E6C874'} if want == '68D587CF' else None)
    cnt = defaultdict(int)
    for p in poses:
        cnt[p[2]] += 1
    # the full-body batch: the multiplayer American's (68D587CF..., texture 0858875245100DA1; a 3rd argument names another hash
    # prefix), else >= 300 vertices drawn most. A recording that also has the campaign holds squad mates drawn far more often.
    pinned = [h for h in meshes if ('%016X' % h).startswith(want)]
    body = pinned[0] if pinned else max((h for h in meshes if meshes[h]['vin_n'] >= 300), key=lambda h: cnt[h])
    # companions: drawn at the same (frame, root) as the body in >= 80% of the body's draws
    key_of = defaultdict(set)
    for t, f, h, A, C, pal, K in poses:
        key_of[(f, round(A[3], 3), round(A[7], 3), round(A[11], 3))].add(h)
    nbody = sum(1 for s in key_of.values() if body in s)
    comp = [h for h in meshes if h != body and sum(1 for s in key_of.values() if body in s and h in s) >= 0.8 * nbody]
    batches = [body] + comp
    print('batches:', ' '.join('%016X (%d v)' % (h, meshes[h]['vin_n']) for h in batches))

    # per (frame, root): the palettes of every batch
    fr = defaultdict(dict)
    for t, f, h, A, C, pal, K in poses:
        if h in batches:
            fr[(f, round(A[3], 3), round(A[7], 3), round(A[11], 3))][h] = (t, A, pal)
    samples = []
    for key, d in fr.items():
        if len(d) == len(batches):
            t, A, _ = d[body]
            pals = []
            for h in batches:
                p = np.zeros((72, 4), np.float32)
                q = np.array(d[h][2], np.float32).reshape(-1, 4)
                p[:len(q)] = q
                pals.append(p)
            samples.append((t, key[0], np.array(A, np.float32).reshape(3, 4), pals))
    samples.sort(key=lambda s: (s[0], s[1]))
    # tracks by root
    tracks = []
    for s in samples:
        best, bd = None, 0.8
        for tr in tracks:
            L = tr[-1]
            d = float(np.hypot(L[2][0, 3] - s[2][0, 3], L[2][1, 3] - s[2][1, 3]))
            if d < bd and 0.0 <= s[0] - L[0] < 0.5:
                best, bd = tr, d
        if best is None:
            tracks.append([s])
        elif s[1] != best[-1][1]:
            best.append(s)

    def path(tr):
        return sum(float(np.hypot(tr[i][2][0, 3] - tr[i - 1][2][0, 3], tr[i][2][1, 3] - tr[i - 1][2][1, 3])) for i in range(1, len(tr)))
    tr = max(tracks, key=path)
    print('track: %d samples %.1f..%.1f s, path %.0f m' % (len(tr), tr[0][0], tr[-1][0], path(tr)))

    # resample at RATE (nearest), flag gaps
    times = np.array([s[0] for s in tr])
    out = []
    t = times[0]
    while t <= times[-1]:
        i = int(np.searchsorted(times, t))
        i = min(max(i, 0), len(tr) - 1)
        if i > 0 and abs(times[i - 1] - t) < abs(times[i] - t):
            i -= 1
        out.append((t, abs(times[i] - t) > 0.1, tr[i]))
        t += 1.0 / RATE
    n = len(out)
    nb = len(batches)
    A = np.array([o[2][2] for o in out])                      # n x 3 x 4
    pal = np.array([o[2][3] for o in out])                    # n x nb x 72 x 4
    gap = np.array([o[1] for o in out])
    seg = np.zeros(n, bool)
    seg[0] = True
    seg[1:] |= gap[1:] | gap[:-1]
    for i in range(1, n):                                     # a jump of the root = another stretch
        if np.hypot(*(A[i, :2, 3] - A[i - 1, :2, 3])) > 0.6:
            seg[i] = True

    # right leg from the mirrored left leg when the recording has no rows 60..71
    if not np.any(pal[:, 0, 60:72]):
        S = np.diag([-1.0, 1.0, 1.0]).astype(np.float32)

        def mir(m):                                           # 3x4 rows: S R S, S t
            r = S @ m[:, :3] @ S
            return np.hstack([r, (S @ m[:, 3:4])])
        L = {36: 52, 40: 60, 44: 64, 48: 68}
        segid = np.cumsum(seg)
        W = int(1.3 * RATE)
        for i in range(n):
            ref = pal[i, 0, 52:55]
            best, bj = 1e30, i
            for j in range(max(0, i - W), min(n, i + W + 1)):
                if segid[j] != segid[i]:
                    continue
                e = float(np.sum((mir(pal[j, 0, 36:39]) - ref) ** 2))
                if e < best:
                    best, bj = e, j
            for l, r in L.items():
                pal[i, 0, r:r + 3] = mir(pal[bj, 0, l:l + 3])
        print('right leg made from the mirrored left leg')

    # features
    pos = A[:, :, 3]
    heading = np.arctan2(A[:, 1, 0], A[:, 0, 0])              # rotation angle of the body (model +Y = forward)
    vel = np.zeros((n, 3))
    yawr = np.zeros(n)
    for i in range(n):
        a, b = max(i - 3, 0), min(i + 3, n - 1)
        while a < i and np.any(seg[a + 1:i + 1]):
            a += 1
        while b > i and np.any(seg[i + 1:b + 1]):
            b -= 1
        if b > a:
            dt = (b - a) / RATE
            vel[i] = (pos[b] - pos[a]) / dt
            dh = (heading[b] - heading[a] + np.pi) % (2 * np.pi) - np.pi
            yawr[i] = dh / dt
    vloc = np.einsum('nji,nj->ni', A[:, :, :3], vel)          # R^T v
    # head top: highest skinned vertex of all batches
    head = np.zeros(n)
    for bi, h in enumerate(batches):
        m = meshes[h]
        vin, gi = data[h]
        V = np.array(vin, np.float32).reshape(m['vin_n'], m['nused'], 4)
        p = V[:, m['slot'][0], :3]
        row = (V[:, m['slot'][4], 0] + 96.5).astype(int)
        for i in range(n):
            P = pal[i, bi]
            z = (P[row + 2, :3] * p).sum(1) + P[row + 2, 3]
            head[i] = max(head[i], float(z.max())) if bi else float(z.max())
    feat = np.stack([vloc[:, 1], vloc[:, 0], head, yawr], 1).astype(np.float32)
    # still samples where the body moves (looking around, shooting, reloading) must not stand for a player who stands still: the
    # restless ones get a large turn rate so the matcher only picks them for a turning player. Restless = pose change per second
    # over the body's bone rows above the calmest 40% of the still samples of its stance.
    mot = np.zeros(n)
    d = np.abs(np.diff(pal[:, 0, :56], axis=0)).mean(axis=(1, 2)) * RATE
    mot[1:] = d
    mot[0] = d[0]
    mot[seg] = np.inf                                         # a stretch start has no previous pose
    for i in np.where(seg)[0]:
        if i + 1 < n:
            mot[i] = mot[i + 1]
    still = np.hypot(feat[:, 0], feat[:, 1]) < 0.3
    # the pose a still player HOLDS per stance (stand, crouch, prone): the calm still sample nearest the median pose of its stance.
    # His test 2026-12-07: playing the recorded still stretches showed P2's aim sweeps, the pistol scope and reloads.
    idle = [0xFFFFFFFF] * 3
    for k, (lo, hi) in enumerate(((1.4, 9), (0.85, 1.4), (0, 0.85))):
        sel = still & (head > lo) & (head <= hi)
        if sel.sum() < 10:
            continue
        cut = np.quantile(mot[sel], 0.4)
        bad = sel & (mot > cut)
        feat[bad, 3] += 12.0
        calm = np.where(sel & ~bad)[0]
        P = pal[calm, 0, :56].reshape(len(calm), -1)
        med = np.median(P, axis=0)
        idle[k] = int(calm[np.argmin(((P - med) ** 2).sum(1))])
        print('still, head %.2f-%.2f m: %d samples, %d calm kept (motion cut %.3f), held pose = sample %d' % (
            lo, hi, sel.sum(), (sel & ~bad).sum(), cut, idle[k]))
    for lo, hi in ((0, 0.3), (0.3, 1.5), (1.5, 2.6), (2.6, 9)):
        sel = (np.hypot(feat[:, 0], feat[:, 1]) >= lo) & (np.hypot(feat[:, 0], feat[:, 1]) < hi)
        print('speed %.1f-%.1f m/s: %d samples (head stand %d crouch %d prone %d)' % (
            lo, hi, sel.sum(), (sel & (head > 1.4)).sum(), (sel & (head <= 1.4) & (head > 0.85)).sum(), (sel & (head <= 0.85)).sum()))

    # textures used
    tl = []
    for h in batches:
        th = meshes[h]['tex'][0]
        if th not in tl:
            tl.append(th)
    with open(dst, 'wb') as f:
        f.write(struct.pack('<4sIIIfI', b'CPB1', nb, len(tl), n, RATE, 72))
        for th in tl:
            w, hh, px = tex[th]
            img = np.frombuffer(px, np.uint8).reshape(hh, w, 4).astype(np.float32)
            levels = [img]
            while levels[-1].shape[0] > 1 or levels[-1].shape[1] > 1:
                a = levels[-1]
                h2, w2 = max(a.shape[0] // 2, 1), max(a.shape[1] // 2, 1)
                a = a[:h2 * 2 if a.shape[0] > 1 else 1, :w2 * 2 if a.shape[1] > 1 else 1]
                if a.shape[0] > 1:
                    a = (a[0::2] + a[1::2]) * 0.5
                if a.shape[1] > 1:
                    a = (a[:, 0::2] + a[:, 1::2]) * 0.5
                levels.append(a)
            f.write(struct.pack('<QII', th, len(levels), 0))
            for a in levels:
                f.write(struct.pack('<II', a.shape[1], a.shape[0]))
            for a in levels:
                f.write(np.clip(a + 0.5, 0, 255).astype(np.uint8).tobytes())
        for h in batches:
            m = meshes[h]
            vin, gi = data[h]
            f.write(struct.pack('<QIII', h, m['vin_n'], m['nused'], len(gi)))
            f.write(struct.pack('<16I', *m['slot']))
            f.write(struct.pack('<II', tl.index(m['tex'][0]), m['nins']))
            f.write(m['prog'])
            f.write(struct.pack('<768f', *m['consts']))
            f.write(np.array(vin, np.float32).tobytes())
            f.write(np.array(gi, np.uint32).tobytes())
        f.write(np.hstack([feat, seg.astype(np.float32)[:, None]]).astype(np.float32).tobytes())
        f.write(pal.astype(np.float32).tobytes())
        f.write(struct.pack('<4s3I', b'IDL1', *idle))          # held still poses (stand, crouch, prone), 0xFFFFFFFF = none
    print('wrote %s: %d samples (%.0f s), %d batches, %d textures' % (dst, n, n / RATE, nb, len(tl)))


if __name__ == '__main__':
    main()
