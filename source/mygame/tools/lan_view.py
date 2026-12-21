"""Install the local viewport optimization into a generated USA build."""
from pathlib import Path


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
                }
            }
        }
    }"""
    if hook in body:
        return
    if not body.startswith(marker + "\n    esi = eax;", body.index(marker)):
        sys.exit("Unexpected edits at multiplayer render loop entry")
    chunk.write_text(body.replace(marker, hook))


if __name__ == "__main__":
    install(Path(__file__).resolve().parents[1] / "src/recomp/gen")
