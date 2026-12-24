"""Campaign M9 pickup with multiplayer animations and optional full arsenal."""
from closure import load
from pathlib import Path
import struct
import sys
import zlib
from mergeall import merge_all
from props import parse
from walk import walk

folder = Path(__file__).resolve().parents[2] / "mods/recomp/levelpatch"
all_weapons = sys.argv[1:2] == ["--all"]
level_id = sys.argv[2] if all_weapons and len(sys.argv) == 3 else "1_2"
assert level_id in ("1_1", "1_2", "1_4", "1_5", "1_8", "1_9", "1_11", "1_15", "1_21", "1_22", "1_24")
output = folder / (level_id + "_level_a.str.allweapons" if all_weapons else "1_2_level_a.str.mpbazooka")
temp = output.with_suffix(".hybrid.tmp")
sp, mp = 0x03157301, 0x9A888FD9
plan = [("2_51", ["MPPlayerM9bazooka"]), ("1_21", ["PlayerM9bazooka"])]
if all_weapons:
    plan[1][1].extend(["PlayerBar", "PlayerGewehrScoped", "PlayerFrag"])
    plan.extend([
        ("1_22", ["PlayerStg", "PlayerShotgun", "PlayerM1Scoped", "PlayerFrag3GPouch"]),
        ("1_11", ["PlayerPPSH", "PlayerGewehr", "PlayerM1bazooka"]),
        ("1_15", ["PlayerMN1891"]), ("1_8", ["PlayerEnfieldScoped"]),
        ("1_4", ["PlayerM1"]),
        ("2_51", ["MPPlayerMP28", "MPPlayerSten", "MPPlayerMNVP"]),
    ])
    plan.append(("1_2", ["Player45Auto", "PlayerStick", "PlayerKarabiner",
                         "PlayerThompson", "PlayerBrit", "PlayerMP40"]))
    native = {n for _, n, t, _, _ in load(level_id)[2] if t == 0x7638fd53}
    if sp in native:
        plan.remove(("2_51", ["MPPlayerM9bazooka"]))
    required = {zlib.crc32(name.encode()) for _, names in plan for name in names} - {mp}
    plan = [(donor, [name for name in names if zlib.crc32(name.encode()) not in native])
            for donor, names in plan]
    plan = [(donor, names) for donor, names in plan if names]
temp.write_bytes(merge_all(level_id, plan))
data, pairs, records, end = walk(temp)
assert len(data) == end and len(records) == sum(c for _, c in pairs)

def weapon(h):
    o, _, _, size, _ = next(r for r in records if r[1:3] == (h, 0x7638fd53))
    body = bytearray(data[o:o+size])
    return o, body, {struct.unpack_from("<I", v)[0]: (i+28, k, v)
                     for i, k, t, _, v in parse(body[16:])[0] if t == 6}

if not all_weapons or sp not in native:
    mo, original, source = weapon(mp)
    so, hybrid, target = weapon(sp)
    # The weapon and hand animation properties share a key and occur in reverse order.
    for campaign, multiplayer in [(0xb689a966, 0xe9c92590), (0x916a4a54, 0xbc282a71),
                                  (0xbc07a894, 0xdb22a675)]:
        offset, key, old = target[campaign]
        _, mp_key, value = source[multiplayer]
        assert key == mp_key and old[4:] == value[4:]
        assert struct.unpack("<II", value) in {r[1:3] for r in records}
        hybrid[offset:offset+8] = value
    assert mo < so
    # Keep the campaign pickup ID. Drop the duplicate MP weapon, retaining its assets.
    out = bytearray(data[:mo] + data[mo+len(original):so] + hybrid + data[so+len(hybrid):])
    struct.pack_into("<II", out, 8, len(out), len(out))
    for i, (kind, count) in enumerate(pairs):
        if kind == 0x7638fd53:
            struct.pack_into("<I", out, 28+8*i, count-1)
    temp.write_bytes(out)
    data, pairs, records, end = walk(temp)
    assert end == len(data) and len(records) == sum(c for _, c in pairs)
    assert not any(r[1] == mp for r in records)
    assert weapon(sp)[1] == hybrid
    assert {0xe9c92590, 0xbc282a71, 0xdb22a675, 0x73afc33b} <= weapon(sp)[2].keys()
if all_weapons:
    keys = {r[1:3] for r in records}
    catalog = []
    for level, names in plan:
        for name in names:
            h = zlib.crc32(name.encode())
            if h == mp:
                continue
            _, body, refs = weapon(h)
            assert all(struct.unpack("<II", v) in keys for _, _, t, _, v in parse(body[16:])[0] if t == 6), name
            catalog.append(name)
    assert len(required) == 23 and required - native == {zlib.crc32(n.encode()) for n in catalog}
    assert all((h, 0x7638fd53) in keys for h in required | native)
    print(len(data), len(records), "validated weapons:", *catalog)
temp.replace(output)
