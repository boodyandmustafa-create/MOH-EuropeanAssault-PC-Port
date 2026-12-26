"""Generate the private USA game sources locally. Run with the extracted DEFAULT.XBE."""
from pathlib import Path
from lan_view import install, install_audio, install_presentation
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile

game = Path(__file__).resolve().parents[1]
toolkit = game.parent / "xboxrecomp-0.16.0"
destination = game / "src/recomp/gen"
xbe = Path(sys.argv[1]).resolve(strict=True)

if hashlib.sha256(xbe.read_bytes()).hexdigest() != "5a34d7f3a38293178c34865dc60819b0796f17e1c7091722079cf075d33335e8":
    sys.exit("The address-specific fixes require the tested USA DEFAULT.XBE.")

def run(tool, *args):
    subprocess.run([sys.executable, "-m", "tools."+tool, xbe, *args], cwd=toolkit, check=True)

if any(destination.glob("*.c")):
    sys.exit("Use an empty gen directory with only the tracked recomp_types.h to preserve local edits.")
with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    analysis = work / "analysis.json"
    run("xbe_parser", "--json", analysis)
    run("disasm", "--analysis-json", analysis, "--text-only", "--extra-sections",
        "D3D,DSOUND,XGRPH,XPP", "-o", work)
    # Indirect entry points seen in live traces. Keep them separate so
    # an overlapping CRT entry does not change adjacent function bounds.
    functions = []
    targets = [(0x1d6320,0x1d6390),(0x1d6930,0x1d6970),
               (0x1d8e0d,0x1d8e21),(0x2c3704,0x2c370b)]
    for a,b in targets:
        functions.append(dict(start=f"0x{a:08X}", end=f"0x{b:08X}", name=f"sub_{a:08X}",
            size=b-a, section=".text", confidence=1, detection_method="manual",
            num_instructions=1, has_prologue=False, calls_to=[], called_by=[]))
    extra = work / "extra.json"
    extra.write_text(json.dumps(functions))
    run("recomp", "--all", "--split", "100", "--disasm-dir", work, "--functions", extra,
        "--gen-dir", work / "extra", "--back-edge-yield")
    gen = work / "gen"
    run("recomp", "--all", "--split", "100", "--disasm-dir", work, "--gen-dir", gen,
        "--exclude-manual", game / "src/recomp_manual.c", "--back-edge-yield")
    shutil.copy2(work / "extra/recomp_0000.c", gen / "recomp_extra.c")
    dispatch = gen / "recomp_dispatch.c"
    lookup = "recomp_func_t recomp_lookup(uint32_t xbox_va)\n{"
    body = dispatch.read_text()
    if body.count(lookup) != 1:
        sys.exit("Cannot locate dispatch table")
    hooks = "".join(f"\n    extern void sub_{a:08X}(void);"
                    f"\n    if (xbox_va == 0x{a:08X}) return sub_{a:08X};" for a,_ in targets)
    dispatch.write_text(body.replace(lookup, lookup + hooks))
    # On an MP respawn the temporary source list can have a null next
    # link. Both the copy and cleanup loops expect a circular sentinel.
    marker = "loc_000F14D0: ;"
    chunks = [f for f in gen.glob("recomp_0*.c") if marker in f.read_text()]
    if len(chunks) != 1:
        sys.exit("Could not locate the multiplayer list copy loop")
    chunk = chunks[0]
    chunk.write_text(chunk.read_text().replace(marker, marker + """
    if (!edx) {
        MEM32(edi + 0x18) = edi + 0x14;
        goto loc_000F1510;
    }"""))
    # The two new APT callbacks reach the game's unknown FSCommand branch.
    marker = "loc_00170A98: ;"
    chunk = next(f for f in gen.glob("recomp_0*.c") if marker in f.read_text())
    chunk.write_text(chunk.read_text().replace(marker, marker + """
    {
        extern int net_menu_command(const char *);
        if (net_menu_command((const char *)&MEM8(esi))) {
            esp -= 12;
            goto loc_00170AAC;
        }
    }"""))
    # Populate the 64-byte temporary string already allocated by GetExternVar.
    marker = "loc_00179089: ;"
    chunk = next(f for f in gen.glob("recomp_0*.c") if marker in f.read_text())
    chunk.write_text(chunk.read_text().replace(marker, marker + """
    {
        extern const char *net_menu_value(const char *);
        const char *value = net_menu_value((const char *)&MEM8(esi));
        if (value && MEM32(esp+12)) {
            unsigned n = 0;
            while (value[n] && n+1 < MEM32(esp+16)) {
                MEM8(MEM32(esp+12)+n) = value[n];
                ++n;
            }
            MEM8(MEM32(esp+12)+n) = 0;
            MEM32(esp+20) = n;
            goto loc_001790D3;
        }
    }"""))
    # Correct thrown grenades at the fuse update. The definition is at +0x184.
    marker = "loc_001855F0: ;"
    chunk = next(f for f in gen.glob("recomp_0*.c") if marker in f.read_text())
    chunk.write_text(chunk.read_text().replace(marker, marker + """
    {
        extern int netplay_active;
        extern void netplay_grenade(uint32_t,volatile float *,volatile float *);
        if (netplay_active && MEM32(ecx+0xE4)==0xED497BEAu) {
            uint32_t row=MEM32(ecx+0x184);
            if (row>=0x80000000u && row<0x83ffffa0u)
                netplay_grenade(MEM32(row),&MEMF(ecx+0x60),&MEMF(ecx+0xE8));
        }
    }"""))
    # USA projectile collision, after the game computes the body-region
    # multiplier and before it dispatches the damage event. Skip only that
    # dispatch on the authority for a remote owner's simulated duplicate.
    marker = "loc_000EC31F: ;"
    chunk = next(f for f in gen.glob("recomp_0*.c") if marker in f.read_text())
    body = chunk.read_text()
    if body.count(marker) != 1 or body.count("loc_000EC32B: ;") != 1:
        sys.exit("Unexpected USA projectile contact layout")
    chunk.write_text(body.replace(marker, marker + """
    {
        extern int netplay_active;
        extern int game_online_bullet(uint32_t,uint32_t);
        if (netplay_active && MEM32(ebp+4)==0x001835D9u &&
            game_online_bullet(MEM32(esi+0x1648),esp+0x20))
            goto loc_000EC32B;
    }"""))
    # Apply host confirmation before the health setter compares old and new HP.
    marker = "loc_001167E5: ;"
    chunk = next(f for f in gen.glob("recomp_0*.c") if marker in f.read_text())
    chunk.write_text(chunk.read_text().replace(marker, marker + """
    {
        extern float netplay_damage(unsigned,float,float);
        extern uint32_t game_online_actor(unsigned);
        extern int netplay_active;
        extern int netplay_seats;
        if (netplay_active) for (int i=0;i<netplay_seats;i++)
            if (esi==game_online_actor(i)) {
                xmm0.f[0]=netplay_damage(i,MEMF(esi+0x3B0),xmm0.f[0]);
                break;
            }
    }"""))
    install(gen)
    install_audio(gen)
    install_presentation(gen)
    for src in [*gen.glob("*.c"), gen / "recomp_funcs.h"]:
        shutil.copy2(src, destination / src.name)
