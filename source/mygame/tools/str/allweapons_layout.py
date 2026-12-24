"""Create the initial 1_2 test layout once and verify the pickup IDs."""
from pathlib import Path
from collections import Counter
from zlib import crc32
from walk import walk

mods = Path(__file__).resolve().parents[2] / "mods"
maps = mods / "maps"
archive = mods / "recomp/levelpatch/1_2_level_a.str.allweapons"
data, pairs, records, end = walk(archive)
assert end == len(data) and Counter(r[2] for r in records) == dict(pairs)
ids = {r[1] for r in records if r[2] == 0x7638fd53}

rows = [
    [("PlayerBar", 40), ("PlayerStg", 30), ("PlayerPPSH", 71),
     ("MPPlayerMP28", 32), ("MPPlayerSten", 32), ("PlayerShotgun", 12)],
    [("PlayerGewehr", 15), ("PlayerGewehrScoped", 15), ("PlayerM1", 32),
     ("PlayerM1Scoped", 16), ("PlayerEnfieldScoped", 15), ("PlayerMN1891", 10)],
    [("MPPlayerMNVP", 10), ("PlayerM1bazooka", 6), ("PlayerM9bazooka", 6),
     ("PlayerFrag", 3), ("PlayerFrag3GPouch", 1)],
]
base = [("Player45Auto", 14), ("PlayerKarabiner", 10), ("PlayerThompson", 40),
        ("PlayerMP40", 32), ("PlayerBrit", 3), ("PlayerStick", 3)]
prefix = "Z:\\MOH4\\data\\Shared\\definitions\\Powerups\\"
catalog = []
layout = []
for row, group in enumerate(rows + [base]):
    for col, (name, ammo) in enumerate(group):
        h = crc32(name.encode())
        assert h in ids, name
        if name == "PlayerM9bazooka":
            name = "MPPlayerM9bazooka"  # editor maps this to the campaign pickup
        else:
            catalog.append(f"{h:08X} {ammo} {prefix}{name}.xdd")
        if row < len(rows):
            x, y = -99.0 + col * 1.45, -56.0 + row * 1.85
            layout.append(f"prop {x:.3f} {y:.3f} 0.150 {prefix}{name}.xdd")
assert len(ids) == 25 and len(layout) == 17
for line in (maps / "props_catalog.txt").read_text().splitlines():
    if "Player" not in line:
        catalog.append(line)
for file, lines in [("props_allweapons.txt", catalog), ("1_2.allweapons.txt", layout)]:
    path = maps / file
    if not path.exists():
        path.write_text("\n".join(lines) + "\n", encoding="ascii")
    print(file, len(path.read_text().splitlines()))
