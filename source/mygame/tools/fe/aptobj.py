"""Dump sections and disassemble an EA Apt '.o' object (MIPS32 LE ELF relocatable)."""
import struct, sys
import capstone

path = sys.argv[1]
b = open(path, "rb").read()

e_type, e_machine, e_ver, e_entry, e_phoff, e_shoff, e_flags, e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack("<HHIIIIIHHHHHH", b[16:52])
secs = []
for i in range(e_shnum):
    o = e_shoff + i * e_shentsize
    name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack("<IIIIIIIIII", b[o:o + 40])
    secs.append(dict(name=name, typ=typ, flags=flags, addr=addr, off=off, size=size, link=link, info=info, align=align, entsize=entsize))

shstr = b[secs[e_shstrndx]["off"]:secs[e_shstrndx]["off"] + secs[e_shstrndx]["size"]]


def nm(x):
    e = shstr.index(b"\x00", x)
    return shstr[x:e].decode("latin1")


for i, s in enumerate(secs):
    s["nm"] = nm(s["name"])
    print("[%2d] %-16s type=%2d flags=%08x off=%5d size=%5d link=%d info=%d entsz=%d" %
          (i, s["nm"], s["typ"], s["flags"], s["off"], s["size"], s["link"], s["info"], s["entsize"]))

# symbols
symtab = [s for s in secs if s["typ"] == 2]
for st in symtab:
    strtab = secs[st["link"]]
    strs = b[strtab["off"]:strtab["off"] + strtab["size"]]
    n = st["size"] // 16
    print("\n-- symbols (%d) --" % n)
    for i in range(n):
        o = st["off"] + i * 16
        name, value, size, info, other, shndx = struct.unpack("<IIIBBH", b[o:o + 16])
        e = strs.index(b"\x00", name)
        print("%3d %-28s value=%5d size=%4d info=%02x shndx=%d" % (i, strs[name:e].decode("latin1"), value, size, info, shndx))

# relocations
for s in secs:
    if s["typ"] != 9:
        continue
    print("\n-- reloc in %s (%d) --" % (secs[s["info"]]["nm"], s["size"] // 8))
    for i in range(s["size"] // 8):
        o = s["off"] + i * 8
        r_off, r_info = struct.unpack("<II", b[o:o + 8])
        print("  off=%5d sym=%d type=%d" % (r_off, r_info >> 8, r_info & 0xff))

# disassemble executable sections
md = capstone.Cs(capstone.CS_ARCH_MIPS, capstone.CS_MODE_MIPS32 + capstone.CS_MODE_LITTLE_ENDIAN)
for s in secs:
    if not (s["flags"] & 4) or s["typ"] == 8:
        continue
    code = b[s["off"]:s["off"] + s["size"]]
    print("\n===== %s =====" % s["nm"])
    for ins in md.disasm(code, 0):
        print("%05x  %-8s %s %s" % (ins.address, ins.bytes.hex(), ins.mnemonic, ins.op_str))
