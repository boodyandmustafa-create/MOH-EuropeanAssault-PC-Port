"""Install the local viewport optimization into a generated USA build."""
from pathlib import Path
import sys


def install(gen):
    # USA split render loop: EBP is the player index, EBX is also
    # the actor count in the inner loop. Never truncate the actor list.
    marker = "loc_00080C0E: ;"
    chunk = next((f for f in gen.glob("recomp_0*.c") if marker in f.read_text()), None)
    if chunk is None:
        sys.exit("USA multiplayer render loop not found")
    body = chunk.read_text()
    if body.count(marker) != 1 or body.count("loc_00080CD4: ;") != 1:
        sys.exit("Unexpected multiplayer renderer layout")
    hook = marker + """
    {
        extern volatile long g_netplay_view;
        long view = g_netplay_view;
        /* The camera's rectangle follows controller assignment, which
         * need not match player iteration order. Use the same table as
         * the following guest code. Keep shared and unusual layouts. */
        if ((ebx == 2 && view >= 1 && view <= 2) ||
            (ebx == 4 && view >= 5 && view <= 8)) {
            uint32_t index = MEM32(eax + 0x39E8);
            if (index >= 1 && index <= 11) {
                uint32_t rect = 0x3C2FD0 + index * 0x70;
                float x = MEMF(rect + 0x40), y = MEMF(rect + 0x44);
                float w = MEMF(rect + 0x58), h = MEMF(rect + 0x5C);
                if (h >= 236 && h <= 242) {
                    if (ebx == 2 && w == 640 && view != 1 + (y > 120))
                        goto loc_00080CD4;
                    if (ebx == 4 && w >= 318 && w <= 322 &&
                        view != 5 + (x > 160) + 2 * (y > 120))
                        goto loc_00080CD4;
                    extern volatile long g_lan_listener;
                    g_lan_listener=(long)ebp+1;
                }
            }
        }
    }"""
    if hook in body:
        return
    # Upgrade the version that only skipped remote scene passes.
    old = hook.replace("                    extern volatile long g_lan_listener;\n                    g_lan_listener=(long)ebp+1;\n", "")
    if old in body:
        chunk.write_text(body.replace(old,hook))
        return
    if not body.startswith(marker + "\n    esi = eax;", body.index(marker)):
        sys.exit("Unexpected edits at multiplayer render loop entry")
    chunk.write_text(body.replace(marker, hook))


def install_audio(gen):
    # Only the sound system's nearest-player queries. The same guest
    # helper is used for AI and gameplay and must stay intact elsewhere.
    sites = {0x141B9C,0x141C68,0x141D11,0x141DE7,0x148B95,0x1496FD,0x14988A}
    pending = {}
    for path in gen.glob("recomp_0*.c"):
        body = path.read_text()
        if "sub_00130D50" not in body:
            continue
        for ret in tuple(sites):
            marker = f"loc_{ret:08X}: ;"
            if marker not in body:
                continue
            if f"0x{ret:08X}u); RECOMP_ABI_CALL(0x00130D50u" not in body:
                sys.exit("Unexpected sound query layout")
            sites.remove(ret)
            hook = marker + """
    {
        extern volatile long g_lan_listener;
        unsigned index=(unsigned)g_lan_listener-1u;
        if (index<4 && index<MEM32(0x3E8D54)) {
            uint32_t actor=MEM32(0x3E8D08+4*index);
            if (actor>=0x80000000u && actor<0x83fffb00u && MEM32(actor)==0x319950)
                eax=actor;
        }
    }"""
            if hook not in body:
                body=body.replace(marker,hook)
                pending[path]=body
    if sites:
        sys.exit("Missing multiplayer sound queries")
    for path,body in pending.items():
        path.write_text(body)


if __name__ == "__main__":
    folder = Path(__file__).resolve().parents[1] / "src/recomp/gen"
    install(folder)
    install_audio(folder)
