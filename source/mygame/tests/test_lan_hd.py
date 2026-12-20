"""Check a generated USA LAN pack against the extracted DATA directory."""
from pathlib import Path
from collections import Counter
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lan_hd import BODY, GUN, METAL, CLOTH, identity, records


def check(data, pack):
    hud = ET.parse(pack / "hudMP.xml")
    for name in ("compass_center", "compass_glass", "ammo_icon", "grenade_icon"):
        assert hud.findall(f".//*[@texture='{name}']"), name
    for field in ("CombinedClipReserve", "GrenadeCount"):
        assert hud.findall(f".//*[@datalink='{field}']"), field
    levels = sorted((data / "2").glob("2_*/level_a.str"))
    assert len(levels) == 15
    for path in levels:
        header, old = records(path)
        new_header, new = records(pack / (path.parent.name + "_level_a.str"))
        assert header[:8] == new_header[:8] and header[16:] == new_header[16:]
        assert list(map(identity, old)) == list(map(identity, new))
        counts = Counter()
        for before, after in zip(old, new):
            if before == after:
                continue
            _, kind = identity(before)
            counts[kind] += 1
            if kind in (METAL, CLOTH):
                assert before[48:52] == after[48:52]
            if kind in (BODY, GUN, METAL, CLOTH):
                assert before[20:24] == after[20:24]
                assert int.from_bytes(after[28:32], "little") == len(after)-32
        assert counts == {BODY:14, GUN:14, METAL:27, CLOTH:14, 0x248a1b68:9}, counts
    print("Verified HUD and", len(levels), "LAN maps")


if __name__ == "__main__":
    check(*map(Path, sys.argv[1:]))
