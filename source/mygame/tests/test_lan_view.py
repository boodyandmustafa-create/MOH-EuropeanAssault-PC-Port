"""Exercise the generated viewport branch without game data."""
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lan_view import install, install_audio, install_presentation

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

    # Exercise the two native sorted results rows and both actor-zero sound
    # fallbacks without distributing any Xbox data.
    src.write_text(r"""
#include <stdint.h>
#include <assert.h>
#include <string.h>
static uint8_t mem[256];
#define MEM8(a) mem[a]
#define MEM32(a) mem[a]
static int online, movies, shots;
void game_online_shot(uint32_t sp) { assert(sp==32); shots++; }
void game_movie_begin(void) { movies++; }
void game_movie_end(void) { movies--; }
int game_movie_skip_pressed(void) { return movies; }
static unsigned emitter_sp;
void game_listener_emitter(uint32_t sp) { emitter_sp=sp; }
#define PUSH32(a,b) ((void)0)
uint32_t lan_local_actor(uint32_t fallback) { return online ? 42 : fallback; }
int netplay_result_name(unsigned seat, char *out) {
    if (!online) return 0;
    strcpy(out,seat ? "Second" : "First");
    return 1;
}
int main(void) {
    unsigned esp=32,esi=1,eax=1;
loc_001B0B00: ;
    assert(emitter_sp==esp);
loc_00183C90: ;
    assert(shots==1);
loc_00136DA0: ;
loc_0007F260: ;
    PUSH32(esp, esi);
    assert(0);
loc_0007F2E7: ;
loc_00179100: ;
    PUSH32(esp, esi);
    assert(0);
loc_00179187: ;
loc_0013738B: ;
    assert(!movies);
    strcpy((char*)mem+80,"PLAYER 2");
loc_001754D5: ;
    assert(!strcmp((char*)mem+80,"PLAYER 2"));
loc_00149707: ;
    assert(eax==1);
    online=1;
loc_00149894: ;
    assert(eax==42);
    mem[esi]=1;
loc_001757A8: ;
    assert(!strcmp((char*)mem+80,"Second") && eax==6);
    return 0;
}
""")
    install_presentation(gen)
    once=src.read_bytes()
    install_presentation(gen)
    assert src.read_bytes()==once
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Online results and fallback listeners passed")

    manual = (Path(__file__).resolve().parents[1]/"src/recomp_manual.c").read_text(encoding="utf-8")
    def function(body, signature):
        start=body.index(signature)
        return body[start:body.index("\n}",start)+2]
    src.write_text("""
#include <math.h>
#include <assert.h>
#define WIDE_MIN_ASPECT 1.80f
#define WIDE_MAX_ASPECT 4.f
static int menu,g_netplay_view;
static float target,presented;
static int recomp_menu_up(void) { return menu; }
static float recomp_wide_target(void) { return target; }
static void recomp_wide_frame(float a) { presented=a; }
static float recomp_present_aspect(float fallback) { return presented; }
static int wide_gate(void) { return !menu; }
static void recomp_wide_set_gate(int (*f)(void)) { }
""" + function(gpu,"static float gameplay_aspect(") + """
""" + function(gpu,"float recomp_wide_hud_k(void)") + """
""" + function(manual,"static float wide_view_factor(") + """
int main(void) {
    float native=16.f/9.f;
    target=gameplay_aspect(1280.f/800.f);
    assert(target==1.6f);
    assert(fabsf(native*wide_view_factor(native)-1.6f)<.00001f);
    assert(presented==target);
    assert(fabsf(recomp_wide_hud_k()*target-native)<.00001f);
    g_netplay_view=2;
    assert(fabsf(recomp_wide_hud_k()+.45f)<.00001f);
    menu=1;
    assert(wide_view_factor(native)==1.f && presented==0);
    assert(gameplay_aspect(native)==0 && gameplay_aspect(4.f/3.f)==0);
    assert(gameplay_aspect(21.f/9.f)==21.f/9.f);
}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("16:10 projection, HUD and menu gate passed")

    patches = (Path(__file__).resolve().parents[1]/"src/game_patches.c").read_text(encoding="utf-8")
    src.write_text("""
#include <math.h>
#include <assert.h>
#include <stdint.h>
int netplay_active=1,netplay_view=1,netplay_seats=4,aim;
static int remote;
int netplay_shot_angles(unsigned i,float *p,float *y) {
    if (!remote) return 0;
    *p=.04f; *y=-1.5707963f;
    return 1;
}
int netplay_aiming(unsigned seat) { return aim==seat; }
int aim_mode(void) { return 3; }
static float mem[4096];
static uint32_t owner;
#define MEMF(addr) mem[((addr)&0x3fff)/4]
static uint32_t read32(uint32_t addr) {
    if (addr==0x24) return owner;
    if (addr==0x14) return 0x1000;
    if (addr==0xC) return 0x2000;
    return 0x80000000u+((addr-0x3E8D08)/4)*0x400;
}
#define MEM32(addr) read32(addr)
#define shot_f(addr) MEMF(addr)
""" + function(patches,"void game_online_shot(") + """
int main(void) {
    for (unsigned i=0;i<4;i++) {
        unsigned actor=0x80000000u+i*0x400;
        owner=actor+0x30;
        MEMF(0x18)=5;
        MEMF(actor+0x110)=-1.5707963f;
        MEMF(actor+0x108)=.1f;
        MEMF(actor+0x14C)=.02f;
        MEMF(0x1000)=1;
        MEMF(0x1004)=.04f;
        MEMF(0x1008)=0;
        MEMF(0x2014)=120;
        aim=(i+1)%4;
        game_online_shot(0);
        assert(MEMF(0x1004)==.04f);
        aim=i;
        MEMF(0x2014)=300;
        game_online_shot(0);
        assert(MEMF(0x1004)==.04f);
        MEMF(0x2014)=120;
        game_online_shot(0);
        assert(fabsf(MEMF(0x1004))<.00001f);
        assert(fabsf(MEMF(0x1008)-sinf(.08f))<.00001f);
        remote=1;
        game_online_shot(0);
        assert(fabsf(MEMF(0x1008)-sinf(.04f))<.00001f);
        remote=0;
    }
}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Aimed shots, independent seats, recoil and throw exclusion passed")

    pb = (Path(__file__).resolve().parents[2] / "xboxrecomp-0.16.0/src/kernel/nv2a_pb_exec.c").read_text()
    start=pb.index("        float base=s_gpu.clip_y",pb.index("static float hud_batch_k("))
    src.write_text("""
#include <math.h>
#include <assert.h>
static struct { float clip_x,clip_y; } s_gpu;
volatile int g_mkb_scoped;
typedef struct { float hud_anchor_x; int scope_mask; } Hud;
static float anchor(Hud *pg,float *shift,float width,float l,float r,float t,float b) {
    unsigned ph=0xb4ff95b4u;
    int quarter=width<400;
    float k=-.5f;
""" + pb[start:pb.index("        return k;",start)] + """
    return k;
}
int main(void) {
    for(int i=0;i<6;i++) {
        Hud pg={0};
        float shift;
        float width=i<2 ? 640 : 320;
        float x=s_gpu.clip_x=i>=2 && (i&1) ? 320 : 0;
        float y=s_gpu.clip_y=i==1 || i>=4 ? 240 : 0;
        float cx=x+width/2,cy=y+120;
        anchor(&pg,&shift,width,cx-40,cx+40,cy-40,cy+40);
        assert(shift==cy);
        if (i>=2) assert(pg.hud_anchor_x==cx);
        anchor(&pg,&shift,width,x+10,x+80,y+100,y+170);
        assert(shift>cy);
        g_mkb_scoped=1;
        float scale=anchor(&pg,&shift,width,x,cx,y,cy);
        assert(pg.scope_mask && shift==cy && pg.hud_anchor_x==cx);
        assert(scale==(i<2 ? -.5f : -1.f));
        assert(anchor(&pg,&shift,width,cx,x+width,cy,y+240)==scale);
        assert(shift==cy);
        g_mkb_scoped=0;
        assert(anchor(&pg,&shift,width,x,x+width,y,y+240)==0);
    }
}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Tall reticles stay centered in all online viewports")

    src.write_text("""
#include <stdint.h>
#include <assert.h>
#include <math.h>
static float values[65536];
#define MEMF(a) values[(a)&65535]
static unsigned g_lan_listener=1, eax=7,ecx=8,edx=9,esp=256;
#define PUSH32(sp,v) do { sp-=4; MEM32(sp)=v; } while(0)
#define RECOMP_ABI_CALL(pc,f) do { eax=0x1234; esp+=4; } while(0)
static uint32_t mem[65536];
#define MEM32(a) mem[(a)&65535]
#define MEM8(a) MEM32(a)
uint32_t lan_local_actor(uint32_t fallback) { return MEM32(0x3E8D08); }
""" + function(patches,"static void online_step_position(") + "\n" + function(patches,"void game_listener_emitter(") + """
int main(void) {
    MEM32(0x3E8D54)=4;
    MEM32(0)=0x1B142B;
    MEM32(4)=0x500;
    for (unsigned i=0;i<4;i++) {
        unsigned actor=0x81001000+0x1000*i, soldier=actor+0x300;
        MEM32(0x3E8D08+4*i)=actor;
        MEM32(actor+0x1CC)=soldier;
        MEM32(soldier+0x1128)=actor+0x600;
        unsigned sites[]={0x14321D,0x149F83,0x1437BB,0x1437BB,0x143540};
        unsigned owners[]={actor+0x600,soldier,actor,0,actor};
        for (int k=0;k<5;k++) {
            MEM32(0x1c)=sites[k];
            MEM32(0x28)=owners[k];
            MEM32(0x24)=k==3 ? actor : 0;
            MEM8(0x544)=0;
            MEMF(0x510)=MEMF(0x51c)=1;
            MEMF(actor+0x90)=i*30;
            g_lan_listener=0;
            game_listener_emitter(0);
            assert(!MEM8(0x544));
            g_lan_listener=1;
            game_listener_emitter(0);
            assert(MEM8(0x544)==(i!=0 && k>0 && k!=4));
            float expected=i && !k ? .65f/(1+i) : 1;
            assert(MEMF(0x510)==expected && MEMF(0x51c)==expected);
            if (k==3) {
                MEM8(0x544)=0;
                MEM32(0x50)=0x11572C;
                MEM32(0x550)=0;
                MEMF(actor+0x90)=i==3 ? 55.f : i*4.f;
                game_listener_emitter(0);
                assert(MEM8(0x544)==(i==3));
                assert(MEM32(0x550)==((i==1 || i==2) ? 0x1234 : 0));
                if (i==1 || i==2) assert(MEMF(0x510)>0 && MEMF(0x510)<.8f);
                assert(eax==7 && ecx==8 && edx==9 && esp==256);
                MEM32(0x50)=0;
            }
            if (k==1) {
                MEM8(0x544)=0;
                MEM32(0x28)=99;
                MEM32(0x34)=0x149627;
                MEM32(0x50)=soldier+8;
                game_listener_emitter(0);
                assert(MEM8(0x544)==(i!=0));
            }
        }
    }
}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Emitter ownership passed for local, remote, world and offline sounds")
