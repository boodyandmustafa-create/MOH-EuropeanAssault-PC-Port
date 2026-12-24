"""Read the exception and the guest call chain out of crash.dmp.

The port pushes guest return addresses (0x0001xxxx..0x002Exxxx) on the stack, so the thread's stack holds the guest
call chain at the crash. dump.py prints the exception, the faulting module+RVA, and every stack word that looks like a
guest code address with the nearest sub_XXXX known to the port (recomp_funcs.h).
"""
import os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
DMP = os.path.join(ROOT, "crash.dmp")
FUNCS = os.path.join(ROOT, "src", "recomp", "gen", "recomp_funcs.h")


def funcs():
    out = []
    rx = re.compile(r"^void (sub_([0-9A-F]{8}))\(void\);\s*$")
    with open(FUNCS, "r", errors="ignore") as f:
        for line in f:
            m = rx.match(line.strip())
            if m:
                out.append((int(m.group(2), 16), m.group(1)))
    out.sort()
    return out


def nearest(fl, pc):
    lo, hi = 0, len(fl) - 1
    best = None
    while lo <= hi:
        mid = (lo + hi) // 2
        if fl[mid][0] <= pc:
            best = fl[mid]
            lo = mid + 1
        else:
            hi = mid - 1
    return best


def main():
    d = open(DMP, "rb").read()
    magic, ver, n, dirrva, chk, tds, flags = struct.unpack_from("<4sIIIIIQ", d, 0)
    print("dump", magic, "streams", n)
    streams = [struct.unpack_from("<III", d, dirrva + 12 * i) for i in range(n)]
    ex = thr = mods = mem = None
    for t, size, rva in streams:
        if t == 6:
            ex = rva
        elif t == 3:
            thr = rva
        elif t == 4:
            mods = rva
        elif t == 9:
            mem = rva
    if ex:
        tid, align, code, eflags, rec, addr, nparam, align2 = struct.unpack_from("<IIIIQQII", d, ex)
        params = struct.unpack_from("<15Q", d, ex + 0x28)
        print("exception thread %d code 0x%08X at 0x%X params %s" % (tid, code, addr, [hex(p) for p in params[:nparam]]))
        tctx_rva, tctx_size = struct.unpack_from("<II", d, ex + 0xA0)
        ctx = d[tctx_rva:tctx_rva + tctx_size]
        rip = struct.unpack_from("<Q", ctx, 0xF8)[0]
        rsp = struct.unpack_from("<Q", ctx, 0x98)[0]
        print("thread context rip 0x%X rsp 0x%X" % (rip, rsp))
    mlist = []
    if mods:
        cnt = struct.unpack_from("<I", d, mods)[0]
        off = mods + 4
        for i in range(cnt):
            base, size, cksum, tds2, nameRva = struct.unpack_from("<QIIII", d, off)
            ln = struct.unpack_from("<I", d, nameRva)[0]
            nm = d[nameRva + 4:nameRva + 4 + ln].decode("utf-16-le", "replace")
            mlist.append((base, size, nm))
            off += 108
        mlist.sort()
        for base, size, nm in mlist:
            if ex:
                a = addr
                if base <= a < base + size:
                    print("fault in %s +0x%X" % (nm, a - base))
                if base <= rip < base + size:
                    print("rip in %s +0x%X" % (nm, rip - base))
    # memory: find the range holding rsp
    ranges = {}
    if mem:
        nr, baserva = struct.unpack_from("<QQ", d, mem)
        off = mem + 16
        for i in range(nr):
            start, size = struct.unpack_from("<QQ", d, off)
            ranges[start] = (baserva, size)
            baserva += size
            off += 16
        print("memory ranges", nr)
    starts = sorted(ranges)
    pick = None
    for s in starts:
        if s <= rsp < s + ranges[s][1]:
            pick = s
    if pick is None:
        print("no stack range for rsp")
        return
    baserva, size = ranges[pick]
    lo = rsp - pick
    stack = d[baserva + lo:baserva + size]
    print("stack range 0x%X..0x%X, showing %d bytes from rsp" % (pick, pick + size, min(len(stack), 0x1200)))
    fl = funcs()
    shown = 0
    for i in range(0, min(len(stack), 0x1200) - 4, 4):
        w = struct.unpack_from("<I", stack, i)[0]
        if 0x10000 <= w < 0x2F0000:
            nb = nearest(fl, w)
            print("  [+%04X] 0x%08X  %s +0x%X" % (i, w, nb[1] if nb else "?", w - nb[0] if nb else 0))
            shown += 1
            if shown > 60:
                break


if __name__ == "__main__":
    main()
