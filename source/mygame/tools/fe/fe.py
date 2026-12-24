"""BIGF (.viv / .big) archive reader/writer for MOH European Assault FE data.

BIGF layout:
   0  'BIGF'
   4  u32 BE total size
   8  u32 BE entry count
  12  u32 BE header size (data start, aligned)
  16  entries: off u32 BE, size u32 BE, name latin1 + NUL
Data area starts at the first entry offset; files may be padded.
"""
import struct, sys, os

ALIGN = 16


def parse(buf):
    assert buf[:4] == b"BIGF", "not a BIGF archive"
    total, count, hdr = struct.unpack(">III", buf[4:16])
    p = 16
    ents = []
    for _ in range(count):
        off, size = struct.unpack(">II", buf[p:p + 8])
        p += 8
        e = buf.index(b"\x00", p)
        name = buf[p:e].decode("latin1")
        p = e + 1
        ents.append((name, off, size))
    return ents, hdr, p


def read(path):
    b = open(path, "rb").read()
    ents, hdr, hdr_end = parse(b)
    return b, ents, hdr, {n: b[o:o + s] for n, o, s in ents}, [(n, o, s) for n, o, s in ents]


def build(ents, data, pad=ALIGN):
    """ents: list of (name, size-placeholder) or list of names -> keeps given order.
    data: dict name -> bytes. Padding between entries follows the alignment given."""
    names = [e if isinstance(e, str) else e[0] for e in ents]
    count = len(names)
    hdr_len = 16 + sum(8 + len(n) + 1 for n in names)
    start = (hdr_len + pad - 1) // pad * pad
    out_hdr = bytearray(b"BIGF" + b"\x00" * 12)
    blob = bytearray()
    pos = start
    for n in names:
        d = data[n]
        out_hdr += struct.pack(">II", pos, len(d)) + n.encode("latin1") + b"\x00"
        blob += d
        pos += len(d)
        nxt = (pos + pad - 1) // pad * pad
        blob += b"\x00" * (nxt - pos)
        pos = nxt
    out_hdr += b"\x00" * (start - len(out_hdr))
    total = start + len(blob)
    out_hdr[4:16] = struct.pack(">III", total, count, start)
    return bytes(out_hdr + blob)


def main(argv):
    if len(argv) < 3:
        print("usage: fe.py list|extract <archive> [outdir] | pack <outdir> <archive>")
        return 1
    cmd, path = argv[1], argv[2]
    if cmd == "list":
        b, ents, hdr, data, _ = read(path)
        for n, o, s in ents:
            print("%-44s %8d %8d" % (n, o, s))
        print("count", len(ents), "hdr", hdr, "size", len(b))
    elif cmd == "extract":
        out = argv[3] if len(argv) > 3 else path + "_x"
        b, ents, hdr, data, _ = read(path)
        os.makedirs(out, exist_ok=True)
        for n, o, s in ents:
            p = os.path.join(out, n.replace("\\", "/"))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            open(p, "wb").write(data[n])
        print("extracted", len(ents), "->", out)
    elif cmd == "pack":
        out = argv[2]
        src = argv[3]
        names = []
        with open(os.path.join(src, "_order.txt")) as f:
            for line in f:
                line = line.strip()
                if line:
                    names.append(line)
        data = {n: open(os.path.join(src, n.replace("\\", "/")), "rb").read() for n in names}
        open(out, "wb").write(build(names, data))
        print("packed", len(names), "->", out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
