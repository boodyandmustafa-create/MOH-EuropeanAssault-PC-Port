"""Exercise the generated viewport branch without game data."""
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lan_view import install

with tempfile.TemporaryDirectory() as tmp:
    gen = Path(tmp)
    src = gen / "recomp_0000.c"
    src.write_text("""
#include <stdint.h>
#include <assert.h>
volatile long g_netplay_view;
#define MEM32(addr) (ebp + 1)
#define MEMF(addr) (rects[((addr)-0x3C2FD0)/4])
static float rects[5*28];
static unsigned render(uint32_t ebx, unsigned rotation) {
    unsigned drawn = 0, ebp = 0, eax = 0, esi = 0;
    for (unsigned i=0; i<ebx; i++) {
        unsigned slot = (i + rotation) % ebx;
        float *r = rects + (i+1)*28;
        r[16] = ebx==4 && (slot&1) ? 321 : 0;
        r[17] = slot >= ebx/2 ? 241 : 0;
        r[22] = ebx==4 ? 319 : 640;
        r[23] = 239;
    }
loc_00080C0E: ;
    esi = eax;
    drawn |= 1u << ((ebp + rotation) % ebx);
loc_00080CD4: ;
    if (++ebp < ebx) goto loc_00080C0E;
    return drawn;
}
int main(void) {
    for (int seats = 1; seats <= 4; seats++) {
        for (int view = -1; view <= 9; view++) {
            g_netplay_view = view;
            unsigned expected = (1u << seats) - 1;
            if (seats == 2 && view >= 1 && view <= 2) expected = 1u << (view-1);
            if (seats == 4 && view >= 5 && view <= 8) expected = 1u << (view-5);
            for (unsigned r=0; r<seats; r++) assert(render(seats,r) == expected);
        }
    }
    return 0;
}
""")
    install(gen)
    once = src.read_bytes()
    install(gen)
    assert src.read_bytes() == once
    exe = gen / "viewport.exe"
    subprocess.run(["gcc", "-std=c11", "-O2", src, "-o", exe], check=True)
    subprocess.run([exe], check=True)
    print("Viewport selection passed for all seats, shared and mismatched layouts")
