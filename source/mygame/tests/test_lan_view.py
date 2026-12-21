"""Exercise the generated viewport branch without game data."""
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lan_view import install, install_audio

with tempfile.TemporaryDirectory() as tmp:
    gen = Path(tmp)
    src = gen / "recomp_0000.c"
    src.write_text("""
#include <stdint.h>
#include <assert.h>
volatile long g_netplay_view, g_lan_listener;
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
            for (unsigned r=0; r<seats; r++) {
                g_lan_listener = 0;
                assert(render(seats,r) == expected);
                if (expected != (1u << seats) - 1) {
                    unsigned slot = (unsigned)view - (seats==4 ? 5 : 1);
                    assert(g_lan_listener == 1 + (slot + seats - r) % seats);
                } else assert(!g_lan_listener);
            }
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

    # Replay the same nearest-player result through all seven sound hooks.
    sites = [0x141B9C,0x141C68,0x141D11,0x141DE7,0x148B95,0x1496FD,0x14988A]
    src.write_text("""
#include <stdint.h>
#include <assert.h>
volatile long g_lan_listener;
static uint32_t players[4], count;
#define MEM32(a) ((a)==0x3E8D54 ? count : (a)>=0x80000000u ? 0x319950 : players[((a)-0x3E8D08)/4])
static void check(uint32_t expected) {
    uint32_t eax;
""" + "".join(f"""
    eax=123;
    // sub_00130D50 0x{ret:08X}u); RECOMP_ABI_CALL(0x00130D50u
loc_{ret:08X}: ;
    assert(eax==expected);
""" for ret in sites) + """
}
int main(void) {
    for (int i=0;i<4;i++) players[i]=0x80100000u + i*0x10000u;
    for (count=2;count<=4;count+=2)
        for (g_lan_listener=0;g_lan_listener<=5;g_lan_listener++)
            check(g_lan_listener && g_lan_listener<=count ? players[g_lan_listener-1] : 123);
    g_lan_listener=1;
    players[0]=0;
    check(123);
    return 0;
}
""")
    install_audio(gen)
    once=src.read_bytes()
    install_audio(gen)
    assert src.read_bytes()==once
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Audio queries passed for all listeners and missing actors")

    gpu = (Path(__file__).resolve().parents[2] / "xboxrecomp-0.16.0/src/kernel/nv2a_gpu.c").read_text()
    start = gpu.index("static void expand_bloom_uv(")
    src.write_text("#include <assert.h>\n" + gpu[start:gpu.index("\n}", start)+2] + """
int main(void) {
    const int views[] = {1,2,5,6,7,8};
    for (unsigned k=0;k<6;k++) {
        int view=views[k];
        float x=view==6 || view==8 ? 321 : 0;
        float y=view==2 || view>=7 ? 241 : 0;
        float w=view<=2 ? 640 : 319;
        float src[8][4]={0}, dst[8][4]={0};
        for (int i=0;i<4;i++) {
            src[2*i+1][0]=x+(i&1)*w;
            src[2*i+1][1]=y+(i>>1)*239;
        }
        expand_bloom_uv(view,src,dst,2,1);
        for (int i=0;i<4;i++) {
            assert(dst[2*i+1][0]==(i&1)*640);
            assert(dst[2*i+1][1]==(i>>1)*480);
            assert(dst[2*i][0]==0 && dst[2*i][1]==0);
        }
        dst[7][1]=123;
        expand_bloom_uv(0,src,dst,2,1);
        assert(dst[7][1]==123);
        src[1][0]+=1;
        expand_bloom_uv(view,src,dst,2,1);
        assert(dst[7][1]==123);
    }
}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Bloom sampling passed for all six online views and unrelated draws")
