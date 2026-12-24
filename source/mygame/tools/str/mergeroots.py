"""mergeroots.py = mergeall.py with ANY record as a root (name, or raw hash 0x........) and env MERGE_SUFFIX (output .str.<suffix>).
usage: python mergeroots.py <target level> <donor>:<root>,<root> [<donor>:<root> ...]   e.g. 2_51:0x256bf40b,MP_Rifle
(closure copies every record the root names by hash; same-name records already in the target are kept as the target's)
Original text of mergeall: many weapons from many levels into one level archive (same method as merge.py, several donors at once).
   e.g. python mergeall.py 1_2 1_21:PlayerBar,PlayerFrag 1_8:PlayerEnfieldScoped
writes mods\\recomp\\levelpatch\\<target>_level_a.str.all"""
import struct, sys, os, collections, zlib
from walk import walk
from closure import load, closure
from rebase import PTR_TYPES, is_ptr
import animbank
BANK = 0x7c5686d5
def ptr_shift(td, tr, dd, dr):
    """the shared 20-byte-item block moves between levels: most common difference of 0x02SSOOOO words in same-name records"""
    byn = {(r[1], r[2]): r for r in dr}
    deltas = collections.Counter()
    for r in tr:
        o = byn.get((r[1], r[2]))
        if r[2] not in PTR_TYPES or not o or o[3] != r[3]:
            continue
        a = td[r[0] + 16:r[0] + r[3]]; b = dd[o[0] + 16:o[0] + r[3]]
        for (x,), (y,) in zip(struct.iter_unpack("<I", a[:len(a) // 4 * 4]), struct.iter_unpack("<I", b[:len(b) // 4 * 4])):
            if is_ptr(y) and (x >> 24) == 2 and not (x & 3):
                deltas[(x - y) & 0xffffffff] += 1
    if not deltas:
        return 0, deltas
    return deltas.most_common(1)[0][0], deltas
def rebase(body, shift):
    n = len(body) // 4
    ws = list(struct.unpack_from("<%dI" % n, body))
    c = 0
    for i, w in enumerate(ws):
        if is_ptr(w):
            ws[i] = (w + shift) & 0xffffffff; c += 1
    return struct.pack("<%dI" % n, *ws) + body[n * 4:], c
def bank_of(d, recs):
    b = [r for r in recs if r[2] == BANK]
    assert len(b) == 1, "level has %d animation banks" % len(b)
    return b[0], d[b[0][0] + 32:b[0][0] + b[0][3]]
_wc = {}
def walk_cached(lv):
    if lv not in _wc:
        _wc[lv] = load(lv)
    return _wc[lv]
def merge_all(target, plan):
    td, tp, tr, _ = load(target)
    ttypes = {h for h, c in tp}
    have = {(r[1], r[2]) for r in tr}
    tbr, tpay = bank_of(td, tr)
    tbank = animbank.Bank(tpay)
    tk = {k for k, o in tbank.tab}
    donors = []                      # (level, data, records, want records, shift, Bank, {donor clip key -> new key})
    spec = []                        # bank entries to add: (new key, donor index, donor clip key)
    blobs = [td]
    def new_key(k):
        v = 0xFFC00000 | (k & 0x3FFFFF)
        while v in used or any(b.find(struct.pack("<I", v)) >= 0 for b in blobs):
            v = 0xFFC00000 | ((v + 1) & 0x3FFFFF)
        used.add(v)
        return v
    used = set()
    for lv, names in plan:
        blobs.append(walk_cached(lv)[0])
    for di, (lv, names) in enumerate(plan):
        dd = blobs[di + 1]
        _, dp, dr, _ = walk_cached(lv)
        shift, deltas = ptr_shift(td, tr, dd, dr)
        dbr, dpay = bank_of(dd, dr)
        dbank = animbank.Bank(dpay)
        dt = dict(dbank.tab)
        want = []
        for nm in names:
            h = int(nm, 16) if nm.lower().startswith("0x") else zlib.crc32(nm.encode()) & 0xffffffff
            if not any(r[1] == h for r in dr):
                raise SystemExit("%s: no record %s" % (lv, nm))
            for r in closure(dd, dr, h):
                if (r[1], r[2]) in have:
                    continue
                if r[2] not in ttypes:
                    raise SystemExit("type %08x of %08x (%s) missing in target" % (r[2], r[1], lv))
                have.add((r[1], r[2])); want.append(r)
        # clips these records use that the target lacks: share an earlier donor's copy only when it is identical
        ren, nnew, nshared = {}, 0, 0
        for r in want:
            body = dd[r[0] + 16:r[0] + r[3]]
            for (w,) in struct.iter_unpack("<I", body[:len(body) // 4 * 4]):
                if w not in dt or w in tk or w in ren:
                    continue
                for nk, j, k in spec:
                    if k == w and animbank.deep_equal(dbank, dt[w], donors[j][5], dict(donors[j][5].tab)[k]):
                        ren[w] = nk; nshared += 1
                        break
                else:
                    ren[w] = new_key(w); spec.append((ren[w], di, w)); nnew += 1
        print("%s: %s | %d records %d KB, clips %d new + %d shared, ptr shift %x (%s)" % (lv, ",".join(names), len(want),
              sum(r[3] for r in want) // 1024, nnew, nshared, shift, deltas.most_common(2)))
        donors.append((lv, dd, dr, want, shift, dbank, ren))
    assert not spec or min(nk for nk, i, k in spec) > max(tk)
    # records
    n = struct.unpack_from("<I", td, 20)[0]
    out = bytearray(td)
    cnt = collections.Counter(r[2] for x in donors for r in x[3])
    for i in range(n):
        h, c = struct.unpack_from("<II", out, 24 + 8 * i)
        if h in cnt:
            struct.pack_into("<II", out, 24 + 8 * i, h, c + cnt[h])
    for lv, dd, dr, want, shift, dbank, ren in donors:
        for r in want:
            rec = bytearray(dd[r[0]:r[0] + r[3]])
            if r[2] in PTR_TYPES and shift:
                body, c = rebase(bytes(rec[16:]), shift)
                rec[16:] = body
            for i in range(16, len(rec) - 3, 4):
                w = struct.unpack_from("<I", rec, i)[0]
                if w in ren:
                    struct.pack_into("<I", rec, i, ren[w])
            out += rec
    # one animation bank, in place, written in the game loader's construction order
    banks = [x[5] for x in donors]
    npay = animbank.merge_stream_multi(tbank, banks, spec)
    nb = animbank.Bank(npay)
    order, skipped = animbank.load_order(npay)
    if skipped or len(order) != len(nb.objs):
        raise SystemExit("bank load order check FAILED: %d objects, %d built, %d skipped" % (len(nb.objs), len(order), len(skipped)))
    src = {nk: (banks[i], dict(banks[i].tab)[k]) for nk, i, k in spec}
    tt = dict(tbank.tab)
    bad = 0
    for k, o in nb.tab:
        b, so = (tbank, tt[k]) if k in tt else src[k]
        bad += not animbank.deep_equal(nb, o, b, so)
    if bad:
        raise SystemExit("bank merge check FAILED: %d clips differ from source" % bad)
    body = bytearray(td[tbr[0] + 16:tbr[0] + 32])
    struct.pack_into("<I", body, 12, len(npay))
    rec = bytearray(td[tbr[0]:tbr[0] + 16]) + body + npay
    struct.pack_into("<I", rec, 8, len(rec))
    out = out[:tbr[0]] + rec + out[tbr[0] + tbr[3]:]
    struct.pack_into("<II", out, 8, len(out), len(out))
    print("BANK: %d -> %d clips, %d objects all built in loader order, all clips equal to source, %d -> %d bytes"
          % (len(tbank.tab), len(nb.tab), len(order), tbr[3], len(rec)))
    return bytes(out)
if __name__ == "__main__":
    target = sys.argv[1]
    plan = [(a.split(":")[0], a.split(":")[1].split(",")) for a in sys.argv[2:]]
    data = merge_all(target, plan)
    fn = os.path.join(r"C:\moh-port\mygame\mods\recomp\levelpatch", "%s_level_a.str.%s" % (target, os.environ.get("MERGE_SUFFIX", "all")))
    open(fn, "wb").write(data)
    d, pairs, recs, end = walk(fn)
    print("wrote", fn, len(data), "| walk", len(recs), "records of", sum(c for h, c in pairs), "end ok" if end == len(d) else "END BAD")
