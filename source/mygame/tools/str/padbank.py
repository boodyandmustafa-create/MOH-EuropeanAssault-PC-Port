"""Diagnostic twin of a splice: the target level's archive with ONLY its animation bank payload grown by N zero bytes
(bank size field, record size and file totals updated, nothing else). Loads fine -> the layout tolerates a bigger bank and a
splice crash comes from the added records; crashes -> the level image layout itself depends on record sizes.
usage: python padbank.py 1_2 <extra bytes> <out file>"""
import struct, sys
from closure import load
lvl, extra, outp = sys.argv[1], int(sys.argv[2]), sys.argv[3]
d, p, rr, end = load(lvl)
b = [r for r in rr if r[2] == 0x7c5686d5][0]
extra = (extra + 3) // 4 * 4
rec = bytearray(d[b[0]:b[0] + b[3]]) + bytes(extra)
struct.pack_into("<I", rec, 8, len(rec))
struct.pack_into("<I", rec, 16 + 12, struct.unpack_from("<I", rec, 16 + 12)[0] + extra)
out = bytearray(d[:b[0]]) + rec + d[b[0] + b[3]:]
struct.pack_into("<II", out, 8, len(out), len(out))
open(outp, "wb").write(out)
from walk import walk
d2, p2, r2, e2 = walk(outp)
print("wrote", outp, len(out), "records", len(r2), "walks to end", e2 == len(out))
