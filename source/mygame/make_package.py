"""Builds the clean player package (what goes to the GitHub repo / release zip).

  python make_package.py [version]        -> ..\\release\\MOH-EuropeanAssault-PC-Port-<version>\\ + .zip + -Setup.exe, each with .sha256

Nothing of the private working folder gets in: no game files, logs, pdb, backups, tex_dump, shader cache, saves,
sources of the closed parts, dev .bat files.
"""
import concurrent.futures
import hashlib
import os
import shutil
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TOOLKIT = os.path.join(ROOT, "xboxrecomp-0.16.0")
VERSION = sys.argv[1] if len(sys.argv) > 1 else "0.9.3-beta"
NAME = "MOH-EuropeanAssault-PC-Port-" + VERSION
OUT = os.path.join(ROOT, "release", NAME)
DOCS = os.path.join(HERE, "package_docs")
KEEP_LOCAL = ("game", "xboxdata", "shader_cache", "screenshots", "play_log.txt", "play_log_prev.txt",
              "play_log_crash.txt", "crash.txt", "crash.dmp", "running.flag", "MoH_report.zip")

XEMU_FILES = [
    "src/apu/apu.h", "src/apu/apu_core.c", "src/apu/apu_dsp.c", "src/apu/apu_vp.c", "src/apu/apu_regs.h",
    "src/apu/apu_state.h", "src/apu/apu_debug.h", "src/apu/fpconv.h",
    "src/nv2a/nv2a_regs.h", "src/nv2a/nv2a_core.c", "src/nv2a/nv2a_state.h",
]


def put(src, dst_rel):
    dst = os.path.join(OUT, dst_rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def put_tree(src_dir, dst_rel, skip=()):
    for dp, dn, fn in os.walk(src_dir):
        rel = os.path.relpath(dp, src_dir)
        for f in fn:
            if f in skip:
                continue
            put(os.path.join(dp, f), os.path.normpath(os.path.join(dst_rel, rel, f)))


def default_ini():
    """recomp_settings.ini with every option at its launcher default (options.txt)"""
    lines = []
    lists = {}      # name:n = the n-th number of one comma line (rain_lens_p, squad_marker)
    fov = draw = None
    with open(os.path.join(HERE, "launcher", "options.txt"), encoding="utf-8") as f:
        for l in f:
            l = l.rstrip("\r\n")
            if not l or l.startswith("#"):
                continue
            p = l.split("|")
            if len(p) < 4:
                continue
            tab, key, typ, dflt = p[0], p[1], p[2], p[3]
            if key == "@fov":
                fov = dflt
            elif key == "@draw":
                draw = dflt
            elif typ in ("choice", "toggle", "lang") and not key.startswith("@"):
                name, _, n = key.partition(":")
                if not n:
                    lines.append("%s=%s" % (key, dflt))
                    continue
                if name not in lists:
                    lists[name] = {}
                    lines.append(name)
                lists[name][int(n)] = dflt
    for i, l in enumerate(lines):
        if l in lists:
            v = lists[l]
            assert sorted(v) == list(range(len(v))), l
            lines[i] = l + "=" + ",".join(v[k] for k in range(len(v)))
    names = [l.split("=")[0] for l in lines]
    assert len(names) == len(set(names)), "a setting twice in options.txt"
    assert "menu_lang" in names
    # first_run=1: the launcher picks the picture size from the monitor once, then removes the line
    lines += ["launcher_lang=en", "launcher_music=1", "first_run=1"]
    return "\r\n".join(lines) + "\r\n", fov, draw


def main():
    # A tester may be running this very folder with his own game files in game\ (and its logs, caches and saves): never
    # delete those, and never zip them (see KEEP_LOCAL and the zip loop).
    if os.path.isdir(OUT):
        for name in os.listdir(OUT):
            if name in KEEP_LOCAL:
                continue
            full = os.path.join(OUT, name)
            shutil.rmtree(full) if os.path.isdir(full) else os.remove(full)
    os.makedirs(OUT, exist_ok=True)

    put(os.path.join(HERE, "MOHEuropeanAssault.exe"), "MOHEuropeanAssault.exe")
    # the linker writes the full path of the .pdb into the exe, with the Windows user name in it: ship only the file name
    exe = os.path.join(OUT, "MOHEuropeanAssault.exe")
    with open(exe, "rb") as f:
        data = f.read()
    end = data.find(b"your_game_recomp.pdb\0")
    at = data.rfind(b"RSDS", 0, end) + 24
    assert end > 0 and 0 < end - at < 260 and data[at + 1:at + 3] == b":\\", "pdb path not found in the exe"
    end += len(b"your_game_recomp.pdb")
    data = data[:at] + b"MOHEuropeanAssault.pdb".ljust(end - at, b"\0") + data[end:]
    assert b"\\Users\\" not in data
    with open(exe, "wb") as f:
        f.write(data)
    put(os.path.join(HERE, "Launcher.exe"), "Launcher.exe")
    put(os.path.join(HERE, "menu_cursor.png"), "menu_cursor.png")
    put(os.path.join(HERE, "mkb.ini"), "mkb.ini")
    # Ship only campaign lighting data, never the player's saved map edits.
    for mission in (1, 2, 4, 5, 8, 9, 11, 15, 21, 22, 24):
        for suffix in ("lights", "spot"):
            rel = os.path.join("mods", "maps", f"1_{mission}.{suffix}")
            put(os.path.join(HERE, rel), rel)

    # launcher data only (its source stays private)
    for f in ("options.txt",):
        put(os.path.join(HERE, "launcher", f), os.path.join("launcher", f))
    put_tree(os.path.join(HERE, "launcher", "lang"), os.path.join("launcher", "lang"))
    put_tree(os.path.join(HERE, "launcher", "art"), os.path.join("launcher", "art"))
    put_tree(os.path.join(HERE, "launcher", "music"), os.path.join("launcher", "music"))

    # mods and languages
    put(os.path.join(HERE, "mods", "README.txt"), os.path.join("mods", "README.txt"))
    put(os.path.join(HERE, "mods", "weapons", "README.txt"), os.path.join("mods", "weapons", "README.txt"))
    put(os.path.join(HERE, "mods", "sounds", "README.txt"), os.path.join("mods", "sounds", "README.txt"))
    put(os.path.join(HERE, "mods", "ai", "README.txt"), os.path.join("mods", "ai", "README.txt"))
    put(os.path.join(HERE, "mods", "ai", "tuning.txt"), os.path.join("mods", "ai", "tuning.txt"))
    # only the shipped set (README + the hi-res font atlases); the working folder also holds test replacements
    # our own pictures ship in mods\recomp\textures; mods\textures stays empty for the player
    found = {}
    for dp, dn, fn in os.walk(os.path.join(HERE, "mods", "recomp", "textures")):
        for f in fn:
            found[f] = os.path.join(dp, f)
    put(os.path.join(HERE, "mods", "README_TEXTURES.txt"), os.path.join("mods", "README_TEXTURES.txt"))
    os.makedirs(os.path.join(OUT, "mods", "textures"), exist_ok=True)   # empty: only for the player's own pictures
    for f, src in sorted(found.items()):
        if f.endswith("_hd.png") or f == "4b5d093417bcbfdd_256x256_f0b.png":
            put(src, os.path.join("mods", "recomp", "textures", f))
    RC = os.path.join("mods", "recomp")   # everything WE added lives in mods\recomp (one folder, so mods\ stays clean for the player)
    put_tree(os.path.join(HERE, RC, "screenfx"), os.path.join(RC, "screenfx"))
    for f in ("snow_trial_1.png", "snow_trial_2.png", "snow6_boot.png"):
        put(os.path.join(HERE, RC, "sky", f), os.path.join(RC, "sky", f))
    put_tree(os.path.join(HERE, RC, "sounds", "snow_trial"), os.path.join(RC, "sounds", "snow_trial"))
    put_tree(os.path.join(HERE, "mods", "HDFont"), os.path.join("mods", "HDFont"))
    put_tree(os.path.join(HERE, RC, "buttons"), os.path.join(RC, "buttons"))
    put_tree(os.path.join(HERE, RC, "filters"), os.path.join(RC, "filters"))   # screen filter preview picture (F1 live preview)
    put_tree(os.path.join(HERE, RC, "blood"), os.path.join(RC, "blood"))   # blood stain atlas (blood_stain.c)
    put_tree(os.path.join(HERE, RC, "bloodclips"), os.path.join(RC, "bloodclips"))   # blood flow: the baked reference clips (toolsloodclips.py)
    for f in ("soldier.hib", "mpanim.bin", "holds.bin", "fingers.bin", "actions.bin", "hold_defaults.txt"):   # the own body: model, clips, weapon holds
        put(os.path.join(HERE, RC, "fpbody", f), os.path.join(RC, "fpbody", f))
    put_tree(os.path.join(HERE, RC, "smoke"), os.path.join(RC, "smoke"))   # smoke grenade model (smoke_model.h)
    put_tree(os.path.join(HERE, RC, "crate"), os.path.join(RC, "crate"))
    put_tree(os.path.join(HERE, RC, "trees"), os.path.join(RC, "trees"))   # our trees: the level folders (picture + maps + wind.png) and the baked densities
    put_tree(os.path.join(HERE, RC, "holt_voice"), os.path.join(RC, "holt_voice"))   # Holt's squad orders (holt_voice.c)
    put_tree(os.path.join(HERE, RC, "radio"), os.path.join(RC, "radio"))   # the SC-536 and the hand pose of the radio gesture (radio_call.c)
    put_tree(os.path.join(HERE, RC, "planes"), os.path.join(RC, "planes"))   # sky planes: atlas.bin + fx.bin (planes.c)
    put_tree(os.path.join(HERE, RC, "sounds", "planes"), os.path.join(RC, "sounds", "planes"))   # sky planes: own sound bank + catalog.txt
    for f in ("hand_pose.txt", "morphine_hand.txt", "bandage_hand.txt", "morphine_pose.txt", "bandage_pose.txt", "syringe.png", "bandage.png"):   # heal animation: the hands + paths tuned with tools\heal\preview
        put(os.path.join(HERE, RC, "heal", f), os.path.join(RC, "heal", f))
    # sounds of pain / breath / hold breath / bullet whiz (game_sfx.c) and of the heal animation
    for d in ("breath", "holdbreath", "pain", "whiz"):
        put_tree(os.path.join(HERE, RC, "sounds", d), os.path.join(RC, "sounds", d))
    put_tree(os.path.join(HERE, RC, "heal", "sounds"), os.path.join(RC, "heal", "sounds"))
    put_tree(os.path.join(HERE, RC, "cursors"), os.path.join(RC, "cursors"))
    for sub, f in (("coopbody", "body.bin"),   # without it there is no body at all (first/third person, co-op)
                   ("sky", "clouds.png"), ("sky", "stars.png"), ("sky", "moon.png"),
                   ("hud", "weapon_icons.png"), ("hud", "hud_sheet.png"), ("hud", "hud_rally.png"),
                   ("decap", "flesh.png"), ("decap", "arm.png"), ("decap", "leg.png"),
                   ("weaponmat", "thompson_pbr.png")):
        put(os.path.join(HERE, RC, sub, f), os.path.join(RC, sub, f))
    # weapons of all missions: only our recipes. The launcher makes the finished files from the player's own copy (weapons_build.h);
    # the finished ones hold parts of the game and must never be shipped
    for mission in (1, 2, 4, 5, 8, 9, 11, 15, 21, 22, 24):
        rel = os.path.join(RC, "levelpatch", f"1_{mission}.lpd")
        put(os.path.join(HERE, rel), rel)
    put(os.path.join(HERE, RC, "levelpatch", "common.bin"), os.path.join(RC, "levelpatch", "common.bin"))
    for f in ("m9_ground.bin", "weapon_ground.bin"):
        put(os.path.join(HERE, RC, "levelpatch", f), os.path.join(RC, "levelpatch", f))
    rel = os.path.join("mods", "maps", "props_allweapons.txt")
    put(os.path.join(HERE, rel), rel)
    tex = os.path.join("mods", "recomp", "textures")
    put(os.path.join(HERE, "mods", "README_PBR.txt"), os.path.join("mods", "README_PBR.txt"))   # the material-map naming (<hash>_h/_n/_r/_e/_m.png)
    for h in ("efac8568169dfff6", "86fcfe3909541bcb", "3c0f2af318ec8ed5", "24bcb3d00e11c12b", "331da2fd38bc1ed9"):   # the 5 shipped parallax height maps; the other maps in the working folder are his test pictures
        src = found.get(h + "_h.png") or os.path.join(HERE, "package_docs", "heights", h + "_h.png")
        put(src, os.path.join(tex, h + "_h.png"))
    for f, dst in (("make_maps.py", "make_maps.py"), ("make_maps.bat", "make_maps.bat"), ("README_MAKE_MAPS.txt", "README.txt")):   # the map maker (needs Python + pillow + numpy on the player's side)
        put(os.path.join(HERE, "tools", f), os.path.join("tools", "MapMaker", dst))
    put_tree(os.path.join(HERE, "languages"), "languages")
    # Shader preload: the list of shader setups the author's game has met (no compiled code, no game data). The game copies it to
    # shader_cache\\setups.bin when the player has none yet (nv2a_gpu.c psm_read)
    with open(os.path.join(HERE, "shader_cache", "setups.bin"), "rb") as f:
        data = f.read()
    size = int.from_bytes(data[4:8], "little")
    assert data[:4] == b"PSM1" and size > 1000 and (len(data) - 8) % size == 0 and len(data) > 8 + 40 * size, "setups.bin is not whole"
    print("shader setups:", (len(data) - 8) // size)
    with open(os.path.join(OUT, RC, "setups.bin"), "wb") as f:
        f.write(data)

    # the version the launcher shows and compares with the newest GitHub release
    with open(os.path.join(OUT, "launcher", "version.txt"), "w", newline="") as f:
        f.write(VERSION + "\n")

    # the empty game folder
    put(os.path.join(DOCS, "game_README.txt"), os.path.join("game", "README.txt"))

    # settings
    ini, fov, draw = default_ini()
    with open(os.path.join(OUT, "recomp_settings.ini"), "w", encoding="utf-8", newline="") as f:
        f.write(ini)
    if fov:
        with open(os.path.join(OUT, "fov_saved.txt"), "w", newline="") as f:
            f.write(fov + "\n")
    if draw:
        with open(os.path.join(OUT, "draw_saved.txt"), "w", newline="") as f:
            f.write(draw + "\n")

    # documents
    for d in ("README.md", "LICENSE.txt", "NOTICE.txt", "SOURCE.txt", "KNOWN_ISSUES.txt", "WHATS_NEW_" + VERSION + ".md", "WHATS_NEW_" + VERSION + ".ar.md"):
        put(os.path.join(DOCS, d), d)
    put(os.path.join(HERE, "recomplauncher.json"), "recomplauncher.json")   # RecompLauncher manifest, top of the zip next to the exe
    put(os.path.join(TOOLKIT, "LICENSES", "LGPL-2.1.txt"), os.path.join("LICENSES", "LGPL-2.1.txt"))
    put(os.path.join(TOOLKIT, "LICENSE"), os.path.join("LICENSES", "xboxrecomp-MIT.txt"))
    for rel in XEMU_FILES:
        put(os.path.join(TOOLKIT, rel), os.path.join("source", "xemu-derived", rel.replace("/", os.sep)))

    # zip + hash
    zpath = OUT + ".zip"
    if os.path.exists(zpath):
        os.remove(zpath)
    sys.path.insert(0, os.path.join(HERE, "setup"))
    import build_setup
    spath = OUT + "-Setup.exe"
    ex = concurrent.futures.ThreadPoolExecutor(1)       # the Setup is made while the zip is written
    th = ex.submit(build_setup.build, OUT, VERSION, spath, KEEP_LOCAL)
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for dp, dn, fn in os.walk(OUT):
            for f in sorted(fn):
                full = os.path.join(dp, f)
                rel = os.path.relpath(full, OUT).replace("\\", "/")
                if rel != "game/README.txt" and rel.split("/")[0] in KEEP_LOCAL:
                    continue
                z.write(full, os.path.join(NAME, os.path.relpath(full, OUT)))
        z.writestr(zipfile.ZipInfo(NAME + "/mods/textures/"), "")
        z.writestr(zipfile.ZipInfo(NAME + "/game/"), "")      # the folder stays even when empty-looking
    th.result()
    ex.shutdown()
    for path in (zpath, spath):
        h = hashlib.sha256()
        with open(path, "rb") as f:
            for b in iter(lambda: f.read(1 << 20), b""):
                h.update(b)
        with open(path + ".sha256", "w") as f:
            f.write("%s  %s\n" % (h.hexdigest(), os.path.basename(path)))
        print("%-60s %.1f MB  %s" % (os.path.basename(path), os.path.getsize(path) / 1e6, h.hexdigest()))
    total = sum(os.path.getsize(os.path.join(dp, f)) for dp, _, fn in os.walk(OUT) for f in fn)
    print("package:", OUT, "%.1f MB" % (total / 1e6))


main()
