"""Structural parser + merger for the level animation bank (record type 7c5686d5).
Layout (payload = record body + 0x10, all offsets payload-relative, little endian), from the GoldMedal
serializer layout recovered by MOH_EA_Asset_Studio (animation_decode.py):
  payload: +0 ?, +4 ?, +8 u16 count, +0xC (clipCRC, AnimationData offset) * count (sorted by CRC)
  AnimationData: class, ?, f32 duration, +12 KeyList, +16 JointList, +20 tracks, +24 (rot, trans) * tracks
  KeyList: class, u16 n @4, u16 frames @6        JointList: class, u16 n @4, u32 crc @8 * n
  channels: see SIZES; F3Channel holds 3 more channel offsets (+4,+8,+12).
Every pointer in the bank is found by walking this graph from the table, so a merge can relocate all of them."""
import struct
CLS = {0x4fa41874: "AnimationData", 0x1c482529: "KeyList", 0x7c3e2e80: "JointList", 0xdafb2d4f: "F1Channel",
       0x16d565ff: "F3Channel", 0x3c0fa344: "F4Channel", 0x1cf22eec: "F1Constant", 0x761193df: "F3Constant",
       0x7d942824: "F4Constant", 0x826eb040: "F1Quant8", 0x12076aa4: "F1Quant16", 0x7eb2da60: "F1Linear",
       0x5a517317: "F1Cubic", 0xd543c8da: "F4SingleAxis", 0x34684110: "F4Smallest3", 0x28198223: "F4StoreYZW",
       0xf0ca79df: "F4StoreXZW", 0xe7d2690f: "F4StoreXYW", 0xb4ef0349: "F4StoreXYZ"}
def u16(d, o): return struct.unpack_from("<H", d, o)[0]
def u32(d, o): return struct.unpack_from("<I", d, o)[0]
def obj_info(d, o):
    """-> (class name, byte size, [payload offsets of pointer fields inside the object])"""
    c = CLS.get(u32(d, o))
    if c is None:
        raise ValueError("unknown class %08x at %x" % (u32(d, o), o))
    if c == "AnimationData":
        t = u32(d, o + 20)
        return c, 24 + 8 * t, [o + 12, o + 16] + [o + 24 + 4 * i for i in range(2 * t)]
    if c == "KeyList":    return c, 6 + 2 * u16(d, o + 4), []
    if c == "JointList":  return c, 8 + 4 * u16(d, o + 4), []
    if c == "F3Channel":  return c, 16, [o + 4, o + 8, o + 12]
    if c == "F1Constant": return c, 8, []
    if c == "F3Constant": return c, 16, []
    if c == "F4Constant": return c, 12, []
    if c == "F1Channel":  return c, 8 + 4 * u16(d, o + 4), []
    if c == "F4Channel":  return c, 8 + 8 * u16(d, o + 4), []          # runtime size (vt[1]) = 8 + 8n, seen in game
    if c == "F1Quant8":   return c, 15 + u16(d, o + 12), []           # runtime size 15 + n (BANKLD log 2026-12-06)
    if c == "F1Quant16":  return c, 14 + 2 * u16(d, o + 12), []
    if c == "F1Linear":   return c, 12, []
    if c == "F1Cubic":    return c, 20, []
    if c == "F4SingleAxis": return c, 14 + 2 * u16(d, o + 10), []  # runtime size 14 + 2n (BANKLD log 2026-12-06)
    if c.startswith("F4Store"): return c, 12 + 4 * u16(d, o + 10), []
    raise ValueError("unsupported class %s at %x" % (c, o))
class Bank:
    def __init__(self, payload):
        self.d = d = bytes(payload)
        self.n = u16(d, 8)
        self.tab = [struct.unpack_from("<II", d, 0xC + 8 * i) for i in range(self.n)]
        self.objs = {}                     # offset -> (class, size, ptr fields)
        for k, o in self.tab:
            self.reach(o)
    def reach(self, o, out=None):
        todo = [o]
        while todo:
            x = todo.pop()
            if out is not None:
                if x in out:
                    continue
                out.add(x)
            if x not in self.objs:
                self.objs[x] = obj_info(self.d, x)
            elif out is None:
                continue
            for p in self.objs[x][2]:
                todo.append(u32(self.d, p))
    def clip_objs(self, key):
        o = dict(self.tab)[key]
        s = set()
        self.reach(o, s)
        return s
    def coverage(self):
        """bytes of the data area not covered by any object (padding/unknown)"""
        start = 0xC + 8 * self.n
        cov = bytearray(len(self.d) - start)
        over = 0
        for o, (c, sz, _) in self.objs.items():
            for i in range(o - start, o - start + sz):
                if cov[i]:
                    over += 1
                cov[i] = 1
        gaps = [i + start for i, v in enumerate(cov) if not v]
        return gaps, over
def deep_equal(a, oa, b, ob, memo=None):
    """object graph at oa in bank a == object graph at ob in bank b (bytes, with pointers followed)"""
    if memo is None:
        memo = {}
    if (oa, ob) in memo:
        return True
    memo[(oa, ob)] = True
    ca, sa, pa = obj_info(a.d, oa)
    cb, sb, pb = obj_info(b.d, ob)
    if ca != cb or sa != sb:
        return False
    ra = bytearray(a.d[oa:oa + sa]); rb = bytearray(b.d[ob:ob + sb])
    for p in pa:
        struct.pack_into("<I", ra, p - oa, 0)
    for p in pb:
        struct.pack_into("<I", rb, p - ob, 0)
    if ra != rb:
        return False
    return all(deep_equal(a, u32(a.d, x), b, u32(b.d, y), memo) for x, y in zip(pa, pb))
def merge(tpay, dpay, keys):
    """target bank payload + the donor clips in `keys` (and every object they reach) -> new payload.
    Target data block is kept whole and shifted by one constant; donor objects are appended after it."""
    t = Bank(tpay); dn = Bank(dpay)
    tkeys = {k for k, o in t.tab}
    add = [k for k in keys if k not in tkeys]
    dtab = dict(dn.tab)
    need = set()
    for k in add:
        dn.reach(dtab[k], need)
    n2 = t.n + len(add)
    old_start = 0xC + 8 * t.n
    new_start = 0xC + 8 * n2
    delta = new_start - old_start
    delta = (delta + 15) // 16 * 16 if delta % 16 != (0) else delta
    # keep the data block's 16-byte phase: pad after the table so delta is a multiple of 16
    while (old_start + delta) < new_start:
        delta += 16
    out = bytearray(old_start + delta)
    out[0:8] = t.d[0:8]
    out += t.d[old_start:]
    # relocate every pointer of the target objects (+delta)
    for o, (c, sz, ptrs) in t.objs.items():
        for p in ptrs:
            struct.pack_into("<I", out, p + delta, u32(t.d, p) + delta)
    # append donor objects in donor order, keeping each object's 16-byte phase
    newpos = {}
    for o in sorted(need):
        c, sz, ptrs = dn.objs[o]
        while len(out) % 16 != o % 16:
            out.append(0)
        newpos[o] = len(out)
        out += dn.d[o:o + sz]
    while len(out) % 4:
        out.append(0)
    for o in need:
        for p in dn.objs[o][2]:
            struct.pack_into("<I", out, newpos[o] + (p - o), newpos[u32(dn.d, p)])
    # table, sorted by CRC
    tab = [(k, o + delta) for k, o in t.tab] + [(k, newpos[dtab[k]]) for k in add]
    tab.sort()
    struct.pack_into("<H", out, 8, n2)
    out[10:12] = t.d[10:12]
    for i, (k, o) in enumerate(tab):
        struct.pack_into("<II", out, 0xC + 8 * i, k, o)
    return bytes(out), add, len(need)
def merge_stable(tpay, dpay, keys, rename):
    """like merge(), but every target clip keeps its table INDEX and every target object keeps its OFFSET:
    donor clips get new keys (rename: old -> new, all above the target's largest key) so they sort after the target
    clips; the table grows over the first target objects, so only those objects move (to the end, same 16-byte phase)"""
    t = Bank(tpay); dn = Bank(dpay)
    tkeys = {k for k, o in t.tab}
    add = [k for k in keys if k not in tkeys]
    assert all(rename[k] > max(tkeys) for k in add) and len({rename[k] for k in add}) == len(add)
    dtab = dict(dn.tab)
    need = set()
    for k in add:
        dn.reach(dtab[k], need)
    n2 = t.n + len(add)
    new_start = 0xC + 8 * n2
    out = bytearray(t.d)
    while len(out) % 16:
        out.append(0)
    moved = sorted(o for o in t.objs if o < new_start)
    newpos = {}
    for o in moved:
        sz = t.objs[o][1]
        while len(out) % 16 != o % 16:
            out.append(0)
        newpos[o] = len(out)
        out += t.d[o:o + sz]
    for o in moved:
        sz = t.objs[o][1]
        out[o:o + sz] = bytes(sz)
    where = lambda o: newpos.get(o, o)
    for o, (c, sz, ptrs) in t.objs.items():
        for p in ptrs:
            v = u32(t.d, p)
            if v in newpos:
                struct.pack_into("<I", out, where(o) + (p - o), newpos[v])
    dpos = {}
    for o in sorted(need):
        c, sz, ptrs = dn.objs[o]
        while len(out) % 16 != o % 16:
            out.append(0)
        dpos[o] = len(out)
        out += dn.d[o:o + sz]
    while len(out) % 4:
        out.append(0)
    for o in need:
        for p in dn.objs[o][2]:
            struct.pack_into("<I", out, dpos[o] + (p - o), dpos[u32(dn.d, p)])
    tab = [(k, where(o)) for k, o in t.tab] + sorted((rename[k], dpos[dtab[k]]) for k in add)
    assert [k for k, o in tab] == sorted(k for k, o in tab)
    out[0:12] = t.d[0:12]
    struct.pack_into("<H", out, 8, n2)
    out[12:new_start] = bytes(new_start - 12)
    for i, (k, o) in enumerate(tab):
        struct.pack_into("<II", out, 0xC + 8 * i, k, o)
    return bytes(out), add, len(need)
def load_order(pay):
    """the game's bank loader (sub_00063250 -> sub_00153270): table entries in order; an object is constructed only when its
    offset is >= the cursor (cursor = object + align4(size) after constructing it), then its pointers are resolved depth-first
    in field order. Returns (built objects in construction order, offsets referenced but never constructed)."""
    b = Bank(pay)
    cursor = 0xC + 8 * b.n
    built, order, skipped = set(), [], []
    stack = [o for k, o in reversed(b.tab)]
    while stack:
        off = stack.pop()
        if off == 0:
            continue
        if off < cursor:
            if off not in built:
                skipped.append(off)
            continue
        c, sz, ptrs = b.objs[off]
        built.add(off); order.append(off)
        cursor = off + ((sz + 3) & ~3)
        stack.extend(u32(pay, p) for p in reversed(ptrs))
    return order, skipped
def merge_stream(tpay, dpay, keys, rename):
    """target bank + donor clips, re-serialized in the order the game's loader constructs objects (see load_order): every
    object is written after the previous one it constructs, so the loader builds all of them. Target clips keep their table
    index (donor keys renamed above every target key)."""
    t = Bank(tpay); dn = Bank(dpay)
    tkeys = {k for k, o in t.tab}
    add = [k for k in keys if k not in tkeys]
    assert all(rename[k] > max(tkeys) for k in add) and len({rename[k] for k in add}) == len(add)
    dtab = dict(dn.tab)
    entries = [(k, t, o) for k, o in t.tab] + sorted((rename[k], dn, dtab[k]) for k in add)
    assert [e[0] for e in entries] == sorted(e[0] for e in entries)
    n2 = len(entries)
    out = bytearray(0xC + 8 * n2)
    out[0:12] = t.d[0:12]
    struct.pack_into("<H", out, 8, n2)
    newpos = {}
    fix = []
    def place(src, o):
        c, sz, ptrs = src.objs[o]
        while len(out) % 16 != o % 16:
            out.append(0)
        start = newpos[(id(src), o)] = len(out)
        out.extend(src.d[o:o + sz])
        while len(out) % 4:
            out.append(0)
        for p in ptrs:
            fix.append((start + (p - o), src, u32(src.d, p)))
    # depth-first in field order, exactly like the loader; an already placed object is only referenced
    for k, src, o in entries:
        stack = [o]
        while stack:
            x = stack.pop()
            if x == 0 or (id(src), x) in newpos:
                continue
            place(src, x)
            stack.extend(u32(src.d, p) for p in reversed(src.objs[x][2]))
    for at, src, v in fix:
        struct.pack_into("<I", out, at, newpos[(id(src), v)] if v else 0)
    for i, (k, src, o) in enumerate(entries):
        struct.pack_into("<II", out, 0xC + 8 * i, k, newpos[(id(src), o)])
    return bytes(out), add, sum(1 for key in newpos if key[0] == id(dn))
def merge_stream_multi(t, banks, spec):
    """merge_stream with several donor banks: t = target Bank, banks = donor Banks, spec = [(new key, donor index, donor key)].
    Same loader-order layout; target clips keep their table index, donor clips sort after them by new key."""
    tkeys = {k for k, o in t.tab}
    dtabs = [dict(b.tab) for b in banks]
    extra = sorted(((nk, banks[i], dtabs[i][k]) for nk, i, k in spec), key=lambda e: e[0])
    assert all(e[0] > max(tkeys) for e in extra) and len({e[0] for e in extra}) == len(extra)
    entries = [(k, t, o) for k, o in t.tab] + extra
    out = bytearray(0xC + 8 * len(entries))
    out[0:12] = t.d[0:12]
    struct.pack_into("<H", out, 8, len(entries))
    newpos, fix = {}, []
    def place(src, o):
        c, sz, ptrs = src.objs[o]
        while len(out) % 16 != o % 16:
            out.append(0)
        start = newpos[(id(src), o)] = len(out)
        out.extend(src.d[o:o + sz])
        while len(out) % 4:
            out.append(0)
        for p in ptrs:
            fix.append((start + (p - o), src, u32(src.d, p)))
    for k, src, o in entries:
        stack = [o]
        while stack:
            x = stack.pop()
            if x == 0 or (id(src), x) in newpos:
                continue
            place(src, x)
            stack.extend(u32(src.d, p) for p in reversed(src.objs[x][2]))
    for at, src, v in fix:
        struct.pack_into("<I", out, at, newpos[(id(src), v)] if v else 0)
    for i, (k, src, o) in enumerate(entries):
        struct.pack_into("<II", out, 0xC + 8 * i, k, newpos[(id(src), o)])
    return bytes(out)
def verify(newpay, tpay, dpay, rename=None):
    """every clip of the new bank must equal (deep) its source clip"""
    nb = Bank(newpay); t = Bank(tpay); dn = Bank(dpay)
    tt = dict(t.tab); dt = dict(dn.tab)
    if rename:
        dt.update({rename[k]: dt[k] for k in rename if k in dt})
    bad = 0
    for k, o in nb.tab:
        src, so = (t, tt[k]) if k in tt else (dn, dt[k])
        if not deep_equal(nb, o, src, so):
            bad += 1
    return len(nb.tab), bad
