"""Look at the 0x02XXXXXX words (in-file pointers) of a level archive.

ptr.py <level> <name-or-0xhash> [type]
  * lists the records that overlap the region around the pointer targets (0x400000..0x600000),
  * for the named record, counts the pointer words and shows where each target lands (which record holds it).
"""
import os, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
BASE = os.path.join(HERE, "..", "..", "game", "DATA")


def walk(path):
    d = open(path, "rb").read()
    n = struct.unpack_from("<I", d, 20)[0]
    pairs = list(struct.iter_unpack("<II", d[24:24 + 8 * n]))
    types = {h for h, c in pairs}
    off = 24 + 8 * n
    recs = []
    while off + 16 <= len(d):
        name, typ, size, tag = struct.unpack_from("<IIII", d, off)
        if size < 16 or off + size > len(d) or typ not in types:
            break
        recs.append((off, name, typ, size, tag))
        off += size
    return d, pairs, recs, off


def is_ptr(w):
    return (w >> 24) == 2 and 0x500000 <= (w & 0xffffff) < 0x530000 and (w & 3) == 0


def owner(recs, off):
    lo, hi = 0, len(recs) - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        r = recs[mid]
        if off < r[0]:
            hi = mid - 1
        elif off >= r[0] + r[3]:
            lo = mid + 1
        else:
            return r
    return None


def main():
    level = sys.argv[1]
    d, pairs, recs, end = walk(os.path.join(BASE, level.split("_")[0], level, "level_a.str"))
    print(level, "len", len(d), "recs", len(recs))
    for lo, hi in ((0x4F0000, 0x540000),):
        print("records overlapping %x..%x:" % (lo, hi))
        for r in recs:
            if r[0] + r[3] > lo and r[0] < hi:
                print("   %08X %08X type %08X off %x size %d" % (r[1], r[1], r[2], r[0], r[3]))
    # how many pointer words does each type hold
    from collections import Counter
    cnt = Counter()
    tot = Counter()
    for r in recs:
        body = d[r[0] + 16:r[0] + r[3]]
        ws = struct.unpack("<%dI" % (len(body) // 4), body[:len(body) // 4 * 4])
        c = sum(1 for w in ws if is_ptr(w))
        tot[r[2]] += 1
        cnt[r[2]] += c
    print("types holding 0x02 pointers (count of ptrs, records):")
    for t, c in cnt.most_common():
        if c:
            print("   type %08X ptrs %d in %d records" % (t, c, tot[t]))
    if len(sys.argv) > 2:
        nm = sys.argv[2]
        h = int(nm, 16) if nm.startswith("0x") else zlib.crc32(nm.encode()) & 0xffffffff
        r = next((x for x in recs if x[1] == h), None)
        if not r:
            print("no record", nm)
            return
        body = d[r[0] + 16:r[0] + r[3]]
        ws = struct.unpack("<%dI" % (len(body) // 4), body[:len(body) // 4 * 4])
        print("== %s type %08X off %x size %d" % (nm, r[2], r[0], r[3]))
        for i, w in enumerate(ws):
            if is_ptr(w):
                o = w & 0xffffff
                ow = owner(recs, o)
                print("   +%03x %08X -> %x %s" % (i * 4, w, o,
                                                   "in %08X type %08X (+%x)" % (ow[1], ow[2], o - ow[0]) if ow else "FREE SPACE"))
        # the plain words too (first 24), help recognise sizes
        print("   head:", " ".join("%08X" % w for w in ws[:24]))


if __name__ == "__main__":
    main()
