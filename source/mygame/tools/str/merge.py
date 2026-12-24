import struct, sys, os, collections, zlib
from walk import walk
from closure import load, closure
from rebase import rebase_body, PTR_TYPES
def merge(target, donor, names):
    td, tp, tr, tend = load(target)
    dd, dp, dr, dend = load(donor)
    tnames = {(r[1], r[2]) for r in tr}
    want = []
    seen = set()
    for n in names:
        for r in closure(dd, dr, n):
            if r[0] in seen or (r[1], r[2]) in tnames:
                continue
            seen.add(r[0]); want.append(r)
    want.sort()
    types = dict(struct.iter_unpack("<II", td[24:24 + 8 * struct.unpack_from("<I", td, 20)[0]]))
    cnt = collections.Counter(r[2] for r in want)
    for t in cnt:
        if t not in types:
            raise SystemExit("type %08x missing in target" % t)
    n = struct.unpack_from("<I", td, 20)[0]
    out = bytearray(td)
    for i in range(n):
        h, c = struct.unpack_from("<II", out, 24 + 8 * i)
        if h in cnt:
            struct.pack_into("<II", out, 24 + 8 * i, h, c + cnt[h])
    # donor anim clips the added records use: they get NEW keys that sort after every target clip, so the target
    # bank's clip indices never change (the game also reaches clips by table index, not only by key)
    import animbank
    tb = [r for r in tr if r[2] == 0x7c5686d5]
    db = [r for r in dr if r[2] == 0x7c5686d5]
    keys, rename = set(), {}
    if len(tb) == 1 and len(db) == 1 and not os.environ.get("BANKMERGE"):
        tk = {k for k, o in animbank.Bank(td[tb[0][0] + 32:tb[0][0] + tb[0][3]]).tab}
        dk = {k for k, o in animbank.Bank(dd[db[0][0] + 32:db[0][0] + db[0][3]]).tab}
        for r in want:
            body = dd[r[0] + 16:r[0] + r[3]]
            for (w,) in struct.iter_unpack("<I", body[:len(body) // 4 * 4]):
                if w in dk and w not in tk:
                    keys.add(w)
        # 0xFFC00000 | low 22 bits: above every target key, and none of these words occurs in the XBE or either level
        rename = {k: 0xFFC00000 | (k & 0x3FFFFF) for k in keys}
        assert not keys or min(rename.values()) > max(tk)
        assert len(set(rename.values())) == len(rename)
        for v in rename.values():
            assert td.find(struct.pack("<I", v)) < 0 and dd.find(struct.pack("<I", v)) < 0, "new clip key %08x already used" % v
    parts = []
    for r in want:
        rec = dd[r[0]:r[0] + r[3]]
        if r[2] in PTR_TYPES:
            body, c = rebase_body(rec[16:])
            rec = rec[:16] + body
            print("rebased %d ptrs in %08x type %08x" % (c, r[1], r[2]))
        if rename:
            rec = bytearray(rec); nren = 0
            for i in range(16, len(rec) - 3, 4):
                w = struct.unpack_from("<I", rec, i)[0]
                if w in rename:
                    struct.pack_into("<I", rec, i, rename[w]); nren += 1
            rec = bytes(rec)
            if nren:
                print("renamed %d clip keys in %08x type %08x" % (nren, r[1], r[2]))
        parts.append(rec)
    add = b"".join(parts)
    out += add
    # animation clips the added anim records use live in the level's ONE animation bank (type 7c5686d5, named by the
    # manifest 26ed4dc8): merge them into the target bank in place (same name, same file position), every bank pointer
    # relocated by a full object-graph walk (animbank.py), then each clip checked against its source
    if len(tb) == 1 and len(db) == 1 and not os.environ.get("BANKMERGE"):
        tb, db = tb[0], db[0]
        tpay = td[tb[0] + 32:tb[0] + tb[3]]
        dpay = dd[db[0] + 32:db[0] + db[3]]
        if keys:
            # written in the loader's construction order (animbank.load_order): any other layout leaves objects unbuilt in game
            npay, added, nobj = animbank.merge_stream(tpay, dpay, sorted(keys), rename)
            nclips, bad = animbank.verify(npay, tpay, dpay, rename)
            order, skipped = animbank.load_order(npay)
            if skipped or len(order) != len(animbank.Bank(npay).objs):
                raise SystemExit("bank load order check FAILED: %d objects, %d built, %d skipped refs"
                                 % (len(animbank.Bank(npay).objs), len(order), len(skipped)))
            print("BANK load order: all %d objects built by the game's loader" % len(order))
            if bad:
                raise SystemExit("bank merge check FAILED: %d of %d clips differ" % (bad, nclips))
            body = bytearray(td[tb[0] + 16:tb[0] + 32])
            struct.pack_into("<I", body, 12, len(npay))
            rec = bytearray(td[tb[0]:tb[0] + 16]) + body + npay
            struct.pack_into("<I", rec, 8, len(rec))
            out = out[:tb[0]] + rec + out[tb[0] + tb[3]:]
            print("BANK %08x: +%d clips (%d objects), %d clips all checked equal to source, %d -> %d bytes"
                  % (tb[1], len(added), nobj, nclips, tb[3], len(rec)))
    bm = os.environ.get("BANKMERGE")           # BANKMERGE=<target bank name>:<donor bank name>:<new name> (hex): clips the added anims use, merged into a new bank
    if bm:
        import bankmerge
        tb, db, nn = (int(x, 16) for x in bm.split(":"))
        r_, b_, ttab_, te_, tcl = bankmerge.load_bank(td, tr, tb)
        r2_, b2_, dtab_, de_, dcl = bankmerge.load_bank(dd, dr, db)
        keys = set()
        for r in want:
            if r[2] != 0x4f888d9c:
                continue
            body = dd[r[0] + 16:r[0] + r[3]]
            for (w,) in struct.iter_unpack("<I", body[:len(body) // 4 * 4]):
                if w in dcl and w not in tcl:
                    keys.add(w)
        rec, added, st = bankmerge.build(target, tb, donor, db, sorted(keys), nn)
        print("BANKMERGE: %d anim clip keys wanted, %d clips added (closure), record %d bytes, ptr words %s" % (len(keys), len(added), len(rec), st))
        if os.environ.get("BANKINPLACE"):       # same name, same position in the file (references only bind to records already loaded)
            r0 = [x for x in tr if x[1] == tb][0]
            out = out[:r0[0]] + bytearray(rec) + out[r0[0] + r0[3]:]
            print("BANKINPLACE: bank %08x replaced at file offset %x, %d -> %d bytes" % (tb, r0[0], r0[3], len(rec)))
            shift = len(rec) - r0[3]                 # the level's only FILE OFFSETS are the 0x02 pointers into the shared block
            if shift:                                # (0x4F0000..0x540000); every one of them sits BELOW the bank (max 0x53F174 vs
                cut, fixed = r0[0] + r0[3], 0         # bank 0x8D3960), so growing the bank moves no pointer at all. The old pass shifted
                pos = 24 + 8 * n                     # EVERY 0x02 word past the bank: that also hit packed 16-bit pairs in the animation
                while pos + 16 <= len(out):          # data (e.g. 0x02BFBFBF) and crashed the load; 2026-11-21, 6672 false moves.
                    nm, typ, size, tag = struct.unpack_from("<IIII", out, pos)
                    if size < 16 or pos + size > len(out) or typ not in types:
                        break
                    if pos != r0[0]:                             # the new bank: its own offsets are body-relative, not file offsets
                        b0 = pos + 16
                        for i in range((size - 16) // 4):
                            w = struct.unpack_from("<I", out, b0 + 4 * i)[0]
                            t = w & 0xffffff
                            if (w >> 24) == 2 and 0x4f0000 <= t < 0x540000 and t >= cut:
                                struct.pack_into("<I", out, b0 + 4 * i, (w + shift) & 0xffffffff)
                                fixed += 1
                    pos += size
                print("BANKINPLACE: %d shared-block file-offset words moved by +%x" % (fixed, shift))
        else:
            out += rec
            for i in range(n):
                h, c = struct.unpack_from("<II", out, 24 + 8 * i)
                if h == 0x7c5686d5:
                    struct.pack_into("<II", out, 24 + 8 * i, h, c + 1)
    struct.pack_into("<II", out, 8, len(out), len(out))
    swap = os.environ.get("BANKSWAP")          # BANKSWAP=<old bank name>:<new bank name> (hex): the level manifest (type 26ed4dc8) names its animation bank
    if swap:
        ob, nb = (int(x, 16) for x in swap.split(":"))
        pat = struct.pack("<I", ob)
        for r in tr:
            if r[2] == 0x26ed4dc8:
                body = bytes(out[r[0] + 16:r[0] + r[3]])
                i = body.find(pat)
                if i >= 0:
                    struct.pack_into("<I", out, r[0] + 16 + i, nb)
                    print("BANKSWAP: manifest %08x +0x%x %08x -> %08x" % (r[1], i, ob, nb))
    return bytes(out), want
if __name__ == "__main__":
    target, donor = sys.argv[1], sys.argv[2]
    names = [int(x, 16) if x.startswith("0x") else zlib.crc32(x.encode()) & 0xffffffff for x in sys.argv[3:]]  # 0x... = raw record name hash (e.g. an animation bank)
    data, want = merge(target, donor, names)
    outp = r"C:\moh-port\mygame\mods\recomp\levelpatch"
    os.makedirs(outp, exist_ok=True)
    fn = os.path.join(outp, "%s_level_a.str" % target)
    open(fn, "wb").write(data)
    print("wrote", fn, len(data), "added", len(want), "records", sum(r[3] for r in want), "bytes")
    # self check
    from walk import walk as w
    d, pairs, recs, end = w(fn)
    print("walk", len(recs), sum(c for h, c in pairs), end == len(d))
