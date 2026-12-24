"""Diagnostic: the target level's archive with ONLY its animation bank replaced by the merged bank (target clips + the donor
weapon's clips, animbank.merge), no weapon records added. Loads clean (no [ANIMSTEP]/[ANIMLOOP] lines) -> the merged bank is
fine and the NaN animation time comes from the weapon's own records; lines appear -> the bank change itself breaks the level.
usage: python bankonly.py 1_2 1_21 PlayerBar <out file>"""
import struct, sys, zlib
from closure import load, closure
import animbank
tl, dl, name, outp = sys.argv[1:5]
td, tp, tr, _ = load(tl); dd, dp, dr, _ = load(dl)
tb = [r for r in tr if r[2] == 0x7c5686d5][0]; db = [r for r in dr if r[2] == 0x7c5686d5][0]
tpay = td[tb[0] + 32:tb[0] + tb[3]]; dpay = dd[db[0] + 32:db[0] + db[3]]
tk = {k for k, o in animbank.Bank(tpay).tab}; dk = {k for k, o in animbank.Bank(dpay).tab}
keys = set()
for r in closure(dd, dr, zlib.crc32(name.encode()) & 0xffffffff):
    body = dd[r[0] + 16:r[0] + r[3]]
    for (w,) in struct.iter_unpack("<I", body[:len(body) // 4 * 4]):
        if w in dk and w not in tk:
            keys.add(w)
npay, added, nobj = animbank.merge(tpay, dpay, sorted(keys))
n, bad = animbank.verify(npay, tpay, dpay)
assert not bad
body = bytearray(td[tb[0] + 16:tb[0] + 32]); struct.pack_into("<I", body, 12, len(npay))
rec = bytearray(td[tb[0]:tb[0] + 16]) + body + npay; struct.pack_into("<I", rec, 8, len(rec))
out = bytearray(td[:tb[0]]) + rec + td[tb[0] + tb[3]:]
struct.pack_into("<II", out, 8, len(out), len(out))
open(outp, "wb").write(out)
from walk import walk
d2, p2, r2, e2 = walk(outp)
print("wrote", outp, len(out), "clips +%d" % len(added), "records", len(r2), "walks", e2 == len(out))
