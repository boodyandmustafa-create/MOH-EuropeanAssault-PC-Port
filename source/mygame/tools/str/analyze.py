"""Compare a merged levelpatch file with the level it replaces.

analyze.py <level> [name]
Prints header dwords, record totals and, for the named record (crc32 of the name), the type and every word in its
body that is a record name in the donor: whether the merged file has that record, with which type and size.
"""
import os, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
BASE = os.path.join(HERE, "..", "..", "game", "DATA")
PATCH = os.path.join(HERE, "..", "..", "mods", "recomp", "levelpatch")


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


def main():
    level = sys.argv[1] if len(sys.argv) > 1 else "1_2"
    names = sys.argv[2:] or ["PlayerBar"]
    donor = os.path.join(BASE, level.split("_")[0], level, "level_a.str")
    for lv in ("1_21", "1_11", "1_1", "1_15", "1_22"):
        p = os.path.join(BASE, lv.split("_")[0], lv, "level_a.str")
        if not os.path.exists(p):
            continue
        d, pairs, recs, end = walk(p)
        for nm in names:
            h = zlib.crc32(nm.encode()) & 0xffffffff
            if any(r[1] == h for r in recs):
                donor = p
                print("donor for %s: %s" % (nm, lv))
                break
    tgt = os.path.join(BASE, level.split("_")[0], level, "level_a.str")
    mer = os.path.join(PATCH, "%s_level_a.str" % level)
    for label, p in (("original", tgt), ("merged", mer)):
        if not os.path.exists(p):
            print(label, "missing", p)
            continue
        d, pairs, recs, end = walk(p)
        hdr = struct.unpack_from("<6I", d, 0)
        print("%s %s: header %s len %d recs %d/%d end %x left %d" % (
            label, p, [hex(x) for x in hdr], len(d), len(recs), sum(c for _, c in pairs), end, len(d) - end))
    dd, dp, dr, _ = walk(donor)
    td, tp, tr, _ = walk(tgt)
    md, mp, mr, _ = walk(mer)
    tnames = {r[1]: r for r in tr}
    mnames = {r[1]: r for r in mr}
    for nm in names:
        h = zlib.crc32(nm.encode()) & 0xffffffff
        r = next((x for x in dr if x[1] == h), None)
        if not r:
            print("donor has no", nm)
            continue
        body = dd[r[0] + 16:r[0] + r[3]]
        words = [w for (w,) in struct.iter_unpack("<I", body[:len(body) // 4 * 4])]
        dnames = {x[1]: x for x in dr}
        refs = sorted({w for w in words if w in dnames and w != h})
        print("== %s (%08X) type %08X size %d refs %d in merged: %s" % (
            nm, h, r[2], r[3], len(refs), "yes" if h in mnames else "NO"))
        for w in refs:
            rd = dnames[w]
            tm, mm = tnames.get(w), mnames.get(w)
            print("   ref %08X type %08X size %d | target %s | merged %s" % (
                w, rd[2], rd[3],
                "type %08X" % tm[2] if tm else "-",
                "type %08X size %d" % (mm[2], mm[3]) if mm else "MISSING"))


if __name__ == "__main__":
    main()
