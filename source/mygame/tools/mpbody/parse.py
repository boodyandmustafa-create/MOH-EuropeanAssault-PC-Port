"""Reader for mpbody_rec.bin (RECOMP_MPBODY_REC, nv2a_pb_exec.c mpb_rec).

python parse.py <mpbody_rec.bin>  -> summary: batch kinds, textures, poses per batch, bodies (by root position) and their speeds.
"""
import struct
import sys
from collections import defaultdict

TAG = {0x4853454D: 'MESH', 0x41544144: 'DATA', 0x54415453: 'STAT', 0x52584554: 'TEXR', 0x58444947: 'GIDX', 0x45534F50: 'POSE'}


def chunks(path):
    with open(path, 'rb') as f:
        d = f.read()
    o = 0
    while o + 8 <= len(d):
        tag, size = struct.unpack_from('<II', d, o)
        if o + 8 + size > len(d):
            break                                   # the last chunk was cut when the game closed
        yield TAG.get(tag, hex(tag)), d[o + 8:o + 8 + size]
        o += 8 + size


def load(path, keep=None):
    """keep: a set of batch hash prefixes (hex strings); POSE chunks of other batches are skipped."""
    meshes, data, tex, gidx = {}, {}, {}, defaultdict(list)
    poses = []
    for tag, p in chunks(path):
        if tag == 'MESH':
            h, = struct.unpack_from('<Q', p, 0)
            hd = struct.unpack_from('<21I', p, 8)
            th = struct.unpack_from('<4Q', p, 92)
            nins = hd[19]
            meshes[h] = dict(vin_n=hd[0], nused=hd[1], slot=hd[2:18], gi_n=hd[18], nins=nins, tex=th,
                             prog=p[124:124 + nins * 16], consts=struct.unpack_from('<768f', p, 124 + nins * 16))
        elif tag == 'DATA':
            h, = struct.unpack_from('<Q', p, 0)
            m = meshes[h]
            nv = m['vin_n'] * m['nused'] * 4
            data[h] = (struct.unpack_from('<%df' % nv, p, 8), struct.unpack_from('<%dI' % m['gi_n'], p, 8 + nv * 4))
        elif tag == 'TEXR':
            h, w, hh = struct.unpack_from('<QII', p, 0)
            tex[h] = (w, hh, p[16:16 + w * hh * 4])
        elif tag == 'GIDX':
            h, n = struct.unpack_from('<QI', p, 0)
            gidx[h].append(struct.unpack_from('<%dI' % n, p, 12))
        elif tag == 'POSE':
            t, frame, _, h = struct.unpack_from('<dIIQ', p, 0)
            if keep and not any(('%016X' % h).startswith(k) for k in keep):
                continue
            if len(p) == 24 + 96 + 56 * 16:                 # first format: A, C, rows 0..55
                AC = struct.unpack_from('<24f', p, 24)
                K = None
                pal = struct.unpack_from('<224f', p, 24 + 96)
            else:                                           # A, C, K, rows 0..71
                AC = struct.unpack_from('<40f', p, 24)
                K = AC[24:40]
                pal = struct.unpack_from('<288f', p, 24 + 160)
            poses.append((t, frame, h, AC[:12], AC[12:24], pal, K))
    return meshes, data, tex, gidx, poses


def main():
    meshes, data, tex, gidx, poses = load(sys.argv[1])
    print('batch kinds %d, textures %d, poses %d' % (len(meshes), len(tex), len(poses)))
    per = defaultdict(int)
    for p in poses:
        per[p[2]] += 1
    for h, m in meshes.items():
        print('%016X  %5d verts %5d tris  tex %016X %s  poses %6d  extra index lists %d' % (
            h, m['vin_n'], m['gi_n'] // 3, m['tex'][0], 'x'.join(map(str, tex[m['tex'][0]][:2])) if m['tex'][0] in tex else '-',
            per[h], len(gidx[h])))
    # bodies: per frame, group batches by their root (A translation)
    byframe = defaultdict(list)
    for p in poses:
        byframe[p[1]].append(p)
    tracks = []                                     # [last pos, last t, set of hashes, n frames, speeds]
    for fr in sorted(byframe):
        roots = {}
        for p in byframe[fr]:
            a = p[3]
            key = (round(a[3], 2), round(a[7], 2), round(a[11], 2))
            roots.setdefault(key, (p[0], set()))[1].add(p[2])
        for key, (t, hs) in roots.items():
            best, bd = None, 1.0
            for tr in tracks:
                d = ((tr[0][0] - key[0]) ** 2 + (tr[0][1] - key[1]) ** 2) ** 0.5
                if d < bd and t - tr[1] < 1.0:
                    best, bd = tr, d
            if best is None:
                tracks.append([key, t, set(hs), 1, []])
            else:
                dt = t - best[1]
                if dt > 0.0:
                    best[4].append(bd / dt)
                best[0], best[1] = key, t
                best[2] |= hs
                best[3] += 1
    for i, tr in enumerate(sorted(tracks, key=lambda x: -x[3])[:20]):
        sp = sorted(tr[4])
        med = sp[len(sp) // 2] if sp else 0.0
        print('body %2d: %6d frames, batches %s, median speed %.2f m/s, max %.2f' % (
            i, tr[3], ' '.join('%08X' % (h >> 32) for h in sorted(tr[2])), med, sp[-1] if sp else 0.0))


if __name__ == '__main__':
    main()
