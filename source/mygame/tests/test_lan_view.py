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
volatile long g_netplay_view, g_lan_listener, g_lan_actor_order, g_online_return;
static int invalid, waiting;
int netplay_waiting_camera(void) { return waiting; }
#define MEM32(addr) (invalid ? 0 : ebp + 1)
#define MEMF(addr) (rects[((addr)-0x3C2FD0)/4])
static float rects[5*28];
static unsigned render(uint32_t ebx, unsigned rotation) {
    unsigned drawn = 0, ebp = 0, eax = 0, esi = 0;
    for (unsigned i=0; i<ebx; i++) {
        unsigned slot = (i + rotation) % ebx;
        float *r = rects + (i+1)*28;
        r[16] = ebx>=3 && (slot&1) ? 321 : 0;
        r[17] = slot >= (ebx+1)/2 ? 241 : 0;
        r[22] = ebx>=3 ? 319 : 640;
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
            waiting=1;
            if (view && seats==1) assert(render(1,0)==0);
            waiting=0;
            unsigned expected = (1u << seats) - 1;
            if (seats > 1 && view) expected = 0;
            if (seats == 2 && view >= 1 && view <= 2) expected = 1u << (view-1);
            if (seats >= 3 && view >= 5 && view <= 4+seats) expected = 1u << (view-5);
            for (unsigned r=0; r<seats; r++) {
                g_lan_listener = 0;
                assert(render(seats,r) == expected);
                if (expected && expected != (1u << seats) - 1) {
                    unsigned slot = (unsigned)view - (seats>=3 ? 5 : 1);
                    assert(g_lan_listener == 1 + (slot + seats - r) % seats);
                    if (seats>=3) for (unsigned i=0;i<seats;i++)
                        assert(((g_lan_actor_order>>(4*i))&15)==1+(i+seats-r)%seats);
                } else assert(!g_lan_listener);
                g_online_return = 1;
                assert(render(seats,r) == 0);
                g_online_return = 0;
                invalid = 1;
                assert(render(seats,r) == (view && seats>1 ? 0 : expected));
                invalid = 0;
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
    print("Viewport selection passed for all seats, invalid layouts and disconnects")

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
    start = gpu.index("static int online_rect(")
    src.write_text("#include <assert.h>\n#include <math.h>\n" + gpu[start:gpu.index("static float s_wide_fixed", start)] + """
int main(void) {
    const int views[] = {1,2,5,6,7,8};
    for (int q=0;q<2;q++) {
        unsigned width=q ? 319 : 640;
        float src[12][4]={0},dst[12][4];
        for (int i=0;i<4;i++) {
            src[3*i][0]=(i&1)*width;
            src[3*i][1]=119.5f+(i>=2 ? 1 : -1)*(q ? 119.5f : 240.f);
            for (int j=0;j<3;j++) src[3*i+1][j]=128.f/255;
            src[3*i+1][3]=1;
            src[3*i+2][0]=i&1;
            src[3*i+2][1]=i>>1;
        }
        float aspects[]={16.f/9.f,1.6f,4.f/3.f};
        for (int a=0;a<3;a++) {
            assert(online_scope_quad(src,dst,width,239,aspects[a]));
            assert(fabsf(dst[0][1]+dst[6][1]-239)<.001f);
            assert(fabsf((dst[6][1]-dst[0][1])*2-480*aspects[a]*.75f)<.001f);
            assert(dst[0][1]<dst[6][1]);
        }
        src[1][1]=.43f;
        assert(!online_scope_quad(src,dst,width,239,1.6f));
    }
    for (unsigned k=0;k<6;k++) {
        int view=views[k];
        for (int normalized=0;normalized<=1;normalized++)
        for (int gap=0;gap<=1;gap++)
        for (int count=4;count<=6;count+=2) {
            float x=view==6 || view==8 ? 320+gap : 0;
            float y=view==2 || view>=7 ? 240+gap : 0;
            float w=view<=2 ? 640 : 320-gap;
            float src[12][4]={0}, dst[12][4]={0};
            int idx[]={0,1,2,3,2,1};
            for (int i=0;i<count;i++) {
                src[2*i+1][0]=(x+(idx[i]&1)*w)/(normalized ? 640.f : 1.f);
                src[2*i+1][1]=(y+(idx[i]>>1)*(240-gap))/(normalized ? 480.f : 1.f);
            }
            assert(online_rect(view,src,count,2,1,normalized)==view);
            expand_online_rect(view,src,dst,count,2,1,normalized);
            for (int i=0;i<count;i++) {
                assert(dst[2*i+1][0]==(idx[i]&1)*(normalized ? 1 : 640));
                assert(dst[2*i+1][1]==(idx[i]>>1)*(normalized ? 1 : 480));
                assert(dst[2*i][0]==0 && dst[2*i][1]==0);
            }
            dst[7][1]=123;
            expand_online_rect(0,src,dst,count,2,1,normalized);
            expand_online_rect(view==1 ? 2:1,src,dst,count,2,1,normalized);
            assert(dst[7][1]==123);
            src[1][0]+=1;
            expand_online_rect(view,src,dst,count,2,1,normalized);
            assert(dst[7][1]==123);
        }
    }
}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Scope mask geometry, screen overlays, feedback and bloom sampling passed for all six online views and unrelated draws")

    def function(body, signature):
        start=body.index(signature)
        return body[start:body.index("\n}",start)+2]
    patches = (Path(__file__).resolve().parents[1]/"src/game_patches.c").read_text(encoding="utf-8")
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
int netplay_active,netplay_view;
uint32_t g_game_frames;
""" + function(patches,"int game_fire_pending(") + r"""
void game_remote_stride(uint32_t actor) { (void)actor; }
static int drawing;
void game_remote_draw(int begin) { drawing=begin; }
static int repeat(uint32_t esi) {
loc_000A41ED: ;
    return 1;
loc_000A427B: ;
    return 0;
}
static void begin(uint32_t edi) {
loc_000A40FB: ;
}
static void aimed(uint32_t eax) {
loc_000A4336: ;
}
static void spend(uint32_t ecx, int reserve) {
    if(reserve) {
loc_00187F6D: ;
    } else {
loc_00187F75: ;
    }
}
static void spend_inline(uint32_t esi) {
loc_00189C9B: ;
}
void game_online_shot(uint32_t sp) { assert(sp==32); shots++; }
void game_movie_begin(void) { movies++; }
void game_movie_end(void) { movies--; }
int game_movie_skip_pressed(void) { return movies; }
static unsigned emitter_sp;
void game_bind_gun_voice(uint32_t copy,uint32_t sp) { assert(copy==108 && sp==48); }
void game_check_gun_voice(uint32_t copy) { assert(copy==108); }
void game_listener_emitter(uint32_t sp) { emitter_sp=sp; }
#define PUSH32(a,b) ((void)0)
uint32_t lan_local_actor(uint32_t fallback) { return online ? 42 : fallback; }
int netplay_result_row(unsigned seat,int *score,int *points) {
    if (!online) return 0;
    *score=17+seat;
    *points=3+seat;
    return 1;
}
int netplay_result_name(unsigned seat, char *out) {
    if (!online) return 0;
    strcpy(out,seat==3 ? "FifteenLetters!" : seat==2 ? "Third" : seat ? "Second" : "First");
    return 1;
}
static unsigned eax,esp;
#undef MEM32
#undef MEM8
static unsigned profile;
volatile long g_auto_aim=1;
static unsigned tracking[128];
#define MEM32(a) tracking[(a)/4]
static int track_target(void) {
    unsigned edi=0;
loc_0011C65E: ;
    return 1;
loc_0011C6C7: ;
    return 0;
}
#undef MEM32
#define MEM32(a) ((a)==0x3888C0 ? profile : 0)
#define MEM8(a) mem[(a)&255]
static void medkit(void) {
loc_00158650: ;
    eax=99;
}
#undef MEM32
#undef MEM8
#define MEM32(a) mem[a]
#define MEM8(a) mem[a]
uint32_t xbox_HeapAlloc(uint32_t size,uint32_t align) {
    assert(size==64 && align==16);
    return 128;
}
static void actor_name(void) {
loc_0012146C: ;
    eax=99;
}
int main(void) {
    tracking[0x190/4]=123;
    assert(track_target() && tracking[0x190/4]==123);
    g_auto_aim=0;
    assert(!track_target() && !tracking[0x190/4]);
    netplay_active=0; medkit(); assert(eax==99 && esp==0);
    netplay_active=1; medkit(); assert(eax==0x51D63C && mem[60]=='0' && !mem[61]);
    netplay_active=0; profile=0x3864D8; mem[(profile+0x1ED4)&255]=16;
    medkit(); assert(eax==0x51D63C);
    esp=0;
    actor_name();
    assert(eax==99 && esp==0);
    online=1;
    for (int i=0;i<4;i++) {
        eax=i;
        actor_name();
        assert(eax==128+i*16 && esp==4*(i+1));
    }
    assert(!strcmp((char*)mem+128,"First") && !strcmp((char*)mem+144,"Second"));
    assert(!strcmp((char*)mem+160,"Third") && !strcmp((char*)mem+176,"FifteenLetters!"));
    eax=4; actor_name(); assert(eax==99);
    online=0;
    unsigned esp=32,esi=1,eax=1;
    begin(1);
    assert(repeat(1) && repeat(1)); /* offline */
    netplay_active=netplay_view=1;
    g_game_frames=UINT32_MAX-1;
    for(int gun=1;gun<=4;gun++) {
        if (gun%2) begin(gun); else aimed(gun);
    }
    for(int frame=0;frame<4;frame++) {
        ++g_game_frames;
        for(int gun=1;gun<=4;gun++) assert(!repeat(gun));
    }
    spend(2,0);
    assert(repeat(2) && !repeat(2) && !repeat(3));
    spend(3,1);
    assert(repeat(3) && !repeat(3));
    spend_inline(4);
    assert(repeat(4) && !repeat(4));
    g_game_frames+=12; /* aborted animation */
    assert(repeat(1));
    netplay_active=0;
    assert(repeat(1));
    uint32_t ecx=100,ebp=108;
loc_001B0C48: ;
loc_001B1272: ;
loc_001B0B00: ;
    assert(emitter_sp==esp);
loc_0011EFAC: ;
loc_00080C2B: ;
    assert(drawing);
loc_00080CD4: ;
    assert(!drawing);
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
    unsigned edi=96,edx=0;
loc_001753F6: ;
    assert(!edx && !MEM32(edi+4));
loc_001754D5: ;
    assert(!strcmp((char*)mem+80,"PLAYER 2"));
loc_00149707: ;
    assert(eax==1);
    online=1;
loc_00149894: ;
    assert(eax==42);
    mem[esi]=1;
loc_001756D0: ;
    assert(edx==18 && MEM32(edi+4)==4);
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
    draw=patches[patches.index('#include "lan_visual.h"'):patches.index('/* The registration input')]
    src.write_text("""
#include <assert.h>
#include <stdint.h>
#include <string.h>
static unsigned char mem[65536], saved[65536];
#define MEM32(a) (*(uint32_t*)(mem+((a)&65535)))
#define MEMF(a) (*(float*)(mem+((a)&65535)))
static int netplay_active=1,netplay_view=2,netplay_seats=4;
static unsigned tick;
static unsigned patch_tick(int n) { return tick; }
static unsigned game_online_actor(unsigned i) { return 0x80001000+i*0x3000; }
static unsigned netplay_voice_life(unsigned i) { return 1; }
static int jumping;
int netplay_jump_pressed(unsigned i) { return jumping; }
float netplay_draw_height(unsigned i,unsigned life,float body) { return i==0 ? 0 : body; }
""" + draw + """
int main(void) {
    for(unsigned i=0;i<4;i++) {
        unsigned a=game_online_actor(i),b=a+0x1000,w=a+0x1800;
        MEM32(a+0x54)=b; MEM32(b)=0x3157f0; MEMF(a+0x3b0)=100;
        MEM32(b+0x1c)=w; MEM32(w+0x18)=b;
        MEMF(b+0x30)=MEMF(b+0x6c)=MEMF(w+0x6c)=1;
    }
    for (int frame=0;frame<10;frame++) {
        tick+=16667;
        for (unsigned i=0;i<4;i++) {
            unsigned a=game_online_actor(i);
            MEMF(a+0xe0)=frame%2 ? .12f : 0;
            MEMF(a+0xe8)=.17f;
            MEMF(a+0x90)=12.f;
            MEMF(a+0x110)=1.f;
            game_remote_stride(a);
            if (frame==9) assert(fabsf(MEMF(a+0xe0)-(i==1 ? .12f : .06f))<.0001f);
            assert(MEMF(a+0xe8)==.17f && MEMF(a+0x90)==12.f && MEMF(a+0x110)==1.f);
        }
    }
    game_remote_draw(1); game_remote_draw(0);
    tick+=16000;
    for(unsigned i=0;i<4;i++) {
        MEMF(game_online_actor(i)+0x1060)=.05f;
        MEMF(game_online_actor(i)+0x1068)=.08f;
    }
    memcpy(saved,mem,sizeof mem);
    game_remote_draw(1);
    for(unsigned i=0;i<4;i++) {
        unsigned a=game_online_actor(i);
        assert((MEMF(a+0x1060)<.05f)==(i!=1));
        assert((MEMF(a+0x1860)<0)==(i!=1));
        assert((MEMF(a+0x1068)<.08f)==(i!=1));
        assert(fabsf(MEMF(a+0x1068)-MEMF(a+0x1868)-.08f)<.00001f);
    }
    game_remote_draw(0); game_remote_draw(0);
    assert(!memcmp(saved,mem,sizeof mem));
    for (int i=0;i<60;i++) {
        tick+=16667;
        unsigned b=game_online_actor(0)+0x1000;
        MEMF(b+0x68)=i%2 ? .125f : -.125f;
        game_remote_draw(1);
        assert(fabsf(MEMF(b+0x68))<.00001f);
        game_remote_draw(0);
    }
    /* Captured socket transition on takeoff. The gun drops 37 cm
     * relative to the root while the remote feet are still rising. */
    for (int host=0;host<2;host++) {
        netplay_view=host ? 1 : 2;
        unsigned a=game_online_actor(host ? 1 : 2),b=a+0x1000,w=a+0x1800;
        MEM32(w)=0x323df8;
        float last=0;
        tick+=200000;
        for (int frame=0;frame<14;frame++) {
            tick+=frame%2 ? 9000 : 24000;
            jumping=frame==8;
            MEMF(b+0x68)=frame>10 ? (frame-10)*.06f : 0;
            MEMF(w+0x68)=MEMF(b+0x68)+(frame<8 ? 1.18f : .81f);
            memcpy(saved,mem,sizeof mem);
            game_remote_draw(1);
            float relative=MEMF(w+0x68)-MEMF(b+0x68);
            if (frame) assert(fabsf(relative-last)<.10f);
            last=relative;
            game_remote_draw(0);
            assert(!memcmp(saved,mem,sizeof mem));
        }
        /* A different gun cannot inherit the previous attachment offset. */
        MEM32(b+0x1c)=w+0x100;
        memcpy(mem+((w+0x100)&65535),mem+(w&65535),128);
        tick+=16667;
        game_remote_draw(1);
        assert(fabsf(MEMF(w+0x168)-MEMF(b+0x68)-.81f)<.0001f);
        game_remote_draw(0);
    }
}
""")
    subprocess.run(["gcc","-std=c11","-O2","-I",Path(__file__).resolve().parents[1]/"src",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Remote body draw, local exclusion and exact restoration passed")

    settings = (Path(__file__).resolve().parents[1]/"src/recomp_settings.c").read_text(encoding="utf-8")
    manual = (Path(__file__).resolve().parents[1]/"src/recomp_manual.c").read_text(encoding="utf-8")
    src.write_text("""
#include <math.h>
#include <assert.h>
#define WIDE_MIN_ASPECT 1.80f
#define WIDE_MAX_ASPECT 4.f
static int menu,g_netplay_view;
#include <windows.h>
static float s_wide_fixed=0, s_client_asp=1.6f, presented;
static int s_wide_auto,s_asp=1,s_asp_run=1;
static volatile LONG s_aspect_selection;
static void wide_read(void) {}
static int recomp_menu_up(void) { return menu; }

static void recomp_wide_frame(float a) { presented=a; }
static float recomp_present_aspect(float fallback) { return presented; }
static int wide_gate(void) { return !menu; }
static void recomp_wide_set_gate(int (*f)(void)) { }
""" + function(gpu,"static float gameplay_aspect(") + """
""" + function(gpu,"void recomp_wide_select(") + """
""" + function(gpu,"float recomp_wide_target(void)") + """
""" + function(settings,"static void a_asp(") + """
""" + function(settings,"static int  p_asp(") + """
""" + function(gpu,"float recomp_wide_hud_k(void)") + """
""" + function(manual,"static int online_camera_projection(") + """
""" + function(manual,"static float wide_view_factor(") + """
int main(void) {
    float native=16.f/9.f;
    for (int seat=1;seat<=2;seat++) for (int weapon=0;weapon<=1;weapon++) {
        float horizontal=tanf((weapon?67.5f:90.f)*.00872664626f)*4.f/3.f;
        float h=atanf(horizontal), v=atanf(horizontal/(native*2));
        assert(!online_camera_projection(0,&h,&v));
        assert(online_camera_projection(seat,&h,&v));
        assert(fabsf(tanf(h)/tanf(v)-native)<.00001f);
        assert(fabsf(tanf(h)-tanf((weapon?52.5f:70.f)*.00872664626f)*4.f/3.f)<.00001f);
        assert(!online_camera_projection(seat,&h,&v));
        assert(!online_camera_projection(5,&h,&v));
    }
    assert(recomp_wide_target()==0);
    a_asp(-1);
    assert(p_asp());
    a_asp(-1);
    assert(s_asp==4 && !p_asp());
    float target=recomp_wide_target();
    assert(target==1.6f);
    assert(fabsf(native*wide_view_factor(native)-1.6f)<.00001f);
    assert(presented==target);
    assert(fabsf(recomp_wide_hud_k()*target-native)<.00001f);
    g_netplay_view=2;
    assert(fabsf(recomp_wide_hud_k()+.45f)<.00001f);
    a_asp(1); a_asp(1);
    assert(!p_asp() && recomp_wide_target()==0);
    a_asp(-1); a_asp(-1);
    menu=1;
    assert(wide_view_factor(native)==1.f && presented==0);
    assert(gameplay_aspect(native)==0 && gameplay_aspect(4.f/3.f)==0);
    assert(gameplay_aspect(21.f/9.f)==21.f/9.f);
}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("16:10 projection, HUD and menu gate passed")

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
void netplay_launch(unsigned seat,uint32_t weapon) { assert(seat<4); }
int aim_mode(void) { return 3; }
static float mem[4096];
static uint32_t owner,rotated;
volatile long g_lan_actor_order;
#define MEMF(addr) mem[((addr)&0x3fff)/4]
static uint32_t read32(uint32_t addr) {
    if (addr==0x24) return owner;
    if (addr==0x14) return 0x1000;
    if (addr==0xC) return 0x2000;
    return 0x80000000u+((addr-0x3E8D08)/4)*0x400;
}
#define MEM32(addr) read32(addr)
#define shot_f(addr) MEMF(addr)
""" + function(patches,"uint32_t game_online_actor(") + "\n" + function(patches,"void game_online_shot(") + """
int main(void) {
    for (unsigned i=0;i<4;i++) {
        unsigned actor=0x80000000u+i*0x400;
        for (rotated=0;rotated<4;rotated++) {
            g_lan_actor_order=0;
            for (unsigned j=0;j<4;j++) g_lan_actor_order|=(j+1)<<(((j+rotated)%4)*4);
            assert(game_online_actor((i+rotated)%4)==actor);
        }
        g_lan_actor_order=0;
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
int netplay_active=1,netplay_view=1,netplay_seats=4;
unsigned life[4]={1,1,1,1};
unsigned netplay_voice_life(unsigned seat) { return life[seat]; }
uint32_t game_online_actor(unsigned seat) { return MEM32(0x3E8D08+4*seat); }
""" + patches[patches.index("/* The registration input"):patches.index("/* USA emitter registration.")] + """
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
        MEMF(actor+0x3b0)=100;
        MEM32(0x1c)=0x14321D;
        MEM32(0x28)=actor+0x600;
        game_bind_gun_voice(0x600+256*i,0);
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
    /* No native stop for 1200 frames. Death cuts only one owner's sound. */
    for (int frame=0;frame<1200;frame++)
        for (unsigned i=0;i<4;i++) game_check_gun_voice(0x600+256*i);
    assert(gun_voice_count==4);
    MEMF(game_online_actor(1)+0x3b0)=0;
    for (unsigned i=0;i<4;i++) {
        game_check_gun_voice(0x600+256*i);
        assert(MEM8(0x644+256*i)==(i==1));
    }
    MEM32(0x1c)=0x1437BB;
    game_bind_gun_voice(0x600,0);
    life[0]=0;
    game_check_gun_voice(0x600);
    assert(!MEM8(0x644)); /* pool reused for footsteps */
    life[2]++;
    game_check_gun_voice(0x800);
    assert(MEM8(0x844));
    MEM32(0x1c)=0x14321D;
    MEM32(0x28)=game_online_actor(2)+0x600;
    MEM8(0x844)=0;
    game_bind_gun_voice(0x800,0);
    game_check_gun_voice(0x800);
    assert(!MEM8(0x844)); /* new life */
    MEM32(MEM32(game_online_actor(3)+0x1cc)+0x1128)=0;
    game_check_gun_voice(0x900);
    assert(MEM8(0x944));

}
""")
    subprocess.run(["gcc","-std=c11","-O2",src,"-o",exe],check=True)
    subprocess.run([exe],check=True)
    print("Emitter ownership passed for local, remote, world and offline sounds")
