"""Where a named record lives and what it pulls in.

probe.py <name> [name...]   (names like PlayerBar, PlayerKarabiner, Medkit)
Reports, for every level of the game, whether the record exists in level_a.str and in asyncstr.rez, its type,
and the words inside its body that are the names of other records in the same file (its closure) or strings
(printable runs) like model paths.
"""
import glob, os, struct, sys, zlib

BASE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "game", "DATA")


def walk(path):
    d = open(path, "rb").read()
    if len(d) < 24:
        return d, [], []
    n = struct.unpack_from("<I", d, 20)[0]
    if n > 100000 or 24 + 8 * n > len(d):
        return d, [], []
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
    return d, pairs, recs


def strings(b, lo=4):
    out, cur = [], bytearray()
    for c in b:
        if 32 <= c < 127:
            cur.append(c)
        else:
            if len(cur) >= lo:
                out.append(cur.decode())
            cur = bytearray()
    if len(cur) >= lo:
        out.append(cur.decode())
    return out


def find(recs, h):
    return [r for r in recs if r[1] == h]


def report(level, name):
    h = zlib.crc32(name.encode()) & 0xffffffff
    row = [name, "%08X" % h]
    for f in ("level_a.str", "asyncstr.rez"):
        p = os.path.join(BASE, level.split("_")[0], level, f)
        if not os.path.exists(p):
            row.append(f + ": no file")
            continue
        d, pairs, recs = walk(p)
        hit = find(recs, h)
        if not hit:
            row.append(f + ": -")
            continue
        r = hit[0]
        body = d[r[0] + 16:r[0] + r[3]]
        names = {x[1] for x in recs}
        refs = [w for (w,) in struct.iter_unpack("<I", body[:len(body) // 4 * 4]) if w in names and w != h]
        row.append("%s: type %08X size %d refs %d strs %s" % (
            f, r[2], r[3], len(refs), ",".join(strings(body))[:200]))
    print(" | ".join(row))


if __name__ == "__main__":
    names = sys.argv[1:] or ["PlayerBar", "PlayerKarabiner", "PlayerThompson"]
    levels = sorted(os.path.basename(os.path.dirname(p)) for p in glob.glob(os.path.join(BASE, "*", "*", "level_a.str")))
    for n in names:
        print("==", n)
        for lv in levels:
            report(lv, n)
