/*
 * game_patches.c -- hand-edited copies of generated functions.
 *
 * Each function here started as the lifter's output (src/recomp/gen) and was
 * changed in as few lines as possible, marked PATCH. recomp_manual.c defines
 * sub_XXXXXXXX as a call to game_patch_XXXXXXXX, which is what keeps the
 * recompiler from generating the original (--exclude-manual).
 */
#include <windows.h>
#include "lan_scores.h"
#include "lan_impact.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include <math.h>
void game_pc_note(uint32_t pc);
extern int game_dev_keys(void);                     /* recomp_manual.c: RECOMP_DEV_KEYS=1 */

/* sub_00196467: before loading a level, flush the menu music stream
 * (IDirectSoundStream_FlushEx), spin on GetStatus until it stops, release it
 * and go on with the load. The spin never ended under the emulated APU, so
 * the campaign never loaded. */
#define PATCH_STREAM_STOP_MS 2000u
#define PATCH_STREAM_QUIET_MS 150u          /* the APU plays none of its voices any more, and DirectSound still says busy */
extern int apu_voices_active(const uint16_t *v, int n);
extern void apu_voice_state_text(const uint16_t *v, int n, char *out, size_t cap);
extern void game_ring_released(void);

/* the APU voices of a DirectSound buffer or stream (interface pointer): the handles, and how many */
static int patch_ds_voices(uint32_t iface, uint16_t *v, int max)
{
    uint32_t m = iface ? MEM32(iface - 0x1C + 0x20) : 0;
    int n = m ? (int)MEM8(m + 0x64) : 0, i;
    if (n > max)
        n = max;
    for (i = 0; i < n; i++)
        v[i] = MEM16(m + 0x0C + 2 * i);
    return n;
}

void game_patch_00196467(void)
{
    DWORD wait_start = 0, quiet_since = 0;
    int still_playing = 0;
    uint32_t ebp = 0;
    ebp = g_ebp;  /* prologue saves caller's frame */
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;

loc_00196467: ;
    PUSH32(esp, ebp);
    ebp = esp;
    g_ebp = ebp; /* publish frame for frameless callees */
    g_seh_ebp = ebp;
    PUSH32(esp, ecx);
    PUSH32(esp, 1);
    PUSH32(esp, 0);
    PUSH32(esp, 0);
    PUSH32(esp, MEM32(0x5239B8));
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0019647Cu); RECOMP_ABI_CALL(0x002ECCBFu, sub_002ECCBF); /* call 0x002ECCBF */

    wait_start = GetTickCount();
loc_0019647C: ;
    eax = ebp + -4;
    PUSH32(esp, eax);
    PUSH32(esp, MEM32(0x5239B8));
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0019648Bu); RECOMP_ABI_CALL(0x002ECD1Fu, sub_002ECD1F); /* call 0x002ECD1F */

loc_0019648B: ;
    _fa = (uint32_t)(MEM8(ebp + -4)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test MEM8(ebp + -4), 1 (8-bit) */
    if (TEST_NZ(_fa, _fb)) {
        /* PATCH: bounded. The APU model does not always report the stream
         * stopped; on the console this takes a few milliseconds. */
        uint16_t vs[4];
        int nv = patch_ds_voices(MEM32(0x5239B8), vs, 4), quiet = nv > 0 && !apu_voices_active(vs, nv);
        DWORD now = GetTickCount();
        char st[320];
        if (!quiet)
            quiet_since = 0;
        else if (!quiet_since)
            quiet_since = now ? now : 1;
        if (now - wait_start < PATCH_STREAM_STOP_MS
            && !(quiet_since && now - quiet_since >= PATCH_STREAM_QUIET_MS)) {
            RECOMP_BACK_EDGE(0x0019648Fu);
            Sleep(1);
            goto loc_0019647C;
        }
        still_playing = 1;
        apu_voice_state_text(vs, nv, st, sizeof st);
        fprintf(stderr, "[PATCH] music stream 0x%08X still busy %u ms after its flush (%s in the APU);"
                        " loading on without releasing it.%s\n",
                MEM32(0x5239B8), (unsigned)(now - wait_start), quiet ? "silent" : "playing", st);
    } else
        fprintf(stderr, "[PATCH] music stream 0x%08X stopped %u ms after its flush\n",
                MEM32(0x5239B8), (unsigned)(GetTickCount() - wait_start));

loc_00196491: ;
    /* PATCH: release the stream only once it has stopped. Freed while its
     * voices are still on DirectSound's service list, the next interrupt
     * walks freed memory. A stream left alive costs a few KB. */
    if (!still_playing) {
        PUSH32(esp, MEM32(0x5239B8));
        g_ebp = ebp; /* frame stays current across calls */
        g_seh_ebp = ebp;
        PUSH32(esp, 0x0019649Cu); RECOMP_ABI_CALL(0x002EBFE1u, sub_002EBFE1); /* call 0x002EBFE1 */
        game_ring_released();
    }

loc_0019649C: ;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x001964A1u); RECOMP_ABI_CALL(0x001950E3u, sub_001950E3); /* call 0x001950E3 */

loc_001964A1: ;
    PUSH32(esp, MEM32(0x5239D0));
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x001964ACu); RECOMP_ABI_CALL(0x00197A91u, sub_00197A91); /* call 0x00197A91 */

loc_001964AC: ;
    POP32(esp, ecx);
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x001964B2u); RECOMP_ABI_CALL(0x001950F1u, sub_001950F1); /* call 0x001950F1 */

loc_001964B2: ;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x001964B7u); RECOMP_ABI_CALL(0x001950E3u, sub_001950E3); /* call 0x001950E3 */

loc_001964B7: ;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x001964BCu); RECOMP_ABI_CALL(0x00199C1Au, sub_00199C1A); /* call 0x00199C1A */

loc_001964BC: ;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x001964C1u); RECOMP_ABI_CALL(0x001950F1u, sub_001950F1); /* call 0x001950F1 */

loc_001964C1: ;
    esp = ebp;
    POP32(esp, ebp); /* leave */
    esp += 4; return; /* ret */

}


/* ── sub_001D68F0: a function the disassembler never found ──────────
 *
 * Reached only through a function pointer, so static analysis missed it and
 * every call to it was dropped ("[ICALL] Failed to resolve VA 0x001D68F0",
 * hundreds of times a level). It is the twin of sub_001D6930 -- flush the
 * cache if asked, sub_001C17B0, then draw the list at 0x528AC8 when the
 * scene has one -- calling sub_001D4E40 where that one calls sub_001D4E80.
 * Lifted by hand from sub_001D6930's generated body; recomp_lookup_manual
 * returns it. wbinvd is a cache flush with nothing to model here. */
void sub_001D68F0(void)
{
    uint32_t ebp = 0;
    int _flags = 0;
    uint32_t _fa = 0, _fb = 0;
    (void)_fa; (void)_fb; (void)_flags;
    ebp = g_seh_ebp;

    SET_LO8(eax, MEM8(0x529068));
    if (LO8(eax) != 0)
        MEM8(0x529068) = 0;                         /* after wbinvd */

    PUSH32(esp, 0x001D6907u); RECOMP_ABI_CALL(0x001C17B0u, sub_001C17B0);

    eax = MEM32(0x528AC4);
    ecx = MEM32(eax + 8);
    if (ecx != 0) {
        ecx = MEM32(0x528AC8);
        PUSH32(esp, ecx);
        PUSH32(esp, 0);
        PUSH32(esp, 0x001D6921u); RECOMP_ABI_CALL(0x001D4E40u, sub_001D4E40);
        esp = esp + 8;
    }
    g_seh_ebp = ebp; sub_001C17B0(); return;       /* tail jmp 0x001C17B0 */
}

/* The vblank callback (sub_00013130, registered with D3D and reached only by
 * indirect call): counts vblanks in 0x38DC8C for the title's frame limiter.
 *
 * The limiter (sub_000137C0) spins until 0x3727D4 vblanks have passed since
 * the last frame and returns how many did; the game steps its simulation by
 * that count, so its speed does not depend on the frame rate. 0x3727D4 is 2
 * (set by sub_0007FC50): a 30 fps cap. RECOMP_60FPS=1 holds it
 * at 1, written here at every vblank so the start-up write cannot win. */
void game_vblank_callback(void)
{
    static int fps60 = -1;
    if (fps60 < 0) {
        const char *e = getenv("RECOMP_60FPS");
        fps60 = e && *e && *e != '0';
    }
    MEM32(0x38DC8C) = MEM32(0x38DC8C) + 1;
    if (fps60)
        MEM32(0x3727D4) = 1;
    esp += 4; return; /* ret */
}

/* RECOMP_FPS=N (61..1000): the frame limiter below paces the game on a host
 * clock ticking N times a second instead of the 60 Hz vblank. 0 = off. */
extern int netplay_active;
extern void netplay_frame(void);

extern int g_proton_pacing;
extern void xbox_GuestFrameSleep(DWORD ms);

static int patch_fps(void)
{
    static int n = -1;
    if (n < 0) {
        const char *e = getenv("RECOMP_FPS");
        n = e ? atoi(e) : 0;
        if (n <= 60 || n > 1000)
            n = 0;
        if (!n && g_proton_pacing) {
            const char *hz=getenv("RECOMP_60FPS");
            if (hz && *hz=='1') n=60;
        }
        if (n)
            fprintf(stderr, "[GAME] frame limiter on a %d Hz host clock\n", n);
    }
    return n;
}

/* The host clock in ticks of 1/n s. */
static uint64_t patch_tick(int n)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart / f.QuadPart) * (uint64_t)n
         + (uint64_t)(c.QuadPart % f.QuadPart) * (uint64_t)n / (uint64_t)f.QuadPart;
}

/* sub_000137C0: the frame limiter (see game_vblank_callback). With the wait
 * flag 0x38DC70 set it calls sub_00013500, spins until [0x3727D4] vblanks
 * have passed since the last frame (0x38DC6C) and runs two methods of the
 * object at this+0x84; either way it returns the vblanks since the last
 * frame, at least 1. Every caller turns that into the frame's time as
 * step * [0x3727C0] (in 59.94 Hz frames: 1.0 on NTSC) and stores it at
 * 0x373268, so the game's clock runs at real speed whatever the frame rate.
 *
 * PATCH (RECOMP_FPS=N): the wait and the step are counted in ticks of a
 * host clock at N Hz, and the caller's copy of [0x3727C0] is scaled to one
 * tick's worth of frames: up to N frames a second with the same real-time
 * clock. The vblank bookkeeping (0x38DC6C) is kept for the counter's other
 * users. */
/* Frames the limiter has let through, for an outside profiler to count
 * (scratchpad hitch.py finds it by name in the PDB). */
volatile uint32_t g_game_frames;

/* The USA weapon controller starts the firing animation before the
 * projectile event sets its cooldown. At 60 Hz its repeat handler can
 * restart that animation every frame, applying recoil without ever
 * reaching the event. Let the first event finish before accepting a
 * repeat. Fresh presses and the game's normal cooldown still apply. */
int game_fire_pending(uint32_t gun, int repeat)
{
    extern int netplay_view;
    static struct { uint32_t gun, start; } pending[4];
    if (!netplay_active || !netplay_view || !gun) return 0;
    for (unsigned i=0;i<4;i++) {
        if (pending[i].gun!=gun) continue;
        if (repeat<0) { pending[i].gun=0; return 0; }
        if (repeat && g_game_frames-pending[i].start<12) return 1;
        pending[i].start=g_game_frames;
        return 0;
    }
    if (repeat<0) return 0;
    unsigned oldest=0;
    for (unsigned i=0;i<4;i++) {
        if (!pending[i].gun) { oldest=i; break; }
        if (g_game_frames-pending[i].start>g_game_frames-pending[oldest].start) oldest=i;
    }
    pending[oldest].gun=gun;
    pending[oldest].start=g_game_frames;
    return 0;
}

volatile LONG g_lan_listener;

/* The split renderer resolves controller assignment even when the guest
 * rotates actor order. Each nibble contains a one-based actor index. */
volatile LONG g_lan_actor_order;
uint32_t game_online_actor(unsigned seat)
{
    extern int netplay_seats;
    if (seat>=4) return 0;
    if (netplay_seats>=3) {
        unsigned entry=((unsigned)g_lan_actor_order>>(seat*4))&15;
        if (entry && entry<=(unsigned)netplay_seats) seat=entry-1;
    }
    return MEM32(0x3E8D08+4*seat);
}

/* USA sub_000165B0 builds type 2 from a projectile. Its owner reference
 * points at the actor's +30 interface. No grenade splash, fall, melee,
 * generic HP write or bystander can submit a bullet. */
int game_online_bullet(uint32_t target,uint32_t event)
{
    extern int netplay_seats;
    extern int netplay_bullet(unsigned,unsigned,uint32_t,unsigned,float);
    if (MEM32(event)!=0x2FF1D0 || MEM32(event+0x18)!=2) return 0;
    uint32_t owner=MEM32(event+0x0C);
    unsigned from=4,victim=4;
    for (int i=0;i<netplay_seats;i++) {
        uint32_t actor=game_online_actor(i);
        if (actor<0x80000000u || actor>=0x83fffc00u) continue;
        if (owner==actor+0x30) from=i;
        if (target==actor) victim=i;
    }
    return netplay_bullet(from,victim,MEM32(event+0x2C),MEM32(event+0x24),MEMF(event+0x30));
}

/* Rebuild the impact with local guest references. Use the same constructor,
 * source binding, dispatch and destructor as sub_000EC000. Setting health
 * directly would bypass team rules, damage feedback and killer attribution. */
static void game_online_hits(void)
{
    extern int netplay_take_hit(LanDelivery *);
    LanDelivery d;
    while (netplay_take_hit(&d)) {
        uint32_t src=game_online_actor(d.shooter), dst=game_online_actor(d.hit.victim);
        if (src<0x80000000u || src>=0x83fffc00u ||
            dst<0x80000000u || dst>=0x83fffc00u || !(MEMF(dst+0x3B0)>0)) continue;
        uint32_t saved_a=eax,saved_c=ecx,saved_d=edx,saved_sp=esp;
        esp=(esp-0x90u)&~15u;
        uint32_t event=esp;
        for (int j=0;j<0x90;j+=4) MEM32(event+j)=0;
        ecx=event;
        PUSH32(esp,0x000EC08Eu);
        RECOMP_ABI_CALL(0x000169F0u,sub_000169F0);
        PUSH32(esp,0);
        MEMF(esp)=d.hit.damage;
        PUSH32(esp,0);
        PUSH32(esp,src+0x30);
        ecx=event;
        PUSH32(esp,0x000165D0u);
        RECOMP_ABI_CALL(0x000164F0u,sub_000164F0);
        MEM32(event+0x18)=2;
        MEM32(event+0x24)=d.hit.region;
        MEM32(event+0x2C)=d.hit.weapon;
        float length2=0;
        for (int k=0;k<12;k+=4) {
            float point=MEMF(dst+0x90+k);
            float diff=point-MEMF(src+0x90+k);
            MEMF(event+0x50+k)=point+(k==8 ? 1.f : 0.f);
            MEMF(event+0x70+k)=diff;
            length2+=diff*diff;
        }
        if (length2>0) {
            float scale=1.f/sqrtf(length2);
            for (int k=0;k<12;k+=4) MEMF(event+0x70+k)*=scale;
        }
        ecx=dst+0x30;
        uint32_t target=MEM32(MEM32(ecx)+0x40);
        PUSH32(esp,0x000EC31Fu);
        RECOMP_ICALL_SAFE_AT(target,event,0x000EC31Cu);
        if (eax>=0x80000000u && eax<0x83fffe00u && MEM32(eax+0x154)==dst) {
            ecx=eax;
            target=MEM32(MEM32(ecx)+4);
            PUSH32(esp,event);
            PUSH32(esp,0x000EC32Bu);
            RECOMP_ICALL_SAFE_AT(target,event,0x000EC328u);
        }
        ecx=event;
        PUSH32(esp,0x000EC371u);
        RECOMP_ABI_CALL(0x00017190u,sub_00017190);
        esp=saved_sp; eax=saved_a; ecx=saved_c; edx=saved_d;
    }
}

/* Only for local presentation. The game rotates actor order in four-seat matches. */
uint32_t lan_local_actor(uint32_t fallback)
{
    unsigned i=(unsigned)g_lan_listener-1u;
    if (i>=4 || i>=MEM32(0x3E8D54)) return fallback;
    uint32_t actor=MEM32(0x3E8D08+4*i);
    return actor>=0x80000000u && actor<0x84000000u ? actor : fallback;
}

/* Footsteps are short one-shots. Use the native world-to-listener
 * angle and the same pan field and dirty bit as sub_001AD930. */
static void online_step_position(uint32_t emitter,uint32_t actor)
{
    uint32_t listener=lan_local_actor(0);
    if (!listener) return;
    float x=MEMF(actor+0x90)-MEMF(listener+0x90);
    float y=MEMF(actor+0x94)-MEMF(listener+0x94);
    float z=MEMF(actor+0x98)-MEMF(listener+0x98);
    float d2=x*x+y*y+z*z;
    if (!(d2<24.f*24.f)) {
        MEM8(emitter+0x44)=1;
        return;
    }
    float gain=.8f/(1.f+d2/36.f);
    MEMF(emitter+0x10)*=gain;
    MEMF(emitter+0x1C)*=gain;
    uint32_t save_a=eax,save_c=ecx,save_d=edx;
    PUSH32(esp,listener+0x30);
    PUSH32(esp,actor+0x90);
    PUSH32(esp,0x00141DFEu);
    RECOMP_ABI_CALL(0x00141720u,sub_00141720);
    esp+=8;
    MEM32(emitter+0x50)=eax&65535;
    MEM8(emitter+0x78)|=4;
    eax=save_a; ecx=save_c; edx=save_d;
}

extern unsigned netplay_voice_life(unsigned);
#include "lan_visual.h"

void game_remote_stride(uint32_t actor)
{
    extern int netplay_view,netplay_seats;
    static LanStride stride[4];
    if (!netplay_active || netplay_view<=0 || netplay_view>netplay_seats ||
        netplay_seats>4 || actor<0x80000000u || actor>=0x83ffe000u) return;
    for (int i=0;i<netplay_seats;i++) {
        if (i+1==netplay_view || game_online_actor(i)!=actor) continue;
        unsigned life=MEMF(actor+0x3b0)>0 ? netplay_voice_life(i) : 0;
        lan_stride_step(&stride[i],actor,life,patch_tick(1000000)*.000001,
                        &MEMF(actor+0xe0),&MEMF(actor+0xe4));
        return;
    }
}

/* The USA split-screen renderer reads the avatar and attached mesh world
 * matrices here. Restore them before leaving this viewport. Never move the
 * controller, camera, projectile origin or the actor's simulation pose. */
typedef struct { uint32_t node; float original[16]; } DrawNode;
static DrawNode draw_nodes[4*6];
static unsigned draw_count;

static void shift_draw_node(uint32_t node,float x,float y,float dx,float dy,float dz,float angle)
{
    if (node<0x80000000u || node>=0x83ffff00u || (node&3) ||
        draw_count>=sizeof draw_nodes/sizeof draw_nodes[0]) return;
    for (unsigned i=0;i<draw_count;i++) if(draw_nodes[i].node==node) return;
    float *m=(float*)&MEMF(node+0x30);
    if (!(fabsf(m[12]-x)<3 && fabsf(m[13]-y)<3 && m[15]==1.f)) return;
    DrawNode *d=&draw_nodes[draw_count++];
    d->node=node;
    memcpy(d->original,m,sizeof d->original);
    float c=cosf(angle),sn=sinf(angle);
    for (int k=0;k<16;k+=4) {
        float a=m[k],b=m[k+1];
        if (k==12) { a-=x; b-=y; }
        m[k]=c*a-sn*b;
        m[k+1]=sn*a+c*b;
    }
    m[12]+=x+dx;
    m[13]+=y+dy;
    m[14]+=dz;
}

void game_remote_draw(int begin)
{
    extern int netplay_view,netplay_seats;
    static LanVisual history[4];
    static LanHeight height[4];
    static LanMount mounts[4][5];
    while (draw_count) {
        DrawNode *d=&draw_nodes[--draw_count];
        memcpy((void*)&MEM32(d->node+0x30),d->original,sizeof d->original);
    }
    if (!begin || !netplay_active || netplay_view<=0 || netplay_view>netplay_seats ||
        netplay_seats>4) return;
    double now=patch_tick(1000000)*.000001;
    for (int i=0;i<netplay_seats;i++) {
        if (i+1==netplay_view) { history[i].actor=height[i].actor=0; continue; }
        uint32_t actor=game_online_actor(i),life=netplay_voice_life(i);
        if (!life || actor<0x80000000u || actor>=0x83ffe000u || !(MEMF(actor+0x3b0)>0)) {
            history[i].actor=height[i].actor=0;
            continue;
        }
        uint32_t body=MEM32(actor+0x54);
        if (body<0x80000000u || body>=0x83ffe000u || MEM32(body)!=0x3157f0) continue;
        float x=MEMF(body+0x60),y=MEMF(body+0x64),dx,dy,angle;
        float yaw=atan2f(MEMF(body+0x34),MEMF(body+0x30));
        extern int netplay_jump_pressed(unsigned);
        extern float netplay_draw_height(unsigned,unsigned,float);
        float raw_z=MEMF(body+0x68);
        float z=netplay_draw_height(i,life,raw_z);
        if (height[i].actor!=actor || height[i].life!=life)
            memset(mounts[i],0,sizeof mounts[i]);
        float dz=(z-raw_z)+lan_height_step(&height[i],actor,life,now,z);
        if (!lan_visual_step(&history[i],actor,life,now,x,y,yaw,&dx,&dy,&angle)) continue;
        shift_draw_node(body,x,y,dx,dy,dz,angle);
        /* The world gun is attached to AvatarBody. The inventory item
         * and its first-person mesh belong to a separate hierarchy. */
        uint32_t attachment=MEM32(body+0x1c);
        for (int j=0;j<5;j++) {
            if (attachment<0x80000000u || attachment>=0x83ffff00u ||
                (attachment&3) || MEM32(attachment+0x18)!=body) break;
            float socket_shift=0;
            /* USA third-person gun mesh, excluding unrelated children. */
            if (MEM32(attachment)==0x323df8)
                socket_shift=lan_mount_step(&mounts[i][j],actor,life,attachment,now,
                                            z,MEMF(attachment+0x68)-raw_z,
                                            netplay_jump_pressed(i));
            shift_draw_node(attachment,x,y,dx,dy,dz+socket_shift,angle);
            attachment=MEM32(attachment+0x24);
        }
    }
}

/* The registration input at 3F32DC is scratch storage, reused for
 * successive shots. Track the mixer's actual pooled copies instead.
 * Both hooks run inside the guest mixer. Never dereference a saved
 * emitter address: only the native live-list walk supplies that address. */
typedef struct {
    uint32_t copy,actor,gun,life;
    unsigned seat;
} OnlineGunVoice;
static OnlineGunVoice gun_voices[256];
static unsigned gun_voice_count;

static uint32_t online_gun(uint32_t actor)
{
    if (actor<0x80000000u || actor>=0x83fff000u) return 0;
    uint32_t soldier=MEM32(actor+0x1cc);
    if (soldier<0x80000000u || soldier>=0x83ffe000u) return 0;
    return MEM32(soldier+0x1128);
}

/* Only resolve primary pickups present in this map's USA weapon table.
 * Never accept a guest pointer, inventory index or slot from another peer. */
static uint32_t online_primary_definition(uint32_t id)
{
    switch (id) {
    case 0x9b42a47b: case 0x3d07d75c: case 0x668b0716: case 0xd0ce0389:
    case 0xad8567e5: case 0x214a404a: case 0x1aa20fe4: case 0xa0aebb04:
    case 0x884f2c3d: case 0x5d2ec45c: case 0xcae6f38c: case 0x848eca3a:
    case 0x28bef24b: break;
    default: return 0;
    }
    uint32_t db=MEM32(0x3db654);
    if (db<0x80000000u || db>=0x83fff000u) return 0;
    uint32_t row=MEM32(db+0x20c), count=MEM32(db+0x210);
    if (count>64 || row<0x80000000u || row>0x84000000u-count*0x164) return 0;
    for (;count;--count,row+=0x164)
        if (MEM32(row)==id) return MEM32(row);
    return 0;
}

static void game_sync_remote_weapon(unsigned seat,uint32_t actor)
{
    extern uint32_t netplay_remote_weapon(unsigned,uint32_t);
    if (!online_gun(actor) || !(MEMF(actor+0x3b0)>0) ||
        MEM8(actor+0x1f8) || MEM8(actor+0x1f9)) return;
    uint32_t held=MEM32(actor+0x1cc);
    if (held!=MEM32(actor+0x1d0) && held!=MEM32(actor+0x1d4)) return;
    uint32_t wanted=netplay_remote_weapon(seat,MEM32(held+0x1120));
    if (!wanted) return;

    /* A holstered primary can be replaced immediately. Re-read the vector
     * after pickup, leaving an animated replacement to the game. */
    for (int pass=0;pass<2;pass++) {
        uint32_t start=MEM32(actor+0x1fc),end=MEM32(actor+0x200);
        if (start<0x80000000u || end>0x84000000u || end<=start ||
            end-start>64 || ((start|end)&3)) return;
        int primary=0;
        for (uint32_t pos=start;pos<end;pos+=4) {
            uint32_t item=MEM32(pos);
            if (item<0x80000000u || item>=0x83ffe000u) return;
            if (item==MEM32(actor+0x1d0)) primary=1;
            if (MEM32(item+0x1120)!=wanted) continue;
            if (item==MEM32(actor+0x1cc) ||
                (item!=MEM32(actor+0x1d0) && item!=MEM32(actor+0x1d4))) return;
            uint32_t a=eax,c=ecx,d=edx;
            ecx=actor;
            PUSH32(esp,(pos-start)/4);
            PUSH32(esp,0x1237c5);
            RECOMP_ABI_CALL(0x00115A80u,sub_00115A80);
            eax=a; ecx=c; edx=d;
            return;
        }
        if (pass || !primary) return;
        uint32_t definition=online_primary_definition(wanted);
        if (!definition) return;
        uint32_t a=eax,c=ecx,d=edx;
        ecx=actor;
        PUSH32(esp,0xffffffffu);
        PUSH32(esp,1);
        PUSH32(esp,definition);
        PUSH32(esp,0x1237c5);
        RECOMP_ABI_CALL(0x001234D0u,sub_001234D0);
        eax=a; ecx=c; edx=d;
        if (MEM8(actor+0x1f9)) return;
    }
}

void game_bind_gun_voice(uint32_t copy,uint32_t sp)
{
    /* Every new registration invalidates the previous pool occupant,
     * including music, footsteps and other non-weapon sounds. */
    for (unsigned j=0;j<gun_voice_count;j++) {
        if (gun_voices[j].copy!=copy) continue;
        gun_voices[j]=gun_voices[--gun_voice_count];
        break;
    }
    extern int netplay_seats,netplay_view;
    if (!netplay_active || !netplay_view || MEM32(sp)!=0x1B142B ||
        MEM32(sp+0x1c)!=0x14321D || gun_voice_count>=256) return;
    uint32_t gun=MEM32(sp+0x28);
    if (!gun) return;
    for (int i=0;i<netplay_seats;i++) {
        uint32_t actor=game_online_actor(i);
        if (online_gun(actor)!=gun) continue;
        gun_voices[gun_voice_count++]=(OnlineGunVoice){copy,actor,gun,netplay_voice_life(i),i};
        return;
    }
}

void game_check_gun_voice(uint32_t copy)
{
    for (unsigned j=0;j<gun_voice_count;j++) {
        OnlineGunVoice v=gun_voices[j];
        if (v.copy!=copy) continue;
        if (!MEM8(copy+0x44)) {
            if (v.life && v.life==netplay_voice_life(v.seat) &&
                game_online_actor(v.seat)==v.actor && online_gun(v.actor)==v.gun &&
                MEMF(v.actor+0x3B0)>0) return;
            /* 1B1272 will stop the backing voice, release its references
             * and unlink this entry through the native cleanup path. */
            MEM8(copy+0x44)=1;
        }
        gun_voices[j]=gun_voices[--gun_voice_count];
        return;
    }
}

/* USA emitter registration. The split-screen mixer submits first-person
 * layers for every controller, even after localizing the 3D listener.
 * Only match known submission sites and positive player ownership. */
void game_listener_emitter(uint32_t sp)
{
    if (!g_lan_listener || MEM32(sp)!=0x1B142B) return;
    uint32_t local=lan_local_actor(0);
    if (!local) return;
    uint32_t site=MEM32(sp+0x1c);
    if (site!=0x14321D && site!=0x149F83 && site!=0x1437BB) return;
    uint32_t owner=MEM32(sp+0x28);
    for (unsigned i=0;i<4 && i<MEM32(0x3E8D54);++i) {
        uint32_t actor=MEM32(0x3E8D08+i*4);
        if (actor==local || actor<0x80000000u || actor>=0x83FFF000u) continue;
        if (site==0x1437BB) {
            /* Movement and stop cues save the actor in different slots. */
            if (owner!=actor && MEM32(sp+0x24)!=actor) continue;
            if (MEM32(sp+0x50)==0x11572C && MEM32(sp+0x24)==actor) {
                uint32_t emitter=MEM32(sp+4);
                if (!MEM32(emitter+0x48)) online_step_position(emitter,actor);
                return;
            }
        } else {
            uint32_t soldier=MEM32(actor+0x1CC);
            if (soldier<0x80000000u || soldier>=0x83FFE000u) continue;
            if (site==0x14321D) {
                if (!owner || owner!=MEM32(soldier+0x1128)) continue;
                /* Keep the opponent's report audible, without the full-volume
                 * first-person mix. Both initial and current gain are cached. */
                float dx=MEMF(actor+0x90)-MEMF(local+0x90);
                float dy=MEMF(actor+0x94)-MEMF(local+0x94);
                float dz=MEMF(actor+0x98)-MEMF(local+0x98);
                float distance=sqrtf(dx*dx+dy*dy+dz*dz);
                if (!isfinite(distance)) return;
                float gain=.65f/(1.f+distance/30.f);
                uint32_t emitter=MEM32(sp+4);
                MEMF(emitter+0x10)*=gain;
                MEMF(emitter+0x1C)*=gain;
                return;
            }
            /* Aim and weapon changes use a separate animation object.
             * Its caller saves the current soldier's embedded interface. */
            if (owner!=soldier && !(MEM32(sp+0x34)==0x149627 &&
                                    MEM32(sp+0x50)==soldier+8)) continue;
        }
        /* Use the guest stop flag. Keep registration and cleanup balanced. */
        uint32_t emitter=MEM32(sp+4);
        MEM8(emitter+0x44)=1;
        return;
    }
}

/* MENU ANIMATIONS (Recomp Settings "Menu animations", ini menu_anim, env RECOMP_MENU_ANIM): 0 Original, 1 Fast (x4), 2 Instant (x16).
 * The multiplier is applied to the frame time in game_patch_000137C0 while a menu is up. Default Instant. */
static int s_menuanim = -1;
int game_menuanim_get(void)
{
    if (s_menuanim < 0) {
        const char *e = getenv("RECOMP_MENU_ANIM");
        s_menuanim = e && *e ? atoi(e) : 2;
        if (s_menuanim < 0 || s_menuanim > 2)
            s_menuanim = 2;
    }
    return s_menuanim;
}
void game_menuanim_set(int v) { game_menuanim_get(); s_menuanim = v < 0 ? 0 : v > 2 ? 2 : v; }
int game_menuanim_mult(void)
{
    int m = game_menuanim_get();
    return m == 2 ? 16 : m == 1 ? 4 : 1;
}

/* PAUSE WHEN THE WINDOW LOSES FOCUS (Recomp Settings "Pause when unfocused", ini pause_unfocus, env RECOMP_PAUSE_UNFOCUS): 0 Off, 1 On (default).
 * The game thread waits here, once a frame, while another program's window is in front; sound is muted meanwhile; the first frame
 * after the wait counts as one step so no time jump follows. */
static int s_pauseunf = -1;
int game_pauseunf_get(void)
{
    if (s_pauseunf < 0) {
        const char *e = getenv("RECOMP_PAUSE_UNFOCUS");
        s_pauseunf = e && *e ? (atoi(e) != 0) : 1;
    }
    return s_pauseunf;
}
void game_pauseunf_set(int v) { game_pauseunf_get(); s_pauseunf = v ? 1 : 0; }

static int pause_other_app_in_front(void)
{
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    if (!fg)
        return 1;
    GetWindowThreadProcessId(fg, &pid);
    return pid != GetCurrentProcessId();
}

/* waits while paused; returns 1 if it waited (the caller resets its frame step) */
static int pause_unfocused_wait(void)
{
    extern volatile int g_audio_muted;
    int waited = 0, prev_mute = 0;
    if (!game_pauseunf_get() || !pause_other_app_in_front())
        return 0;
    Sleep(60);                                           /* a short alt-tab through another window is not a pause */
    if (!pause_other_app_in_front())
        return 0;
    prev_mute = g_audio_muted;
    g_audio_muted = 1;
    fprintf(stderr, "[PAUSE] another window is in front: game paused\n");
    while (game_pauseunf_get() && pause_other_app_in_front()) {
        Sleep(30);
        waited = 1;
    }
    g_audio_muted = prev_mute;
    fprintf(stderr, "[PAUSE] back in front: game continues\n");
    return waited;
}

void game_patch_000137C0(void)
{
    static uint64_t last_tick;
    extern void net_menu_frame(void);
    extern void netplay_exit_frame(void);
    netplay_exit_frame();
#ifdef _WIN32
    extern int netplay_exit_pending(void);
    extern volatile LONG g_online_return;
#endif
    net_menu_frame();
#ifdef _WIN32
    extern volatile LONG g_online_audio;
    g_online_audio = netplay_active || netplay_exit_pending();
#endif
    extern volatile LONG g_netplay_view;
    extern int netplay_render_view(void);
    int fps = netplay_active ? 60 : patch_fps();
    if (netplay_active) {
        extern int netplay_view;
        extern void netplay_order(volatile float *,volatile float *);
        uint32_t first=MEM32(0x3E8D08), second=MEM32(0x3E8D0C);
        if (first>=0x80000000u && first<0x83fffc00u && second>=0x80000000u && second<0x83fffc00u)
            netplay_order(&MEMF(first+0x90),&MEMF(second+0x90));
        extern int netplay_seats;
        if (netplay_seats>=3) {
            extern void netplay_order_four(volatile float **);
            volatile float *xyz[4]={0};
            for (int i=0;i<netplay_seats;i++) {
                uint32_t pc=game_online_actor(i);
                if (pc>=0x80000000u && pc<0x83fffc00u) xyz[i]=&MEMF(pc+0x90);
            }
            netplay_order_four(xyz);
        }
        /* USA MP_Stats (0x175376) resolves each controller via +0x9c
         * (0x1142e0). The team thunk at 0x122320 reads the same index.
         * Only the running match block is eligible, never saved totals. */
        uint32_t profile=MEM32(0x3888c0), indexes[4]={0}, seen=0;
        memset(&netplay_local_scores,0,sizeof netplay_local_scores);
        if (netplay_view && profile==0x3864d8 && MEM8(profile+0x1ed0)==netplay_seats &&
            (MEM8(profile+0x1ed4)&0x10)) {
            netplay_local_scores.teams=!!(MEM8(profile+0x1ed4)&0x20);
            for (int i=0;i<netplay_seats;i++) {
                uint32_t pc=game_online_actor(i);
                if (pc<0x80000000 || pc>0x83fffb00 || MEM32(pc)!=0x319950) break;
                uint32_t id=MEM32(pc+0x424);
                if (id>=4 || (seen&(1u<<id))) break;
                seen|=1u<<id;
                indexes[i]=profile+0x1fbc+16*id;
                LanScore *r=&netplay_local_scores.row[i];
                r->kills=MEM32(indexes[i]);
                r->deaths=MEM32(indexes[i]+4);
                r->points=MEM32(indexes[i]+8);
                r->score=MEM32(indexes[i]+12);
                if (netplay_local_scores.teams)
                    netplay_local_scores.team[i]=MEM8(profile+0x1e91+16*id);
                if (i+1==netplay_seats) netplay_local_scores.valid=1;
            }
            if (netplay_local_scores.teams) for (int i=0;i<2;i++)
                netplay_local_scores.team_score[i]=MEM32(profile+0x1fac+i*4);
        }
        netplay_frame();
        game_online_hits();
        /* Use the same set-health call as the game's own player command
         * at 0015C0FD. No address or function ID comes from the wire. */
        extern int netplay_take_teleport(unsigned,volatile float *);
        extern int netplay_take_death(unsigned,volatile float *);
        for (unsigned seat=0;seat<netplay_seats;seat++) {
            uint32_t obj=game_online_actor(seat);
            if (obj<0x80000000u || obj>=0x83fffbf0u) continue;
            game_sync_remote_weapon(seat,obj);
            /* Use the USA teleport routine. It moves the physics controller
             * at +384 to the feet at +90, clears velocity, and updates both
             * movement references. Writing only the feet sweeps through walls. */
            if (netplay_take_teleport(seat,&MEMF(obj+0x90))) {
                uint32_t save_a=eax, save_c=ecx, save_d=edx;
                ecx=obj;
                PUSH32(esp,0x0011F141u);
                RECOMP_ABI_CALL(0x00119E30u, sub_00119E30);
                eax=save_a; ecx=save_c; edx=save_d;
            }
            if (!netplay_take_death(seat,&MEMF(obj+0x3B0))) continue;
            uint32_t vt=MEM32(obj);
            if (vt<0x2FE5C0u || vt>=0x3554C0u) continue;
            uint32_t sv_eax=eax, sv_ecx=ecx, sv_edx=edx;
            uint32_t _icall_esp=g_esp;
            ecx=obj;
            PUSH32(esp,0);
            PUSH32(esp,0x0015C109u);
            RECOMP_ICALL_SAFE_AT(MEM32(vt+0x50),_icall_esp,0x0015C106u);
            eax=sv_eax; ecx=sv_ecx; edx=sv_edx;
        }
        if (netplay_active && netplay_view && netplay_apply_scores && netplay_local_scores.valid &&
            netplay_match_scores.teams==netplay_local_scores.teams && MEM32(0x3888c0)==profile) {
            for (int i=0;i<netplay_seats;i++) {
                const LanScore *r=&netplay_match_scores.row[i];
                MEM32(indexes[i])=r->kills;
                MEM32(indexes[i]+4)=r->deaths;
                MEM32(indexes[i]+8)=r->points;
                MEM32(indexes[i]+12)=r->score;
            }
            if (netplay_local_scores.teams) for (int i=0;i<2;i++)
                MEM32(profile+0x1fac+i*4)=netplay_match_scores.team_score[i];
        }
    }
    /* netplay_frame can detach synchronously. Publish the return guard
     * before the first guest render on that very same frame. */
    InterlockedExchange(&g_online_return, netplay_exit_pending());
    InterlockedExchange(&g_netplay_view, netplay_render_view());
    if (!g_netplay_view) g_lan_listener=g_lan_actor_order=0;
    g_game_frames++;
    if (!netplay_active && pause_unfocused_wait()) {                        /* the wait must not show up as one huge frame */
        if (fps)
            last_tick = patch_tick(fps) - 1;
        MEM32(0x38DC6C) = MEM32(0x38DC8C) - 1;
    }
    {
        extern void game_sampler_note_thread(void);
        game_sampler_note_thread();              /* per frame, on the game loop's thread (main.c) */
    }
    {
        extern void game_echo_tick(void);
        game_echo_tick();                        /* ECHO: room rays, 3 a frame */
        extern void game_sun_probe(void);
        game_sun_probe();
        extern void game_lamp_probe(void);
        game_lamp_probe();
    }
    {
        extern void game_planes_tick(void);
        game_planes_tick();                      /* SKY PLANES: the world was not drawn for a moment (menu, loading) -> every plane voice stops */
        {
            extern void game_planes_probe(void);
            game_planes_probe();                 /* SKY PLANES: occlusion rays (4 a frame) for the plane sounds */
        }
    }
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs; (void)_flags;

    if (fps) {                                                  /* PATCH */
        /* The caller's copy of [0x3727C0], which it multiplies the step by
         * once this returns: [esp+4+off] here, off by return address.
         * [0x3727C0] is not seconds: it is 1.0 (NTSC; 1.1988 PAL), the game
         * keeping its time in 59.94 Hz frames ([0x3727C8] = 0.016683 s, a
         * vblank). A tick of 1/N s is then [0x3727C0] / N / [0x3727C8]
         * frames: 0.4995 at 120. (Given 1/N there, the clock ran N times
         * slow and the screen never faded in from black.) The global is
         * left alone; the copy is checked to hold its value first. */
        uint32_t off = 0xFFFFFFFFu, slot;
        switch (MEM32(esp)) {
        case 0x000804F3u: case 0x00080B7Cu: off = 0; break;
        case 0x0008073Bu: case 0x000809BEu: case 0x000817B2u: off = 0xC; break;
        }
        slot = esp + 4 + off;
        if (off != 0xFFFFFFFFu && MEM32(slot) == MEM32(0x3727C0)
            && MEMF(0x3727C8) > 0.001f)
            MEMF(slot) = MEMF(slot) / (float)fps / MEMF(0x3727C8);
    }
    {   /* FREECAM with the world frozen: the frame time the caller multiplies in is cut to almost nothing, so the game's
         * clock, physics, AI and scripts stand still while the camera flies (the same caller copy as above, any frame rate) */
        extern int game_freecam_frozen(void);
        extern int game_deadeye_frozen(void);
        extern float game_killcam_scale(void);
        extern float game_deadeye_scale(void);
        extern float game_qte_scale(void);
        float kcs = game_killcam_scale() * game_deadeye_scale() * game_qte_scale();   /* KILL CAM / DEAD EYE volley slow motion: 1 normally */
        uint32_t off = 0xFFFFFFFFu, slot;
        int frz = game_freecam_frozen() || game_deadeye_frozen();   /* DEAD EYE marking freezes the world the same way */
        if (frz || kcs < 0.999f) {
            switch (MEM32(esp)) {
            case 0x000804F3u: case 0x00080B7Cu: off = 0; break;
            case 0x0008073Bu: case 0x000809BEu: case 0x000817B2u: off = 0xC; break;
            }
            slot = esp + 4 + off;
            if (off != 0xFFFFFFFFu && MEMF(slot) > 0.0f && MEMF(slot) < 100.0f)
                MEMF(slot) = MEMF(slot) * (frz ? 0.0002f : 1.0f) * (kcs < 0.999f ? kcs : 1.0f);
        }
    }
    {   /* MENU ANIMATIONS (Recomp Settings "Menu animations"): while a menu is up the frame time the caller multiplies in is
         * scaled up, so the screen-to-screen animations of the menus (Singleplayer -> campaign list ...) play fast or at once */
        extern int game_menuanim_mult(void);
        extern int recomp_menu_up(void);
        int mult = game_menuanim_mult();
        extern volatile uint32_t g_movie_last_tick;
        uint32_t movie = g_movie_last_tick;
        /* Keep normal timing through movie playback and the return to the menu. */
        extern volatile int g_menu_content_screen;      /* recomp_settings.c: a briefing, results, credits ... keeps its own speed */
        if (mult > 1 && !g_menu_content_screen && recomp_menu_up() && (!movie || GetTickCount() - movie > 1500u)) {
            uint32_t off = 0xFFFFFFFFu, slot;
            switch (MEM32(esp)) {
            case 0x000804F3u: case 0x00080B7Cu: off = 0; break;
            case 0x0008073Bu: case 0x000809BEu: case 0x000817B2u: off = 0xC; break;
            }
            slot = esp + 4 + off;
            if (off != 0xFFFFFFFFu && MEMF(slot) > 0.0f && MEMF(slot) < 100.0f) {
                static int logged;
                float before = MEMF(slot), after = before * (float)mult;
                if (after > 30.0f)
                    after = 30.0f;
                MEMF(slot) = after;
                if (logged < 6) {
                    logged++;
                    fprintf(stderr, "[MENUANIM] menu frame time %.3f -> %.3f (caller %08X)\n", (double)before, (double)after, (unsigned)MEM32(esp));
                }
            }
        }
    }

loc_000137C0: ;
    SET_LO8(eax, MEM8(0x38DC70));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    PUSH32(esp, esi);
    esi = ecx;
    if (CMP_EQ(_fa, _fb)) goto loc_0001380D; /* je: equal / zero */

loc_000137CC: ;
    PUSH32(esp, 0x000137D1u); RECOMP_ABI_CALL(0x00013500u, sub_00013500); /* call 0x00013500 */

loc_000137D1: ;
    if (fps) {                         /* PATCH: one tick of the host clock */
        if (g_proton_pacing && last_tick) {
            /* Sleep through the coarse portion of the remaining frame.
             * The original counter and back-edge checks finish the wait. */
            LARGE_INTEGER freq, now;
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&now);
            uint64_t deadline = (last_tick+1)/fps * freq.QuadPart
                + ((last_tick+1)%fps * freq.QuadPart + fps-1)/fps;
            if (deadline > (uint64_t)now.QuadPart) {
                uint64_t ms=(deadline-now.QuadPart)*1000/freq.QuadPart;
                if (ms>=2 && ms<=17) xbox_GuestFrameSleep((DWORD)ms-1);
            }
        }
        while (patch_tick(fps) - last_tick < 1) {
            RECOMP_BACK_EDGE(0x000137EAu);
            YieldProcessor();
        }
        goto loc_000137EC;
    }
    eax = MEM32(0x38DC6C);
    ecx = MEM32(0x3727D4);

loc_000137E0: ;
    edx = MEM32(0x38DC8C);
    edx = edx - eax;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fb = (uint32_t)(ecx) & 0xFFFFFFFFu;
    if (CMP_B(_fa, _fb)) { RECOMP_BACK_EDGE(0x000137EAu); goto loc_000137E0; } /* jb: below (unsigned <) */

loc_000137EC: ;
    ecx = MEM32(esi + 0x84);
    eax = MEM32(ecx);
    { uint32_t _icall_esp = g_esp;
    { uint32_t _icall_target = MEM32(eax + 4); PUSH32(esp, 0x000137F7u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x000137F4u); } /* indirect call */
    }

loc_000137F7: ;
    MEM32(0x38DCA8) = MEM32(0x38DCA8) - 1;
    ecx = MEM32(esi + 0x84);
    edx = MEM32(ecx);
    { uint32_t _icall_esp = g_esp;
    { uint32_t _icall_target = MEM32(edx); PUSH32(esp, 0x00013807u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x00013805u); } /* indirect call */
    }

loc_00013807: ;
    MEM32(0x38DCA8) = MEM32(0x38DCA8) + 1;

loc_0001380D: ;
    if (fps) {                         /* PATCH: the step in host ticks */
        uint64_t now = patch_tick(fps);
        extern int netplay_view;
        eax = (!netplay_active || netplay_view) && last_tick && now > last_tick
              ? (uint32_t)(now - last_tick) : 1u;
        /* Advance slow LAN frames in real time, bounding a stall after loading. */
        extern unsigned netplay_elapsed;
        if (netplay_active && netplay_view && netplay_elapsed) eax=netplay_elapsed;
        if (netplay_active && eax>6) eax=6;
        last_tick = now;
        MEM32(0x38DC6C) = MEM32(0x38DC8C);
        POP32(esp, esi);
        esp += 4; return; /* ret */
    }
    eax = MEM32(0x38DC8C);
    edx = MEM32(0x38DC6C);
    ecx = MEM32(0x38DC8C);
    eax = eax - edx;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(1) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 1 (32-bit) */
    MEM32(0x38DC6C) = ecx;
    POP32(esp, esi);
    if (CMP_GE(_fas, _fbs)) goto loc_00013831; /* jge: greater or equal (signed >=) */

loc_0001382C: ;
    eax = 1;

loc_00013831: ;
    esp += 4; return; /* ret */
}

/* sub_0017B210: once a frame, with the frame time (in 59.94 Hz frames) as
 * its float argument: turns it into milliseconds as (int)frame_time *
 * [0x51FBB8] (16, 1000 / 59.94 truncated) and counts a timer object down by
 * them, handing the milliseconds on to sub_00170730 as well. Below one frame
 * (RECOMP_FPS above 60: 0.4995 at 120) that was 0 ms every frame, the game's
 * clock stood still and the screen never faded in from black.
 * PATCH: the product is taken first and rounded. A whole frame time gives
 * exactly what it did. */
void game_patch_0017B210(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    #define fp_push(v) do { double _fp_value = (v); \
        g_fp_top = (g_fp_top + 7u) & 7u; \
        g_fp_stack[g_fp_top] = _fp_value; } while (0)
    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)
    #define fp_top() g_fp_stack[g_fp_top]
    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]
    #define fp_st1() fp_st(1)

loc_0017B210: ;
    PUSH32(esp, esi);
    esi = ecx;
    SET_LO8(eax, MEM8(esi + 5));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0017B273; /* je: equal / zero */

loc_0017B21A: ;
    SET_LO8(eax, MEM8(esi + 6));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0017B234; /* je: equal / zero */

loc_0017B221: ;
    eax = MEM32(esi + 0x14);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0017B234; /* je: equal / zero */

loc_0017B228: ;
    ecx = esi + 8;
    PUSH32(esp, 0x0017B230u); RECOMP_ABI_CALL(0x0010B220u, sub_0010B220); /* call 0x0010B220 */

loc_0017B230: ;
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0017B273; /* je: equal / zero */

loc_0017B234: ;
    ecx = esi;
    PUSH32(esp, 0x0017B23Bu); RECOMP_ABI_CALL(0x0017AF80u, sub_0017AF80); /* call 0x0017AF80 */

loc_0017B23B: ;
    eax = MEM32(0x51FB7C);
    PUSH32(esp, 0x322E08);
    MEM32(0x51FB74) = eax;
    PUSH32(esp, 0x0017B24Fu); RECOMP_ABI_CALL(0x00151EF0u, sub_00151EF0); /* call 0x00151EF0 */

loc_0017B24F: ;
    _fb = (uint32_t)(4) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    esp = esp + 4;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    PUSH32(esp, 0x322DF4);
    if (CMP_EQ(_fa, _fb)) goto loc_0017B262; /* je: equal / zero */

loc_0017B25B: ;
    PUSH32(esp, 0x322DFC);
    goto loc_0017B267;

loc_0017B262: ;
    PUSH32(esp, 0x307A28);

loc_0017B267: ;
    PUSH32(esp, 0x0017B26Cu); RECOMP_ABI_CALL(0x00170760u, sub_00170760); /* call 0x00170760 */

loc_0017B26C: ;
    _fb = (uint32_t)(8) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    esp = esp + 8;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */
    MEM8(esi + 5) = 0;

loc_0017B273: ;
    SET_LO8(eax, MEM8(esi + 4));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0017B302; /* je: equal / zero */

loc_0017B27E: ;
    _fa = (uint32_t)(MEM8(0x51FBBC)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test MEM8(0x51FBBC), 1 (8-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0017B2AA; /* jne: not equal / not zero */

loc_0017B287: ;
    fp_push(MEMF(0x2FEFB0)); /* fld float */
    eax = MEM32(0x51FBBC);
    fp_top() = RECOMP_FP_PC(fp_top() / MEMF(0x3727C4)); /* fdiv dword ptr [0x3727c4] */
    eax = eax | 1;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* or result */
    MEM32(0x51FBBC) = eax;
    PUSH32(esp, 0x0017B2A5u); RECOMP_ABI_CALL(0x002BE320u, sub_002BE320); /* call 0x002BE320 */

loc_0017B2A5: ;
    MEM32(0x51FBB8) = eax;

loc_0017B2AA: ;
    fp_push(MEMF(esp + 8)); /* fld float */
    PUSH32(esp, edi);
    PUSH32(esp, 0x0017B2B4u); RECOMP_ABI_CALL(0x002BE320u, sub_002BE320); /* call 0x002BE320 */

loc_0017B2B4: ;
    ecx = MEM32(esp + 0xC);
    edi = eax;
    /* PATCH: (frame time * ms per frame), rounded -- was (int)frame time
     * * ms per frame, 0 below one 60 Hz frame (RECOMP_FPS). */
    edi = (uint32_t)(int32_t)(MEMF(esp + 0xC) * (float)(int32_t)MEM32(0x51FBB8) + 0.5f);
    PUSH32(esp, ecx);
    ecx = esi;
    PUSH32(esp, 0x0017B2C9u); RECOMP_ABI_CALL(0x001789F0u, sub_001789F0); /* call 0x001789F0 */

loc_0017B2C9: ;
    eax = MEM32(esi);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    if (CMP_LE(_fas, _fbs)) goto loc_0017B2E3; /* jle: less or equal (signed <=) */

loc_0017B2CF: ;
    _fb = (uint32_t)(edi) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* sub source, before the write */
    eax = eax - edi;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* sub result */
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    MEM32(esi) = eax;
    if (CMP_G(_fas, _fbs)) goto loc_0017B301; /* jg: greater (signed >) */

loc_0017B2D7: ;
    POP32(esp, edi);
    MEM8(0x3C250F) = 1;
    POP32(esp, esi);
    esp += 8; return; /* ret 4 */

loc_0017B2E3: ;
    _fa = (uint32_t)(MEM32(0x388876)) & 0xFFFFFFFFu; _fb = (uint32_t)(0x192) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test MEM32(0x388876), 0x192 (32-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0017B2F8; /* je: equal / zero */

loc_0017B2EF: ;
    _fa = (uint32_t)(MEM32(0x51FB74)) & 0xFFFFFFFFu; _fb = (uint32_t)(0xC) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(0x51FB74), 0xC (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0017B301; /* jne: not equal / not zero */

loc_0017B2F8: ;
    PUSH32(esp, edi);
    PUSH32(esp, 0x0017B2FEu); RECOMP_ABI_CALL(0x00170730u, sub_00170730); /* call 0x00170730 */

loc_0017B2FE: ;
    _fb = (uint32_t)(4) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    esp = esp + 4;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */

loc_0017B301: ;
    POP32(esp, edi);

loc_0017B302: ;
    POP32(esp, esi);
    esp += 8; return; /* ret 4 */

    #undef fp_push
    #undef fp_pop
    #undef fp_top
    #undef fp_st
    #undef fp_st1
}

/* sub_001AD630: the sound system's per-frame update (thiscall, the frame
 * time in 59.94 Hz frames as its float argument): fades, then every sound
 * source through sub_001B1460, and every 20th call sub_002B0661. Busy spots
 * of a level have it at 1.5 ms a frame -- 8x its usual cost -- which at 120
 * fps is paid twice per 60 Hz tick for nothing the ear can tell.
 * PATCH: under RECOMP_FPS it runs once per 60 Hz frame with the frame time
 * gathered since, as at 60 fps. Its return value is not used by its one
 * caller (sub_00081190). */
/* EXPERIMENT (corpses): RECOMP_KEEP_CORPSES=<mask> skips game functions that run once per kill a few seconds
 * after the ragdoll is built (call-profile run of 2026-10-29, 8 kills): bit 1 = sub_00017930 (kill event), bit 2 =
 * sub_0002B0A0 (AI tactic object destructor), bit 16 = sub_000F8C80 (soldier vtable +0x1B0 "start fade":
 * sets {mode 2, 0, duration, 0.5} at this+0x2588, called by the kill event), bit 4 = sub_0004F920 + sub_0004F940 (ragdoll object destructors, run
 * ~15 s after the kill when the body vanishes). The marked edits in recomp_0001.c / recomp_0004.c call this. */
/* RECOMP_CORPSE_TRACE=1: every call of the traced functions prints the guest stack's code addresses (a poor
 * man's call chain) with a millisecond clock, so the kill / vanish moments can be lined up with the player's eyes. */
void game_corpse_trace(uint32_t fn)
{
    static int on = -1;
    static unsigned n;
    char line[600];
    int len, i;
    uint32_t sp;
    if (on < 0) {
        const char *e = getenv("RECOMP_CORPSE_TRACE");
        on = e && *e == '1';
    }
    if (!on || n++ > 400)
        return;
    sp = esp;
    len = snprintf(line, sizeof line, "[CORPSE-TRACE] t=%lu fn=%08X this=%08X stack:", (unsigned long)GetTickCount(),
                   (unsigned)fn, (unsigned)g_ecx);
    for (i = 0; i < 40 && len < (int)sizeof line - 12; i++) {
        uint32_t v = MEM32(sp + 4u * (uint32_t)i);
        if (v >= 0x11000u && v < 0x2D8000u)
            len += snprintf(line + len, sizeof line - (size_t)len, " %X", (unsigned)v);
    }
    fprintf(stderr, "%s\n", line);
}

/* The game's delayed-command list (head [0x3E8B34], nodes next/+4 command/+8 countdown, run by sub_0012F0F0 once
 * per tick) holds the command that deletes a killed soldier's body about two seconds after the kill (sub_000388F0,
 * which asks the world to remove the object whose handle is at command+0x18). With bit 8 of RECOMP_KEEP_CORPSES the
 * command, when it comes up for a soldier (vtable 0x317008), is put back on the list with a long countdown instead
 * (sub_0012F220), so the body stays; at most RECOMP_KEEP_CORPSES_N (default 6) bodies are kept: the oldest one's
 * countdown is cut to 1 when a new one needs the room, and it is then deleted by the game's own command. (Keeping
 * every body starved the game's pools -- ragdolls: 10 -- and soldiers froze.) */
#define KEEP_MAX 2048                        /* KEEP_MAX - 1 = the row's "Unlimited" (more bodies than any mission has) */
static uint32_t s_kept[KEEP_MAX], s_rel[KEEP_MAX];
static int s_nkept, s_nrel;
static int s_keep_mask = -1;                 /* RECOMP_KEEP_CORPSES (mask) / the Recomp Settings row (0 off, 24 on) */
static int s_keep_n = 6;                     /* how many bodies stay */
static volatile int s_keep_release;

static void keep_init(void)
{
    if (s_keep_mask < 0) {
        const char *e = getenv("RECOMP_KEEP_CORPSES");
        const char *n = getenv("RECOMP_KEEP_CORPSES_N");
        s_keep_mask = e ? atoi(e) : 0;
        if (n && atoi(n) > 0)
            s_keep_n = atoi(n);
        if (s_keep_n > KEEP_MAX - 1)
            s_keep_n = KEEP_MAX - 1;
        if (s_keep_mask)
            fprintf(stderr, "[CORPSE] RECOMP_KEEP_CORPSES=%d, %d bodies\n", s_keep_mask, s_keep_n);
    }
}

/* The settings row: 0 = off (vanilla), n = keep the last n bodies (mask 24: no fade, bodies stay; dead soldiers also
 * use their coarse model, see game_lod_scale). */
/* GHOST MODE (2026-12-04, off since 2026-12-06: RECOMP_CORPSE_GHOST_MODE=1 only): the game deletes the soldier as always (only the
 * fade is skipped, mask 16) and the renderer draws a frozen copy of his body (CORPSE GHOST in nv2a_pb_exec.c). */
static int s_ghost;
int game_ghost_on(void)
{
    return s_ghost > 0;
}
extern void nv2a_cg_set_enabled(int on);
extern void nv2a_cg_limit(int n);
extern void nv2a_cg_clear(void);
extern void nv2a_cg_track(uint32_t id, const float *root);
extern void nv2a_cg_untrack(uint32_t id);
extern int nv2a_cg_commit(uint32_t id, char *info, int infosz);
extern void nv2a_cg_stats(int *ghosts, int *tracked, unsigned *cap, unsigned *commit, unsigned *nogood, unsigned *draw, unsigned *texbad);
#define CGT_MAX 64
static uint32_t s_cgt[CGT_MAX];                 /* the soldiers that died and are not deleted yet */
static int s_ncgt;

int game_keep_get(void)
{
    keep_init();
    return (s_keep_mask || s_ghost) ? s_keep_n : 0;
}

/* SPAWN GUARD (recomp_manual.c game_spawn_guard_log): a spawner got no entity (the soldier pool is full, bodies kept alive count against it: seen with 22+ kept).
 * Lower the number of kept bodies to a bit under what is kept now (never below 4); the cap logic then deletes the oldest ones. */
void game_keep_pool_full(void)
{
    int n;
    if (!s_keep_mask && !s_ghost)
        return;
    n = s_nkept > 10 ? s_nkept - 6 : 4;
    if (n < s_keep_n) {
        s_keep_n = n;
        fprintf(stderr, "[KEEP] soldier pool full: kept bodies capped at %d (was %d kept)\n", n, s_nkept);
    }
}

/* the row's "Unlimited" value (recomp_settings.c) */
int game_keep_max(void)
{
    return KEEP_MAX - 1;
}

/* 2026-12-06: the row keeps the game's OWN bodies again (mask 24), now that only killed soldiers are kept (keep_was_killed: the
 * frozen soldiers were living soldiers the game removed). The ghost renderer stays only behind RECOMP_CORPSE_GHOST_MODE=1. */
void game_keep_set(int n)
{
    static int alive_env = -1;
    keep_init();
    if (alive_env < 0) {
        const char *e = getenv("RECOMP_CORPSE_GHOST_MODE");
        alive_env = !(e && *e && *e != '0');
    }
    if (n <= 0) {
        if (s_keep_mask)
            s_keep_release = 1;
        s_keep_mask = 0;
        if (s_ghost) {
            s_ghost = 0;
            nv2a_cg_set_enabled(0);
            nv2a_cg_clear();
            s_ncgt = 0;
        }
    } else {
        s_keep_n = n > KEEP_MAX - 1 ? KEEP_MAX - 1 : n;
        if (alive_env) {
            s_keep_mask = 24;
        } else {
            s_keep_mask = 16;                   /* no fade; the delete command is NOT postponed (bit 8 stays off) */
            s_ghost = 1;
            nv2a_cg_limit(s_keep_n);
            nv2a_cg_set_enabled(1);
        }
    }
    fprintf(stderr, "[CORPSE] keep corpses: %d (%s)\n", game_keep_get(), s_ghost ? "ghost" : s_keep_mask ? "keep-alive" : "off");
}

/* SOLDIER MONITOR (RECOMP_SOLDIER_MON=1): lifecycle events (kill, delete) kept in a ring and written, with the renderer's data (frozen poses,
 * timings, which trigger drew the ghosts), the soldier census and the pool levels, to soldier_report.txt every 10 s (cg_mon_tick, below the
 * kill cam include). It also takes its own pictures: with the ghosts and, a moment later, without them (screenshots\cghost_NNN_*.png). */
static int s_mon = -1;
#define MON_LINES 120
static char s_monlog[MON_LINES][280];
static int s_nmon;
static FILE *fm_hist(void)
{
    static FILE *f;
    static int tried;
    if (!f && !tried) {
        tried = 1;
        f = fopen("freeze_history.txt", "w");
    }
    if (f && ftell(f) > 6000000L)                               /* never grows past ~6 MB */
        return NULL;
    return f;
}
static void mon_event(const char *fmt, ...)
{
    va_list ap;
    char *d = s_monlog[s_nmon % MON_LINES];
    int n;
    if (s_mon <= 0)
        return;
    n = snprintf(d, 40, "[%8.1f s] ", (double)GetTickCount64() / 1000.0);
    va_start(ap, fmt);
    vsnprintf(d + n, sizeof s_monlog[0] - (size_t)n, fmt, ap);
    va_end(ap);
    s_nmon++;
    {                                                           /* every event is also appended to freeze_history.txt (the report file is rewritten every 10 s) */
        FILE *h = fm_hist();
        if (h) {
            fprintf(h, "%s\n", d);
            fflush(h);
        }
    }
}
static void cg_mon_tick(void);
/* FREEZE MONITOR (keep-alive mode, bodies bodies kept as the game's own objects): per-soldier table + allocation traps, see fm_* below cg_mon_alive */
static void fm_ctor(uint32_t self);
static void fm_gone(uint32_t obj);
static void fm_f9690(uint32_t obj);
static void fm_lod(uint32_t owner, uint32_t in, uint32_t out);
static void fm_pool_reg(uint32_t pool);
static unsigned fm_hits(uint32_t obj);
static unsigned fm_dmgs(uint32_t obj);
static void fm_spawner_msg(uint32_t sp);
void game_alloc_fail(uint32_t size, uint32_t sp, int kind);
static uint32_t s_fm_poolcur;                   /* the pool that was full (set by game_pool_full just before game_alloc_fail kind 3) */

/* kill: start following his root so the renderer can copy his body (game_lod_dead) */
static void cg_note_death(uint32_t obj)
{
    int i;
    mon_event("KILL soldier %08X at %.1f %.1f %.1f (frame %u)", (unsigned)obj, (double)MEMF(obj + 0x60u), (double)MEMF(obj + 0x64u),
              (double)MEMF(obj + 0x68u), (unsigned)g_game_frames);
    for (i = 0; i < s_ncgt; i++)
        if (s_cgt[i] == obj)
            return;
    if (s_ncgt < CGT_MAX)
        s_cgt[s_ncgt++] = obj;
}
/* deleted: stop following (game_lod_undead; the delete command commits first) */
static void cg_note_gone(uint32_t obj)
{
    int i;
    for (i = 0; i < s_ncgt; i++)
        if (s_cgt[i] == obj) {
            s_cgt[i] = s_cgt[--s_ncgt];
            nv2a_cg_untrack(obj);
            return;
        }
}
/* once a frame: where each dead soldier's root is (+0x60), for the renderer */
static void cg_poll(void)
{
    int i;
    static unsigned long last_log;
    static int env_done;
    if (!env_done) {                            /* ini corpse_ghosts= / RECOMP_CORPSE_GHOSTS=<n>: ghost mode from the start */
        const char *e = getenv("RECOMP_CORPSE_GHOSTS");
        const char *m = getenv("RECOMP_SOLDIER_MON");
        env_done = 1;
        s_mon = m && *m && *m != '0';
        extern void nv2a_cg_mon_set(int on);
        nv2a_cg_mon_set(s_mon);
        if (s_mon)
            nv2a_cg_set_enabled(1);             /* the renderer's frozen-pose detector runs inside cg_hook: needed in keep-alive mode too (tracking stays idle) */
        if (e && atoi(e) > 0)
            game_keep_set(atoi(e));
    }
    cg_mon_tick();
    if (!s_ghost)
        return;
    for (i = 0; i < s_ncgt; i++) {
        uint32_t o = s_cgt[i];
        float p[3];
        if (o < 0x10000u || o >= 0x90000000u || MEM32(o) != 0x317008u)
            continue;
        p[0] = MEMF(o + 0x60u); p[1] = MEMF(o + 0x64u); p[2] = MEMF(o + 0x68u);
        nv2a_cg_track(o, p);
    }
    if (GetTickCount() - last_log >= 5000u) {
        int g, t;
        unsigned cap, com, ng, dr, tb;
        last_log = GetTickCount();
        nv2a_cg_stats(&g, &t, &cap, &com, &ng, &dr, &tb);
        if (g || t) {
            extern void nv2a_cg_diag(float *eye2, unsigned *skin, unsigned *skin_eye, float *near_xy, float *a3, float *r3, unsigned *views);
            float e2, nr, a3[3], r3[3];
            unsigned sk, ske, vw;
            fprintf(stderr, "[CGHOST] ghosts %d tracked %d | snapshots %u committed %u no-snapshot %u drawn %u texture-bad %u\n", g, t, cap, com, ng, dr, tb);
            nv2a_cg_diag(&e2, &sk, &ske, &nr, a3, r3, &vw);
            fprintf(stderr, "[CGHOST] diag: draws %u, closest view eye^2 %.3f m2, skinned bodies %u (in main pass %u), nearest tracked soldier %.2f m (A %.1f %.1f %.1f, root %.1f %.1f %.1f)\n",
                    vw, (double)e2, sk, ske, (double)nr, (double)a3[0], (double)a3[1], (double)a3[2], (double)r3[0], (double)r3[1], (double)r3[2]);
        }
    }
}
static void keep_levelreset(void);
static void airstrike_levelreset(void);             /* airstrike.c */
void game_cg_levelload(void)
{
    { extern void game_mmg_levelreset(void); game_mmg_levelreset(); }   /* mounted MG42 belts: a restart refills every gun */
    airstrike_levelreset();                     /* PATCH: air strike ready again */
    keep_levelreset();                          /* the kept-body lists belong to the old level */
    if (s_ghost) {
        nv2a_cg_clear();
        s_ncgt = 0;
    }
}

static int cmd_find(const uint32_t *a, int n, uint32_t cmd)
{
    int i;
    for (i = 0; i < n; i++)
        if (a[i] == cmd)
            return i;
    return -1;
}

static void list_set_ticks(uint32_t cmd, uint32_t ticks)
{
    uint32_t head = MEM32(0x3E8B34), node;
    int guard = 0;
    for (node = head ? MEM32(head) : 0; node && guard < 4096; node = MEM32(node), guard++)
        if (MEM32(node + 4) == cmd) {
            MEM32(node + 8) = ticks;
            return;
        }
}

static int list_get_ticks(uint32_t cmd, uint32_t *ticks)
{
    uint32_t head = MEM32(0x3E8B34), node;
    int guard = 0;
    for (node = head ? MEM32(head) : 0; node && guard < 4096; node = MEM32(node), guard++)
        if (MEM32(node + 4) == cmd) {
            *ticks = MEM32(node + 8);
            return 1;
        }
    return 0;
}

static void list_schedule(uint32_t cmd, uint32_t ticks)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi,
             s_ebp = g_ebp, s_esp = esp;
    g_ecx = cmd;
    PUSH32(esp, ticks);
    PUSH32(esp, 0x000388F0u);
    RECOMP_ABI_CALL(0x0012F220u, sub_0012F220);
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; esp = s_esp;
}

/* RECOMP_CORPSE_WATCH=1 (diagnostic only): every body that is being kept is snapshotted (0x2600 bytes of the soldier
 * object, which includes the fade state at +0x2588) and compared each draw frame; only pointer-like dwords and the
 * fade-state words are logged ("[CWATCH] obj+off old -> new"), plus a vtable change (object freed or reused), the
 * body leaving the kept list, and every pending delayed command that holds the body's pointer in its first 0x40
 * bytes. F11 prints "[CWATCH] MARK": press it the moment a body shows spikes or turns transparent. */
#define CW_MAX 32
#define CW_WORDS (0x2600 / 4)
static struct {
    uint32_t obj, cmd, t0, ticks, tick_t;
    uint32_t snap[CW_WORDS];
    uint8_t cnt[CW_WORDS];
} s_cw[CW_MAX];
static int s_ncw;

static int cw_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_CORPSE_WATCH");
        on = e && *e == '1';
        if (on)
            fprintf(stderr, "[CWATCH] on, F9 = MARK\n");
    }
    return on;
}

static int cw_ptrlike(uint32_t v)
{
    return (v >= 0x11000u && v < 0x400000u) || (v >= 0x80000000u && v < 0x90000000u);
}

static void corpse_watch_add(uint32_t obj, uint32_t cmd)
{
    int i;
    if (!cw_on() || s_ncw >= CW_MAX)
        return;
    fprintf(stderr, "[CWATCH] ragdoll pool 0x3A6738: size %u used %u peak %u\n", (unsigned)MEM32(0x3A6738 + 8),
            (unsigned)MEM32(0x3A6738 + 0x1C), (unsigned)MEM32(0x3A6738 + 0x20));
    s_cw[s_ncw].obj = obj;
    s_cw[s_ncw].cmd = cmd;
    s_cw[s_ncw].t0 = GetTickCount();
    for (i = 0; i < CW_WORDS; i++)
        s_cw[s_ncw].snap[i] = MEM32(obj + 4u * (uint32_t)i);
    memset(s_cw[s_ncw].cnt, 0, sizeof s_cw[s_ncw].cnt);
    fprintf(stderr, "[CWATCH] t=%lu keep obj=%08X cmd=%08X fade+2588: %08X %08X %08X %08X\n",
            (unsigned long)s_cw[s_ncw].t0, (unsigned)obj, (unsigned)cmd,
            (unsigned)MEM32(obj + 0x2588), (unsigned)MEM32(obj + 0x258C), (unsigned)MEM32(obj + 0x2590),
            (unsigned)MEM32(obj + 0x2594));
    s_ncw++;
}

static void lod_dead_keys(void);
void game_holders_poll(void);
void game_corpse_watch_poll(void)
{
    static int down;
    static unsigned lines, tick;
    static uint32_t seen[64];
    static int nseen;
    int i, k;
    game_holders_poll();
    cg_poll();
    /* ("Keep corpses" switched off: keep_tick, on the game thread, gives every kept body its delete) */
    lod_dead_keys();
    if (!cw_on())
        return;
    tick++;
    k = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (k && !down)
        fprintf(stderr, "[CWATCH] MARK t=%lu\n", (unsigned long)GetTickCount());
    down = k;
    for (i = 0; i < s_ncw; i++) {
        uint32_t obj = s_cw[i].obj, w;
        unsigned long dt = (unsigned long)(GetTickCount() - s_cw[i].t0);
        if (MEM32(obj) != 0x317008u) {
            fprintf(stderr, "[CWATCH] obj=%08X +%lums vtable now %08X: freed or reused\n", (unsigned)obj, dt,
                    (unsigned)MEM32(obj));
            s_cw[i] = s_cw[--s_ncw];
            i--;
            continue;
        }
        if (cmd_find(s_kept, s_nkept, s_cw[i].cmd) < 0) {
            fprintf(stderr, "[CWATCH] obj=%08X +%lums left the kept list (evicted)\n", (unsigned)obj, dt);
            s_cw[i] = s_cw[--s_ncw];
            i--;
            continue;
        }
        if ((tick & 3) == 0) {
            uint32_t tk;
            if (list_get_ticks(s_cw[i].cmd, &tk)) {
                if (s_cw[i].ticks && (tk > s_cw[i].ticks || s_cw[i].ticks - tk > 400))
                    fprintf(stderr, "[CWATCH] obj=%08X +%lums countdown %u -> %u (jump)\n", (unsigned)obj, dt,
                            (unsigned)s_cw[i].ticks, (unsigned)tk);
                s_cw[i].ticks = tk;
                s_cw[i].tick_t = GetTickCount();
            } else if (s_cw[i].ticks) {
                fprintf(stderr, "[CWATCH] obj=%08X +%lums no pending node any more (last countdown %u)\n", (unsigned)obj,
                        dt, (unsigned)s_cw[i].ticks);
                s_cw[i].ticks = 0;
            }
        }
        for (w = 0; w < CW_WORDS; w++) {
            uint32_t nv = MEM32(obj + 4u * w), ov = s_cw[i].snap[w];
            int fade = (w >= 0x2580u / 4 && w < 0x25A0u / 4);
            if (nv == ov)
                continue;
            s_cw[i].snap[w] = nv;
            if ((fade || cw_ptrlike(nv) || cw_ptrlike(ov)) && s_cw[i].cnt[w] < ((w == 0x253Cu / 4 || w == 0x2550u / 4) ? 250 : 6) && lines < 6000) {
                s_cw[i].cnt[w]++;
                lines++;
                fprintf(stderr, "[CWATCH] obj=%08X +%lums off %04X: %08X -> %08X%s\n", (unsigned)obj, dt,
                        (unsigned)(w * 4), (unsigned)ov, (unsigned)nv, fade ? " (fade state)" : "");
            }
        }
    }
    if (s_ncw && (tick % 15) == 0) {                          /* pending delayed commands that name a kept body */
        uint32_t head = MEM32(0x3E8B34), node;
        int guard = 0;
        for (node = head ? MEM32(head) : 0; node && guard < 4096; node = MEM32(node), guard++) {
            uint32_t cmd = MEM32(node + 4), off;
            if (cmd < 0x10000u || cmd >= 0x90000000u)
                continue;
            for (off = 0; off < 0x40; off += 4)
                for (i = 0; i < s_ncw; i++)
                    if (MEM32(cmd + off) == s_cw[i].obj) {
                        uint32_t key = cmd ^ (off << 28);
                        int j;
                        for (j = 0; j < nseen; j++)
                            if (seen[j] == key)
                                break;
                        if (j == nseen && nseen < 64) {
                            uint32_t vt = MEM32(cmd);
                            seen[nseen++] = key;
                            fprintf(stderr, "[CWATCH] pending cmd=%08X vtable=%08X fn=%08X ticks=%d holds obj=%08X at +%X\n",
                                    (unsigned)cmd, (unsigned)vt, (unsigned)MEM32(vt + 8), (int)MEM32(node + 8),
                                    (unsigned)s_cw[i].obj, (unsigned)off);
                        }
                    }
        }
    }
}

/* Corpses kept at boot? The pools below are made once at boot, before the settings row is applied (cg_poll), so the ini value
 * (corpse_ghosts=, put into RECOMP_CORPSE_GHOSTS by rs_startup before the game starts) decides. Freeze run 2026-12-05 had x1 pools:
 * Ragdoll 360/360, Animation and PlaybackTask full (the game falls back to its general heap then, slower). Costs memory only. */
static int keep_boot_on(void)
{
    const char *g = getenv("RECOMP_CORPSE_GHOSTS");
    keep_init();
    return s_keep_mask || (g && atoi(g) > 0);
}
/* the row on "Unlimited" (or 100+ bodies) at boot: the pools below grow more (memory only; a full pool falls back to the slower general heap) */
static int keep_boot_big(void)
{
    const char *g = getenv("RECOMP_CORPSE_GHOSTS");
    return g && atoi(g) >= 100;
}

/* RECOMP_RAGDOLL_POOL=<k> (default 1): the game's "Pool (Ragdoll)" (sub_002CF870) is a 0x168-byte arena (nine 0x28-byte
 * blocks); this makes it k times bigger, so keeping many bodies cannot exhaust it. */
uint32_t game_ragdoll_pool_bytes(void)
{
    static uint32_t bytes;
    if (!bytes) {
        const char *e = getenv("RECOMP_RAGDOLL_POOL");
        int k = e ? atoi(e) : keep_boot_big() ? 64 : keep_boot_on() ? 16 : 1;   /* only while corpses are kept (vanilla otherwise: the game ran fine with its own sizes) */
        if (k < 1)
            k = 1;
        if (k > 64)
            k = 64;
        bytes = 0x168u * (uint32_t)k;
        if (k != 1)
            fprintf(stderr, "[CORPSE] ragdoll pool %u bytes (x%d)\n", (unsigned)bytes, k);
    }
    return bytes;
}

/* RECOMP_PLAYBACK_POOL=<k> (default 4): size multiplier of the game's "Pool (PlaybackTask)" (sub_002CF850, 0xABE0 bytes,
 * 224-byte blocks). It runs full even in normal play; kept bodies hold their tasks and starved the living soldiers. */
uint32_t game_playback_pool_bytes(void)
{
    static uint32_t bytes;
    if (!bytes) {
        const char *e = getenv("RECOMP_PLAYBACK_POOL");
        int k = e ? atoi(e) : keep_boot_big() ? 12 : keep_boot_on() ? 4 : 1;   /* 2026-11-17 log: 200 POOLFULL (196 of 196 tasks) with kept bodies */
        if (k < 1)
            k = 1;
        if (k > 64)
            k = 64;
        bytes = 0xABE0u * (uint32_t)k;
        if (k != 1) fprintf(stderr, "[CORPSE] playback pool %u bytes (x%d)\n", (unsigned)bytes, k);
    }
    return bytes;
}

/* Pool constructor hook (sub_00065970): "Pool (Animation)" (0x3A7878, 40320 bytes, 676-byte animation blocks) is full
 * even in normal play and kept bodies starved the living soldiers of animations (frozen, no blending, spikes).
 * RECOMP_ANIM_POOL=<k> (default 6) multiplies it. */
uint32_t game_pool_size(uint32_t pool, uint32_t size)
{
    fm_pool_reg(pool);
    if (pool == 0x3A7878u) {
        const char *e = getenv("RECOMP_ANIM_POOL");
        int k = e ? atoi(e) : keep_boot_big() ? 24 : keep_boot_on() ? 8 : 1;   /* the animation pool was FULL (39884 of 40320) with 25 kept bodies */
        if (k < 1)
            k = 1;
        if (k > 64)
            k = 64;
        if (k != 1) fprintf(stderr, "[CORPSE] animation pool %u -> %u bytes (x%d)\n", (unsigned)size, (unsigned)(size * (uint32_t)k), k);
        return size * (uint32_t)k;
    }
    return size;
}

/* called by the game's pool allocator (sub_00065B20) when no free block is big enough: it then prints a message and
 * falls back to the general allocator. Logged for every pool (first 200 times). */
void game_pool_full(uint32_t pool, uint32_t req)
{
    static unsigned n;
    if (n++ < 200) {
        char name[48];
        uint32_t p = MEM32(pool + 4);
        int i = 0;
        if (p >= 0x10000u && p < 0x400000u)
            for (; i < 40; i++) {
                name[i] = (char)MEM8(p + (uint32_t)i);
                if (!name[i])
                    break;
            }
        name[i < 40 ? i : 39] = 0;
        fprintf(stderr, "[POOLFULL] pool %08X \"%s\" request %u (arena %u used %u peak %u)\n", (unsigned)pool, name,
                (unsigned)req, (unsigned)MEM32(pool + 8), (unsigned)MEM32(pool + 0x1C), (unsigned)MEM32(pool + 0x20));
    }
    s_fm_poolcur = pool;
    game_alloc_fail(req, esp, 3);               /* FREEZE-MON ring (kind 3 = a pool had no free block) */
}

/* RECOMP_SCHED_TRACE=1 (diagnostic): every command put on the game's delayed-command list (sub_0012F1C0: command, ticks)
 * with the command's class (vtable at +0, its first virtual), the object handle at +0x18 and its class, and the caller.
 * Used to find which delayed commands remove thrown helmets / dropped weapons. */
#define SCHED_REC 1024
static struct { uint32_t cmd, frame, ticks, vt, ret; char stk[160]; } s_sched[SCHED_REC];
static unsigned s_sched_n;
static uint32_t s_sched_run;

/* sub_0012F0F0 (the per-frame tick of that list) is about to run this command */
void game_sched_run(uint32_t cmd)
{
    s_sched_run = cmd;
}

/* The command the list is running right now and who put it there (newest record for it); "" when none. */
const char *game_sched_who(char *out, size_t cap)
{
    unsigned i, n = s_sched_n < SCHED_REC ? s_sched_n : SCHED_REC;
    out[0] = 0;
    if (!s_sched_run)
        return out;
    for (i = 1; i <= n; i++) {
        unsigned q = (s_sched_n - i) & (SCHED_REC - 1);
        if (s_sched[q].cmd == s_sched_run) {
            snprintf(out, cap, "cmd %08X vt %08X scheduled frame %u ticks %u ret %05X stack:%s", (unsigned)s_sched_run,
                     (unsigned)s_sched[q].vt, (unsigned)s_sched[q].frame, (unsigned)s_sched[q].ticks,
                     (unsigned)s_sched[q].ret, s_sched[q].stk);
            return out;
        }
    }
    snprintf(out, cap, "cmd %08X vt %08X (no schedule record)", (unsigned)s_sched_run,
             (unsigned)(s_sched_run >= 0x10000u && s_sched_run < 0x90000000u ? MEM32(s_sched_run) : 0));
    return out;
}

void game_sched_trace(uint32_t sp)
{
    static int on = -1;
    static unsigned n;
    uint32_t cmd, ticks, ret, h, vt = 0, ovt = 0, i;
    char stk[160];
    int len = 0;
    if (on < 0) {
        const char *e = getenv("RECOMP_SCHED_TRACE");
        on = e && *e == '1';
    }
    static struct { uint32_t vt, ovt, caller, cnt; } keys[128];
    static int nkeys;
    static DWORD last_sum;
    int k;
    ret = MEM32(sp);
    cmd = MEM32(sp + 4);
    ticks = MEM32(sp + 8);
    if (cmd >= 0x10000u && cmd < 0x90000000u)
        vt = MEM32(cmd);
    h = (cmd >= 0x10000u && cmd < 0x90000000u) ? MEM32(cmd + 0x18) : 0;
    if (h >= 0x10000u && h < 0x90000000u)
        ovt = MEM32(h);
    for (i = 2; i < 24 && len < 150; i++) {
        uint32_t v = MEM32(sp + 4 * i);
        if (v >= 0x11000u && v < 0x300000u)
            len += snprintf(stk + len, sizeof stk - (size_t)len, " %05X", (unsigned)v);
    }
    stk[len] = 0;
    /* always (cheap, rare): remember who put each command on the list, so the delete that runs later can say who asked */
    {
        unsigned q = s_sched_n++ & (SCHED_REC - 1);
        s_sched[q].cmd = cmd;
        s_sched[q].frame = g_game_frames;
        s_sched[q].ticks = ticks;
        s_sched[q].vt = vt;
        s_sched[q].ret = ret;
        memcpy(s_sched[q].stk, stk, (size_t)len + 1);
    }
    if (!on)
        return;
    /* one line per distinct (command class, object class, caller chain start); counts every few seconds */
    {
        uint32_t c1 = 0;
        for (i = 3; i < 24 && !c1; i++) {
            uint32_t v = MEM32(sp + 4 * i);
            if (v >= 0x11000u && v < 0x300000u)
                c1 = v;
        }
        for (k = 0; k < nkeys && !(keys[k].vt == vt && keys[k].ovt == ovt && keys[k].caller == c1); k++) {}
        if (k == nkeys) {
            if (nkeys >= 128)
                return;
            keys[nkeys].vt = vt;
            keys[nkeys].ovt = ovt;
            keys[nkeys].caller = c1;
            keys[nkeys].cnt = 0;
            nkeys++;
            fprintf(stderr, "[SCHED] NEW t=%lu cmd=%08X vt=%08X ticks=%u obj=%08X objvt=%08X ret=%05X stack:%s\n",
                    (unsigned long)GetTickCount(), (unsigned)cmd, (unsigned)vt, (unsigned)ticks, (unsigned)h, (unsigned)ovt,
                    (unsigned)ret, stk);
        }
        keys[k].cnt++;
        n++;
    }
    if (GetTickCount() - last_sum > 5000) {
        last_sum = GetTickCount();
        fprintf(stderr, "[SCHED-SUM] t=%lu total %u:", (unsigned long)last_sum, n);
        for (k = 0; k < nkeys; k++)
            fprintf(stderr, " %08X/%08X/%05X=%u", (unsigned)keys[k].vt, (unsigned)keys[k].ovt, (unsigned)keys[k].caller,
                    (unsigned)keys[k].cnt);
        fprintf(stderr, "\n");
    }
}

/* RECOMP_HOLDERS=1 (diagnostic, corpse research): when the game deletes a soldier the normal way (Keep corpses off), list
 * every guest dword that points at the soldier BEFORE (the delete command is about to run) and, 400 ms later, which of
 * those no longer do: the lists / slots the delete clears, among them whatever tells the spawner "this one is dead". */
#define HOLD_N 160
#define HOLD_MAX_OBJ 6
extern int game_scan_holders(uint32_t target, uint32_t skip_lo, uint32_t skip_hi, uint32_t *out, int max);
static struct { uint32_t obj, due, n, at[HOLD_N]; } s_hold[HOLD_MAX_OBJ];
static int s_nhold;

static void hold_dump_ctx(const char *tag, uint32_t at)
{
    fprintf(stderr, "[HOLD]   %s %08X:", tag, (unsigned)at);
    {
        int i;
        for (i = -6; i <= 6; i++)
            fprintf(stderr, " %08X", (unsigned)MEM32(at + (uint32_t)(i * 4)));
    }
    fprintf(stderr, "\n");
}

/* While a watched soldier's delete is pending, every block the game frees (hook in gen/recomp_0056.c, the pool free
 * at loc_001F509F) that holds the soldier pointer in its first 16 dwords is logged with the guest return chain:
 * these are the group / list nodes the delete removes the soldier from, and the chain says which function does it. */
int g_free_trace_on;

/* RECOMP_SPAWN_TRACE=1: the spawner's "member removed" handler (sub_000A1200): msg flag at msg+8 == 0 gives the spawn
 * quota back (+0x40 spawned--, +0x48 remaining++), non-zero counts a kill (+0x44++). Logs who sends it. */
void game_spawnerrm_trace(uint32_t sp)
{
    static int on = -1;
    static unsigned n;
    int j;
    uint32_t a1, a2;
    if (on < 0) {
        const char *e = getenv("RECOMP_SPAWN_TRACE");
        on = e && *e == '1';
    }
    if (!on || n++ > 600)
        return;
    a1 = MEM32(sp + 4);
    a2 = MEM32(sp + 8);
    fprintf(stderr, "[SPAWNERRM] t=%lu ret=%X iface %08X msg %08X: [%08X %08X %08X %08X %08X] spawner(+40/44/48) %u/%u/%u stack:",
            (unsigned long)GetTickCount(), (unsigned)MEM32(sp), (unsigned)a1, (unsigned)a2,
            a2 >= 0x10000u ? (unsigned)MEM32(a2) : 0u, a2 >= 0x10000u ? (unsigned)MEM32(a2 + 4) : 0u,
            a2 >= 0x10000u ? (unsigned)MEM32(a2 + 8) : 0u, a2 >= 0x10000u ? (unsigned)MEM32(a2 + 12) : 0u,
            a2 >= 0x10000u ? (unsigned)MEM32(a2 + 16) : 0u,
            a1 ? (unsigned)MEM32(a1 - 8 + 0x40) : 0u, a1 ? (unsigned)MEM32(a1 - 8 + 0x44) : 0u,
            a1 ? (unsigned)MEM32(a1 - 8 + 0x48) : 0u);
    for (j = 1; j < 40; j++) {
        uint32_t v = MEM32(sp + (uint32_t)(j * 4));
        if (v >= 0x10000u && v < 0x300000u)
            fprintf(stderr, " %X", (unsigned)v);
    }
    fprintf(stderr, "\n");
}

/* RECOMP_SPAWN_TRACE=1: every spawn REQUEST (sub_000396B0: type, id, name) with the return chain (60 dwords). */
void game_spawnreq_trace(uint32_t sp)
{
    static int on = -1;
    static unsigned n;
    int j;
    if (on < 0) {
        const char *e = getenv("RECOMP_SPAWN_TRACE");
        on = e && *e == '1';
    }
    if (!on || n++ > 600)
        return;
    fprintf(stderr, "[SPAWNREQ] t=%lu ret=%X args %08X %08X %08X stack:", (unsigned long)GetTickCount(),
            (unsigned)MEM32(sp), (unsigned)MEM32(sp + 4), (unsigned)MEM32(sp + 8), (unsigned)MEM32(sp + 12));
    for (j = 1; j < 60; j++) {
        uint32_t v = MEM32(sp + (uint32_t)(j * 4));
        if (v >= 0x10000u && v < 0x300000u)
            fprintf(stderr, " %X", (unsigned)v);
    }
    fprintf(stderr, "\n");
}

#include "map_editor.c"                                          /* IN-GAME EDITOR (soldiers placed with the free camera, saved per level) */
#include "echo.c"                                                /* ECHO: room reverb, rays round the player tell the audio mixer how enclosed the place is */
#include "auto_lean.c"                                           /* AUTO LEAN: wall-corner detection for the automatic lean (applied in cam_bob_view) */
#include "kill_cam.c"                                          /* KILL CAM: slow motion and a camera beside the enemy a shot is about to kill */
#include "friendly_fire.c"                                       /* FRIENDLY FIRE: the player's bullets hurt squad mates and theirs hurt the player (OnHit called by hand) */
#include "dead_eye.c"                                           /* DEAD EYE: Adrenaline mode option, time stops, red X marks, a volley at the end */
#include "melee_counter.c"                                      /* MELEE COUNTER: slow motion + a prompt when an enemy swings at the player, press melee to cancel the hit */
#include "coop.c"                                               /* CO-OP RESEARCH: a second (multiplayer-class) player made in the campaign, RECOMP_COOP=1 */
#include "comp_keep.c"                                          /* map cells stay loaded behind the player (no pop-in on a fast turn), RECOMP_COMPKEEP=0 = off */

/* RECOMP_SPAWN_TRACE=1: every soldier constructor call (sub_000FA290) with the guest return chain: which function
 * brings a soldier back when the player returns to an area. */
void game_ctor_trace(uint32_t self, uint32_t sp)
{
    static int on = -1;
    static unsigned n;
    int j;
    ed_note_soldier(self);
    kc_note_soldier(self);
    fm_ctor(self);
    ed_ctor_seen(self);
    if (on < 0) {
        const char *e = getenv("RECOMP_SPAWN_TRACE");
        on = e && *e == '1';
    }
    if (!on || n++ > 400)
        return;
    fprintf(stderr, "[SPAWN] t=%lu soldier %08X stack:", (unsigned long)GetTickCount(), (unsigned)self);
    for (j = 0; j < 40; j++) {
        uint32_t v = MEM32(sp + (uint32_t)(j * 4));
        if (v >= 0x10000u && v < 0x300000u)
            fprintf(stderr, " %X", (unsigned)v);
    }
    fprintf(stderr, "\n");
}

void game_free_trace(uint32_t blk, uint32_t sp)
{
    int i, k;
    static unsigned logged;
    if (blk < 0x10000u || blk >= 0x90000000u)
        return;
    for (i = 0; i < s_nhold; i++) {
        if (!s_hold[i].due)
            continue;
        for (k = 0; k < 16; k++)
            if (MEM32(blk + (uint32_t)(k * 4)) == s_hold[i].obj) {
                int j;
                if (logged++ > 600)
                    return;
                fprintf(stderr, "[FREETRACE] soldier %08X block %08X +%02X stack:", (unsigned)s_hold[i].obj, (unsigned)blk,
                        (unsigned)(k * 4));
                for (j = 0; j < 96; j++) {
                    uint32_t v = MEM32(sp + (uint32_t)(j * 4));
                    if (v >= 0x10000u && v < 0x300000u)
                        fprintf(stderr, " %X", (unsigned)v);
                }
                fprintf(stderr, "\n");
                return;
            }
    }
}

static void hold_before(uint32_t obj)
{
    static int on = -1;
    int i;
    if (on < 0) {
        const char *e = getenv("RECOMP_HOLDERS");
        on = e && *e == '1';
    }
    if (!on || s_nhold >= HOLD_MAX_OBJ)
        return;
    i = s_nhold++;
    s_hold[i].obj = obj;
    s_hold[i].n = (uint32_t)game_scan_holders(obj, obj, obj + 0x3000u, s_hold[i].at, HOLD_N);
    s_hold[i].due = GetTickCount() + 400u;
    g_free_trace_on = 1;
    fprintf(stderr, "[HOLD] soldier %08X before delete: %u holders\n", (unsigned)obj, (unsigned)s_hold[i].n);
}

void game_holders_poll(void)
{
    int i;
    for (i = 0; i < s_nhold; i++) {
        uint32_t k, gone = 0;
        if (!s_hold[i].due || (int32_t)(GetTickCount() - s_hold[i].due) < 0)
            continue;
        s_hold[i].due = 0;
        for (k = 0; k < s_hold[i].n; k++) {
            uint32_t at = s_hold[i].at[k];
            if (MEM32(at) != s_hold[i].obj) {
                gone++;
                fprintf(stderr, "[HOLD] soldier %08X holder %08X CLEARED (now %08X)\n", (unsigned)s_hold[i].obj, (unsigned)at,
                        (unsigned)MEM32(at));
                if (gone <= 24)
                    hold_dump_ctx("ctx", at);
            }
        }
        fprintf(stderr, "[HOLD] soldier %08X: %u of %u holders cleared by the delete\n", (unsigned)s_hold[i].obj, (unsigned)gone,
                (unsigned)s_hold[i].n);
    }
    {
        int pending = 0;
        for (i = 0; i < s_nhold; i++)
            pending |= s_hold[i].due != 0;
        g_free_trace_on = pending;
    }
}

/* The soldier destructor (sub_000FA5C0, at 0xFA71D) looks its spawn id (soldier+0x1430 / +0x1434) up in the level's
 * entity record table (registry [0x3C2E30]: count at +0x4B4, 0x14-byte entries from +4, found by sub_00077E80) and sets
 * the byte at entry+0x11 (sub_00077EF0): the "this one was removed" mark, the likeliest thing that stops the spawner
 * from making it again. A kept body is destroyed late (area unload / cap) when that no longer works, so set the mark
 * at the moment the delete is postponed. Setting it twice is harmless. */
static uint32_t s_fm_km[64][3];
static int s_fm_nkm;
static void keep_mark_record(uint32_t soldier)
{
    static unsigned n;
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi,
             s_ebp = g_ebp, s_esp = esp;
    uint32_t reg = MEM32(0x3C2E30), lo = MEM32(soldier + 0x1430), hi = MEM32(soldier + 0x1434), ent = 0;
    if (reg >= 0x10000u && reg < 0x90000000u) {
        g_ecx = reg;
        PUSH32(esp, hi);
        PUSH32(esp, lo);
        PUSH32(esp, 0x00077EA0u);
        RECOMP_ABI_CALL(0x00077E80u, sub_00077E80);
        ent = g_eax;
    }
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; esp = s_esp;
    if (n++ < 40)
        fprintf(stderr, "[KEEPMARK] soldier %08X id %08X:%08X registry %08X entry %08X flags10/11 %02X/%02X\n",
                (unsigned)soldier, (unsigned)hi, (unsigned)lo, (unsigned)reg, (unsigned)ent,
                ent ? (unsigned)MEM8(ent + 0x10) : 0u, ent ? (unsigned)MEM8(ent + 0x11) : 0u);
    if (ent)
        MEM8(ent + 0x11) = 1;
    if (s_fm_nkm < 64) {                        /* FREEZE-MON: the ids marked "removed", for the collision check in the report */
        s_fm_km[s_fm_nkm][0] = hi; s_fm_km[s_fm_nkm][1] = lo; s_fm_km[s_fm_nkm][2] = soldier;
        s_fm_nkm++;
    }
}

/* Kept bodies (soldier object pointers). When the player leaves an area the game tells every soldier's spawner
 * "this member is gone" (msg code 0x16FF1 into sub_000A1200), which gives the spawn quota back (+0x40--, +0x48++) so the
 * spawner makes a new soldier on return. A killed soldier normally no longer exists by then; a kept body does, so it
 * would hand its quota back and a dead enemy would come back to life. The filter drops that message for kept bodies. */
static uint32_t s_kobj[KEEP_MAX];
static int s_nkobj;

static void kobj_add(uint32_t h)
{
    int i;
    for (i = 0; i < s_nkobj; i++)
        if (s_kobj[i] == h)
            return;
    if (s_nkobj < KEEP_MAX)
        s_kobj[s_nkobj++] = h;
}

static void kobj_del(uint32_t h)
{
    int i;
    for (i = 0; i < s_nkobj; i++)
        if (s_kobj[i] == h) {
            s_kobj[i] = s_kobj[--s_nkobj];
            return;
        }
}

/* KEEP ONLY THE KILLED (2026-12-06). The delete command sub_000388F0 is not only the end of a kill: the game also uses it to
 * remove LIVING soldiers (area unload: refund msg 0x16FF1 reason 8 first; script clean-ups; the ally squad swapped at an area
 * change). Keeping those left them standing in their last pose with no AI and no hit volumes: the "frozen soldiers" (blood on
 * a hit, no hit marker, never die, some half faded), and their spawner, already refunded, made a new one beside them (the
 * "doubled" enemies). Freeze run 2026-12-05: 30 bodies kept, only ~8 of them had a kill. So a body is kept only when the
 * soldier was killed: the kill's fade start (game_lod_dead) or the spawner's kill message 0x2AE95 (sent ~1.7 s earlier, at the
 * start of the death; covers a soldier whose area unloads before his fade starts). */
#define KMSG_MAX 64
static uint32_t s_kmsg[KMSG_MAX];
static int s_nkmsg, s_kmsg_next;
int game_lod_is_dead(uint32_t obj);
void game_lod_mark_dead_quiet(uint32_t obj);
static void rec_attach(uint32_t rec);
static int kmsg_has(uint32_t obj)
{
    int i;
    for (i = 0; i < s_nkmsg; i++)
        if (s_kmsg[i] == obj)
            return 1;
    return 0;
}
static void kmsg_add(uint32_t obj)
{
    if (kmsg_has(obj))
        return;
    if (s_nkmsg < KMSG_MAX) {
        s_kmsg[s_nkmsg++] = obj;
    } else {
        s_kmsg[s_kmsg_next] = obj;
        s_kmsg_next = (s_kmsg_next + 1) % KMSG_MAX;
    }
}
static int keep_was_killed(uint32_t obj)
{
    return game_lod_is_dead(obj) || kmsg_has(obj);
}
/* soldier destructor (game_lod_undead): forget him everywhere, so no held delete command keeps pointing at a freed soldier */
static void keep_forget(uint32_t obj)
{
    int i;
    for (i = 0; i < s_nkmsg; i++)
        if (s_kmsg[i] == obj) {
            s_kmsg[i] = s_kmsg[--s_nkmsg];
            s_kmsg_next = 0;
            break;
        }
    for (i = 0; i < s_nkobj; i++)
        if (s_kobj[i] == obj) {
            int k;
            static unsigned nlog;
            s_kobj[i] = s_kobj[--s_nkobj];
            for (k = s_nkept - 1; k >= 0; k--)
                if (MEM32(s_kept[k] + 0x18) == obj) {
                    memmove(s_kept + k, s_kept + k + 1, (size_t)(s_nkept - k - 1) * sizeof s_kept[0]);
                    s_nkept--;
                }
            for (k = s_nrel - 1; k >= 0; k--)
                if (MEM32(s_rel[k] + 0x18) == obj) {
                    rec_attach(s_rel[k]);   /* its delete is already scheduled: it must find its record in the list */
                    s_rel[k] = s_rel[--s_nrel];
                }
            if (nlog++ < 20)
                fprintf(stderr, "[KEEP] kept body %08X destroyed by another path: dropped from the keep lists (kept %d)\n", (unsigned)obj, s_nkept);
            break;
        }
}

/* a level was loaded / the mission restarted: the old level's bodies and delete commands are gone with it, so the keep lists must not carry their
 * pointers into the new level (a new soldier at an old body's address would be taken for a kept body: its spawner message dropped) */
static int dead_count(void);
static void keep_levelreset(void)
{
    mon_event("LEVEL LOAD: kept bodies %d, held delete commands %d, release list %d (all cleared)", s_nkobj, s_nkept, s_nrel);
    fprintf(stderr, "[KEEP] level load / restart: kept bodies %d, release list %d, dead set %d, soldier records used %u of %u, living %u (lists cleared)\n",
            s_nkept, s_nrel, dead_count(), (unsigned)MEM32(0x3A04F0 + 0xC), (unsigned)MEM32(0x3A04F0 + 8), (unsigned)MEM32(0x3A0334));
    s_nkobj = 0;
    s_nkept = 0;
    s_nrel = 0;
    s_nkmsg = 0;
    s_kmsg_next = 0;
}

/* SOLDIER RECORDS (2026-12-06, why far bodies vanished). The "delete command" the hook gets is the soldier's 0x24-byte RECORD (made by
 * sub_00038B70 at the spawn from pool 0x3A04F0, ended by sub_000388F0). Every record sits in the list [0x3A0338] (+0xC next, +0x10 prev)
 * counted by [0x3A0334], and the count is held under the level's soldier maximum [0x3A0330] (from commondata.xdd). When a spawn needs room,
 * sub_00037990 ("The maximum number of soldiers in existance has been reached ... Attempting to remove %d soldiers") walks that list and
 * NonVisDestructs the FARTHEST soldiers out of view (message 0x22). Kept bodies stayed in the count, so walking away made the game remove
 * the far bodies, and while bodies filled the count it removed far LIVING soldiers too. Now a kept body's record leaves the list and the
 * count (rec_detach) and goes back in just before its delete really runs (rec_attach), so bodies never count as soldiers in existence.
 * The record pool (75 records) is enlarged by KEEP_MAX (game_rec_pool_n, recomp_0006.c) so the detached records fit. Invariant: every
 * record in s_kept or s_rel is detached. */
static void rec_detach(uint32_t rec)
{
    uint32_t next = MEM32(rec + 0xC), prev = MEM32(rec + 0x10);
    if (prev)
        MEM32(prev + 0xC) = next;
    if (next)
        MEM32(next + 0x10) = prev;
    if (MEM32(0x3A0338) == rec)
        MEM32(0x3A0338) = next;
    MEM32(rec + 0xC) = 0;
    MEM32(rec + 0x10) = 0;
    MEM32(0x3A0334) = MEM32(0x3A0334) - 1;
}
static void rec_attach(uint32_t rec)
{
    uint32_t head = MEM32(0x3A0338);
    MEM32(rec + 0x10) = 0;
    MEM32(rec + 0xC) = head;
    if (head)
        MEM32(head + 0x10) = rec;
    MEM32(0x3A0338) = rec;
    MEM32(0x3A0334) = MEM32(0x3A0334) + 1;
}
/* 75 records + room for every kept body: the pool is sized once (sub_00037460 / sub_00039330 share one arena), so this never changes */
uint32_t game_rec_pool_n(uint32_t n)
{
    return n + KEEP_MAX + 16;
}
/* SOLDIER OBJECT POOL (sub_000E8C10, recomp_0027.c): the manager's pool of 0x2DB0-byte soldier objects holds the level's own count (the level
 * setting at +0xE4, else 45). A kept body keeps its object, so with Keep corpses on the pool ran dry after ~25 bodies and the next spawn got
 * NULL (the Bulge 3 crash). Room for the kept bodies is added here; each object is 11.7 KB, so the extra is capped at 150 (1.7 MB). */
uint32_t game_soldier_pool_n(uint32_t n)
{
    int extra;
    keep_init();
    if (!s_keep_mask && !s_ghost)
        return n;
    extra = s_keep_n < 150 ? s_keep_n : 150;
    fprintf(stderr, "[KEEP] soldier object pool %u + %d for kept bodies\n", (unsigned)n, extra);
    return n + (uint32_t)extra + 8u;
}
/* how many bodies the record pool can hold next to the living soldiers (the level's maximum). Counted from the pool's own use count, so a
 * record lost on a mission restart (keep lists cleared, the body gone with the old world) still counts as taken. */
static int rec_room(void)
{
    int cap = (int)MEM32(0x3A04F0 + 8), used = (int)MEM32(0x3A04F0 + 0xC), mx = (int)MEM32(0x3A0330);
    int living = (int)MEM32(0x3A0334), unborn = mx - living;
    if (cap <= 0 || mx <= 0 || mx > cap || used < 0 || used > cap)
        return 0;
    if (unborn < 0)
        unborn = 0;
    return s_nkept + (cap - used) - unborn - 4;
}
/* a kept body's delete must really run now: it moves to the release list and gets a fresh delayed-list entry (the hook then attaches
 * its record and lets the game delete it). Game thread only (calls the game's scheduler). */
static void keep_release_one(uint32_t rec)
{
    if (s_nrel < KEEP_MAX)
        s_rel[s_nrel++] = rec;
    list_schedule(rec, 1);
}
/* ---- THE GAME'S OBJECT POOLS (POOLS, 2026-12-23) --------------------------------------------------------------------------------------
 * Every pool of game objects is made by sub_000EF360(pool, name, size, count, float) with a count from the level's data. The body of a
 * soldier is one "SkinnedRenderNodes" entry (pool 0x3E8B90, soldier+0xF0): 80 in 1_24 / 1_21 / 1_2 / 1_15, 100 in 1_11 / 1_4 / 1_8 / 1_9.
 * A kept body keeps its entry, so with about 55 bodies beside the living soldiers the pool was empty and every NEW soldier was made without
 * a body: only his gun could be seen (his report 2026-12-23; that run: 58 bodies + 23 soldiers in a level of 80). His helmet and gear use
 * "RigidRenderNodes", his guns "Weapons". Room for the kept bodies is added when the pools are made, and keep_pool_guard gives the oldest
 * bodies back before a pool can run dry, so a living soldier always gets his body whatever the numbers are. */
#define OP_MAX 24
static struct { uint32_t p, name; int peak, full; } s_op[OP_MAX];
static int s_nop;
static uint32_t s_op_soldiers, s_items_peak, s_items_full;
static unsigned s_nobody_n;

static int op_bodies(void)
{
    keep_init();
    if (!s_keep_mask && !s_ghost)
        return 0;
    return (s_keep_n < 150 ? s_keep_n : 150) + 8;               /* as game_soldier_pool_n: more bodies than that never exist */
}
static void op_name(uint32_t p, char *out, int cap)
{
    int i = 0;
    if (p >= 0x10000u && p < 0x400000u)
        for (; i < cap - 1 && MEM8(p + (uint32_t)i); i++)
            out[i] = (char)MEM8(p + (uint32_t)i);
    out[i] = 0;
}
/* gen/recomp_0028.c loc_000EF360: sp -> return address, name, object size, count, float */
void game_objpool_init(uint32_t pool, uint32_t sp)
{
    uint32_t name = MEM32(sp + 4u), n = MEM32(sp + 0xCu);
    int i, add = 0, b = op_bodies();
    if (b && n) {
        if (name == 0x31AE90u)                                  /* SkinnedRenderNodes: one per body */
            add = b + 16;
        else if (name == 0x31AEA4u)                             /* RigidRenderNodes: helmet and gear */
            add = 2 * b;
        else if (name == 0x3075B4u)                             /* Weapons */
            add = b;
    }
    if (add) {
        char t[40];
        op_name(name, t, sizeof t);
        fprintf(stderr, "[POOLS] %s: %u of the level + %d for kept bodies (%u KB more)\n", t, (unsigned)n, add,
                (unsigned)(((MEM32(sp + 8u) + 0x10u) * (uint32_t)add) >> 10));
        MEM32(sp + 0xCu) = n + (uint32_t)add;
    }
    if (name == 0x3155C0u)
        s_op_soldiers = pool;
    for (i = 0; i < s_nop && s_op[i].p != pool; i++) {}
    if (i == s_nop) {
        if (s_nop >= OP_MAX)
            return;
        s_nop++;
    }
    s_op[i].p = pool;
    s_op[i].name = name;
    s_op[i].peak = s_op[i].full = 0;
}
/* gen/recomp_0027.c sub_000E8680: the animated object got no body node */
void game_no_body_node(uint32_t obj)
{
    if (s_nobody_n++ < 40)
        fprintf(stderr, "[POOLS] object %08X made WITHOUT A BODY: SkinnedRenderNodes %u of %u used, bodies kept %d\n", (unsigned)obj,
                (unsigned)MEM32(0x3E8B90u + 8u), (unsigned)MEM32(0x3E8B90u + 4u), s_nkept);
}
/* gen/recomp_0045.c sub_0018D280 (the draw list of a view starts again): n = the entries it held. The list had room for 512 things in one
 * picture, and the bodies are put in last (world, then guns and props, then bodies): now 1280. */
void game_items_peak(uint32_t n)
{
    if (n > s_items_peak)
        s_items_peak = n;
    if (n >= 0x500u)
        s_items_full++;
}
/* once a world tick, game thread */
static void op_tick(void)
{
    static DWORD last;
    DWORD now = GetTickCount();
    int i;
    for (i = 0; i < s_nop; i++) {
        int used = (int)MEM32(s_op[i].p + 8u), cap = (int)MEM32(s_op[i].p + 4u);
        if (used > s_op[i].peak)
            s_op[i].peak = used;
        if (cap > 0 && used >= cap && !s_op[i].full) {
            char t[40];
            s_op[i].full = 1;
            op_name(s_op[i].name, t, sizeof t);
            fprintf(stderr, "[POOLS] %s FULL: %d of %d, bodies kept %d\n", t, used, cap, s_nkept);
        }
    }
    if (now - last > 60000u && s_nop) {
        char line[900];
        int len = 0;
        last = now;
        for (i = 0; i < s_nop && len < (int)sizeof line - 80; i++) {
            char t[40];
            if (s_op[i].peak < 1)
                continue;
            op_name(s_op[i].name, t, sizeof t);
            len += snprintf(line + len, sizeof line - (size_t)len, " | %s %u/%u peak %d", t, (unsigned)MEM32(s_op[i].p + 8u),
                            (unsigned)MEM32(s_op[i].p + 4u), s_op[i].peak);
        }
        if (len)
            fprintf(stderr, "[POOLS] bodies kept %d, draw list peak %u of 1280 (full %u times), made without a body %u%s\n", s_nkept,
                    (unsigned)s_items_peak, (unsigned)s_items_full, s_nobody_n, line);
        s_items_peak = 0;
    }
}
/* a pool the living soldiers need is nearly empty: the oldest body goes (its delete runs a tick later: s_nrel are on their way) */
static void keep_pool_guard(void)
{
    uint32_t pool[3] = { 0x3E8B90u, s_op_soldiers, MEM32(0x3DB614u) };
    int unborn = (int)MEM32(0x3A0330u) - (int)MEM32(0x3A0334u), need, k;
    static unsigned nlog;
    if (unborn < 0) unborn = 0;
    if (unborn > 12) unborn = 12;                                /* no level sends more at once */
    need = unborn + 4;
    for (k = 0; k < 3; k++) {
        int cap, used;
        if (pool[k] < 0x10000u || pool[k] >= 0xFD000000u)
            continue;
        /* the third one is the detail manager: its work array (+0x468 .. +0xAA8) holds 200 requests, one per soldier and body, and is not
         * checked by the game: one more would write over the table behind it */
        cap = k == 2 ? 200 : (int)MEM32(pool[k] + 4u);
        used = (int)MEM32(pool[k] + (k == 2 ? 0x138u : 8u));
        if (cap <= need || used < 0)
            continue;
        while (s_nkept > 0 && cap - used + s_nrel < need) {
            uint32_t old = s_kept[0];
            memmove(s_kept, s_kept + 1, (size_t)(s_nkept - 1) * sizeof s_kept[0]);
            s_nkept--;
            keep_release_one(old);
            if (nlog++ < 20)
                fprintf(stderr, "[POOLS] pool %08X %d of %d used: the oldest body gives its place (bodies %d)\n", (unsigned)pool[k], used, cap, s_nkept);
        }
    }
}
/* once a world tick, game thread (from game_hk_step_gate): "Keep corpses" switched off or its number lowered -> release the oldest */
static void keep_tick(void)
{
    int lim;
    s_keep_release = 0;                         /* (switched off: the mask alone says it; a stale flag must not empty a later setting) */
    op_tick();
    if (!s_nkept)
        return;
    keep_pool_guard();
    lim = (s_keep_mask & 8) ? s_keep_n : 0;
    if (s_nkept <= lim)
        return;
    while (s_nkept > lim) {
        uint32_t old = s_kept[0];
        memmove(s_kept, s_kept + 1, (size_t)(s_nkept - 1) * sizeof s_kept[0]);
        s_nkept--;
        keep_release_one(old);
    }
    fprintf(stderr, "[KEEP] bodies released to %d (setting %s)\n", lim, lim ? "lowered" : "off");
}

int game_spawnerrm_filter(uint32_t sp)
{
    uint32_t a2 = MEM32(sp + 8), brain, soldier;
    int i;
    static unsigned skipped;
    game_spawnerrm_trace(sp);
    fm_spawner_msg(sp);                          /* FREEZE-MON ledger */
    if (a2 < 0x10000u)
        return 0;
    if (game_editor_is_placed(MEM32(a2 + 4) - 0x2760u)) {   /* a map-editor soldier is invisible to the spawner's counts (spawned is restored after each of ours): neither its */
        static unsigned edrop;                                 /* refund (leaves the area / deleted: would make the spawner respawn its own one) nor its kill (killed++) may reach it */
        if (edrop++ < 12)
            fprintf(stderr, "[EDITOR] dropped member message (code %X, reason flag %u) for editor soldier %08X\n", (unsigned)MEM32(a2 + 0xC),
                    (unsigned)(MEM32(a2 + 8) >= 0x10000u ? MEM32(MEM32(a2 + 8) + 0x18) : 0u), (unsigned)(MEM32(a2 + 4) - 0x2760u));
        return 1;
    }
    if (MEM32(a2 + 0xC) == 0x2AE95u && MEM32(a2 + 4) >= 0x10000u) {   /* kill message: this soldier was killed (keep_was_killed) */
        kmsg_add(MEM32(a2 + 4) - 0x2760u);
        return 0;
    }
    if (MEM32(a2 + 0xC) != 0x16FF1u)
        return 0;
    brain = MEM32(a2 + 4);
    soldier = brain - 0x2760u;
    if ((s_keep_mask & 8) && MEM32(a2 + 8) >= 0x10000u && MEM32(MEM32(a2 + 8) + 0x18) == 8u && keep_was_killed(soldier)) {
        static unsigned nk;                     /* refund (reason 8) for a killed soldier whose body is not in the kept list yet: */
        if (nk++ < 60)                          /* his body stays, so he must not come back on return */
            fprintf(stderr, "[KEEPSPAWNER] dropped quota refund for killed soldier %08X (%u so far)\n", (unsigned)soldier, nk);
        return 1;
    }
    if (!s_nkobj)
        return 0;
    for (i = 0; i < s_nkobj; i++)
        if (s_kobj[i] == soldier) {
            if (skipped++ < 60)
                fprintf(stderr, "[KEEPSPAWNER] dropped quota refund for kept body %08X (%u so far)\n", (unsigned)soldier,
                        skipped);
            return 1;
        }
    return 0;
}

int game_keep_corpse_obj(uint32_t cmd)
{
    uint32_t h, vt = 0;
    extern int game_keep_corpses(int bit);
    extern int game_editor_deleting(void);
    if (!MEM32(cmd + 0xC) && !MEM32(cmd + 0x10) && MEM32(0x3A0338) != cmd && cmd_find(s_kept, s_nkept, cmd) < 0 &&
        cmd_find(s_rel, s_nrel, cmd) < 0) {
        static unsigned nlost;                  /* a detached record the keep lists lost (a mission restart cleared them, or its body went by */
        if (nlost++ < 20)                       /* another path): it goes back first, so the game's count-- and unlink stay right */
            fprintf(stderr, "[KEEP] record %08X was out of the soldier list with no keep entry: put back (%u so far)\n", (unsigned)cmd, nlost);
        rec_attach(cmd);
    }
    if (game_editor_deleting())                 /* the map editor removes a soldier on purpose: no body is kept */
        return 0;
    h = MEM32(cmd + 0x18);
    if (h >= 0x10000u && h < 0x90000000u)
        vt = MEM32(h);
    if (vt == 0x317008u && s_ghost) {           /* GHOST MODE: the renderer keeps a copy of the body, the game deletes the soldier now */
        char info[300];
        int made;
        static unsigned nlog;
        info[0] = 0;
        made = nv2a_cg_commit(h, info, sizeof info);
        if (nlog++ < 60)
            fprintf(stderr, "[CGHOST] delete %08X: %s | %s\n", (unsigned)h, made ? "ghost made" : "NO snapshot", info);
        mon_event("DELETE soldier %08X: %s | %s", (unsigned)h, made ? "GHOST MADE" : "no snapshot", info);
        return 0;
    }
    if (vt == 0x317008u && !game_keep_corpses(8))
        hold_before(h);
    {
        static int on = -1;
        static unsigned n;
        if (on < 0) {
            const char *e = getenv("RECOMP_CORPSE_TRACE");
            on = e && *e == '1';
        }
        if (on && n++ < 400)
            fprintf(stderr, "[CORPSE-TRACE] t=%lu delete-command cmd=%08X obj=%08X vtable=%08X\n",
                    (unsigned long)GetTickCount(), (unsigned)cmd, (unsigned)h, (unsigned)vt);
    }
    {
        int i;
        if ((i = cmd_find(s_rel, s_nrel, cmd)) >= 0) {          /* released (cap, row lowered or off): its record goes back, the game deletes it */
            if (cw_on())
                fprintf(stderr, "[CWATCH] release cmd=%08X obj=%08X: cap eviction (kept %d)\n", (unsigned)cmd, (unsigned)h,
                        s_nkept);
            s_rel[i] = s_rel[--s_nrel];
            rec_attach(cmd);
            kobj_del(h);
            return 0;
        }
        if ((i = cmd_find(s_kept, s_nkept, cmd)) >= 0) {
            if (vt == 0x317008u && game_keep_corpses(8)) {      /* the game itself wants a kept body gone again: it stays */
                static unsigned nheld;
                nheld++;
                if (nheld <= 30 || nheld % 50 == 0)
                    fprintf(stderr, "[KEEP] the game tried to delete kept body %08X again: held (%u times so far)\n", (unsigned)h, nheld);
                mon_event("HELD AGAIN kept body %08X", (unsigned)h);
                return 1;
            }
            memmove(s_kept + i, s_kept + i + 1, (size_t)(s_nkept - i - 1) * sizeof s_kept[0]);
            s_nkept--;
            rec_attach(cmd);
            kobj_del(h);
            return 0;
        }
    }
    if (vt != 0x317008u || !game_keep_corpses(8))
        return 0;
    {
        int keep_n = s_keep_n, room;
        {                                                       /* only a KILLED soldier's body stays (see keep_was_killed) */
            static unsigned nkept, nremoved;
            if (!keep_was_killed(h)) {
                nremoved++;
                if (nremoved <= 40 || nremoved % 50 == 0)
                    fprintf(stderr, "[KEEP] not kept: soldier %08X removed by the game without a kill, deleted as normal (removed %u, kept %u so far)\n",
                            (unsigned)h, nremoved, nkept);
                mon_event("NOT KEPT soldier %08X: removed without a kill (d8 %u)", (unsigned)h, (unsigned)MEM32(h + 0xD8u));
                return 0;
            }
            if (!game_lod_is_dead(h))
                game_lod_mark_dead_quiet(h);    /* killed, but deleted before his fade start: still a body, coarse-LOD rules apply */
            nkept++;
            if (nkept <= 40 || nkept % 50 == 0)
                fprintf(stderr, "[KEEP] kept body of killed soldier %08X (kept %u, removed-not-kept %u so far)\n", (unsigned)h, nkept, nremoved);
        }
        room = rec_room();                                      /* the record pool must keep room for the living soldiers */
        if (keep_n > room) {
            static unsigned nlog;
            if (nlog++ < 5)
                fprintf(stderr, "[KEEP] record pool allows %d bodies (pool %u, level maximum %u), setting %d\n", room,
                        (unsigned)MEM32(0x3A04F0 + 8), (unsigned)MEM32(0x3A0330), keep_n);
            keep_n = room;
        }
        if (keep_n <= 0)
            return 0;
        while (s_nkept >= keep_n) {                              /* make room: the oldest body goes */
            uint32_t old = s_kept[0];
            memmove(s_kept, s_kept + 1, (size_t)(s_nkept - 1) * sizeof s_kept[0]);
            s_nkept--;
            keep_release_one(old);
        }
        s_kept[s_nkept++] = cmd;
        kobj_add(h);
        rec_detach(cmd);                                        /* no longer a "soldier in existence": never NonVisDestructed, no living soldier culled for it */
        if (cw_on())
            fprintf(stderr, "[CWATCH] keep cmd=%08X obj=%08X (kept %d of %d) anim pool %u/%u peak %u\n", (unsigned)cmd,
                    (unsigned)h, s_nkept, keep_n, (unsigned)MEM32(0x3A7878 + 0x1C), (unsigned)MEM32(0x3A7878 + 8),
                    (unsigned)MEM32(0x3A7878 + 0x20));
        corpse_watch_add(h, cmd);
        return 1;                                               /* (no delayed-list entry: the body waits with no countdown at all) */
    }
}

int game_keep_corpses(int bit)
{
    keep_init();
    return (s_keep_mask & bit) != 0;
}

/* ---- diagnostic call profile (cmake -DRECOMP_CALL_PROFILE=ON, separate build dir) ----
 * Every direct call of the recompiled game bumps a counter; F10 (while the game window is in front) writes the
 * non-zero counts to profile_<n>.txt ("<va hex> <count>"), the file number rising per press. Two snapshots around
 * an event (a corpse vanishing, a bullet hitting flesh instead of a wall) diff to the functions that event ran:
 * tools_dbg/profdiff.py. Without the define the poll is empty. */
#ifdef RECOMP_CALL_PROFILE
static uint32_t s_prof[0x300000], s_pfirst[0x300000], s_plast[0x300000];
static volatile uint32_t s_pframe = 1;      /* draw frames so far (game_prof_poll) */
/* DT-HUNT (RECOMP_DT_HUNT=1, profile build only): find the functions that receive the frame's dt as a float argument
 * (stack args 0..2 of a direct call). Matches dt in 59.94 Hz frames ([0x373268]) and in seconds (x [0x3727C8]) to 0.1 %.
 * Logs each (function, arg) once: [DTHUNT] va arg kind. Used to find the Havok world step for the corpse-fling bug. */
static void dt_hunt(uint32_t va)
{
    static int on = -1, nlog;
    static uint8_t seen[0x300000 / 8][3];
    uint32_t k;
    float dtf, dts;
    if (on < 0) {
        const char *e = getenv("RECOMP_DT_HUNT");
        on = e && *e && *e != '0';
    }
    if (!on || nlog >= 400 || va >= 0x300000)
        return;
    dtf = MEMF(0x373268);
    dts = dtf * MEMF(0x3727C8);
    if (!(dtf > 0.05f && dtf < 3.0f))
        return;
    for (k = 0; k < 3; k++) {
        float a = MEMF(g_esp + 4 + 4 * k);
        int kind = 0;
        if (a != a)
            continue;
        if (a > dtf * 0.999f && a < dtf * 1.001f)
            kind = 1;
        else if (a > dts * 0.999f && a < dts * 1.001f)
            kind = 2;
        if (kind && !(seen[va >> 3][k] & (1u << (va & 7)))) {
            seen[va >> 3][k] |= (uint8_t)(1u << (va & 7));
            nlog++;
            fprintf(stderr, "[DTHUNT] va %06X arg%u %s %.6f frame %u\n", (unsigned)va, (unsigned)k, kind == 1 ? "frames" : "seconds",
                    (double)a, (unsigned)g_game_frames);
        }
    }
}
void recomp_call_profile_hit(uint32_t va)
{
    dt_hunt(va);
    if (va < sizeof s_prof / sizeof s_prof[0]) {
        if (!s_prof[va]++)
            s_pfirst[va] = s_pframe;
        s_plast[va] = s_pframe;
    }
}
void game_prof_poll(void)
{
    static int down;
    static unsigned n;
    int k = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    s_pframe++;
    if (k && !down) {
        char name[64];
        FILE *fp;
        uint32_t i;
        snprintf(name, sizeof name, "profile_%u.txt", n);
        fp = fopen(name, "w");
        if (fp) {
            fprintf(fp, "# frame %u\n", s_pframe);
            for (i = 0; i < sizeof s_prof / sizeof s_prof[0]; i++)
                if (s_prof[i])
                    fprintf(fp, "%X %u %u %u\n", i, s_prof[i], s_pfirst[i], s_plast[i]);
            fclose(fp);
        }
        fprintf(stderr, "[PROFILE] snapshot %u written (%s) at frame %u\n", n, name, s_pframe);
        n++;
    }
    down = k;
}
#else
void game_prof_poll(void) {}
#endif

/* TEST AID: RECOMP_EMITTER_STRESS=<n> makes the game itself create the problem. About four times a second it asks
 * the game's own emitter registration (sub_001B0B00, the same call the game uses) for n copies of a live emitter,
 * then clears the copies' sound object / playing / finished fields so they are idle and backend-less, exactly the
 * kind the pool fills with when the bug shows. The pool therefore grows by about 4*n a second until emitter_reap
 * (RECOMP_EMITTER_REAP_AT, default 500) starts freeing it. Registering a copy stops the emitter it was copied
 * from, so sounds are audibly disturbed while this is on. Every 4 s: [SOUNDFIX-STRESS] pool size and peak. */
static void emitter_stress(uint32_t obj, uint32_t n_now)
{
    static int per = -1, real, repro_kind;
    static unsigned calls, peak, target = 230, delay_s = 60;
    static uint64_t t_first;
    static uint32_t old[2048];
    uint32_t head = obj + 0x200, node, n = 0, src = 0, idle = 0, k, j;

    if (per < 0) {
        /* RECOMP_SOUND_REPRO=<n> (play_soundrepro.bat): the same, but the copies KEEP their backend object (their own sound
         * object, as the real burst when a level part streams in), stay un-finished, and it starts RECOMP_SOUND_REPRO_DELAY
         * seconds (default 60) after the first call and stops adding once the pool holds RECOMP_SOUND_REPRO_TARGET (230). */
        const char *e = getenv("RECOMP_EMITTER_STRESS"), *r = getenv("RECOMP_SOUND_REPRO"),
                   *d = getenv("RECOMP_SOUND_REPRO_DELAY"), *t = getenv("RECOMP_SOUND_REPRO_TARGET");
        per = e ? atoi(e) : 0;
        if (r && atoi(r) > 0) {
            per = atoi(r);
            real = 1;
        }
        if (getenv("RECOMP_SOUND_REPRO_KIND") && *getenv("RECOMP_SOUND_REPRO_KIND") == '3')
            repro_kind = 1;                         /* clone the stand-in (class 0x302BAC) emitters, the kind the real leak is made of */
        if (d)
            delay_s = (unsigned)atoi(d);
        if (t && atoi(t) > 20)
            target = (unsigned)atoi(t);
    }
    if (per <= 0)
        return;
    if (n_now > peak)
        peak = n_now;
    if (!(++calls & 15u))
        fprintf(stderr, "[SOUNDFIX-STRESS] %spool %u, peak %u\n", real ? "REPRO " : "", n_now, peak);
    if (real) {
        uint64_t now = GetTickCount64();
        if (!t_first && n_now >= 3)                 /* the clock starts when the first sounds of a level exist */
            t_first = now;
        if (!t_first || now - t_first < (uint64_t)delay_s * 1000u || n_now >= target)
            return;
    }
    for (node = MEM32(obj + 0x204); node && node != head && n < 2048; node = MEM32(node + 4)) {
        uint32_t em = MEM32(node + 8);
        old[n++] = em;
        if (real) {                                 /* a live emitter that has a backend object (not a position marker) */
            uint32_t bk = em ? MEM32(em + 0x48) : 0;
            if (!src && em && !MEM8(em + 0x44) && bk && ((MEM32(bk) == 0x302BACu) == (repro_kind == 1)))
                src = em;
            continue;
        }
        if (!idle && em && !MEM8(em + 0x44) && !MEM8(em + 0xC0) && !MEM32(em + 0x48))
            idle = em;
        if (!src && em && !MEM8(em + 0x44))
            src = em;
    }
    if (idle)                                       /* copy an idle one: stopping it harms no real sound */
        src = idle;
    if (!src || n + (uint32_t)per + 12 >= 1000)
        return;
    {
        uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi,
                 s_ebp = g_ebp, s_esp = esp;
        for (k = 0; k < (uint32_t)per; k++) {
            g_ecx = obj;
            PUSH32(esp, src);
            PUSH32(esp, 0x001AD630u);
            RECOMP_ABI_CALL(0x001B0B00u, sub_001B0B00);
        }
        g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
        g_ebp = s_ebp; esp = s_esp;
    }
    for (node = MEM32(obj + 0x204); node && node != head; node = MEM32(node + 4)) {
        uint32_t em = MEM32(node + 8), seen = 0;
        for (j = 0; j < n && !seen; j++)
            seen = old[j] == em;
        if (!seen && em) {
            if (real) {                             /* keep the backend object: only undo the stop the registration did */
                MEM8(em + 0x44) = 0;
                continue;
            }
            MEM32(em + 0x48) = 0;
            MEM8(em + 0xC0) = 0;
            MEM8(em + 0x44) = 0;
        }
    }
}

/* The sound emitter pool (was 150 + the manager's own, now 1000; [0x524300]; list at +0x200, node +4 next, +8 emitter) fills
 * up some minutes into a level and then stays full: the game goes on creating emitters (every shot, every line
 * of dialogue) that never get a sound object (+0x48 == 0) and never finish, so nothing new can play and the
 * weapon and the dialogue go silent. The game's own cleanup (sub_001B1220, run by this update) destroys an
 * emitter whose byte +0x44 is 1. REAP: when the list is nearly full, the oldest emitters that are not playing
 * (+0xC0 == 0) and have no sound object are marked finished, so there is always room. Found and tried live
 * with tools_dbg/emit_free.py (2026-10-29). RECOMP_EMITTER_REAP=0 switches it off; RECOMP_EMITTER_REAP_AT=<n>
 * (default 500 of the 1000: the game's own 150 pool is raised to 1000 in the generated sub_001B0AD0 / sub_001B0B00 / sub_001AD4D0, see EMITTER-CAP) is the list length that starts it, and it frees down to 3/4 of that. */
static int hist_force;

/* [EMHIST]: what the emitters of the pool look like, grouped by the fields that decide their fate. The game's per-emitter
 * update (sub_001ADA50) marks an emitter finished (+0x44 = 1) only when the backend object says "not playing" (vtable +0x10) AND
 * "nothing pending" (vtable +0x14) AND the byte at +8 is non-zero. Printed on [MARK] and, up to 6 times, when 100 or more
 * emitters hold a sound object. One line per group (count, +8, +0x44, +0x78, voice present, +0xC0, class of the emitter
 * and of its backend object, backend byte +4), then the raw words of one sample emitter and its backend object for the
 * two biggest groups. */
static void emitter_hist(uint32_t obj)
{
    enum { MAXG = 24 };
    struct G { uint32_t key[9]; uint32_t cnt, sample; } g[MAXG];
    uint32_t ng = 0, node, head = obj + 0x200, i, j, tot = 0;
    int guard = 0;
    extern int game_emupd_last(uint32_t em);

    memset(g, 0, sizeof g);
    for (node = MEM32(obj + 0x204); node && node != head && guard++ < 2000; node = MEM32(node + 4)) {
        uint32_t em = MEM32(node + 8), bk, k[9];
        if (!em)
            continue;
        bk = MEM32(em + 0x48);
        k[0] = MEM8(em + 8);
        k[1] = MEM8(em + 0x44);
        k[2] = MEM8(em + 0x78);
        k[3] = MEM32(em + 0xBC) != 0xFFFFFFFFu;
        k[4] = MEM8(em + 0xC0);
        k[5] = MEM32(em);
        k[6] = bk ? MEM32(bk) : 0;
        k[7] = bk ? MEM8(bk + 4) : 0xFFu;
        k[8] = (uint32_t)game_emupd_last(em);       /* last verdict of the game's update: 1 busy, 2 pending, 3 kept, 4 finished, 5 no backend, -1 never */
        tot++;
        for (i = 0; i < ng && memcmp(g[i].key, k, sizeof k); i++)
            ;
        if (i == ng) {
            if (ng == MAXG)
                continue;
            memcpy(g[ng].key, k, sizeof k);
            g[ng].sample = em;
            ng++;
        }
        g[i].cnt++;
    }
    for (i = 0; i < ng; i++)                        /* biggest first */
        for (j = i + 1; j < ng; j++)
            if (g[j].cnt > g[i].cnt) {
                struct G t = g[i];
                g[i] = g[j];
                g[j] = t;
            }
    fprintf(stderr, "[EMHIST] t=%u %u emitters in %u groups\n", (unsigned)(GetTickCount64() / 1000), tot, ng);
    for (i = 0; i < ng && i < 12; i++)
        fprintf(stderr, "[EMHIST]  x%u: verdict=%d(1 busy,2 pending,3 kept,4 finished,5 no-backend) +8=%u fin=%u f78=%02X voice=%u c0=%u emitter-class=%08X backend-class=%08X backend+4=%02X\n",
                g[i].cnt, (int)g[i].key[8], g[i].key[0], g[i].key[1], g[i].key[2], g[i].key[3], g[i].key[4], g[i].key[5], g[i].key[6], g[i].key[7]);
    for (i = 0; i < ng && i < 2; i++) {
        uint32_t em = g[i].sample, bk = MEM32(em + 0x48), w;
        fprintf(stderr, "[EMHIST]  sample of group %u, emitter %08X:", i, em);
        for (w = 0; w < 0xD0; w += 4)
            fprintf(stderr, "%s%08X", (w & 0x1F) ? " " : "\n[EMHIST]   ", MEM32(em + w));
        if (bk) {
            fprintf(stderr, "\n[EMHIST]  backend object %08X:", bk);
            for (w = 0; w < 0x60; w += 4)
                fprintf(stderr, "%s%08X", (w & 0x1F) ? " " : "\n[EMHIST]   ", MEM32(bk + w));
        }
        fprintf(stderr, "\n");
    }
}

static void emitter_reap(void)
{
    static int on = -1, at = 500, aggr;
    static unsigned calls, ticks;
    static int mdown;
    static unsigned nmark;
    static int rescue_on = 1, rescue_at = 125, rescue_to = 95, rescue_hard = 140;
    static unsigned rescues;
    uint32_t obj, head, node, n = 0, freed = 0;

    if (on < 0) {
        const char *e = getenv("RECOMP_EMITTER_REAP"), *a = getenv("RECOMP_EMITTER_REAP_AT"),
                   *g = getenv("RECOMP_EMITTER_REAP_AGGR"), *r = getenv("RECOMP_SOUND_RESCUE"),
                   *ra = getenv("RECOMP_SOUND_RESCUE_AT"), *rt = getenv("RECOMP_SOUND_RESCUE_TO");
        on = !(e && *e == '0');
        if (a && atoi(a) > 20)
            at = atoi(a);
        aggr = g && *g == '1';
        rescue_on = !(r && *r == '0');
        if (ra && atoi(ra) > 30)
            rescue_at = atoi(ra);
        if (rt && atoi(rt) > 10)
            rescue_to = atoi(rt);
    }
    {
        /* [MARK]: Pause/Break or End pressed when the sound is heard to break. It prints a line with the time and makes the
         * next pass print the emitter log (SOUNDLOG), so the log shows the state at that very moment. */
        int k = game_dev_keys() && ((GetAsyncKeyState(VK_PAUSE) | GetAsyncKeyState(VK_END)) & 0x8000) != 0;
        if (k && !mdown) {
            fprintf(stderr, "[MARK] t=%u #%u: sound break marked by the player\n", (unsigned)(GetTickCount64() / 1000), ++nmark);
            calls = 15u;
            ticks = 19u;
            hist_force = 1;
        }
        mdown = k;
    }
    if (!on || (++calls & 15u))                     /* about four times a second */
        return;
    obj = MEM32(0x524300);
    if (!obj)
        return;
    head = obj + 0x200;
    for (node = MEM32(obj + 0x204); node && node != head && n < 2000; node = MEM32(node + 4))
        n++;
    emitter_stress(obj, n);
    {
        /* [SOUNDLOG] every ~5 s: the emitter pool next to the kept bodies */
        if ((++ticks % 20u) == 0) {
            uint32_t nb = 0, np = 0, nf = 0;
            int guard = 0;
            extern int game_lod_dead_count(void);
            for (node = MEM32(obj + 0x204); node && node != head && guard++ < 2000; node = MEM32(node + 4)) {
                uint32_t em = MEM32(node + 8);
                if (!em)
                    continue;
                if (MEM32(em + 0x48))
                    nb++;
                if (MEM8(em + 0xC0))
                    np++;
                if (MEM8(em + 0x44))
                    nf++;
            }
            fprintf(stderr, "[SOUNDLOG] t=%u emitters %u (with sound object %u, playing %u, finished-flag %u); kept bodies %d, dead set %d\n",
                    (unsigned)(GetTickCount64() / 1000), n, nb, np, nf, s_nkept, game_lod_dead_count());
            {
                static unsigned auto_hist;
                if (hist_force || (nb >= 100 && auto_hist++ < 6u)) {
                    emitter_hist(obj);
                    hist_force = 0;
                }
            }
        }
    }
    if (rescue_on && (int)n >= rescue_at) {
        /* SOUND RESCUE (2026-10-30, blind safety net): in the sessions where the sound broke, the emitter pool jumped from ~15 to
         * 96-193 within seconds (a streamed level part creating ~80 at once) and never drained, while healthy play peaks at
         * ~66. When it reaches RECOMP_SOUND_RESCUE_AT (125) the oldest emitters are stopped the game's own way (+0x44 = 1, the
         * byte its own stop call sets; its cleanup then destroys them and frees their sound objects) until RECOMP_SOUND_RESCUE_TO
         * (95) are left. The newest 40 and the class 0x302BAC position markers are left alone. RECOMP_SOUND_RESCUE=0 switches it
         * off (the repro launcher does). [RESCUE] line each time. */
        /* Pass 1 takes only emitters that are doing nothing audible: no voice under them (+0xBC == -1) and not playing
         * (+0xC0 == 0). Pass 2 (an emitter that is playing or has a voice) only when the pool is at RECOMP_SOUND_RESCUE_HARD
         * (140), i.e. right under the ~150 sound-object ceiling, so ambient loops and other live sounds are not cut needlessly. */
        int want = (int)n - rescue_to, pass;
        uint32_t rf = 0, rf_idle = 0, rf_far = 0;
        {   /* Distance pass (2026-10-30): the leaked stand-ins (class 0x302BAC, fixed position at +8..+0x10, no voice) of the level
             * parts the player already left are the farthest from the camera ([0x3E8D08] + 0x90), the ones still around him the
             * nearest, so stop the FARTHEST first (only those beyond RECOMP_SOUND_RESCUE_FAR, default 40 units) and leave the
             * ambient/dialogue stand-ins near the player alone. The oldest-first passes below take whatever is still needed. */
            static float far_min = -1.0f;
            uint32_t cam = lan_local_actor(MEM32(0x3E8D08));
            if (far_min < 0.0f) {
                const char *e = getenv("RECOMP_SOUND_RESCUE_FAR");
                far_min = (e && atof(e) > 0.0) ? (float)atof(e) : 40.0f;
            }
            if (((cam >= 0x10000u && cam < 0x00800000u) || (cam >= 0x80010000u && cam < 0x83FF0000u))) {
                static uint32_t cand[1024];
                static float cdist[1024];
                static int dlog = 0;
                uint32_t nc = 0, i, j, idx = 0;
                float cx = MEMF(cam + 0x90), cy = MEMF(cam + 0x94), cz = MEMF(cam + 0x98);
                for (node = MEM32(obj + 0x204); node && node != head && nc < 1024; node = MEM32(node + 4)) {
                    uint32_t em = MEM32(node + 8), bk;
                    if (idx++ + 40u >= n)
                        break;
                    if (!em || MEM8(em + 0x44) || MEM32(em + 0xBC) != 0xFFFFFFFFu)
                        continue;
                    bk = MEM32(em + 0x48);
                    if (bk && MEM32(bk) == 0x302BACu) {
                        float dx = MEMF(bk + 8) - cx, dy = MEMF(bk + 0xC) - cy, dz = MEMF(bk + 0x10) - cz;
                        float d = sqrtf(dx * dx + dy * dy + dz * dz);
                        if (d == d && d > far_min) {          /* d == d: not NaN */
                            cand[nc] = em;
                            cdist[nc++] = d;
                        }
                    }
                }
                for (i = 1; i < nc; i++) {                     /* insertion sort, farthest first */
                    uint32_t ce = cand[i]; float cd = cdist[i];
                    for (j = i; j > 0 && cdist[j - 1] < cd; j--) {
                        cand[j] = cand[j - 1];
                        cdist[j] = cdist[j - 1];
                    }
                    cand[j] = ce;
                    cdist[j] = cd;
                }
                for (i = 0; i < nc && rf < (uint32_t)want; i++) {
                    if (dlog < 20) {
                        dlog++;
                        fprintf(stderr, "[RESCUE-DIST] stand-in %08X is %.1f units from the camera (far limit %.0f)\n", cand[i],
                                (double)cdist[i], (double)far_min);
                    }
                    MEM8(cand[i] + 0x44) = 1;
                    rf++;
                    rf_idle++;
                    rf_far++;
                }
            }
        }
        for (pass = 0; pass < 2 && rf < (uint32_t)want; pass++) {
            uint32_t idx = 0;
            if (pass == 1 && (int)n < rescue_hard)
                break;
            for (node = MEM32(obj + 0x204); node && node != head && rf < (uint32_t)want; node = MEM32(node + 4)) {
                uint32_t em = MEM32(node + 8);
                if (idx++ + 40u >= n)
                    break;
                if (!em || MEM8(em + 0x44))
                    continue;
                /* 2026-10-30 (live [EMHIST]): the emitters that fill the pool are class 0x302BAC ones (a stand-in sound object that
                 * never makes a sound: vtable +0x10 -> 0, +0x14 -> 1, so the game's update never finishes them), 112-140 of them,
                 * no voice, not playing. They must NOT be left out here: they ARE the leak. */
                if (pass == 0) {
                    uint32_t bk = MEM32(em + 0x48);
                    int standin = bk && MEM32(bk) == 0x302BACu;   /* a started stand-in (byte +4 = 1, so +0xC0 = 1) still makes no sound */
                    if (MEM32(em + 0xBC) != 0xFFFFFFFFu || (MEM8(em + 0xC0) && !standin))
                        continue;
                }
                {   /* ROOT-CAUSE EVIDENCE (2026-10-30): state of the EA stream slot under a stuck emitter before it is stopped, so the
                     * log alone says why its handle never expires (slot in-use byte, length/pos words, DS buffer play flags). */
                    static int slotlog = 0;
                    if (slotlog < 30 && MEM32(0x523BF4) && MEM32(em + 0x8C) != 0xFFFFFFF4u) {
                        uint32_t h = MEM32(em + 0x8C), tbl = MEM32(0x523BF4), idx = h & 0xFFu, sl = tbl + idx * 0x90u;
                        uint32_t pool = MEM32(0x5239B0), dsb = pool ? MEM32(pool + idx * 0x24u + 0x18u) : 0;
                        slotlog++;
                        fprintf(stderr, "[RESCUE-SLOT] em=%08X bk=%08X h=%08X slot=%u id=%08X inuse=%02X +14=%u +18=%d +20=%u +22=%02X +25=%02X +6E=%u +8E=%u | dsb=%08X flags12=%04X c0=%u v=%d\n",
                                em, MEM32(em + 0x48), h, idx, MEM32(sl), MEM8(sl + 0x6D), MEM32(sl + 0x14), (int)MEM32(sl + 0x18),
                                MEM16(sl + 0x20), MEM8(sl + 0x22), MEM8(sl + 0x25), MEM16(sl + 0x6E), MEM16(sl + 0x8E),
                                dsb, dsb ? MEM16(dsb + 0x12) : 0, MEM8(em + 0xC0), (int)MEM32(em + 0xBC));
                    }
                }
                MEM8(em + 0x44) = 1;
                rf++;
                if (pass == 0)
                    rf_idle++;
            }
        }
        if (rf) {
            rescues++;
            fprintf(stderr, "[RESCUE] t=%u #%u: emitter pool had %u, stopped %u old emitters (%u idle, %u live, %u of them far from the player)\n",
                    (unsigned)(GetTickCount64() / 1000), rescues, n, rf, rf_idle, rf - rf_idle, rf_far);
        }
    }
    if ((int)n < at)
        return;
    {
        /* 2026-10-30: the game's sound goes bad at ~150-190 emitters (garbled, every new sound cut after a millisecond,
         * APU lists empty) although the pool cap is 1000, so the reaper starts at 110 and also takes emitters WITH a
         * sound object, as long as they are idle (+0xC0 == 0, no voice: +0xBC == -1) and old: the newest 30 are left
         * alone (a sound that is just starting has no voice yet), and the class 0x302BAC positional markers are kept. */
        int want = (int)n - at * 3 / 4;
        uint32_t idx = 0;
        for (node = MEM32(obj + 0x204); node && node != head && freed < (uint32_t)want; node = MEM32(node + 4)) {
            uint32_t em = MEM32(node + 8), bk;
            if (idx++ + 30u >= n)
                break;
            if (!em || MEM8(em + 0x44) || MEM8(em + 0xC0) || MEM32(em + 0xBC) != 0xFFFFFFFFu)
                continue;
            bk = MEM32(em + 0x48);
            if (bk && !aggr)                        /* the 10-29 safe rule: only emitters with no sound object at all */
                continue;
            if (bk && MEM32(bk) == 0x302BACu)
                continue;
            MEM8(em + 0x44) = 1;
            freed++;
        }
    }
    if (freed) {
        static unsigned logged;
        if (logged++ < 40 || (logged & 255u) == 0)
            fprintf(stderr, "[SOUNDFIX] emitter pool had %u, marked %u idle emitters finished\n", n, freed);
    }
}

void game_patch_001AD630(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    double _fca = 0.0, _fcb = 0.0;
    (void)_fca; (void)_fcb;
    #define fp_push(v) do { double _fp_value = (v); \
        g_fp_top = (g_fp_top + 7u) & 7u; \
        g_fp_stack[g_fp_top] = _fp_value; } while (0)
    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)
    #define fp_top() g_fp_stack[g_fp_top]
    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]
    #define fp_st1() fp_st(1)

    /* PATCH (RECOMP_FPS): at most once per 60 Hz frame. The frame time
     * (the float argument, in 59.94 Hz frames) of the calls skipped is
     * added to the next one, which is then what a 60 fps frame hands it. */
    static int every = -1;                /* RECOMP_SOUND_EVERY_FRAME=1: off */
    if (every < 0) {
        const char *e = getenv("RECOMP_SOUND_EVERY_FRAME");
        every = e && *e == '1';
    }
    if (patch_fps() && !every) {
        static float acc;
        acc += MEMF(esp + 4);
        if (acc < 0.99f) {
            esp += 8; return; /* ret 4, skipped */
        }
        MEMF(esp + 4) = acc;
        acc = 0.0f;
    }
    emitter_reap();
loc_001AD630: ;
    PUSH32(esp, esi);
    esi = ecx;
    SET_LO8(eax, MEM8(esi + 0x10332));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_001AD6E4; /* jne: not equal / not zero */

loc_001AD641: ;
    xmm0 = XMM_SCALAR(MEMF(esi + 0x100C8)); /* movss */
    _fca = xmm0.f[0]; _fcb = MEMF(esi + 0x100D0); /* comiss */
    if ((_fca < _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_001AD667; /* jb: below (unsigned <) (xmm0.f[0] vs MEMF(esi + 0x100D0)) */

loc_001AD652: ;
    eax = MEM32(esi + 0x100C0);
    MEM32(esi + 0x100BC) = eax;
    MEM8(esi + 0x100CC) = 0;
    goto loc_001AD6A0;

loc_001AD667: ;
    xmm0 = XMM_SCALAR(MEMF(esp + 8)); /* movss */
    xmm1 = XMM_SCALAR(MEMF(esi + 0x100C4)); /* movss */
    xmm1.f[0] = xmm1.f[0] * xmm0.f[0]; /* mulss */
    xmm1.f[0] = xmm1.f[0] + MEMF(esi + 0x100BC); /* addss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x100C8); /* addss */
    MEMF(esi + 0x100BC) = xmm1.f[0]; /* movss */
    MEMF(esi + 0x100C8) = xmm0.f[0]; /* movss */
    MEM8(esi + 0x100CC) = 1;

loc_001AD6A0: ;
    PUSH32(esp, 0x001AD6A5u); RECOMP_ABI_CALL(0x001950E3u, sub_001950E3); /* call 0x001950E3 */

loc_001AD6A5: ;
    ecx = esi;
    PUSH32(esp, 0x001AD6ACu); RECOMP_ABI_CALL(0x001AD2E0u, sub_001AD2E0); /* call 0x001AD2E0 */

loc_001AD6AC: ;
    ecx = MEM32(esp + 8);
    PUSH32(esp, ecx);
    ecx = MEM32(0x524300);
    PUSH32(esp, 0x001AD6BCu); RECOMP_ABI_CALL(0x001B1460u, sub_001B1460); /* call 0x001B1460 */

loc_001AD6BC: ;
    PUSH32(esp, 0x001AD6C1u); RECOMP_ABI_CALL(0x001950F1u, sub_001950F1); /* call 0x001950F1 */

loc_001AD6C1: ;
    eax = MEM32(esi + 0x1032C);
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFF : 0; /* cdq */
    ecx = 0x14;
    { int64_t _dividend = ((int64_t)(int32_t)edx << 32) | eax;
      eax = (uint32_t)((int32_t)(_dividend / (int32_t)ecx));
      edx = (uint32_t)((int32_t)(_dividend % (int32_t)ecx)); }
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp edx, 0 (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_001AD6DE; /* jne: not equal / not zero */

loc_001AD6D3: ;
    PUSH32(esp, 0x001AD6D8u); RECOMP_ABI_CALL(0x002B0661u, sub_002B0661); /* call 0x002B0661 */

loc_001AD6D8: ;
    MEMF(esi + 0x10328) = (float)fp_top(); fp_pop(); /* fstp */

loc_001AD6DE: ;
    MEM32(esi + 0x1032C) = MEM32(esi + 0x1032C) + 1;
    _fa = (uint32_t)(MEM32(esi + 0x1032C)) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fb = (_fa == 0x80000000u); /* inc result/SF/OF; CF unchanged */

loc_001AD6E4: ;
    POP32(esp, esi);
    esp += 8; return; /* ret 4 */

    #undef fp_push
    #undef fp_pop
    #undef fp_top
    #undef fp_st
    #undef fp_st1
}

/* ---- native mouse aim ----------------------------------------------------
 *
 * The look update, sub_00114D20 (thiscall on the character; the stick's x
 * and y as floats), shapes the right stick through response curves, aim
 * slow-downs and ramps, then steps the view: sub_001149E0 adds
 *   arg * this->turn_speed (+0x1C8) * (1/59.94)
 * to the yaw at +0x110 (radians, wrapped at 2 pi, larger = further left)
 * and rebuilds the orientation from it; sub_00114B60 does the same for the
 * pitch, with the weapon's kick and recovery on top. Both are called from
 * there alone.
 *
 * PATCH: the mouse goes into those two arguments as the exact angle it
 * moved (mkb_native_aim_take, input/mkb_input.c): no curve, no ramp, no
 * cap, at any frame rate -- the yaw step takes the mouse since the last
 * frame and leaves the pitch part for the pitch step of the same character.
 * Off unless RECOMP_MKB is on and the game has the foreground; while it is
 * taking the mouse, the mouse no longer drives the emulated stick. */
int mkb_native_aim_take(float *yaw, float *pitch);
extern float game_zoom_scale(void);   /* recomp_manual.c: 1, or the scope zoom factor while zoomed (SCOPE ZOOM) */
void game_sway_take(float *dyaw, float *dpitch);   /* game_sfx.c: change of the low-health scope wave since the last call */
void game_hirecoil_take(float mdyaw, float mdpitch, float *dyaw, float *dpitch);   /* high_recoil.c: per-bullet climb of the aim */
void game_mount_root(void);                                                       /* high_recoil.c: a mounted gun roots the body (the move sticks are zeroed) */

int  game_freecam_active(void);       /* recomp_manual.c: FREECAM is flying */
void game_freecam_mouse(float dyaw, float dpitch);
static float    s_aim_pitch;        /* taken with the yaw, for the pitch step */
static uint32_t s_aim_this;         /* the character it was taken for */

/* Which characters run the look update, and how often (RECOMP_AIM_LOG=1). */
static void aim_log(uint32_t self)
{
    static int on = -1;
    static uint32_t who[8];
    static unsigned calls[8], n, total;
    static DWORD last;
    unsigned i;
    if (on < 0) { const char *e = getenv("RECOMP_AIM_LOG"); on = e && *e == '1'; }
    if (!on) return;
    for (i = 0; i < n && who[i] != self; i++) {}
    if (i == n && n < 8) who[n++] = self;
    if (i < 8) calls[i]++;
    total++;
    if (GetTickCount() - last > 5000) {
        last = GetTickCount();
        fprintf(stderr, "[AIM] %u look updates:", total);
        for (i = 0; i < n; i++) fprintf(stderr, " %08X x%u", who[i], calls[i]);
        fprintf(stderr, "\n");
    }
}

/* The character the local player controls: the look update runs for it
 * alone (RECOMP_AIM_LOG showed one object), so the yaw step records it. */
static uint32_t s_player;
uint32_t game_pan_player(void) { return s_player; }   /* for the PAN TRACE (recomp_manual.c) */

/* Split-screen: more than one character runs the look update. The mouse belongs to player 1 alone. Characters seen in the
 * last second are tracked; player 1 is the highest address among them. With one character
 * (single player) that one is player 1. */
static uint32_t s_look_who[4];
static DWORD    s_look_t[4];
static uint32_t s_p1;

static int look_is_p1(uint32_t self)
{
    /* Pointer order is unrelated to the selected online controller.
     * Keep first-person movement, breathing and weapon helpers together. */
    if (netplay_active && g_lan_listener)
        return self == lan_local_actor(0);
    DWORD now = GetTickCount();
    unsigned i, free_slot = 4;
    uint32_t low = 0;
    for (i = 0; i < 4; i++) {
        if (s_look_who[i] == self) { s_look_t[i] = now; break; }
        if (free_slot == 4 && (!s_look_who[i] || now - s_look_t[i] > 1000)) free_slot = i;
    }
    if (i == 4 && free_slot < 4) { s_look_who[free_slot] = self; s_look_t[free_slot] = now; }
    for (i = 0; i < 4; i++)
        if (s_look_who[i] && now - s_look_t[i] <= 1000 && (!low || s_look_who[i] > low))
            low = s_look_who[i];
    if (low != s_p1) {
        s_p1 = low;
        fprintf(stderr, "[AIM] player 1 character is now %08X\n", s_p1);
    }
    return self == s_p1;
}

/* AIM ASSIST off: sub_00115B90 (recomp_0032.c, marked AIM-ASSIST) eases a character's yaw (+0x110) and pitch (+0x108) toward a target
 * object kept at +0x190 - the slow, light pull of the crosshair toward a nearby enemy (RECOMP_YAWWATCH showed it writing the player's
 * yaw with tiny steps between the mouse steps). The gen code asks here per call; true = leave the angles alone. Only for characters that
 * run the look update (the people playing), so the AI keeps turning toward its targets. */
int game_aimassist_get(void);
int game_aim_pull_blocked(uint32_t chr)
{
    DWORD now;
    unsigned i;
    static int shown;
    if (game_aimassist_get())
        return 0;
    now = GetTickCount();
    for (i = 0; i < 4; i++)
        if (s_look_who[i] == chr && now - s_look_t[i] <= 1000) {
            if (shown < 6) {
                shown++;
                fprintf(stderr, "[AIMASSIST] pull blocked on %08X (target %08X)\n", chr, MEM32(chr + 0x190));
            }
            return 1;
        }
    return 0;
}

/* AIM ASSIST Strong: the easing rates of sub_00115B90 are multiplied for the people playing (1 = the game's own). */
float game_aim_pull_boost(uint32_t chr)
{
    DWORD now;
    unsigned i;
    if (game_aimassist_get() < 2)
        return 1.0f;
    now = GetTickCount();
    for (i = 0; i < 4; i++)
        if (s_look_who[i] == chr && now - s_look_t[i] <= 1000)
            return (float)(game_aimassist_get() + 1);   /* state 2 = x3 ... state 9 = x10 */
    return 1.0f;
}

static void aim_inject_yaw(void)
{
    float dyaw, dpitch, k;
    if (netplay_active) {
        extern void netplay_track(volatile float *, volatile float *, volatile float *);
        extern void netplay_stats(volatile float *, volatile float *, volatile uint32_t *, uint32_t);
        netplay_track(&MEMF(ecx + 0x90), &MEMF(ecx + 0x108), &MEMF(ecx + 0x110));
        uint32_t sol = MEM32(ecx + 0x1CC);
        uint32_t gun = sol >= 0x80000000u && sol < 0x83ffe000u ? MEM32(sol + 0x1128) : 0;
        int armed = gun >= 0x80000000u && gun < 0x83fffe00u;
        /* sub_001890F0 copies the definition hash from row+0x18.
         * The vtable is identical for different weapon types. */
        netplay_stats(&MEMF(ecx + 0x3B0), &MEMF(ecx + 0x3B4),
                      armed ? &MEM32(gun + 0x1CC) : NULL, armed ? MEM32(gun + 0x1E8) : 0);
        /* The inventory definition is distinct from the projectile ID. */
        extern void netplay_equipped(uint32_t);
        netplay_equipped(armed ? MEM32(sol+0x1120) : 0);
    }
    aim_log(ecx);
    s_aim_pitch = 0.0f;
    if (!look_is_p1(ecx))               /* the mouse is player 1's alone */
        return;
    s_player = ecx;
    s_aim_pitch = 0.0f;
    {   /* AIM-DRIFT PROBE (RECOMP_YAWWATCH=1, off by default): who writes the player's yaw (+0x110)? The game's own look update
         * (sub_001149E0) is the normal writer; anything else in the [WATCH] chains is what turns the view without the mouse. */
        static int armed = -1, argl = 0;
        if (armed < 0) {
            const char *w = getenv("RECOMP_YAWWATCH");
            armed = w && w[0] == '1' ? 0 : 2;
            argl = w && w[0] == '2';    /* mode 2: log the game's own look arg whenever it is not zero (mouse only, no pad touched => auto-aim) */
        }
        if (argl) {
            static int n;
            float a = MEMF(esp + 4);
            if ((a > 1e-5f || a < -1e-5f) && n < 3000) {
                n++;
                fprintf(stderr, "[YAWARG] %.6f pitch=%.5f yaw=%.5f\n", a, MEMF(ecx + 0x108), MEMF(ecx + 0x110));
            }
        }
        if (armed == 0) {
            extern int xbox_WatchArmAt(uint32_t va, unsigned max_reports, int reads);
            armed = 1;
            fprintf(stderr, "[YAWWATCH] player %08X: watching yaw at %08X\n", ecx, ecx + 0x110);
            xbox_WatchArmAt(ecx + 0x110, 4000, 0);
        }
    }
    game_coop_frame(ecx);
    {
        extern void recomp_screenfx_set_split(int active);
        recomp_screenfx_set_split(game_split_mode());
    }
    if (game_freecam_active()) {        /* FREECAM: the mouse flies the camera, the soldier stays */
        float fy, fp;
        extern int game_editor_look_ok(void);
        if (mkb_native_aim_take(&fy, &fp) && game_editor_look_ok())     /* with the editor window up, only the right button turns the camera */
            game_freecam_mouse(fy, fp);
        return;
    }
    if (game_killcam_active() || game_deadeye_volley()) {   /* KILL CAM / DEAD EYE volley: the camera is not yours for now; the mouse movement is thrown away */
        float fy, fp;
        mkb_native_aim_take(&fy, &fp);
        return;
    }
    dyaw = dpitch = 0.0f;
    if (mkb_native_aim_take(&dyaw, &dpitch)) {
        /* SCOPE ZOOM: the more the scope is zoomed, the slower the mouse turns */
        float zs = game_zoom_scale();
        dyaw *= zs;
        dpitch *= zs;
    } else {
        dyaw = dpitch = 0.0f;
    }
    {   /* SCOPE SWAY (game_sfx.c): in a scope with low health the aim moves in a slow wave, mouse or pad alike */
        float sy, sp;
        game_sway_take(&sy, &sp);
        dyaw += sy;
        dpitch += sp;
        {   /* HIGH RECOIL (high_recoil.c): the per-bullet climb; what the mouse did this frame is passed so a pull-down is taken off the climb */
            float ry, rp;
            game_hirecoil_take(dyaw - sy, dpitch - sp, &ry, &rp);
            dyaw += ry;
            dpitch += rp;
        }
        if (dyaw == 0.0f && dpitch == 0.0f)
            return;
    }
    s_aim_this = ecx;
    s_aim_pitch = dpitch;
    k = MEMF(ecx + 0x1C8) * MEMF(0x2FF020);
    if (dyaw != 0.0f && (k > 1e-6f || k < -1e-6f))
        MEMF(esp + 4) = MEMF(esp + 4) - dyaw / k;   /* right = smaller yaw */
}

static void aim_inject_pitch(void)
{
    float dpitch = s_aim_pitch, k;
    s_aim_pitch = 0.0f;
    if (ecx != s_aim_this || dpitch == 0.0f)
        return;
    k = MEMF(ecx + 0x1C8) * MEMF(0x2FF020);
    if (k > 1e-6f || k < -1e-6f)
        MEMF(esp + 4) = MEMF(esp + 4) + dpitch / k;
}

void game_patch_001149E0(void)
{
    uint32_t ebp = 0;
    ebp = g_ebp;  /* prologue saves caller's frame */
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    double _fca = 0.0, _fcb = 0.0;
    (void)_fca; (void)_fcb;

    aim_inject_yaw();   /* PATCH: native mouse aim */
loc_001149E0: ;
    PUSH32(esp, ebp);
    ebp = esp;
    g_ebp = ebp; /* publish frame for frameless callees */
    g_seh_ebp = ebp;
    esp = esp & 0xFFFFFFF0u;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* and result */
    _fb = (uint32_t)(0x5C) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* sub source, before the write */
    esp = esp - 0x5C;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* sub result */
    xmm1 = XMM_SCALAR(MEMF(ebp + 8)); /* movss */
    PUSH32(esp, esi);
    esi = ecx;
    xmm0 = XMM_SCALAR(MEMF(esi + 0x1C8)); /* movss */
    SET_LO8(eax, MEM8(esi + 0x128));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    xmm0.f[0] = xmm0.f[0] * xmm1.f[0]; /* mulss */
    xmm0.f[0] = xmm0.f[0] * MEMF(0x2FF020); /* mulss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x110); /* addss */
    MEMF(esi + 0x10C) = xmm1.f[0]; /* movss */
    MEMF(esi + 0x110) = xmm0.f[0]; /* movss */
    if (CMP_EQ(_fa, _fb)) goto loc_00114A4B; /* je: equal / zero */

loc_00114A27: ;
    xmm1 = XMM_SCALAR(MEMF(esi + 0x12C)); /* movss */
    _fca = xmm1.f[0]; _fcb = xmm0.f[0]; /* comiss */
    xmm2 = XMM_SCALAR(MEMF(esi + 0x130)); /* movss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114A41; /* jbe: below or equal (unsigned <=) (xmm1.f[0] vs xmm0.f[0]) */

loc_00114A3C: ;
    xmm0 = xmm1; /* movaps */
    goto loc_00114A6F;

loc_00114A41: ;
    _fca = xmm0.f[0]; _fcb = xmm2.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114A6F; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm2.f[0]) */

loc_00114A46: ;
    xmm0 = xmm2; /* movaps */
    goto loc_00114A6F;

loc_00114A4B: ;
    xmm1 = XMM_SCALAR(MEMF(0x301054)); /* movss */
    _fca = xmm0.f[0]; _fcb = xmm1.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114A5E; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm1.f[0]) */

loc_00114A58: ;
    xmm0.f[0] = xmm0.f[0] - xmm1.f[0]; /* subss */
    goto loc_00114A6F;

loc_00114A5E: ;
    xmm2 = XMM_SCALAR(MEMF(0x319298)); /* movss */
    _fca = xmm2.f[0]; _fcb = xmm0.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114A77; /* jbe: below or equal (unsigned <=) (xmm2.f[0] vs xmm0.f[0]) */

loc_00114A6B: ;
    xmm0.f[0] = xmm0.f[0] + xmm1.f[0]; /* addss */

loc_00114A6F: ;
    MEMF(esi + 0x110) = xmm0.f[0]; /* movss */

loc_00114A77: ;
    eax = MEM32(esi + 0x1C0);
    eax = eax >> 0xD;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(eax), 1 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_00114AD4; /* je: equal / zero */

loc_00114A84: ;
    xmm1 = XMM_SCALAR(MEMF(0x375F84)); /* movss */
    xmm1.f[0] = xmm1.f[0] * MEMF(0x2FF084); /* mulss */
    xmm0 = XMM_SCALAR(MEMF(esi + 0x110)); /* movss */
    xmm0.f[0] = xmm0.f[0] / xmm1.f[0]; /* divss */
    xmm1 = XMM_SCALAR(MEMF(0x319294)); /* movss */
    _fca = xmm1.f[0]; _fcb = xmm0.f[0]; /* comiss */
    MEMF(esi + 0x464) = xmm0.f[0]; /* movss */
    if ((_fca > _fcb)) goto loc_00114AC2; /* ja: above (unsigned >) (xmm1.f[0] vs xmm0.f[0]) */

loc_00114AB5: ;
    xmm1 = XMM_SCALAR(MEMF(0x303CFC)); /* movss */
    _fca = xmm0.f[0]; _fcb = xmm1.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114AC5; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm1.f[0]) */

loc_00114AC2: ;
    xmm0 = xmm1; /* movaps */

loc_00114AC5: ;
    MEMF(esi + 0x464) = xmm0.f[0]; /* movss */
    POP32(esp, esi);
    esp = ebp;
    POP32(esp, ebp);
    esp += 8; return; /* ret 4 */

loc_00114AD4: ;
    xmm0 = XMM_MEM(esi + 0x60); /* movaps */
    ecx = MEM32(esi + 0x110);
    XMM_STORE(esp + 0x20, xmm0); /* movaps */
    xmm0 = XMM_MEM(esi + 0x70); /* movaps */
    XMM_STORE(esp + 0x30, xmm0); /* movaps */
    xmm0 = XMM_MEM(esi + 0x80); /* movaps */
    XMM_STORE(esp + 0x40, xmm0); /* movaps */
    xmm0 = XMM_MEM(esi + 0x90); /* movaps */
    XMM_STORE(esp + 0x50, xmm0); /* movaps */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x50)); /* movss */
    MEMF(esp + 0x10) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x54)); /* movss */
    MEMF(esp + 0x14) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x58)); /* movss */
    PUSH32(esp, ecx);
    ecx = esp + 0x24;
    MEMF(esp + 0x1C) = xmm0.f[0]; /* movss */
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x00114B32u); RECOMP_ABI_CALL(0x00265DA0u, sub_00265DA0); /* call 0x00265DA0 */

loc_00114B32: ;
    edx = esp + 0x10;
    PUSH32(esp, edx);
    ecx = esp + 0x24;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x00114B40u); RECOMP_ABI_CALL(0x00264FA0u, sub_00264FA0); /* call 0x00264FA0 */

loc_00114B40: ;
    eax = MEM32(esi + 0x30);
    ecx = esi + 0x30;
    edx = esp + 0x20;
    { uint32_t _icall_esp = g_esp;
    PUSH32(esp, edx);
    { uint32_t _icall_target = MEM32(eax + 0xEC); PUSH32(esp, 0x00114B51u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x00114B4Bu); } /* indirect call */
    }

loc_00114B51: ;
    POP32(esp, esi);
    esp = ebp;
    POP32(esp, ebp);
    esp += 8; return; /* ret 4 */

}

void game_patch_00114B60(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    double _fca = 0.0, _fcb = 0.0;
    (void)_fca; (void)_fcb;

    if (look_is_p1(ecx))
        game_pc_note(ecx); /* PROJ-PROBE: player character pointer (player 1 only) */
    aim_inject_pitch(); /* PATCH: native mouse aim */
loc_00114B60: ;
    xmm1 = XMM_SCALAR(MEMF(esp + 4)); /* movss */
    xmm0 = XMM_SCALAR(MEMF(ecx + 0x14C)); /* movss */
    xmm2 = XMM_ZERO(); /* xorps self = zero */
    _fca = xmm0.f[0]; _fcb = xmm2.f[0]; /* comiss */
    xmm1.f[0] = xmm1.f[0] * MEMF(ecx + 0x1C8); /* mulss */
    xmm1.f[0] = xmm1.f[0] * MEMF(0x2FF020); /* mulss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114C01; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm2.f[0]) */

loc_00114B86: ;
    _fca = xmm2.f[0]; _fcb = xmm1.f[0]; /* comiss */
    xmm4 = xmm1; /* movaps */
    if ((_fca > _fcb)) goto loc_00114B91; /* ja: above (unsigned >) (xmm2.f[0] vs xmm1.f[0]) */

loc_00114B8E: ;
    xmm4 = xmm2; /* movaps */

loc_00114B91: ;
    xmm3 = XMM_SCALAR(MEMF(ecx + 0x14C)); /* movss */
    xmm0 = xmm3; /* movaps */
    xmm0.f[0] = xmm0.f[0] + xmm4.f[0]; /* addss */
    _fca = xmm2.f[0]; _fcb = xmm0.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114BAA; /* jbe: below or equal (unsigned <=) (xmm2.f[0] vs xmm0.f[0]) */

loc_00114BA5: ;
    xmm3 = xmm2; /* movaps */
    goto loc_00114BB2;

loc_00114BAA: ;
    _fca = xmm0.f[0]; _fcb = xmm3.f[0]; /* comiss */
    if ((_fca > _fcb)) goto loc_00114BB2; /* ja: above (unsigned >) (xmm0.f[0] vs xmm3.f[0]) */

loc_00114BAF: ;
    xmm3 = xmm0; /* movaps */

loc_00114BB2: ;
    xmm0 = XMM_SCALAR(MEMF(ecx + 0x13C)); /* movss */
    xmm0.f[0] = xmm0.f[0] * MEMF(ecx + 0x1C8); /* mulss */
    xmm0.f[0] = xmm0.f[0] * MEMF(0x31929C); /* mulss */
    xmm4 = xmm2; /* movaps */
    xmm4.f[0] = xmm4.f[0] - xmm3.f[0]; /* subss */
    _fca = xmm4.f[0]; _fcb = xmm0.f[0]; /* comiss */
    MEMF(ecx + 0x14C) = xmm3.f[0]; /* movss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114BE3; /* jbe: below or equal (unsigned <=) (xmm4.f[0] vs xmm0.f[0]) */

loc_00114BDE: ;
    xmm0 = xmm4; /* movaps */
    goto loc_00114BEB;

loc_00114BE3: ;
    _fca = xmm0.f[0]; _fcb = xmm2.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114BEB; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm2.f[0]) */

loc_00114BE8: ;
    xmm0 = xmm2; /* movaps */

loc_00114BEB: ;
    xmm4 = xmm0; /* movaps */
    xmm4.f[0] = xmm4.f[0] + xmm1.f[0]; /* addss */
    xmm3.f[0] = xmm3.f[0] + xmm0.f[0]; /* addss */
    xmm1 = xmm4; /* movaps */
    MEMF(ecx + 0x14C) = xmm3.f[0]; /* movss */

loc_00114C01: ;
    xmm5 = XMM_SCALAR(MEMF(ecx + 0x144)); /* movss */
    xmm0 = xmm5; /* movaps */
    _fca = xmm0.f[0]; _fcb = xmm2.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114C20; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm2.f[0]) */

loc_00114C11: ;
    xmm0.f[0] = xmm0.f[0] + xmm1.f[0]; /* addss */
    xmm1 = xmm0; /* movaps */
    MEMF(ecx + 0x144) = xmm2.f[0]; /* movss */

loc_00114C20: ;
    SET_LO8(eax, MEM8(ecx + 0x11C));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    xmm0 = xmm1; /* movaps */
    xmm0.f[0] = xmm0.f[0] + MEMF(ecx + 0x108); /* addss */
    if (CMP_EQ(_fa, _fb)) goto loc_00114C57; /* je: equal / zero */

loc_00114C35: ;
    xmm3 = XMM_SCALAR(MEMF(ecx + 0x120)); /* movss */
    _fca = xmm3.f[0]; _fcb = xmm0.f[0]; /* comiss */
    xmm4 = XMM_SCALAR(MEMF(ecx + 0x124)); /* movss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114C4F; /* jbe: below or equal (unsigned <=) (xmm3.f[0] vs xmm0.f[0]) */

loc_00114C4A: ;
    xmm0 = xmm3; /* movaps */
    goto loc_00114C57;

loc_00114C4F: ;
    _fca = xmm0.f[0]; _fcb = xmm4.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114C57; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm4.f[0]) */

loc_00114C54: ;
    xmm0 = xmm4; /* movaps */

loc_00114C57: ;
    _fca = xmm1.f[0]; _fcb = xmm2.f[0]; /* comiss */
    xmm0.f[0] = xmm0.f[0] - MEMF(ecx + 0x108); /* subss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114C6D; /* jbe: below or equal (unsigned <=) (xmm1.f[0] vs xmm2.f[0]) */

loc_00114C64: ;
    xmm1.f[0] = xmm1.f[0] - xmm0.f[0]; /* subss */
    xmm3 = xmm1; /* movaps */
    goto loc_00114C74;

loc_00114C6D: ;
    xmm3 = xmm0; /* movaps */
    xmm3.f[0] = xmm3.f[0] - xmm1.f[0]; /* subss */

loc_00114C74: ;
    _fca = xmm0.f[0]; _fcb = xmm2.f[0]; /* comiss */
    xmm1 = xmm5; /* movaps */
    xmm1.f[0] = xmm1.f[0] - xmm3.f[0]; /* subss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114CA6; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs xmm2.f[0]) */

loc_00114C80: ;
    _fca = xmm2.f[0]; _fcb = xmm1.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114C8A; /* jbe: below or equal (unsigned <=) (xmm2.f[0] vs xmm1.f[0]) */

loc_00114C85: ;
    xmm1 = xmm2; /* movaps */
    goto loc_00114C92;

loc_00114C8A: ;
    _fca = xmm1.f[0]; _fcb = xmm5.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114C92; /* jbe: below or equal (unsigned <=) (xmm1.f[0] vs xmm5.f[0]) */

loc_00114C8F: ;
    xmm1 = xmm5; /* movaps */

loc_00114C92: ;
    xmm2 = XMM_SCALAR(MEMF(ecx + 0x14C)); /* movss */
    xmm2.f[0] = xmm2.f[0] + xmm1.f[0]; /* addss */
    MEMF(ecx + 0x14C) = xmm2.f[0]; /* movss */

loc_00114CA6: ;
    eax = MEM32(ecx + 0x1C0);
    eax = eax >> 0xD;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(eax), 1 (8-bit) */
    xmm1 = xmm0; /* movaps */
    xmm1.f[0] = xmm1.f[0] + MEMF(ecx + 0x108); /* addss */
    MEMF(ecx + 0x108) = xmm1.f[0]; /* movss */
    MEMF(ecx + 0x104) = xmm0.f[0]; /* movss */
    if (TEST_Z(_fa, _fb)) goto loc_00114D0F; /* je: equal / zero */

loc_00114CCE: ;
    xmm0 = XMM_SCALAR(MEMF(0x375F88)); /* movss */
    xmm0.f[0] = xmm0.f[0] * MEMF(0x2FF084); /* mulss */
    xmm1.f[0] = xmm1.f[0] / xmm0.f[0]; /* divss */
    xmm0 = XMM_SCALAR(MEMF(0x319294)); /* movss */
    _fca = xmm0.f[0]; _fcb = xmm1.f[0]; /* comiss */
    MEMF(ecx + 0x460) = xmm1.f[0]; /* movss */
    if ((_fca > _fcb)) goto loc_00114D04; /* ja: above (unsigned >) (xmm0.f[0] vs xmm1.f[0]) */

loc_00114CF7: ;
    xmm0 = XMM_SCALAR(MEMF(0x303CFC)); /* movss */
    _fca = xmm1.f[0]; _fcb = xmm0.f[0]; /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_00114D07; /* jbe: below or equal (unsigned <=) (xmm1.f[0] vs xmm0.f[0]) */

loc_00114D04: ;
    xmm1 = xmm0; /* movaps */

loc_00114D07: ;
    MEMF(ecx + 0x460) = xmm1.f[0]; /* movss */

loc_00114D0F: ;
    esp += 8; return; /* ret 4 */

}

/* ---- sprint ---------------------------------------------------------------
 *
 * The character's move update, sub_0011AC60 (thiscall; vtable +0x104 of the
 * soldier classes; the stick as floats, forward/back first, then sideways,
 * then a third the stances clear), turns the stick into a step with
 * constants per stance -- forward 4.0 x a gait factor, sideways 0.1 x the
 * same, crouched 0.03 -- linearly in the stick.
 *
 * PATCH: while the sprint key is held (mkb_sprint_query, input/mkb_input.c:
 * Alt by default, mkb.ini sprint_*), the local player's stick input is
 * scaled by the sprint factor, so the same step code moves it that much
 * faster. Stamina: a sprint lasts sprint_time seconds of running forward;
 * spent, it is gone until the key is let go and half of it has come back;
 * it refills over sprint_recover seconds. Only the character the look
 * update runs for (s_player) sprints -- the AI shares this method. */
int mkb_sprint_query(float *speed, float *secs, float *recover);
void mkb_sprint_pad_moving(int moving, int tired);   /* ends the pad's toggled sprint */
extern void nv2a_gpu_hud_bar(float x, float y, float h, float aspect, float fill);
extern int recomp_menu_up(void);
/* Customize HUD (hud_layout.c): our overlays follow the layout. hl: 0 compass, 11 stamina capsule, 12 fire mode badge, 13 grenade countdown */
extern int hudlay_apply(int hl, float *fx, float *fy, float *fh, float *alpha);

/* Stamina bar show/hide (Recomp Settings row "Stamina bar", ini stamina_bar, env RECOMP_STAMINA_BAR; default on).
 * The bar expires 200 ms after the last draw call, so not calling it hides the bar. */
/* Three states: 0 = hide, 1 = always show, 2 = only while sprinting (and a moment after). */
static int s_stambar = -1;
int game_stambar_get(void)
{
    if (s_stambar < 0) {
        const char *e = getenv("RECOMP_STAMINA_BAR");
        s_stambar = e && *e ? atoi(e) : 1;
        if (s_stambar < 0 || s_stambar > 2)
            s_stambar = 1;
    }
    return s_stambar;
}
void game_stambar_set(int on)
{
    s_stambar = on < 0 || on > 2 ? 1 : on;
}

/* Stamina bar look (row "Stamina bar style", ini stamina_style, env RECOMP_STAMINA_STYLE): 0 = vertical capsule, 1 = ring around the compass. */
static int s_stamstyle = -1;
int game_stamstyle_get(void)
{
    if (s_stamstyle < 0) {
        const char *e = getenv("RECOMP_STAMINA_STYLE");
        s_stamstyle = e && *e ? atoi(e) : 1;
        if (s_stamstyle < 0 || s_stamstyle > 1)
            s_stamstyle = 1;
    }
    return s_stamstyle;
}
void game_stamstyle_set(int v)
{
    s_stamstyle = v ? 1 : 0;
}

static int s_health_regen = -1;
int game_health_regen_get(void)
{
    if (s_health_regen < 0) {
        const char *e = getenv("RECOMP_HEALTH_REGEN");
        s_health_regen = (e && *e && *e != '0');   /* default OFF (0.9.4): turn it on in the F1 menu (Cheats) or the launcher */
    }
    return s_health_regen;
}
void game_health_regen_set(int on)
{
    s_health_regen = on ? 1 : 0;
}

/* Grenade countdown (Recomp Settings row "Grenade timer", ini grenade_timer, env RECOMP_GRENADE_TIMER; default on). The player's
 * thrown grenade goes through the projectile spawner sub_00182050 (def CRC DD8CB982/ED497BEA, type 9, fuse 5.0 in arg 5, owner =
 * the player). The fuse starts when the fire button goes down (pin pulled; measured: blast 4.5 s after the throw for a quick
 * throw, 1.8 s after a long hold), so the end is the last fire press + 5 s. */
/* Controller routing is independent of the current mission's player count. */

/* Health regeneration (RECOMP_HEALTH_REGEN): if enabled, player health regenerates after 10 s of no damage. */
#define RECOMP_HEALTH_REGEN 1
static int game_split_mode(void)
{
    uint32_t players = MEM32(0x3E8D54);
    return players >= 2u && players <= 4u;
}
extern volatile int g_recomp_rt_last;
extern void recomp_screenfx_timer(float x, float y, float h, int tenths);
static int s_grentm = -1;
int game_grentm_get(void)
{
    if (s_grentm < 0) {
        const char *e = getenv("RECOMP_GRENADE_TIMER");
        s_grentm = !(e && *e == '0');
    }
    return s_grentm;
}
void game_grentm_set(int on)
{
    s_grentm = on ? 1 : 0;
}

/* Walk in the scope (Recomp Settings row "Walk in scope", ini scope_walk, env RECOMP_SCOPE_WALK; default on). The move dispatcher
 * sub_00121530 (gen, recomp_0033.c) skips the move update while the soldier's bytes +0x1541 / +0x1542 are set; that is what
 * roots the player in a scope. With the option on, the dispatcher asks game_scope_walk_ok first and walks on while the local
 * player's scope is up. [SCOPEWALK] log lines show the flags the first times, so a test run tells if another gate remains. */
static int s_scopewalk = -1;
int game_scopewalk_get(void)
{
    if (s_scopewalk < 0) {
        const char *e = getenv("RECOMP_SCOPE_WALK");
        s_scopewalk = !(e && *e == '0');
    }
    return s_scopewalk;
}
void game_scopewalk_set(int on)
{
    s_scopewalk = on ? 1 : 0;
}
void game_scope_probe(uint32_t soldier, uint32_t sp)
{
    extern int game_scope_up(void);
    static unsigned n;
    static uint32_t last;
    float a, b, c;
    uint32_t st;
    if (!soldier || soldier != s_player || n >= 60 || !game_scope_up())
        return;
    a = MEMF(sp + 4); b = MEMF(sp + 8); c = MEMF(sp + 12);
    st = MEM32(soldier + 0x1C0) ^ (MEM8(soldier + 0x1541) << 24) ^ (MEM8(soldier + 0x1542) << 25) ^ ((a != 0.0f) << 3) ^ ((b != 0.0f) << 4);
    if (st == last)
        return;
    last = st;
    n++;
    fprintf(stderr, "[SCOPEPROBE] dispatcher: flags %08X b1541 %u b1542 %u stick %.2f %.2f %.2f bit11 %u bit13 %u\n", MEM32(soldier + 0x1C0),
            (unsigned)MEM8(soldier + 0x1541), (unsigned)MEM8(soldier + 0x1542), (double)a, (double)b, (double)c,
            (MEM32(soldier + 0x1C0) >> 11) & 1u, (MEM32(soldier + 0x1C0) >> 13) & 1u);
}
/* The move update asks the soldier (vtable +0x10C) for a speed factor and multiplies the stick by it. Probe: while Aim is held
 * the stick arrives but the soldier does not walk, and no direction flag is raised, so this factor is the suspect. The factor
 * seen while walking un-aimed is remembered; with "Walk in scope" on and Aim held, a much smaller factor is raised to it. */
/* Found by the probe: with Aim held (flag bit 18 of +0x1C0) the move update hands the stick to the aim handler (vtable +0x150)
 * and then zeroes it, so nothing walks. With "Walk in scope" on, the local player's stick is left in place. */
volatile DWORD g_aim_walk_ms;           /* tick of the last frame the player walked with Aim held (stick kept) */
int game_aim_walk_keep(uint32_t soldier)
{
    extern volatile int g_mkb_aim_held;
    static unsigned n;
    extern int game_mount_walking(void);                /* high_recoil.c: the weapon mount's walk-in is running (its sticks must reach the walk, aiming or not) */
    if (soldier && soldier == s_player && game_mount_walking() && !game_split_mode())
        return 1;
    if (!soldier || soldier != s_player || !g_mkb_aim_held || !game_scopewalk_get() || game_split_mode())
        return 0;
    if (n < 5) {
        n++;
        fprintf(stderr, "[SCOPEWALK] aim held: stick kept for walking\n");
    }
    return 1;
}
float game_aim_walk_factor(uint32_t soldier, float f, float fwd, float side)
{
    extern volatile int g_mkb_aim_held;
    static float norm;
    static unsigned n;
    int moving = fwd != 0.0f || side != 0.0f;
    if (!soldier || soldier != s_player || game_split_mode())
        return f;
    if (moving && n < 40 && (g_mkb_aim_held || norm == 0.0f || f != norm)) {
        n++;
        fprintf(stderr, "[SCOPEPROBE] speed factor %.3f aim %d (un-aimed seen %.3f) in %.2f %.2f\n", (double)f, g_mkb_aim_held,
                (double)norm, (double)fwd, (double)side);
    }
    if (!g_mkb_aim_held) {
        if (moving && f > norm)
            norm = f;
        return f;
    }
    if (game_scopewalk_get() && moving && norm > 0.0f && f < norm * 0.5f)
        return norm;
    return f;
}
int game_scope_walk_ok(uint32_t soldier)
{
    extern int game_scope_up(void);                 /* recomp_manual.c */
    static unsigned n;
    static uint32_t last;
    if (!soldier || soldier != s_player || !game_scopewalk_get() || game_split_mode() || !game_scope_up())
        return 0;
    {
        uint32_t st = MEM32(soldier + 0x1C0) ^ (MEM8(soldier + 0x1541) << 24) ^ (MEM8(soldier + 0x1542) << 25);
        if (st != last && n < 40) {
            n++;
            last = st;
            fprintf(stderr, "[SCOPEWALK] scope up: flags %08X b1541 %u b1542 %u (walking allowed)\n", MEM32(soldier + 0x1C0),
                    (unsigned)MEM8(soldier + 0x1541), (unsigned)MEM8(soldier + 0x1542));
        }
    }
    return 1;
}
uint32_t game_pc_get(void);
extern volatile int g_recomp_dup_down;
extern volatile unsigned g_recomp_dup_press;
extern volatile unsigned g_recomp_b_press;
extern volatile unsigned g_recomp_a_press;
static float s_gt;              /* game-side clock: only runs while the player's frames run (a pause does not count) */
static float s_gren_press = -1000.0f;   /* clock of the last grenade-button press */
static float s_gren_end;        /* clock the grenade goes off; 0 = no countdown */
static float s_gren_rel;        /* clock the button was let go (-1: still held) */
static int s_gren_inhand;
static float s_rt_down_t, s_gun_t = -100.0f;   /* clock: fire went down / the last gun bullet spawned */
static int g_equipped;          /* the grenade control was pressed and no weapon change / throw since */
static int s_gren_thrown;       /* the spawner has seen the throw */

/* HUD Auto (Recomp Settings "HUD: Whole HUD" = Auto): the HUD stays away until the player throws, reloads or changes weapon, then it
 * shows for 3 s (game_hud_wake restarts the 3 s). */
static volatile DWORD s_hud_until;
void game_hud_wake(void) { s_hud_until = GetTickCount() + 3000u; }

int game_held_weapon_grenade(void);     /* recomp_manual.c: 1 a grenade is in the player's hands, 0 a gun, -1 not known */
static void grenade_cd_tick(float dt)
{
    static unsigned dseen, bseen, aseen;
    static int rtprev;
    static DWORD last_tick;
    DWORD now_ms = GetTickCount();
    int rt = g_recomp_rt_last > 40, held, inhand;
    if (game_split_mode())
        return;
    if (!last_tick || now_ms - last_tick > 300) {       /* first frame of a mission, or back from a pause / menu: the press counters
                                                         * hold presses made in the menus (Enter, Up ...), which are not throws */
        dseen = g_recomp_dup_press;
        bseen = g_recomp_b_press;
        aseen = g_recomp_a_press;
        rtprev = rt;
    }
    last_tick = now_ms;
    if (dt > 0.1f)
        dt = 0.1f;
    s_gt += dt;
    held = game_held_weapon_grenade();                  /* what is really in the hands; unknown (-1) falls back to the button guess */
    inhand = held >= 0 ? held : g_equipped;
    if (g_recomp_dup_press != dseen) {                  /* grenade control: the grenade is in hand (pin still in) */
        dseen = g_recomp_dup_press;
        g_equipped = 1;
        fprintf(stderr, "[GRENTIMER] t %.2f grenade control pressed\n", s_gt);
    }
    if (g_recomp_b_press != bseen) {                    /* change weapon: may or may not have landed on the grenade; logged */
        bseen = g_recomp_b_press;
        if (s_gren_end <= 0.0f || !s_gren_thrown) {      /* a pulled pin that was never thrown: it was not a grenade */
            s_gren_end = 0.0f;
            g_equipped = 0;
        }
        fprintf(stderr, "[GRENTIMER] t %.2f B pressed (equipped=%d end=%.2f)\n", s_gt, g_equipped, s_gren_end);
    }
    /* Action with a grenade in the hands pulls the pin: the fuse (5 s) starts now. The fire button does NOT arm it: holding
     * the throw button only raises the grenade with the pin still in (the throw on release), and a quick tap throws at once
     * (both start the countdown in grenade_cd_spawn, at the throw). */
    if (g_recomp_a_press != aseen) {
        aseen = g_recomp_a_press;
        if (inhand && s_gren_end <= 0.0f) {
            s_gren_press = s_gt;
            s_gren_end = s_gt + 5.0f;
            s_gren_rel = -1.0f;
            s_gren_thrown = 0;
            fprintf(stderr, "[GRENTIMER] t %.2f pin pulled (Action with the grenade in hand, held=%d)\n", s_gt, held);
        }
    }
    if (rtprev && !rt)
        s_gren_rel = s_gt;
    rtprev = rt;
    s_gren_inhand = inhand;
    if (s_gren_end > 0.0f) {
        float left = s_gren_end - s_gt;
        /* released, no throw seen for 1.5 s: there was no grenade to arm */
        if (left <= 0.0f) {
            if (!s_gren_thrown)
                g_equipped = 0;          /* the fuse ran out in the hand: no grenade was there */
            s_gren_end = 0.0f;
        }
        else if (!s_gren_thrown && s_gren_rel >= 0.0f && s_gt - s_gren_rel > 1.0f) {
            s_gren_end = 0.0f;          /* it was a gun shot, not a grenade */
            g_equipped = 0;
        }
        else if (game_grentm_get()) {
            float tx = 0.955f, ty = 0.45f, th = 0.075f;
            if (hudlay_apply(13, &tx, &ty, &th, NULL))
                recomp_screenfx_timer(tx, ty, th, (int)(left * 10.0f + 0.99f));
        }
    }
}

/* ---- Enemy grenades (Recomp Settings row "Enemy grenades", ini enemy_grenades, env RECOMP_ENEMY_GRENADES; 0 off, 1 low, 2 medium,
 * 3 high; default off). The game's soldiers never throw (his hide-and-wait test, 2026-11-19: no grenade in 5 minutes), so the
 * throw is made by us: the projectile spawner sub_00182050 (thiscall, ecx 0x3C2F40, ret 40 = ten arguments) is called with the
 * Mills definition hash pair DD8CB982/ED497BEA, type 9 and the soldier as owner, exactly the arguments the player's throw logged
 * ([GRENSPAWN] lines). Who may throw: a soldier (vtable 0x317008) whose bullet, seen by the spawner hook, was aimed at the player
 * within the last 6 s (so it is alive, hostile and has a line to the player; allies shoot enemies, not the player). The
 * grenade then flies and explodes by the game's own projectile code. No throw animation: it appears at the soldier's hand. */
#define EG_N 24
typedef struct { uint32_t obj; float t, last_throw, pos[3]; } EgShooter;
static EgShooter s_eg[EG_N];
static float s_eg_global_last = -1000.0f, s_eg_live_until, s_eg_cd_cur = 5.0f;
static int s_egren = -1;
static unsigned s_eg_rand = 12345u;
static unsigned s_eg_stat[8];           /* 0 allies seen, 1 shots noted, 2 rejected old, 3 rejected dead, 4 rejected cooldown, 5 rejected range, 6 throws */
static unsigned s_eg_blast_n, s_eg_form;
static float s_eg_thrown_t = -1000.0f, s_eg_aim[3], s_eg_start[3];

int game_egren_get(void)
{
    if (s_egren < 0) {
        const char *e = getenv("RECOMP_ENEMY_GRENADES");
        s_egren = e && *e ? atoi(e) : 1;     /* default Low (user's decision 2026-11-21) */
        if (s_egren < 0 || s_egren > 3)
            s_egren = 1;
    }
    return s_egren;
}
void game_egren_set(int m)
{
    s_egren = m < 0 ? 0 : m > 3 ? 3 : m;
}

static float eg_rand01(void)
{
    s_eg_rand = s_eg_rand * 1664525u + 1013904223u;
    return (float)((s_eg_rand >> 8) & 0xFFFFu) / 65535.0f;
}

static float eg_f(uint32_t va)
{
    float f;
    uint32_t w = MEM32(va);
    memcpy(&f, &w, 4);
    return f;
}

static int eg_guest_ok(uint32_t va)
{
    return (va >= 0x10000u && va < 0x04000000u) || (va >= 0x80000000u && va < 0x84000000u);
}

/* player position: float triple at player+0x90 (found by the aim measurement, 2026-11-04) */
static int eg_player_pos(float *p)
{
    uint32_t pc = game_pc_get();
    if (pc < 0x80000000u)
        return 0;
    p[0] = eg_f(pc + 0x90); p[1] = eg_f(pc + 0x94); p[2] = eg_f(pc + 0x98);
    return fabsf(p[0]) > 0.001f || fabsf(p[1]) > 0.001f;
}

int game_shadow_feet(float *p) { return eg_player_pos(p); }

static int eg_alive(uint32_t obj)
{
    uint32_t meter = obj + 0x2C60u;
    return MEM32(obj) == 0x317008u && MEM32(obj + 0xD8) == 3u && MEM32(meter + 0x88) != 3u && eg_f(meter + 0x9C) > 0.0f;
}

/* called by the spawner hook for every projectile: remember soldiers that shoot at the player */
static void egren_note(uint32_t sp)
{
    uint32_t owner = MEM32(sp + 4 + 32), pos = MEM32(sp + 4 + 12), dir = MEM32(sp + 4 + 16);
    float pp[3], p[3], d[3], t[3], dist, dn, dot;
    int i, slot = -1;
    if (game_egren_get() <= 0)
        return;
    if (MEM32(sp) == 0x00185A8Bu && s_eg_blast_n < 6 && s_gt - s_eg_thrown_t < 7.0f && s_gt >= s_eg_thrown_t && eg_guest_ok(pos)) {
        /* an explosion's fragments within 7 s of our throw: where did it go off, and when (range / fuse calibration) */
        float bx = eg_f(pos), by = eg_f(pos + 4), bz = eg_f(pos + 8);
        s_eg_blast_n++;
        fprintf(stderr, "[EGREN] blast %.2f s after the throw at (%.1f %.1f %.1f): %.1f from the aimed point, %.1f from the thrower's start\n",
                s_gt - s_eg_thrown_t, (double)bx, (double)by, (double)bz,
                (double)sqrtf((bx - s_eg_aim[0]) * (bx - s_eg_aim[0]) + (by - s_eg_aim[1]) * (by - s_eg_aim[1]) + (bz - s_eg_aim[2]) * (bz - s_eg_aim[2])),
                (double)sqrtf((bx - s_eg_start[0]) * (bx - s_eg_start[0]) + (by - s_eg_start[1]) * (by - s_eg_start[1])));
        return;
    }
    if (!eg_guest_ok(owner) || !eg_guest_ok(pos) || !eg_guest_ok(dir))
        return;
    if (MEM32(owner) != 0x317008u || !eg_player_pos(pp))
        return;
    if (MEM32(owner + 0xD8) != 3u) {         /* team 3 = enemies; 6 = squad mates (RECOMP_TEAM_PROBE, 2026-11-18): allies never throw */
        s_eg_stat[0]++;
        return;
    }
    if (MEM32(sp + 4 + 24) == 9u)            /* a thrown grenade, not a bullet */
        return;
    p[0] = eg_f(pos); p[1] = eg_f(pos + 4); p[2] = eg_f(pos + 8);
    d[0] = eg_f(dir); d[1] = eg_f(dir + 4); d[2] = eg_f(dir + 8);
    t[0] = pp[0] - p[0]; t[1] = pp[1] - p[1]; t[2] = pp[2] - p[2];
    dist = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
    dn = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist < 3.0f || dist > 60.0f || dn < 0.01f)
        return;
    dot = (t[0] * d[0] + t[1] * d[1] + t[2] * d[2]) / (dist * dn);
    if (dot < 0.94f)                        /* not aimed at the player (within about 20 degrees) */
        return;
    for (i = 0; i < EG_N; i++)
        if (s_eg[i].obj == owner) { slot = i; break; }
    if (slot < 0) {
        float oldest = 1e30f;
        for (i = 0; i < EG_N; i++)
            if (!s_eg[i].obj) { slot = i; break; }
            else if (s_eg[i].t < oldest) { oldest = s_eg[i].t; slot = i; }
        s_eg[slot].obj = owner;
        s_eg[slot].last_throw = -1000.0f;
    }
    s_eg_stat[1]++;
    s_eg[slot].t = s_gt;
    s_eg[slot].pos[0] = p[0]; s_eg[slot].pos[1] = p[1]; s_eg[slot].pos[2] = p[2];
}

/* BULLET WHIZ: an enemy bullet that will pass 0.3 .. 2.2 m from the player's head without hitting makes a crack + zip (game_sfx.c plays it).
 * The spawner hook (grenade_cd_spawn) sees every bullet with its start point and direction; the closest point of the straight line to the head
 * is worked out there. The wall check (ed_cast) is NOT done inside the spawner (the game is mid-spawn) but next frame in whiz_tick, which also
 * waits the flight time (distance / 450 m/s) so a far shot is heard later. */
#define WZ_Q 12
typedef struct { int used, checked, clip; float t_spawn, delay, p[3], c[3], miss, pan; } WzCand;
static WzCand s_wzq[WZ_Q];
static float  s_wz_last_t = -10.0f;
extern int  game_whiz_get(void);
extern void game_whiz_play(int clip, float miss, float pan);
extern int  game_whiz_pick(float *lead);

static void whiz_note(uint32_t sp)
{
    uint32_t owner = MEM32(sp + 4 + 32), pos = MEM32(sp + 4 + 12), dir = MEM32(sp + 4 + 16);
    float pp[3], p[3], d[3], h[3], t[3], c[3], rel[3], dn, along, miss, yaw, fx, fy, right;
    int i;
    if (game_whiz_get() <= 0 || game_split_mode())
        return;
    if (MEM32(sp) == 0x00185A8Bu || MEM32(sp + 4 + 24) == 9u)       /* blast fragments, thrown grenades */
        return;
    if (!eg_guest_ok(owner) || !eg_guest_ok(pos) || !eg_guest_ok(dir) || MEM32(owner) != 0x317008u || MEM32(owner + 0xD8) != 3u)
        return;                                                      /* only soldiers of team 3 (enemies) */
    if (!eg_player_pos(pp))
        return;
    p[0] = eg_f(pos); p[1] = eg_f(pos + 4); p[2] = eg_f(pos + 8);
    d[0] = eg_f(dir); d[1] = eg_f(dir + 4); d[2] = eg_f(dir + 8);
    dn = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(dn > 0.01f))
        return;
    d[0] /= dn; d[1] /= dn; d[2] /= dn;
    h[0] = pp[0]; h[1] = pp[1]; h[2] = pp[2] + 0.5f;                 /* head: half a metre above the player position (feet / chest not known for sure) */
    t[0] = h[0] - p[0]; t[1] = h[1] - p[1]; t[2] = h[2] - p[2];
    along = t[0] * d[0] + t[1] * d[1] + t[2] * d[2];
    if (along < 1.0f || along > 120.0f)
        return;
    c[0] = p[0] + d[0] * along; c[1] = p[1] + d[1] * along; c[2] = p[2] + d[2] * along;
    rel[0] = c[0] - h[0]; rel[1] = c[1] - h[1]; rel[2] = c[2] - h[2];
    miss = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
    if (miss < 0.3f || miss > 2.2f)                                  /* closer = a hit, farther = no sound */
        return;
    yaw = eg_f(game_pc_get() + 0x110) + 1.5707963f;                  /* forward; the same convention as the grenade warning icons */
    fx = cosf(yaw); fy = sinf(yaw);
    right = rel[0] * fy - rel[1] * fx;
    for (i = 0; i < WZ_Q; i++)
        if (!s_wzq[i].used) {
            WzCand *w = &s_wzq[i];
            w->used = 1; w->checked = 0;
            {
                float lead = 0.0f;
                w->clip = game_whiz_pick(&lead);                     /* the loud moment of the clip is the pass, so it starts earlier */
                w->delay = along / 450.0f - lead;
                if (w->delay < 0.0f) w->delay = 0.0f;
            }
            w->t_spawn = s_gt;
            memcpy(w->p, p, sizeof p); memcpy(w->c, c, sizeof c);
            w->miss = miss;
            w->pan = 1.3f * right / miss;
            w->pan = w->pan < -1.0f ? -1.0f : w->pan > 1.0f ? 1.0f : w->pan;
            return;
        }
}

static void whiz_tick(void)
{
    int i;
    for (i = 0; i < WZ_Q; i++) {
        WzCand *w = &s_wzq[i];
        if (!w->used)
            continue;
        if (s_gt < w->t_spawn || s_gt - w->t_spawn > 3.0f) {         /* a pause or a level change: forget it */
            w->used = 0;
            continue;
        }
        if (!w->checked) {                                           /* is there a wall between the muzzle and the passing point? */
            uint32_t ob = 0;
            float f = ed_cast(w->p, w->c, 0x4006u, &ob);
            w->checked = 1;
            if (f >= 0.0f && f < 0.96f && !(ed_ptr(ob) && MEM32(ob) == 0x317008u)) {
                w->used = 0;
                continue;
            }
        }
        if (s_gt - w->t_spawn < w->delay)
            continue;
        w->used = 0;
        if (s_gt - s_wz_last_t < 0.10f)                              /* a machine gun does not need a sound per bullet */
            continue;
        s_wz_last_t = s_gt;
        game_whiz_play(w->clip, w->miss, w->pan);
    }
}

/* flight tracker: a few grenades (ours 'A' soldier owner, 'B' soldier+0x30 owner, 'C' player-form owner, the player's own 'P') are
 * followed at fixed times after the spawn: the position (found by scanning the object for the spawn point), the fuse word
 * +0xE8 and whether the object still exists. The first sample also dumps the object, so P and A/B/C can be compared word by word. */
typedef struct { uint32_t obj; float t0; int next; int off; char tag; } EgTrack;
static EgTrack s_tr[6];
static const float k_tr_t[10] = { 0.1f, 0.5f, 1.0f, 2.0f, 3.0f, 4.0f, 4.4f, 4.7f, 5.2f, 6.5f };
static float s_last_spawn_pos[3];       /* start point of the last grenade the spawner saw (set by the spawner hook) */
static void eg_dump(const char *what, uint32_t base, uint32_t from, uint32_t to);

/* EXPLOSION LIGHT: every thrown grenade (player or soldier) is watched until its vtable flips from the live grenade (0x323B70) to the spent
 * one (0x2FEC34) = the detonation; the light goes at the grenade's own position (word at +0x60, the same one the flight tracker found). */
typedef struct { uint32_t obj; float t0; } EgWatch;
static EgWatch s_wt[12];
/* MP rocket experiment: validate deferred scene links before 130AD0
 * mutates the sibling list, and before 130C60 walks the parent chain. */
int game_m9_queue_active;
static float m9_spawn_time;
void game_m9_queue_repair(uint32_t slot, uint32_t end, uint32_t sp, uint32_t actual_slot, uint32_t actual_end, uint32_t actual_sp)
{
    static unsigned count;
    if (count++ < 32)
        fprintf(stderr, "[M9] callback %08X restored slot %08X->%08X end %08X->%08X sp %08X->%08X\n",
                MEM32(slot + 0x48), actual_slot, slot, actual_end, end, actual_sp, sp);
}
int game_m9_queue_skip(uint32_t slot, uint32_t end)
{
    static unsigned logged;
    uint32_t op, obj, vt = 0, parent, a = 0, b = 0;
    if (s_gt < m9_spawn_time || s_gt - m9_spawn_time > 12.0f) {
        game_m9_queue_active = 0;
        return 0;
    }
    op = MEM32(slot + 0x48);
    if (op != 0x130AD0u && op != 0x130C60u)
        return 0;
    obj = MEM32(slot + 0x40);
    if (eg_guest_ok(obj) && eg_guest_ok(obj + 0x27u)) {
        vt = MEM32(obj);
        if (eg_guest_ok(vt) && eg_guest_ok(vt + 0xcfu)) {
            a = MEM32(vt + 0xc4);
            b = MEM32(vt + 0xcc);
            if (a && b && RECOMP_ICALL_IS_CODE(a) && RECOMP_ICALL_IS_CODE(b)) {
                if (op == 0x130AD0u)
                    return 0;
                parent = MEM32(obj + 0x18);
                for (int i = 0; i < 128; ++i) {
                    if (!parent || parent == 0x3E8C40u)
                        return 0;
                    if (!eg_guest_ok(parent) || !eg_guest_ok(parent + 0x1bu))
                        break;
                    parent = MEM32(parent + 0x18);
                }
            }
        }
    }
    if (logged++ < 32)
        fprintf(stderr, "[M9] skipped scene node slot=%08X end=%08X op=%08X obj=%08X vt=%08X methods=%08X/%08X\n",
                slot, end, op, obj, vt, a, b);
    return 1;
}

static void eg_watch_add(uint32_t obj)
{
    int i, slot = 0;
    float oldest = 1e30f;
    if (!obj)
        return;
    for (i = 0; i < 12; i++)
        if (s_wt[i].obj == obj)
            return;
    for (i = 0; i < 12; i++)
        if (!s_wt[i].obj) { slot = i; break; }
        else if (s_wt[i].t0 < oldest) { oldest = s_wt[i].t0; slot = i; }
    s_wt[slot].obj = obj;
    s_wt[slot].t0 = s_gt;
}
static void eg_watch_tick(void)
{
    int i;
    for (i = 0; i < 12; i++) {
        EgWatch *w = &s_wt[i];
        uint32_t vt;
        if (!w->obj)
            continue;
        if (s_gt - w->t0 > 12.0f || !eg_guest_ok(w->obj)) { w->obj = 0; continue; }
        vt = MEM32(w->obj);
        if (vt == 0x2FEC34u) {
            extern void nv2a_gpu_xl_add(const float *pos, float r, float g, float b, float radius, float life, float peak);
            float p[3];
            static int lg;
            p[0] = eg_f(w->obj + 0x60); p[1] = eg_f(w->obj + 0x64); p[2] = eg_f(w->obj + 0x68);
            if (p[0] - p[0] == 0.0f && p[1] - p[1] == 0.0f && p[2] - p[2] == 0.0f) {
                extern void nv2a_gpu_xl_anchor(const float *pos);
                nv2a_gpu_xl_add(p, 1.0f, 0.52f, 0.20f, 15.0f, 1.4f, 3.5f);
                nv2a_gpu_xl_anchor(p);                  /* a thrown grenade rests on a surface: its disc may follow the depth under it */
                if (lg < 60) {
                    lg++;
                    fprintf(stderr, "[XLIGHT] t=%lu grenade detonated %08X at %.1f %.1f %.1f\n", (unsigned long)GetTickCount(), (unsigned)w->obj, (double)p[0], (double)p[1], (double)p[2]);
                }
            }
            w->obj = 0;
        }
    }
}

static void eg_track_add(uint32_t obj, char tag)
{
    int i, slot = 0, off = -1;
    float oldest = 1e30f;
    uint32_t o;
    static unsigned nown;
    eg_watch_add(obj);
    if (!obj || (tag != 'P' && nown++ >= 8))
        return;
    for (o = 0x40; o < 0x400; o += 4) {
        float x = eg_f(obj + o), y = eg_f(obj + o + 4), z = eg_f(obj + o + 8);
        if (fabsf(x - s_last_spawn_pos[0]) < 0.6f && fabsf(y - s_last_spawn_pos[1]) < 0.6f && fabsf(z - s_last_spawn_pos[2]) < 0.6f &&
            (fabsf(x) > 0.5f || fabsf(y) > 0.5f)) {
            off = (int)o;
            break;
        }
    }
    for (i = 0; i < 6; i++)
        if (!s_tr[i].obj) { slot = i; break; }
        else if (s_tr[i].t0 < oldest) { oldest = s_tr[i].t0; slot = i; }
    s_tr[slot].obj = obj;
    s_tr[slot].t0 = s_gt;
    s_tr[slot].next = 0;
    s_tr[slot].off = off;
    s_tr[slot].tag = tag;
    fprintf(stderr, "[EGFLY] %c %08X spawned, start (%.1f %.1f %.1f), position word offset %d\n", tag, (unsigned)obj,
            (double)s_last_spawn_pos[0], (double)s_last_spawn_pos[1], (double)s_last_spawn_pos[2], off);
}

static void eg_track_tick(void)
{
    int i;
    for (i = 0; i < 6; i++) {
        EgTrack *r = &s_tr[i];
        uint32_t vt;
        if (!r->obj || r->next >= 10 || s_gt - r->t0 < k_tr_t[r->next])
            continue;
        vt = eg_guest_ok(r->obj) ? MEM32(r->obj) : 0u;
        if (r->off >= 0)
            fprintf(stderr, "[EGFLY] %c %08X t+%.2f vt %08X pos (%.1f %.1f %.1f) fuse %g\n", r->tag, (unsigned)r->obj, (double)(s_gt - r->t0),
                    (unsigned)vt, (double)eg_f(r->obj + (uint32_t)r->off), (double)eg_f(r->obj + (uint32_t)r->off + 4),
                    (double)eg_f(r->obj + (uint32_t)r->off + 8), (double)eg_f(r->obj + 0xE8));
        else
            fprintf(stderr, "[EGFLY] %c %08X t+%.2f vt %08X (position not found) fuse %g\n", r->tag, (unsigned)r->obj, (double)(s_gt - r->t0),
                    (unsigned)vt, (double)eg_f(r->obj + 0xE8));
        r->next++;
        if (r->next >= 10)
            r->obj = 0;
    }
}

static void eg_dump(const char *what, uint32_t base, uint32_t from, uint32_t to)
{
    uint32_t o;
    if (!eg_guest_ok(base))
        return;
    fprintf(stderr, "[EGDUMP] %s %08X +%X..:", what, (unsigned)base, (unsigned)from);
    for (o = from; o < to; o += 4)
        fprintf(stderr, " %X", (unsigned)MEM32(base + o));
    fprintf(stderr, "\n");
}

/* Check the segment actually travelled, including the first step from the
 * muzzle. Only the game's own fuse path should run damage and cleanup. */
typedef struct { uint32_t obj; float p[3], born; } RocketSegment;
static RocketSegment rocket_segments[16];
static unsigned rocket_next;
static void rocket_watch(uint32_t obj)
{
    RocketSegment *r = &rocket_segments[rocket_next++ % 16];
    for (int i = 0; i < 16; ++i)
        if (rocket_segments[i].obj == obj) rocket_segments[i].obj = 0;
    r->obj = obj;
    r->born = s_gt;
    for (int i = 0; i < 3; ++i) r->p[i] = ed_f(obj + 0x60 + 4*i);
    fprintf(stderr, "[ROCKET] tracking %08X at %.2f %.2f %.2f\n", obj, r->p[0], r->p[1], r->p[2]);
}

void game_rocket_sweep(uint32_t obj)
{
    static const uint32_t masks[] = {0x4006u, 0x4003u, 0x4001u};
    RocketSegment *r = NULL;
    for (int i = 0; i < 16; ++i)
        if (rocket_segments[i].obj == obj) { r = &rocket_segments[i]; break; }
    if (!r) return;
    if (s_gt < r->born || s_gt - r->born > 12.0f || MEM32(obj) != 0x323B70u ||
        (MEM8(obj + 0x1A8) & 0x10) || !(ed_f(obj + 0xE8) > 0.0f)) {
        r->obj = 0;
        return;
    }
    float p[3], delta[3], d2 = 0.0f, best = 1.0f;
    for (int i = 0; i < 3; ++i) {
        p[i] = ed_f(obj + 0x60 + i*4);
        delta[i] = p[i] - r->p[i];
        d2 += delta[i]*delta[i];
    }
    if (!(d2 > 0.000001f)) return;
    if (d2 > 144.0f) { r->obj = 0; return; } /* reset or reused object */
    for (int m = 0; m < 3; ++m) {
        uint32_t hit = 0;
        float f = ed_cast(r->p, p, masks[m], &hit);
        if (!(f >= 0.0f && f < best) || hit == obj) continue;
        if (ed_ptr(hit) && (MEM32(hit) == 0x317008u || MEM32(hit) == 0x323B70u ||
                            MEM32(hit) == 0x307690u || MEM32(hit) == 0x317248u)) continue;
        best = f;
    }
    if (best < 1.0f) {
        float t = fmaxf(0.0f, best - 0.015f / sqrtf(d2));
        for (int i = 0; i < 3; ++i)
            ed_setf(obj + 0x60 + i*4, r->p[i] + t*delta[i]);
        ed_setf(obj + 0xE8, 0.0f);
        r->obj = 0;
        fprintf(stderr, "[ROCKET] surface %08X fraction %.4f at %.2f %.2f %.2f\n",
                obj, best, ed_f(obj+0x60), ed_f(obj+0x64), ed_f(obj+0x68));
    } else {
        memcpy(r->p, p, sizeof p);
    }
}

/* sub_00189420, right after the projectile spawner returned (hook EGREN-LOG in recomp_0045.c): the fire object (esi) and the new
 * projectile. The player's grenade (type [fire+0x1E4] == 9) goes through here; what the game does to it afterwards (virtual calls
 * +0x160 / +0x15C, flags) is what our direct spawn skips. Logged for the first player throws, to compare with [EGREN] objects. */
void game_post_spawn_log(uint32_t fire, uint32_t proj)
{
    static unsigned n9, nb;
    if (!proj || !eg_guest_ok(fire) || !eg_guest_ok(proj))
        return;
    if (MEM32(fire + 0x1E4) == 9u) {
        uint32_t vt;
        if (ed_all_weapons() && MEM32(proj + 0xE4) == 0x902BB5DEu && MEM32(proj) == 0x323B70u)
            rocket_watch(proj);
        eg_watch_add(proj);
        if (n9++ >= 8)
            return;
        vt = MEM32(proj);
        eg_track_add(proj, 'P');
        fprintf(stderr, "[EGDUMP] player grenade: fire %08X def %08X proj %08X vtable %08X slots 118:%X 15C:%X 160:%X 178:%X type byte %02X\n",
                (unsigned)fire, (unsigned)MEM32(fire + 0x1C0), (unsigned)proj, (unsigned)vt, (unsigned)MEM32(vt + 0x118), (unsigned)MEM32(vt + 0x15C),
                (unsigned)MEM32(vt + 0x160), (unsigned)MEM32(vt + 0x178), (unsigned)MEM8(MEM32(fire + 0x1C0) + 0x40));
        eg_dump("fire", fire, 0x1D8, 0x260);
        eg_dump("proj", proj, 0xE0, 0x230);
    } else if (nb < 2 && MEM32(fire + 0x254) != 0 && MEM32(MEM32(fire + 0x254)) == 0x317008u) {
        uint32_t vt = MEM32(proj);
        nb++;
        fprintf(stderr, "[EGDUMP] enemy bullet: fire %08X proj %08X vtable %08X slots 15C:%X 160:%X\n", (unsigned)fire, (unsigned)proj, (unsigned)vt,
                (unsigned)MEM32(vt + 0x15C), (unsigned)MEM32(vt + 0x160));
        eg_dump("fire", fire, 0x1D8, 0x260);
    }
}

/* Grenade definitions the spawner has seen (hash pair, spawn type 9). The game has three: Mills (British, known), Stielhandgranate (German
 * stick) and Mk2 (American); the pairs of the last two are learned from the first spawn of each in the running level (the player's throw,
 * or a soldier the game itself made throw, which is marked as faction-correct and preferred). The spawner returns 0 for a definition that
 * the level has not loaded, so the thrower just tries the next one. */
typedef struct { uint32_t h1, h2; unsigned n; int by_soldier; } GrenDef;
/* Pairs read from his 2026-11-19 logs: the first hash is the projectile hash in the weapon entry (+0x124: "Brit" DD8CB982, "Stick" 8517EE6E,
 * "Frag" 98156AD4); the second hash is the same for all three. Enemies are German, so the stick grenade is the preferred one (by_soldier = 1). */
static GrenDef s_gdef[6] = { { 0xDD8CB982u, 0xED497BEAu, 0, 0 }, { 0x8517EE6Eu, 0xED497BEAu, 0, 1 }, { 0x98156AD4u, 0xED497BEAu, 0, 0 } };
static int s_gdef_n = 3;
static int s_gdef_self;                  /* set while our own throw runs through the spawner hook */

static void grenade_def_learn(uint32_t h1, uint32_t h2, uint32_t owner)
{
    int i, soldier = eg_guest_ok(owner) && MEM32(owner) == 0x317008u;
    for (i = 0; i < s_gdef_n; i++)
        if (s_gdef[i].h1 == h1 && s_gdef[i].h2 == h2) {
            if (soldier && !s_gdef[i].by_soldier && !s_gdef_self) {
                s_gdef[i].by_soldier = 1;
                fprintf(stderr, "[GRENTYPE] %08X/%08X is thrown by soldiers (faction-correct)\n", (unsigned)h1, (unsigned)h2);
            }
            s_gdef[i].n++;
            return;
        }
    if (s_gdef_n >= 6)
        return;
    s_gdef[s_gdef_n].h1 = h1; s_gdef[s_gdef_n].h2 = h2; s_gdef[s_gdef_n].n = 1; s_gdef[s_gdef_n].by_soldier = soldier && !s_gdef_self;
    s_gdef_n++;
    fprintf(stderr, "[GRENTYPE] new grenade definition %08X/%08X, owner %08X vt %08X (%s), known now %d\n", (unsigned)h1, (unsigned)h2, (unsigned)owner,
            (unsigned)(owner >= 0x10000u && owner < 0x90000000u ? MEM32(owner) : 0u), soldier ? "soldier" : "player or other", s_gdef_n);
}

/* ---- Warning icons for enemy grenades (row "Enemy grenade icon" under Enemy grenades, ini enemy_grenade_icon, env
 * RECOMP_ENEMY_GRENADE_ICON; default on). Every grenade our throw makes gets its own triangle on a ring round the screen centre, at the
 * bearing of the grenade relative to where the player looks (player yaw at pc+0x110, larger = left; forward = yaw + 90 deg, see AIMFIX).
 * Icons that would overlap are spread apart along the ring. A grenade is followed until its vtable leaves the live-grenade class
 * (0x323B70, i.e. it went off) or 6 s pass. Drawing is in screen_fx.c (the overlay thread), so it costs the game thread one call. */
#define EW_N 12
typedef struct { uint32_t obj; int off; float t0, radius; } EgWarn;
static EgWarn s_ew[EW_N];
static int s_egwarn = -1;
extern void recomp_screenfx_warn(int n, const float *xyd, float size);

int game_egwarn_get(void)
{
    if (s_egwarn < 0) {
        const char *e = getenv("RECOMP_ENEMY_GRENADE_ICON");
        s_egwarn = e && *e ? (atoi(e) != 0) : 1;
    }
    return s_egwarn;
}
void game_egwarn_set(int on)
{
    s_egwarn = on ? 1 : 0;
}

/* The spawner reserves a projectile slot FIRST and only then searches its definition table (base [0x3C2F40+4], count [+0xC], stride
 * 0x5C, hash in the entry's first word); a missing definition returns 0 WITHOUT giving the slot back (read from sub_00182050, and his
 * 2026-11-27 log: Stick and Mk2 are not loaded in a British level, every try leaked 2 slots, after ~7 throws the pool was full and
 * nothing could spawn, his own grenades included). So a definition is only used when the table really holds it. */
static uint32_t eg_def_entry(uint32_t h1)
{
    uint32_t base = MEM32(0x3C2F40u + 4u), cnt = MEM32(0x3C2F40u + 0xCu), i;
    if (!eg_guest_ok(base) || cnt == 0u || cnt > 4096u)
        return 0;
    for (i = 0; i < cnt; i++)
        if (MEM32(base + i * 0x5Cu) == h1)
            return base + i * 0x5Cu;
    return 0;
}
static int eg_def_present(uint32_t h1)
{
    return eg_def_entry(h1) != 0;
}
/* The definition entry (0x5C bytes) holds the field BlastRadius at +0x4C: the definition's property setter sub_00185AC0 stores the
 * value of the hash D28AC85F (= CRC32 "BlastRadius") there, and sub_00088880 reads "Damage" + "BlastRadius" to build the explosion.
 * World units are metres (gravity 10 u/s^2 measured). Anything outside 1..80 is not trusted and the fallback is used. */
static float eg_blast_radius(uint32_t h1)
{
    uint32_t e = eg_def_entry(h1);
    float r = e ? eg_f(e + 0x4Cu) : 0.0f;
    return (r >= 1.0f && r <= 80.0f) ? r : 10.0f;
}
static float s_eg_last_radius = 10.0f;     /* blast radius of the definition the last throw used */

static int egwarn_live(void)                  /* grenades of ours still in the air; also forgets the ones that went off */
{
    int i, n = 0;
    for (i = 0; i < EW_N; i++) {
        EgWarn *w = &s_ew[i];
        if (!w->obj)
            continue;
        if (s_gt < w->t0 || s_gt - w->t0 > 6.0f || !eg_guest_ok(w->obj) || MEM32(w->obj) != 0x323B70u)
            w->obj = 0;
        else
            n++;
    }
    return n;
}

static void egwarn_add(uint32_t obj)
{
    int i, slot = 0, off = -1;
    float oldest = 1e30f;
    uint32_t o;
    for (o = 0x40; o < 0x400; o += 4) {         /* the position word: the one that holds the spawn point (same scan as the flight tracker) */
        float x = eg_f(obj + o), y = eg_f(obj + o + 4), z = eg_f(obj + o + 8);
        if (fabsf(x - s_last_spawn_pos[0]) < 0.6f && fabsf(y - s_last_spawn_pos[1]) < 0.6f && fabsf(z - s_last_spawn_pos[2]) < 0.6f &&
            (fabsf(x) > 0.5f || fabsf(y) > 0.5f)) {
            off = (int)o;
            break;
        }
    }
    for (i = 0; i < EW_N; i++)
        if (!s_ew[i].obj) { slot = i; break; }
        else if (s_ew[i].t0 < oldest) { oldest = s_ew[i].t0; slot = i; }
    s_ew[slot].obj = obj;
    s_ew[slot].off = off;
    s_ew[slot].t0 = s_gt;
    s_ew[slot].radius = s_eg_last_radius;
}

static void egwarn_tick(void)
{
    float pp[3], yaw, fx, fy, a[EW_N * 3], th[EW_N], dg[EW_N];
    int i, j, n = 0, pass;
    uint32_t pc;
    if (!game_egwarn_get() || game_egren_get() <= 0 || game_split_mode() || game_freecam_active())
        return;
    pc = game_pc_get();
    if (pc < 0x80000000u || !eg_player_pos(pp))
        return;
    yaw = eg_f(pc + 0x110) + 1.5707963f;
    fx = cosf(yaw); fy = sinf(yaw);
    for (i = 0; i < EW_N; i++) {
        EgWarn *w = &s_ew[i];
        float dx, dy, age;
        if (!w->obj)
            continue;
        age = s_gt - w->t0;
        if (age < 0.0f || age > 6.0f || !eg_guest_ok(w->obj) || MEM32(w->obj) != 0x323B70u) {
            w->obj = 0;
            continue;
        }
        if (w->off < 0)
            continue;
        {   /* the icon belongs to the blast: only while the player is inside its radius (3D distance) */
            float ex = eg_f(w->obj + (uint32_t)w->off) - pp[0], ey = eg_f(w->obj + (uint32_t)w->off + 4) - pp[1], ez = eg_f(w->obj + (uint32_t)w->off + 8) - pp[2];
            if (ex * ex + ey * ey + ez * ez > w->radius * w->radius)
                continue;
        }
        dx = eg_f(w->obj + (uint32_t)w->off) - pp[0];
        dy = eg_f(w->obj + (uint32_t)w->off + 4) - pp[1];
        th[n] = atan2f(dx * fy - dy * fx, dx * fx + dy * fy);       /* right component over forward component: 0 ahead, +90 deg right */
        dg[n] = age / 4.7f > 1.0f ? 1.0f : age / 4.7f;
        n++;
    }
    if (!n)
        return;
    for (i = 1; i < n; i++) {                                       /* sort by bearing, then push neighbours apart (min 0.24 rad) */
        float t = th[i], d = dg[i];
        for (j = i - 1; j >= 0 && th[j] > t; j--) { th[j + 1] = th[j]; dg[j + 1] = dg[j]; }
        th[j + 1] = t; dg[j + 1] = d;
    }
    for (pass = 0; pass < 6 && n > 1; pass++)
        for (i = 1; i < n; i++)
            if (th[i] - th[i - 1] < 0.24f) {
                float push = (0.24f - (th[i] - th[i - 1])) * 0.5f;
                th[i] += push; th[i - 1] -= push;
            }
    for (i = 0; i < n; i++) {
        a[3 * i] = th[i]; a[3 * i + 1] = 0.0f; a[3 * i + 2] = dg[i];
    }
    recomp_screenfx_warn(n, a, 0.065f);
}

static void egren_throw(EgShooter *e, const float *pp, float dist, int form)
{
    static unsigned nlog;
    uint32_t owner = e->obj;
    char tag = 'A';
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi,
             s_ebp = g_ebp, s_sehebp = g_seh_ebp, s_esp = esp, base, posb, dirb, obj;
    RecompXmm s_x[8];
    double s_fps[8];
    int s_fpt = g_fp_top, k;
    float hx = pp[0] - e->pos[0], hy = pp[1] - e->pos[1], hd = sqrtf(hx * hx + hy * hy), elev, power, ce, se, fuse = 5.0f;     /* [5] is 5.0 in every logged player throw; enemy bullets carry their speed here, so it may be the launch speed */
    float v[8];
    uint32_t w;
    if (hd < 0.5f)
        return;
    hx /= hd; hy /= hd;
    (void)form;
    elev = 0.70f;                                           /* about 40 degrees, like the player's flat-look throws (z 0.68) */
    power = 0.35f + dist / 40.0f;
    if (power > 1.0f) power = 1.0f;
    ce = cosf(elev); se = sinf(elev);
    s_x[0] = g_xmm0; s_x[1] = g_xmm1; s_x[2] = g_xmm2; s_x[3] = g_xmm3; s_x[4] = g_xmm4; s_x[5] = g_xmm5; s_x[6] = g_xmm6; s_x[7] = g_xmm7;
    for (k = 0; k < 8; k++)
        s_fps[k] = g_fp_stack[k];
    base = (esp - 0x200u) & ~0xFu;
    posb = base;
    dirb = base + 0x10u;
    v[0] = e->pos[0] + hx * 0.4f; v[1] = e->pos[1] + hy * 0.4f; v[2] = e->pos[2] + 0.2f; v[3] = 0.0f;
    v[4] = ce * hx; v[5] = ce * hy; v[6] = se; v[7] = 0.0f;
    for (k = 0; k < 4; k++) { memcpy(&w, &v[k], 4); MEM32(posb + 4u * (uint32_t)k) = w; }
    for (k = 0; k < 4; k++) { memcpy(&w, &v[4 + k], 4); MEM32(dirb + 4u * (uint32_t)k) = w; }
    esp = base - 0x40u;
    {
        int pick = -1, nb = 0, i, tr;
        uint32_t sv_esp = esp;
        for (i = 0; i < s_gdef_n; i++)
            if (s_gdef[i].by_soldier) nb++;
        if (nb) {                                           /* a soldier-thrown definition is the right one for this level's enemies */
            int want = (int)(eg_rand01() * (float)nb) % nb;
            for (i = 0; i < s_gdef_n; i++)
                if (s_gdef[i].by_soldier && want-- == 0) { pick = i; break; }
        } else {
            pick = (int)(eg_rand01() * (float)s_gdef_n) % s_gdef_n;
        }
        obj = 0;
        for (tr = 0; tr < s_gdef_n && !obj; tr++) {
            int di = (pick + tr) % s_gdef_n;
            if (!eg_def_present(s_gdef[di].h1))             /* never ask the spawner for a definition that is not there: it leaks a slot */
                continue;
            esp = sv_esp;
            PUSH32(esp, 0xFFFFFFFFu);                       /* [9] */
            PUSH32(esp, owner);                             /* [8] owner: the soldier */
            memcpy(&w, &power, 4); PUSH32(esp, w);          /* [7] throw strength (the player's logged 0.08 .. 1.0) */
            PUSH32(esp, 9u);                                /* [6] type: thrown grenade */
            memcpy(&w, &fuse, 4); PUSH32(esp, w);           /* [5] fuse */
            PUSH32(esp, dirb);                              /* [4] direction */
            PUSH32(esp, posb);                              /* [3] start position */
            PUSH32(esp, 0u);                                /* [2] */
            PUSH32(esp, s_gdef[di].h2);                     /* [1] definition hash, second half */
            PUSH32(esp, s_gdef[di].h1);                     /* [0] definition hash, first half */
            PUSH32(esp, 0x0018A000u);                       /* return address (only read by the logging hooks) */
            g_ecx = 0x3C2F40u;
            s_gdef_self = 1;
            RECOMP_ABI_CALL(0x00182050u, sub_00182050);
            s_gdef_self = 0;
            obj = g_eax;
            if (obj)
                s_eg_last_radius = eg_blast_radius(s_gdef[di].h1);
            if (!obj && nlog < 40)
                fprintf(stderr, "[EGREN] spawner returned 0 for definition %08X (pool full?)\n", (unsigned)s_gdef[di].h1);
            if (!obj) {                                     /* the registers hold results: put the caller's back before the next try */
                g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
                g_ebp = s_ebp; g_seh_ebp = s_sehebp;
            }
        }
        if (obj && nlog < 40)
            fprintf(stderr, "[EGREN] used definition %08X/%08X, BlastRadius %.2f (raw %g)\n", (unsigned)s_gdef[(pick + tr - 1) % s_gdef_n].h1, (unsigned)s_gdef[(pick + tr - 1) % s_gdef_n].h2, (double)s_eg_last_radius, (double)eg_f(eg_def_entry(s_gdef[(pick + tr - 1) % s_gdef_n].h1) + 0x4Cu));
    }
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; g_seh_ebp = s_sehebp; esp = s_esp;
    g_xmm0 = s_x[0]; g_xmm1 = s_x[1]; g_xmm2 = s_x[2]; g_xmm3 = s_x[3]; g_xmm4 = s_x[4]; g_xmm5 = s_x[5]; g_xmm6 = s_x[6]; g_xmm7 = s_x[7];
    for (k = 0; k < 8; k++)
        g_fp_stack[k] = s_fps[k];
    g_fp_top = s_fpt;
    /* The game derives the launch velocity from the owner through virtual calls that a soldier answers differently from the player (his
     * 2026-11-19 test: the grenades flew past him at 40..70 units/s, one straight up, and landed more than 10 m behind). The object keeps
     * its velocity at +0x100 (units per 1/60 s tick, measured), so it is replaced by a ballistic arc that lands near the player. */
    if (obj && eg_guest_ok(obj) && MEM32(obj) == 0x323B70u) {
        const float g = 10.0f;                              /* measured from the flight samples: vertical speed drops 10 units per second */
        float ang = eg_rand01() * 6.2831853f, rr = 1.0f + eg_rand01() * 2.5f;
        float tx = pp[0] + cosf(ang) * rr, ty = pp[1] + sinf(ang) * rr, tz = pp[2] + 0.2f;
        float dx = tx - v[0], dy = ty - v[1], d = sqrtf(dx * dx + dy * dy), h = tz - v[2], th = 0.78f, den, vv, vel[3], old[3];
        int tries;
        old[0] = eg_f(obj + 0x100); old[1] = eg_f(obj + 0x104); old[2] = eg_f(obj + 0x108);
        if (d < 1.0f) d = 1.0f;
        for (tries = 0; tries < 3; tries++) {               /* 45 degrees; steeper when the target is high above the thrower */
            den = 2.0f * cosf(th) * cosf(th) * (d * tanf(th) - h);
            if (den >= 1.0f)
                break;
            th += 0.25f;
        }
        den = 2.0f * cosf(th) * cosf(th) * (d * tanf(th) - h);
        vv = den >= 1.0f ? sqrtf(g * d * d / den) : 25.0f;
        if (vv < 5.0f) vv = 5.0f;
        if (vv > 32.0f) vv = 32.0f;
        vel[0] = vv * cosf(th) * dx / d / 60.0f;
        vel[1] = vv * cosf(th) * dy / d / 60.0f;
        vel[2] = vv * sinf(th) / 60.0f;
        for (k = 0; k < 3; k++) { memcpy(&w, &vel[k], 4); MEM32(obj + 0x100u + 4u * (uint32_t)k) = w; }
        if (nlog < 40)
            fprintf(stderr, "[EGREN] velocity: game gave (%.3f %.3f %.3f)/tick, set speed %.1f at %.0f deg to land %.1f from the player (distance %.1f, height %.1f)\n",
                    (double)old[0], (double)old[1], (double)old[2], (double)vv, (double)(th * 57.29578f), (double)rr, (double)d, (double)h);
    }
    eg_track_add(obj, tag);
    if (obj && eg_guest_ok(obj))
        egwarn_add(obj);
    if (nlog < 3 && obj) {
        uint32_t vt = MEM32(obj);
        fprintf(stderr, "[EGDUMP] our grenade: proj %08X vtable %08X slots 118:%X 15C:%X 160:%X 178:%X\n", (unsigned)obj, (unsigned)vt,
                (unsigned)MEM32(vt + 0x118), (unsigned)MEM32(vt + 0x15C), (unsigned)MEM32(vt + 0x160), (unsigned)MEM32(vt + 0x178));
        eg_dump("proj", obj, 0xE0, 0x230);
    }
    if (nlog++ < 40)
        fprintf(stderr, "[EGREN] form %c owner %08X vt %08X t %.2f soldier %08X dist %.1f power %.2f elev %.2f from (%.1f %.1f %.1f) to (%.1f %.1f %.1f) object %08X\n",
                tag, (unsigned)owner, (unsigned)MEM32(owner), s_gt, (unsigned)e->obj, (double)dist, (double)power, (double)elev, (double)e->pos[0], (double)e->pos[1], (double)e->pos[2],
                (double)pp[0], (double)pp[1], (double)pp[2], (unsigned)obj);
}

static void egren_tick(void)
{
    static const float k_cd[4] = { 0.0f, 10.0f, 5.0f, 2.5f };       /* seconds between two throws by anybody; each soldier waits 9 s */
    static const int k_cap[4] = { 0, 2, 3, 5 };                      /* grenades of ours in the air at once */
    int lvl = game_egren_get(), i, best = -1;
    float pp[3], bestd = 1e30f;
    static float next_status = 10.0f;
    eg_track_tick();
    eg_watch_tick();
    { extern void game_xl_poll(void); game_xl_poll(); }
    whiz_tick();
    egwarn_tick();
    if (lvl <= 0 || game_split_mode())
        return;
    if (s_gt >= next_status) {                /* a status line every 10 s: shows what the picker sees even when nothing is thrown */
        int known = 0, fresh = 0;
        for (i = 0; i < EG_N; i++)
            if (s_eg[i].obj) {
                known++;
                if (s_gt - s_eg[i].t <= 6.0f) fresh++;
            }
        fprintf(stderr, "[EGREN] status t %.1f level %d: shooters known %d (shot in the last 6 s: %d), shots noted %u, allies skipped %u, rejected old %u dead %u cooldown %u range %u, throws %u\n",
                s_gt, lvl, known, fresh, s_eg_stat[1], s_eg_stat[0], s_eg_stat[2], s_eg_stat[3], s_eg_stat[4], s_eg_stat[5], s_eg_stat[6]);
        next_status = s_gt + 10.0f;
    }
    if (egwarn_live() >= k_cap[lvl])
        return;
    if (s_gt - s_eg_global_last < s_eg_cd_cur)
        return;
    if (!eg_player_pos(pp))
        return;
    for (i = 0; i < EG_N; i++) {
        EgShooter *e = &s_eg[i];
        float dx, dy, dz, d, score;
        if (!e->obj)
            continue;
        if (s_gt - e->t > 6.0f || s_gt < e->t) { s_eg_stat[2]++; continue; }
        if (s_gt - e->last_throw < 9.0f) { s_eg_stat[4]++; continue; }
        if (!eg_guest_ok(e->obj) || !eg_alive(e->obj)) { s_eg_stat[3]++; continue; }
        dx = pp[0] - e->pos[0]; dy = pp[1] - e->pos[1]; dz = pp[2] - e->pos[2];
        d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d < 8.0f || d > 28.0f) { s_eg_stat[5]++; continue; }
        score = fabsf(d - 16.0f);
        if (score < bestd) { bestd = score; best = i; }
    }
    if (best < 0)
        return;
    {
        EgShooter *e = &s_eg[best];
        float dx = pp[0] - e->pos[0], dy = pp[1] - e->pos[1], dz = pp[2] - e->pos[2];
        egren_throw(e, pp, sqrtf(dx * dx + dy * dy + dz * dz), s_eg_form++ % 3);
        e->last_throw = s_gt;
        s_eg_stat[6]++;
        s_eg_thrown_t = s_gt;
        s_eg_blast_n = 0;
        s_eg_aim[0] = pp[0]; s_eg_aim[1] = pp[1]; s_eg_aim[2] = pp[2];
        s_eg_start[0] = e->pos[0]; s_eg_start[1] = e->pos[1]; s_eg_start[2] = e->pos[2];
        s_eg_global_last = s_gt;
        s_eg_cd_cur = k_cd[lvl] * (0.75f + 0.5f * eg_rand01());
    }
}


static void smoke_bullet_filter(uint32_t sp);   /* smoke.c: enemy bullets aimed through a smoke cloud miss */
static void grenade_cd_spawn(uint32_t sp)
{
    extern volatile int s_air_spawning;
    if (s_air_spawning)
        return;                         /* an air strike bomb (airstrike.c): no countdown, no warnings */
    smoke_bullet_filter(sp);
    whiz_note(sp);
    egren_note(sp);
    if (MEM32(sp) == 0x0009F3A5u)
        s_gun_t = s_gt;
    uint32_t owner = MEM32(sp + 4 + 32);
    if (MEM32(sp + 4 + 24) != 9u)
        return;
    if ((MEM32(sp + 4) == 0xDB22A675u || (MEM32(sp + 4) == 0x6FE2B321u && ed_all_weapons())) &&
        getenv("RECOMP_MP_BAZOOKA_TEST")) {
        game_m9_queue_active = 1;
        m9_spawn_time = s_gt;
        fprintf(stderr, "[M9] rocket t=%.3f\n", (double)s_gt);
    }
    grenade_def_learn(MEM32(sp + 4), MEM32(sp + 8), owner);
    if (game_pc_get() >= 0x80000000u && owner >= game_pc_get() && owner < game_pc_get() + 0x100)
        game_hud_wake();                                /* the player's throw */
    if (eg_guest_ok(MEM32(sp + 4 + 12))) {
        uint32_t pv = MEM32(sp + 4 + 12);
        s_last_spawn_pos[0] = eg_f(pv); s_last_spawn_pos[1] = eg_f(pv + 4); s_last_spawn_pos[2] = eg_f(pv + 8);
    }
    {   /* AI-GRENADE: who throws grenades (player or soldier) and from where; at most 60 lines, only for the grenade definition */
        static unsigned nlog;
        if (nlog < 60) {
            int j;
            int ply = game_pc_get() >= 0x80000000u && owner >= game_pc_get() && owner < game_pc_get() + 0x100;
            nlog++;
            fprintf(stderr, "[GRENSPAWN] t %.2f owner %08X vt %08X %s stack:", s_gt, owner, (owner >= 0x10000u && owner < 0x90000000u) ? MEM32(owner) : 0u, ply ? "PLAYER" : "OTHER");
            for (j = 0; j < 64; j++) {
                uint32_t v = MEM32(sp + (uint32_t)(j * 4));
                if (v >= 0x11000u && v < 0x2D8280u)
                    fprintf(stderr, " %X", (unsigned)v);
            }
            fprintf(stderr, "\n");
            fprintf(stderr, "[GRENSPAWN]   args:");           /* template for a script-made throw: the spawner's arguments, and what the pointers hold */
            for (j = 0; j < 12; j++) {
                uint32_t v = MEM32(sp + 4 + (uint32_t)(j * 4));
                float f0 = 0, f1 = 0, f2 = 0, f3 = 0;
                if ((v >= 0x10000u && v < 0x04000000u) || (v >= 0x80000000u && v < 0x84000000u)) {
                    uint32_t w;
                    w = MEM32(v); memcpy(&f0, &w, 4);
                    w = MEM32(v + 4); memcpy(&f1, &w, 4);
                    w = MEM32(v + 8); memcpy(&f2, &w, 4);
                    w = MEM32(v + 12); memcpy(&f3, &w, 4);
                    fprintf(stderr, " [%d]%08X->(%g %g %g %g)", j, v, (double)f0, (double)f1, (double)f2, (double)f3);
                } else {
                    memcpy(&f0, &v, 4);
                    fprintf(stderr, " [%d]%08X(%g)", j, v, (double)f0);
                }
            }
            fprintf(stderr, "\n");
        }
    }
    if (!(game_pc_get() >= 0x80000000u && owner >= game_pc_get() && owner < game_pc_get() + 0x100))
        return;
    {   /* only a hand grenade (Mills / Stick / Mk2) starts the countdown: a bazooka rocket or a planted charge is also a type 9 spawn by the player */
        uint32_t h1 = MEM32(sp + 4), h2 = MEM32(sp + 8);
        int k, hand = 0;
        for (k = 0; k < 3; k++)
            if (s_gdef[k].h1 == h1 && s_gdef[k].h2 == h2)
                hand = 1;
        int held = game_held_weapon_grenade();
        if (!hand && held == 1)         /* a quick throw can carry another definition pair: a grenade in the hands at the spawn is a grenade throw */
            hand = 1;
        {
            static unsigned nrej;
            if (nrej < 40) {
                nrej++;
                fprintf(stderr, "[GRENTIMER] t %.2f spawn %08X/%08X held=%d -> %s\n", s_gt, (unsigned)h1, (unsigned)h2, held, hand ? "grenade" : "not a grenade");
            }
        }
        if (!hand) {
            s_gren_end = 0.0f;          /* a pin pull that turned into a rocket / charge is not a grenade */
            g_equipped = 0;
            return;
        }
    }
    s_gren_thrown = 1;
    g_equipped = 0;             /* the grenade has left the hand: a later Action (reload, use) is not a pin pull */
    s_gren_rel = s_gt;
    if (s_gren_end <= s_gt || s_gt - s_gren_press > 5.5f) {   /* no pin pull seen: a direct throw, the fuse runs 4.5 s from the spawn */
        s_gren_end = s_gt + 4.5f;
        s_gren_press = s_gt - 0.5f;
    }

    fprintf(stderr, "[GRENTIMER] throw: press age %.2f s, left %.2f s\n", s_gt - s_gren_press, s_gren_end - s_gt);
}

/* ---- Run icon: the HUD stance indicator (hudstanceindicator.cpp, vtable 0x320C68) owns three HUD images, stand / crouch /
 * prone, at +0x90 / +0x94 / +0x98. An image keeps its sheet rectangle in frame 0 at img+0x90: texture, then four floats at
 * +0x94 top (v0), +0x98 left (u0), +0x9C bottom (v1), +0xA0 right (u1); +0x73 is its dirty flag. While sprinting the "stand"
 * image is pointed at a fourth cell of the same sheet (mods\textures\eb0d3f9abd2b0110*.png has the running figure there,
 * built by tools\hud\build_stance_hd.py); when the sprint ends the stand rectangle is put back. Only with the sheet mod
 * loaded (the original sheet has nothing in that cell). The object is remembered by hooks in the generated
 * sub_0016CBD0 (load) and sub_0016D2B0 (destructor). */
int texdec_texmod_get(void);
int texmod_has(uint64_t hash);
#define HUD_SHEET_HASH 0xEB0D3F9ABD2B0110ull
#define RUN_CELL_X 144.0f
#define RUN_CELL_Y 77.0f
#define RUN_CELL_W 27.0f
#define RUN_CELL_H 57.0f
static uint32_t s_stance_obj;
static int s_run_shown;
static float s_run_idle;
static float s_stand_rect[4];

void game_stance_seen(uint32_t obj)
{
    s_stance_obj = obj;
    s_run_shown = 0;
    g_equipped = 0;             /* a mission starts: nothing is in hand, no countdown (a grenade state of the last mission must not arm on the first Action) */
    s_gren_end = 0.0f;
    s_gren_thrown = 0;
    memset(s_eg, 0, sizeof s_eg);   /* enemy grenades: no shooters known, the first throw waits a few seconds */
    s_eg_global_last = s_gt;
    s_eg_live_until = 0.0f;
    s_eg_cd_cur = 6.0f;
}

void game_stance_gone(uint32_t obj)
{
    if (obj == s_stance_obj) {
        s_stance_obj = 0;
        s_run_shown = 0;
    }
}

static void stance_run_icon(int running, float dt)
{
    static int logged;
    uint32_t obj = s_stance_obj, img, tex;
    float tw, th;
    int want;

    if (!obj)
        return;
    if (running)
        s_run_idle = 0.0f;
    else
        s_run_idle += dt;
    want = running || (s_run_shown && s_run_idle < 0.15f);           /* a short hold, so the icon does not flicker */
    if (want && !(texdec_texmod_get() && texmod_has(HUD_SHEET_HASH)))
        want = 0;
    if (want == s_run_shown)
        return;
    if (MEM32(obj) != 0x320C68u)                                     /* not a stance indicator any more */
        return;
    img = MEM32(obj + 0x90);
    if (!img || MEM32(img) != 0x31F448u || MEM32(img + 0xE0) != 0u)  /* the stand image, frame 0 */
        return;
    tex = MEM32(img + 0x90);
    if (!tex)
        return;
    tw = (float)MEM32(tex + 8);
    th = (float)MEM32(tex + 0xC);
    if (want) {
        float w, h;
        s_stand_rect[0] = MEMF(img + 0x94);
        s_stand_rect[1] = MEMF(img + 0x98);
        s_stand_rect[2] = MEMF(img + 0x9C);
        s_stand_rect[3] = MEMF(img + 0xA0);
        w = (s_stand_rect[3] - s_stand_rect[1]) * tw;
        h = (s_stand_rect[2] - s_stand_rect[0]) * th;
        if (w < 20.0f || w > 40.0f || h < 50.0f || h > 70.0f) {      /* not the 27 x 61 stand cell: the layout guess is wrong */
            if (logged < 3) {
                logged++;
                fprintf(stderr, "[STANCE] stand rect looks wrong (%.1f x %.1f px, texture %.0f x %.0f), run icon off\n", w, h, tw, th);
            }
            s_stance_obj = 0;
            return;
        }
        MEMF(img + 0x94) = RUN_CELL_Y / th;
        MEMF(img + 0x98) = RUN_CELL_X / tw;
        MEMF(img + 0x9C) = (RUN_CELL_Y + RUN_CELL_H) / th;
        MEMF(img + 0xA0) = (RUN_CELL_X + RUN_CELL_W) / tw;
    } else {
        MEMF(img + 0x94) = s_stand_rect[0];
        MEMF(img + 0x98) = s_stand_rect[1];
        MEMF(img + 0x9C) = s_stand_rect[2];
        MEMF(img + 0xA0) = s_stand_rect[3];
    }
    MEM8(img + 0x73) = 1;
    s_run_shown = want;
    if (logged < 12) {
        logged++;
        fprintf(stderr, "[STANCE] %s icon (obj %08X img %08X tex %.0fx%.0f)\n", want ? "run" : "stand", obj, img, tw, th);
    }
}

/* Slide (Recomp Settings row "Slide", ini slide, env RECOMP_SLIDE; default on): crouch while sprinting = a slide. See sprint_apply. */
static int s_slide = -1;
int game_slide_get(void)
{
    if (s_slide < 0) {
        const char *e = getenv("RECOMP_SLIDE");
        s_slide = !(e && *e == '0');
    }
    return s_slide;
}
void game_slide_set(int on)
{
    s_slide = on ? 1 : 0;
}

/* Stand-run (env RECOMP_SPRINT_STAND=0 turns it off; default on): sprint pressed while crouched or prone = stand up and run in one go,
 * instead of the crouched / prone body running with the run animation. The soldier's stance is at +0x3F8 (0 prone, 1 crouch, 2 stand;
 * the same numbers sub_0011F170 = SetStance(stance, force) takes, thiscall ret 8; it keeps +0x1C0 bit 0 = crouched and bit 31 = prone
 * in step and does its own "is there room to stand" test, returning 0 when blocked). The press opens a short window; the first call
 * inside it with the stick forward asks for stance 2. A press made while standing opens nothing, so crouch-while-sprinting stays the slide. */
static int s_sprint_sliding;                /* the slide (sprint_apply) is running: do not stand the player up under it */

static void sprint_set_stance(uint32_t sol, uint32_t stance, int *ok)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi,
             s_ebp = g_ebp, s_sehebp = g_seh_ebp, s_esp = esp;
    RecompXmm s_x[8];
    double s_fps[8];
    int s_fpt = g_fp_top, k;
    s_x[0] = g_xmm0; s_x[1] = g_xmm1; s_x[2] = g_xmm2; s_x[3] = g_xmm3; s_x[4] = g_xmm4; s_x[5] = g_xmm5; s_x[6] = g_xmm6; s_x[7] = g_xmm7;
    for (k = 0; k < 8; k++)
        s_fps[k] = g_fp_stack[k];
    g_ecx = sol;
    PUSH32(esp, 0u);                        /* [1] force: no, the call is a no-op when the stance already is the asked one */
    PUSH32(esp, stance);                    /* [0] stance: 2 stand, 1 crouch (the weapon mount crouches behind low cover) */
    PUSH32(esp, 0x0011AC60u);               /* return address (the move update, whose start this runs in) */
    RECOMP_ABI_CALL(0x0011F170u, sub_0011F170);
    *ok = (int)(g_eax & 0xFFu);
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; g_seh_ebp = s_sehebp; esp = s_esp;
    g_xmm0 = s_x[0]; g_xmm1 = s_x[1]; g_xmm2 = s_x[2]; g_xmm3 = s_x[3]; g_xmm4 = s_x[4]; g_xmm5 = s_x[5]; g_xmm6 = s_x[6]; g_xmm7 = s_x[7];
    for (k = 0; k < 8; k++)
        g_fp_stack[k] = s_fps[k];
    g_fp_top = s_fpt;
}

static void sprint_stand_up(uint32_t sol, int *ok)
{
    sprint_set_stance(sol, 2u, ok);
}

static float weight_speed(uint32_t sol, float dt);      /* weight.c, included at the end of this file */
static float weight_drain(void);
static void weight_overlay(void);
int game_weight_get(void);

static double rl_ms(void);
static void split_sprint(uint32_t who){
    extern volatile int winter_mp_run[4];
    static struct {uint32_t who;double last;float energy;int tired;} run[4];
    int port=-1;
    DWORD stamp=GetTickCount();
    for(int i=0;i<4;i++){
        if(s_look_who[i]==who && stamp-s_look_t[i]<1000) port=0;
    }
    if(port<0 || recomp_menu_up())return;
    for(int i=0;i<4;i++) if(s_look_who[i]>who && stamp-s_look_t[i]<1000) port++;
    /* Prefer the game's port order when the player array is populated. */
    unsigned count=MEM32(0x3E8D54);
    for(unsigned i=0;i<count && i<4;i++){
        uint32_t obj=MEM32(0x3E8D08+4*i);
        if(obj==who || obj==who+0x30){port=(int)i;break;}
    }
    float speed,secs,recover;
    int held=mkb_sprint_query(&speed,&secs,&recover);
    if(port) held=winter_mp_run[port];
    else mkb_sprint_pad_moving(MEMF(esp+4)>.2f,run[0].tired);
    double tick=rl_ms();
    float dt=(float)((tick-run[port].last)*.001);
    if(run[port].who!=who || dt>3){
        run[port].who=who;run[port].energy=secs;run[port].tired=0;
    }
    run[port].last=tick;
    dt=fmaxf(0,fminf(.1f,dt));
    if(held && !run[port].tired && MEMF(esp+4)>.2f){
        MEMF(esp+4)*=speed; MEMF(esp+8)*=speed;
        run[port].energy=fmaxf(0,run[port].energy-dt);
        if(run[port].energy<=0){run[port].tired=1;winter_mp_run[port]=0;}
    }else{
        run[port].energy=fminf(secs,run[port].energy+dt*secs/fmaxf(.1f,recover));
        if(!held && run[port].energy>=secs*.5f)run[port].tired=0;
    }
}
static void airstrike_tick(void);          /* airstrike.c, included near the end */
static void blast_gore_tick(void);         /* blast_gore.c, included last */
static void sprint_apply_core(void)
{
    static LARGE_INTEGER freq, last;
    static float stamina = -1.0f;
    static int tired;
    LARGE_INTEGER now;
    float speed, secs, recover, dt;
    int held;

    { extern void game_hitmark_poll(void); game_hitmark_poll(); }     /* hit marker: white X = hit, red X = kill */
    if (game_split_mode()) {
        split_sprint(ecx); return;
    }
    if (!s_player || ecx != s_player)
        return;
    game_mount_root();                  /* WEAPON MOUNT: mounted = the body stays put */
    {   /* SCOPE-WALK probe: what the move update gets while a scope is up */
        extern int game_scope_up(void);
        static unsigned pn;
        static uint32_t plast;
        extern volatile int g_mkb_aim_held;
        if (pn < 30 && g_mkb_aim_held) {
            int sc = game_scope_up(), mv = MEMF(esp + 4) != 0.0f || MEMF(esp + 8) != 0.0f;
            uint32_t pst = MEM32(ecx + 0x1C0) ^ (MEM8(ecx + 0x1541) << 24) ^ (MEM8(ecx + 0x1542) << 25) ^ (sc << 3) ^ (g_mkb_aim_held << 4) ^ (mv << 5);
            if (pst != plast) {
                plast = pst;
                pn++;
                fprintf(stderr, "[SCOPEPROBE] scope %d aim %d: ret %08X flags %08X b1541 %u b1542 %u stick %.2f %.2f %.2f\n", sc, g_mkb_aim_held, MEM32(esp),
                        MEM32(ecx + 0x1C0), (unsigned)MEM8(ecx + 0x1541), (unsigned)MEM8(ecx + 0x1542),
                        (double)MEMF(esp + 4), (double)MEMF(esp + 8), (double)MEMF(esp + 12));
            }
        }
    }
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0.0f;
    last = now;
    if (dt > 0.1f)
        dt = 0.1f;                      /* a pause or a load is not rest */
    grenade_cd_tick(dt);
    egren_tick();                       /* PATCH: enemy grenades */
    airstrike_tick();                   /* PATCH: air strike (airstrike.c) */
    blast_gore_tick();                  /* PATCH: explosions dismember (blast_gore.c) */
    held = mkb_sprint_query(&speed, &secs, &recover);
    mkb_sprint_pad_moving(MEMF(esp + 4) > 0.2f, tired);
    if (stamina < 0.0f)
        stamina = secs;
    {   /* STAND-RUN: sprint pressed while crouched / prone = stand up and run (see sprint_stand_up) */
        static int was_held, ss_cfg = -1, ss_log;
        static float ss_win, ss_wait, ss_hold, ss_prone_wait = 0.45f;
        if (ss_cfg < 0) {
            const char *e = getenv("RECOMP_SPRINT_STAND");
            ss_cfg = !(e && *e == '0');
            if ((e = getenv("RECOMP_SPRINT_STAND_WAIT")) && *e && atof(e) > 0.05)
                ss_prone_wait = (float)atof(e);
        }
        {
            uint32_t stance = MEM32(ecx + 0x3F8);
            if (held && !was_held)
                ss_win = (ss_cfg && !s_sprint_sliding && (stance == 0u || stance == 1u)) ? 0.6f : 0.0f;
            else if (!held || stance == 2u)
                ss_win = 0.0f;
            else if (ss_win > 0.0f)
                ss_win -= dt;
            was_held = held;
            ss_wait -= dt;
            if (ss_win > 0.0f && ss_wait <= 0.0f && !tired && stamina > 0.0f && MEMF(esp + 4) > 0.2f && !s_sprint_sliding && !recomp_menu_up()) {
                int ok = 0;
                ss_wait = 0.1f;                                 /* a blocked stand-up (low ceiling) is asked again a little later, not every call */
                sprint_stand_up(ecx, &ok);
                if (ss_log < 12) {
                    ss_log++;
                    fprintf(stderr, "[SPRINTSTAND] stance %u -> asked stand, now %u (call returned %d)\n", (unsigned)stance, (unsigned)MEM32(ecx + 0x3F8), ok);
                }
                if (MEM32(ecx + 0x3F8) == 2u) {
                    ss_win = 0.0f;
                    if (stance == 0u)
                        ss_hold = ss_prone_wait;                /* the get-up animation (Spine_ProneToStand) plays in place, then the run starts */
                }
            }
            if (ss_hold > 0.0f) {
                ss_hold -= dt;
                if (!held || recomp_menu_up())
                    ss_hold = 0.0f;
                else {
                    float u = 1.0f - ss_hold / ss_prone_wait;   /* 0 -> 1 over the get-up: he starts moving at once and builds up to the full sprint */
                    if (u < 0.0f) u = 0.0f;
                    if (u > 1.0f) u = 1.0f;
                    MEMF(esp + 4) *= u;
                    MEMF(esp + 8) *= u;
                }
            }
        }
    }
    /* stamina bar: a vertical capsule beside the posture icon, drawn into the frame by the presenter. Fractions of the
     * picture measured on a 16:9 HUD: the icon spans y 0.81-0.93, its rifle ends at x 0.303; the capsule is 0.252 wide per height. */
    {
        int sbm = game_stambar_get();
        int sprinting = held && !tired && stamina > 0.0f && MEMF(esp + 4) > 0.2f;
        int active = sprinting || stamina < secs - 0.01f;
        extern float recomp_wide_hud_k(void);                       /* ultrawide: the HUD is pulled toward the centre (nv2a_gpu.c) */
        float hk = recomp_wide_hud_k();
        float fill = secs > 0.0f ? stamina / secs : 0.0f;
        if (recomp_menu_up()) {
            /* nothing over the menus */
        } else if (sbm == 0 || (sbm == 2 && !active)) {
            /* Stamina bar row: Hide = nothing (ring or capsule); Sprint only = only while sprinting / refilling */
        } else if (game_stamstyle_get()) {
            /* Ring style: on the compass' white line; greyed while
             * idle, gold and draining while sprinting / refilling. Box = the compass' thin black band between the white rim and the bezel (ellipse fitted to 46 points of a 2560x1440 shot: centre 406.55,1134.73, radii 212.9 x 171.1, band 5 px wide, error < 0.7%; the box adds half the band width);
             * the negative aspect asks the presenter for the ring style, a negative fill means idle. */
            float bx = 0.074668f, by = 0.66743f, bh = 0.24111f;
            if (hudlay_apply(0, &bx, &by, &bh, NULL))           /* the ring sits on the compass: it follows it */
                nv2a_gpu_hud_bar(hk > 0.0f ? bx * hk : bx, by, bh, -1.2408f, active ? fill : -1.0f);
        } else {
            /* mode 2: shown while sprinting and while it refills, gone once it is full again */
            float bx = 0.307f, by = 0.810f, bh = 0.120f;
            if (hudlay_apply(11, &bx, &by, &bh, NULL))
                nv2a_gpu_hud_bar(hk > 0.0f ? bx * hk : bx, by, bh, 0.252f, fill);
        }
    }
    { extern void game_xhstyle_tick(void); game_xhstyle_tick(); }                          /* CROSSHAIR STYLE (xh_style.c) */
    stance_run_icon(held && !tired && stamina > 0.0f && MEMF(esp + 4) > 0.2f, dt);
    { extern void game_runpose_tick(int running, float dt);                               /* RUN POSE (recomp_manual.c) */
      game_runpose_tick(held && !tired && stamina > 0.0f && MEMF(esp + 4) > 0.2f, dt); }
    { extern void game_breath_tick(int running, int tired, float dt);                     /* BREATH (game_sfx.c) */
      game_breath_tick(held && !tired && stamina > 0.0f && MEMF(esp + 4) > 0.2f, tired, dt); }
    {   /* SLIDE: crouch pressed during a sprint = a slide. The crouched step constant is 0.03 against 4.0 standing (flag bit 0 of
         * +0x1C0 = crouched), so the forward stick is scaled by 4.0/0.03 x sprint speed, then eased out. RECOMP_SLIDE=0 turns it off,
         * RECOMP_SLIDE_TIME (seconds, default 0.9) and RECOMP_SLIDE_BOOST (default 1.15, x sprint speed at the start) tune it. */
        static float slide_left, run_recent;
        static int was_crouch = -1, slide_cfg = -1;
        static float slide_time = 1.5f, slide_boost = 1.1f;
        int crouch = (int)(MEM32(ecx + 0x1C0) & 1u);
        int sprinting_now = held && !tired && stamina > 0.0f && MEMF(esp + 4) > 0.2f;
        if (slide_cfg < 0) {
            const char *e = getenv("RECOMP_SLIDE");
            slide_cfg = !(e && *e == '0');
            if ((e = getenv("RECOMP_SLIDE_TIME")) && *e && atof(e) > 0.1)
                slide_time = (float)atof(e);
            if ((e = getenv("RECOMP_SLIDE_BOOST")) && *e && atof(e) > 0.1)
                slide_boost = (float)atof(e);
        }
        run_recent = sprinting_now ? 0.3f : (run_recent > dt ? run_recent - dt : 0.0f);
        static float slide_p0[3], slide_dist = 4.0f, slide_t;
        if (slide_cfg == 1) {
            const char *e = getenv("RECOMP_SLIDE_DIST");   /* metres (game units) the slide covers, default 4 */
            if (e && *e && atof(e) > 0.5)
                slide_dist = (float)atof(e);
            slide_cfg = 2;
        }
        /* measured speed (units/s) from the position change since the last call, smoothed; the slide steers THIS number so it
         * starts at the sprint's real speed (no jump) and brakes smoothly, whatever the game's step constants do with the stick */
        static float pp[3], vmeas, vsprint, m_prev, v0, disp_last, kest = 0.01416f;
        static int pp_ok, slide_log;
        {
            float px = MEMF(ecx + 0x90), py = MEMF(ecx + 0x94), pz = MEMF(ecx + 0x98);
            if (pp_ok && dt > 0.0005f) {
                float ddx = px - pp[0], ddy = py - pp[1], ddz = pz - pp[2];
                float v = sqrtf(ddx * ddx + ddy * ddy + ddz * ddz) / dt;
                if (v < 60.0f) {                    /* a teleport / load is not a speed */
                    vmeas += (v - vmeas) * 0.35f;
                    disp_last = v * dt;
                } else {
                    disp_last = 0.0f;
                }
            }
            pp[0] = px; pp[1] = py; pp[2] = pz; pp_ok = 1;
            if (sprinting_now)
                vsprint = vmeas;
        }
        if (game_slide_get() && crouch && was_crouch == 0 && run_recent > 0.0f) {
            slide_left = slide_time;
            slide_t = 0.0f;
            slide_p0[0] = pp[0]; slide_p0[1] = pp[1]; slide_p0[2] = pp[2];
            v0 = (vsprint > 1.0f ? vsprint : 6.0f) * slide_boost;
            m_prev = 0.0f;
            run_recent = 0.0f;
            slide_log = 0;
            fprintf(stderr, "[SLIDE] start (target %.1f units, max %.2f s, sprint speed %.2f u/s, start speed %.2f)\n", (double)slide_dist, (double)slide_time, (double)vsprint, (double)v0);
        }
        was_crouch = crouch;
        if (slide_left > 0.0f) {
            float dx = MEMF(ecx + 0x90) - slide_p0[0], dy = MEMF(ecx + 0x94) - slide_p0[1], dz = MEMF(ecx + 0x98) - slide_p0[2];
            float d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (!crouch || recomp_menu_up() || !game_slide_get() || d >= slide_dist || slide_left <= dt) {
                fprintf(stderr, "[SLIDE] end: %.2f units in %.2f s (%s)\n", (double)d, (double)slide_t, d >= slide_dist ? "distance" : "time/stand");
                slide_left = 0.0f;                  /* the slide is over */
            } else {
                float f = 1.0f - d / slide_dist;    /* 1 -> 0 along the way */
                /* friction: v^2 falls in a straight line with the distance (constant braking), so it bursts off fast and
                 * glides to a stop instead of walking at one pace */
                float target = v0 * (0.08f + 0.92f * sqrtf(f > 0.0f ? f : 0.0f));
                float m;
                /* The crouched step is NOT scaled by the frame time (the standing branch multiplies by sub_00127A40's result, the
                 * crouched one does not): one call moved 3.1 units at stick 220 (log 2026-11-27). So units per call = k x stick;
                 * k is learned from the last call's real movement, and the stick is set to give target x dt of travel. */
                if (m_prev > 0.0f && slide_t > 0.0f && disp_last > 0.0f)
                    kest += (disp_last / m_prev - kest) * 0.3f;
                if (kest < 0.0005f) kest = 0.0005f;
                m = target * dt / kest;
                if (m > 60.0f) m = 60.0f;
                m_prev = m;
                if (slide_log++ < 90)
                    fprintf(stderr, "[SLIDE] t %.3f d %.2f v %.2f target %.2f stick %.1f\n", (double)slide_t, (double)d, (double)vmeas, (double)target, (double)m);
                { extern void game_slide_pose_tick(int sliding, float dt); game_slide_pose_tick(1, dt); }    /* SLIDE pose (recomp_manual.c) */
                slide_left -= dt;
                slide_t += dt;
                MEMF(esp + 4) = m;                  /* forward, even with the stick let go */
                MEMF(esp + 8) = 0.0f;               /* no sideways drift */
                s_sprint_sliding = 1;
                return;
            }
        }
        s_sprint_sliding = 0;
        { extern void game_slide_pose_tick(int sliding, float dt); game_slide_pose_tick(0, dt); }    /* not sliding: the pose blends out */
    }
    { extern volatile int snow_effort;
      snow_effort = tired ? 2 : (held && stamina > 0.0f && MEMF(esp + 4) > 0.2f); }
    if (held && !tired && stamina > 0.0f && MEMF(esp + 4) > 0.2f) {
        stamina -= dt * weight_drain();                 /* WEIGHT: a heavy load tires him faster */
        if (stamina <= 0.0f) {
            stamina = 0.0f;
            tired = 1;
            mkb_sprint_pad_moving(1, 1);
        }
        MEMF(esp + 4) = MEMF(esp + 4) * speed;
        MEMF(esp + 8) = MEMF(esp + 8) * speed;
        return;
    }
    stamina += dt * secs / recover;
    if (stamina > secs)
        stamina = secs;
    if (tired && !held && stamina >= 0.5f * secs)
        tired = 0;
}

/* WEIGHT (weight.c): the sprint code above does its work, then the stick it leaves for the move update is scaled by the load factor.
 * Not while the slide runs (the slide steers its own measured speed) and not in split-screen. */
static void sprint_apply(void)
{
    static LARGE_INTEGER wfreq, wlast;
    LARGE_INTEGER wnow;
    float wdt, f;
    uint32_t sol = ecx;
    sprint_apply_core();
    if (!game_weight_get() || !s_player || sol != s_player || game_split_mode())
        return;
    if (!wfreq.QuadPart)
        QueryPerformanceFrequency(&wfreq);
    QueryPerformanceCounter(&wnow);
    wdt = wlast.QuadPart ? (float)(wnow.QuadPart - wlast.QuadPart) / (float)wfreq.QuadPart : 0.0f;
    wlast = wnow;
    if (wdt > 0.1f)
        wdt = 0.1f;
    f = weight_speed(sol, wdt);
    weight_overlay();                                   /* the kettlebell + kilograms beside the stamina bar */
    if (s_sprint_sliding || recomp_menu_up())
        return;
    MEMF(esp + 4) *= f;
    MEMF(esp + 8) *= f;
}

/* Health regeneration variables */
static float s_health_regen_prev_hp = -1.0f;    /* the player's health at the last look */
static DWORD s_health_regen_prev_ms = 0;        /* time of the last look */
static DWORD s_health_last_damage_tick = 0;     /* tick count when last damage was taken */
static uint32_t s_health_regen_obj = 0;         /* the player object the peak below belongs to */
static float s_health_regen_peak = 0.0f;        /* highest health seen for that object = the full health */
static void health_regen_poll(void);
static float player_health_cap(uint32_t sol, float hp);
static void armor_tick(uint32_t pc);            /* armor.c, included at the end of this file */
static void smoke_tick(uint32_t pc);            /* smoke.c, included at the end of this file */
static void heal_poll(uint32_t pc);             /* heal_anim.c, included at the end of this file */
static void radio_poll(uint32_t pc);            /* radio_call.c, included at the end of this file */
static void combat_msgs_poll(uint32_t pc);      /* combat_msgs.c, included at the end of this file */

/* Full health (the reference of the regen and of Invincible). The field at +0x3B4 is NOT it: it is 0 in play (the game's own
 * setter sub_00116770 asks the character definition when that field is 0), so the highest health seen for the player is used. */
static float player_health_cap(uint32_t sol, float hp)
{
    if (sol != s_health_regen_obj) {
        s_health_regen_obj = sol;
        s_health_regen_peak = hp;
    } else if (hp > s_health_regen_peak) {
        s_health_regen_peak = hp;
    }
    return s_health_regen_peak;
}

/* Health regeneration (RECOMP_HEALTH_REGEN): if enabled, player health regenerates after 10 s of no damage.
 * Default OFF; turned on from the launcher or the F1 menu (Cheats). */
static int game_health_regen_enabled(void)
{
    return game_health_regen_get();
}

/* Health regeneration (Recomp Settings "Health regen"): after 10 s with no damage the health comes back at 2% of the
 * maximum per second. Damage = the health went down since the last look (the game's own flags do not report it). */
static void health_regen_poll(void)
{
    uint32_t sol = MEM32(0x3E8D08);
    float hp, mx;
    DWORD now, dt;
    if (!game_health_regen_enabled() || sol < 0x80000000u || sol >= 0x84000000u) {
        s_health_regen_prev_hp = -1.0f;
        return;
    }
    hp = MEMF(sol + 0x3B0);
    if (!(hp > 0.0f) || !(hp < 100000.0f)) {
        s_health_regen_prev_hp = -1.0f;
        return;
    }
    mx = player_health_cap(sol, hp);
    now = GetTickCount();
    if (s_health_last_damage_tick == 0)
        s_health_last_damage_tick = now;
    if (s_health_regen_prev_hp >= 0.0f && hp < s_health_regen_prev_hp - 0.05f)
        s_health_last_damage_tick = now;                /* took damage */
    if (hp + 0.01f < mx) {   /* only while the player is hurt: one line per 2 s, so a test run shows what happens */
        static DWORD s_log_ms;
        if (s_log_ms == 0 || now - s_log_ms >= 2000u) {
            s_log_ms = now;
            fprintf(stderr, "[REGEN] player %08X hp %.2f/%.2f quiet %u ms\n", sol, hp, mx,
                    (unsigned)(now - s_health_last_damage_tick));
        }
    }
    if (hp < mx && now - s_health_last_damage_tick >= 10000u) {
        dt = s_health_regen_prev_ms ? now - s_health_regen_prev_ms : 0;
        if (dt > 0 && dt < 1000u) {
            float add = mx * 0.02f * (float)dt / 1000.0f;
            if (add > mx - hp)
                add = mx - hp;
            if (add > 0.0f)
                MEMF(sol + 0x3B0) = hp + add;
        }
    }
    s_health_regen_prev_hp = hp;
    s_health_regen_prev_ms = now;
}

void game_patch_0011AC60(void)
{
    uint32_t ebp = 0;
    ebp = g_ebp;  /* prologue saves caller's frame */
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    double _fca = 0.0, _fcb = 0.0;
    (void)_fca; (void)_fcb;
    #define fp_push(v) do { double _fp_value = (v); \
        g_fp_top = (g_fp_top + 7u) & 7u; \
        g_fp_stack[g_fp_top] = _fp_value; } while (0)
    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)
    #define fp_top() g_fp_stack[g_fp_top]
    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]
    #define fp_st1() fp_st(1)

    sprint_apply();     /* PATCH: sprint */
loc_0011AC60: ;
    PUSH32(esp, ebp);
    ebp = esp;
    g_ebp = ebp; /* publish frame for frameless callees */
    g_seh_ebp = ebp;
    esp = esp & 0xFFFFFFF0u;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* and result */
    _fb = (uint32_t)(0xA8) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* sub source, before the write */
    esp = esp - 0xA8;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* sub result */
    PUSH32(esp, ebx);
    PUSH32(esp, esi);
    esi = ecx;
    eax = MEM32(esi + 0x1C0);
    ecx = eax;
    ecx = ecx >> 0xD;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    _fa = (uint32_t)(LO8(ecx)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(ecx), 1 (8-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0011B184; /* jne: not equal / not zero */

loc_0011AC84: ;
    xmm0 = XMM_ZERO(); /* xorps self = zero */
    edx = eax;
    edx = edx >> 0xB;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    _fa = (uint32_t)(LO8(edx)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(edx), 1 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0011ACA0; /* je: equal / zero */

loc_0011AC91: ;
    MEMF(ebp + 0x10) = xmm0.f[0]; /* movss */
    MEMF(ebp + 8) = xmm0.f[0]; /* movss */
    MEMF(ebp + 0xC) = xmm0.f[0]; /* movss */

loc_0011ACA0: ;
    eax = eax >> 0x12;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(eax), 1 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0011ACE5; /* je: equal / zero */

loc_0011ACA7: ;
    xmm1 = XMM_SCALAR(MEMF(ebp + 0xC)); /* movss */
    eax = MEM32(esi);
    MEMF(esi + 0x430) = xmm1.f[0]; /* movss */
    xmm1 = XMM_SCALAR(MEMF(ebp + 8)); /* movss */
    ecx = MEM32(esi + 0x430);
    MEMF(esi + 0x434) = xmm1.f[0]; /* movss */
    edx = MEM32(esi + 0x434);
    if (game_aim_walk_keep(esi)) {      /* PATCH: walk while aiming - the aim handler leans with this stick, so it gets none */
        if (fabsf(MEMF(esi + 0x430)) > 0.2f || fabsf(MEMF(esi + 0x434)) > 0.2f)
            g_aim_walk_ms = GetTickCount();     /* read by game_sway_take (game_sfx.c): the walk shake */
        MEM32(esi + 0x430) = 0; MEM32(esi + 0x434) = 0; ecx = 0; edx = 0;
    }
    { uint32_t _icall_esp = g_esp;
    PUSH32(esp, ecx);
    PUSH32(esp, edx);
    ecx = esi;
    if (!game_aim_walk_keep(esi)) {     /* PATCH: walk while aiming - the game hands the stick to the aim handler and zeroes it here */
    MEMF(ebp + 0xC) = xmm0.f[0]; /* movss */
    MEMF(ebp + 8) = xmm0.f[0]; /* movss */
    }
    { uint32_t _icall_target = MEM32(eax + 0x150); PUSH32(esp, 0x0011ACE3u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0011ACDDu); } /* indirect call */
    }

loc_0011ACE3: ;
    goto loc_0011ACF5;

loc_0011ACE5: ;
    MEMF(esi + 0x430) = xmm0.f[0]; /* movss */
    MEMF(esi + 0x434) = xmm0.f[0]; /* movss */

loc_0011ACF5: ;
    eax = MEM32(esi);
    ecx = esi;
    { uint32_t _icall_esp = g_esp;
    { uint32_t _icall_target = MEM32(eax + 0x10C); PUSH32(esp, 0x0011ACFFu); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0011ACF9u); } /* indirect call */
    }

loc_0011ACFF: ;
    MEMF(esp + 0xC) = (float)fp_top(); fp_pop(); /* fstp */
    _fa = (uint32_t)(MEM8(esi + 0x1C0)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test MEM8(esi + 0x1C0), 1 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0011AD4E; /* je: equal / zero */

loc_0011AD0C: ;
    xmm3 = XMM_ZERO(); /* xorps self = zero */
    xmm2 = XMM_SCALAR(MEMF(ebp + 8)); /* movss */
    _fca = xmm3.f[0]; _fcb = xmm2.f[0]; /* comiss */
    xmm1 = XMM_SCALAR(MEMF(esp + 0xC)); /* movss */
    xmm0 = XMM_SCALAR(MEMF(0x376168)); /* movss */
    if ((_fca > _fcb)) goto loc_0011AD2F; /* ja: above (unsigned >) (xmm3.f[0] vs xmm2.f[0]) */

loc_0011AD27: ;
    xmm0 = XMM_SCALAR(MEMF(0x376164)); /* movss */

loc_0011AD2F: ;
    xmm0.f[0] = xmm0.f[0] * xmm1.f[0]; /* mulss */
    xmm0.f[0] = xmm0.f[0] * xmm2.f[0]; /* mulss */
    MEMF(ebp + 8) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(0x37616C)); /* movss */
    MEMF(ebp + 0x10) = xmm3.f[0]; /* movss */
    goto loc_0011ADE6;

loc_0011AD4E: ;
    ecx = MEM32(esi + 0x1C0);
    ecx = ecx >> 0x1F;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    _fa = (uint32_t)(LO8(ecx)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(ecx), 1 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0011AD9B; /* je: equal / zero */

loc_0011AD5C: ;
    xmm3 = XMM_ZERO(); /* xorps self = zero */
    xmm2 = XMM_SCALAR(MEMF(ebp + 8)); /* movss */
    _fca = xmm3.f[0]; _fcb = xmm2.f[0]; /* comiss */
    xmm1 = XMM_SCALAR(MEMF(esp + 0xC)); /* movss */
    xmm0 = XMM_SCALAR(MEMF(0x376178)); /* movss */
    if ((_fca > _fcb)) goto loc_0011AD7F; /* ja: above (unsigned >) (xmm3.f[0] vs xmm2.f[0]) */

loc_0011AD77: ;
    xmm0 = XMM_SCALAR(MEMF(0x376174)); /* movss */

loc_0011AD7F: ;
    xmm0.f[0] = xmm0.f[0] * xmm1.f[0]; /* mulss */
    xmm0.f[0] = xmm0.f[0] * xmm2.f[0]; /* mulss */
    MEMF(ebp + 8) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(0x37617C)); /* movss */
    MEMF(ebp + 0x10) = xmm3.f[0]; /* movss */
    goto loc_0011ADE6;

loc_0011AD9B: ;
    ecx = esi + 0x13D4;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011ADA6u); RECOMP_ABI_CALL(0x00127A40u, sub_00127A40); /* call 0x00127A40 */

loc_0011ADA6: ;
    fp_top() = RECOMP_FP_PC(fp_top() * MEMF(esp + 0xC)); /* fmul dword ptr [esp + 0xc] */
    xmm0 = XMM_ZERO(); /* xorps self = zero */
    xmm2 = XMM_SCALAR(MEMF(ebp + 8)); /* movss */
    MEMF(esp + 0xC) = (float)fp_top(); fp_pop(); /* fstp */
    _fca = xmm0.f[0]; _fcb = xmm2.f[0]; /* comiss */
    xmm1 = XMM_SCALAR(MEMF(esp + 0xC)); /* movss */
    xmm0 = XMM_SCALAR(MEMF(0x37614C)); /* movss */
    if ((_fca > _fcb)) goto loc_0011ADD1; /* ja: above (unsigned >) (xmm0.f[0] vs xmm2.f[0]) */

loc_0011ADC9: ;
    xmm0 = XMM_SCALAR(MEMF(0x376148)); /* movss */

loc_0011ADD1: ;
    xmm0.f[0] = xmm0.f[0] * xmm1.f[0]; /* mulss */
    xmm0.f[0] = xmm0.f[0] * xmm2.f[0]; /* mulss */
    MEMF(ebp + 8) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(0x376150)); /* movss */

loc_0011ADE6: ;
    edx = MEM32(ebp + 0x10);
    eax = MEM32(ebp + 8);
    xmm0.f[0] = xmm0.f[0] * xmm1.f[0]; /* mulss */
    xmm0.f[0] = xmm0.f[0] * MEMF(ebp + 0xC); /* mulss */
    PUSH32(esp, edx);
    MEMF(ebp + 0xC) = xmm0.f[0]; /* movss */
    ecx = MEM32(ebp + 0xC);
    PUSH32(esp, eax);
    PUSH32(esp, ecx);
    ecx = esi;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011AE07u); RECOMP_ABI_CALL(0x00113E40u, sub_00113E40); /* call 0x00113E40 */

loc_0011AE07: ;
    eax = MEM32(esi + 0x1C0);
    edx = eax;
    edx = edx >> 0x12;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    _fa = (uint32_t)(LO8(edx)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(edx), 1 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0011AE3E; /* je: equal / zero */

loc_0011AE17: ;
    xmm0 = XMM_SCALAR(MEMF(0x376188)); /* movss */
    xmm1 = xmm0; /* movaps */
    xmm0.f[0] = xmm0.f[0] * MEMF(ebp + 8); /* mulss */
    xmm1.f[0] = xmm1.f[0] * MEMF(ebp + 0xC); /* mulss */
    MEMF(ebp + 8) = xmm0.f[0]; /* movss */
    xmm0 = XMM_ZERO(); /* xorps self = zero */
    MEMF(ebp + 0xC) = xmm1.f[0]; /* movss */
    MEMF(ebp + 0x10) = xmm0.f[0]; /* movss */

loc_0011AE3E: ;
    eax = eax >> 4;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* shift result */
    ebx = 0; /* xor self */
    _fa = (uint32_t)(ebx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* xor result */
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(eax), 1 (8-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0011AFBF; /* jne: not equal / not zero */

loc_0011AE4B: ;
    xmm0 = XMM_SCALAR(MEMF(ebp + 0x10)); /* movss */
    _fca = xmm0.f[0]; _fcb = MEMF(0x3210B0); /* comiss */
    if ((_fca <= _fcb || (_fca != _fca || _fcb != _fcb))) goto loc_0011AFBF; /* jbe: below or equal (unsigned <=) (xmm0.f[0] vs MEMF(0x3210B0)) */

loc_0011AE5D: ;
    eax = MEM32(esi);
    { uint32_t _icall_esp = g_esp;
    PUSH32(esp, 4);
    ecx = esi;
    { uint32_t _icall_target = MEM32(eax + 0x5C); PUSH32(esp, 0x0011AE66u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0011AE63u); } /* indirect call */
    }

loc_0011AE66: ;
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0011AFB7; /* je: equal / zero */

loc_0011AE6E: ;
    edx = MEM32(esi);
    ecx = esi;
    { uint32_t _icall_esp = g_esp;
    { uint32_t _icall_target = MEM32(edx + 0xE8); PUSH32(esp, 0x0011AE78u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0011AE72u); } /* indirect call */
    }

loc_0011AE78: ;
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0011AFB7; /* je: equal / zero */

loc_0011AE80: ;
    eax = MEM32(esi);
    { uint32_t _icall_esp = g_esp;
    PUSH32(esp, 2);
    ecx = esi;
    { uint32_t _icall_target = MEM32(eax + 0x60); PUSH32(esp, 0x0011AE89u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0011AE86u); } /* indirect call */
    }

loc_0011AE89: ;
    ecx = (uint32_t)(int32_t)SMEM16(esi + 0x330);
    xmm1 = XMM_ZERO(); /* xorps self = zero */
    xmm0 = XMM_SCALAR(MEMF(0x2FE99C)); /* movss */
    MEM32(esp + 0x68) = ecx;
    ecx = esp + 0x40;
    MEM32(esp + 0x44) = ebx;
    MEM32(esp + 0x48) = ebx;
    MEM32(esp + 0x5C) = ebx;
    MEM32(esp + 0x50) = ebx;
    MEM32(esp + 0x54) = ebx;
    MEM32(esp + 0x58) = ebx;
    MEMF(esp + 0x4C) = xmm1.f[0]; /* movss */
    MEMF(esp + 0x70) = xmm0.f[0]; /* movss */
    MEMF(esp + 0x78) = xmm0.f[0]; /* movss */
    MEM32(esp + 0x40) = 0x30BC64;
    MEM32(esp + 0x88) = ebx;
    MEM32(esp + 0x8C) = ebx;
    MEM32(esp + 0xA0) = ebx;
    MEM32(esp + 0x94) = ebx;
    MEM32(esp + 0x98) = ebx;
    MEM32(esp + 0x9C) = ebx;
    MEMF(esp + 0x90) = xmm1.f[0]; /* movss */
    MEM32(esp + 0x84) = 0x2FF9EC;
    MEM32(esp + 0xA4) = ebx;
    MEMF(esp + 0xA8) = xmm0.f[0]; /* movss */
    MEM8(esp + 0xAC) = LO8(ebx);
    MEM8(esp + 0x2C) = LO8(ebx);
    MEM32(esp + 0x28) = 0x2FFA54;
    MEM32(esp + 0x34) = ebx;
    MEM32(esp + 0x38) = ebx;
    MEM32(esp + 0x3C) = ebx;
    MEM32(esp + 0x30) = 0x2FF02C;
    MEM32(esp + 0x74) = 1;
    MEM32(esp + 0x60) = ebx;
    MEMF(esp + 0x64) = xmm1.f[0]; /* movss */
    MEM32(esp + 0x6C) = 0x11;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011AF69u); RECOMP_ABI_CALL(0x00143580u, sub_00143580); /* call 0x00143580 */

loc_0011AF69: ;
    ecx = MEM32(esp + 0x34);
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, ebx (32-bit) */
    MEM32(esp + 0x28) = 0x2FFA54;
    MEM32(esp + 0x30) = 0x2FEC40;
    if (CMP_EQ(_fa, _fb)) goto loc_0011AF8B; /* je: equal / zero */

loc_0011AF81: ;
    edx = esp + 0x30;
    PUSH32(esp, edx);
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011AF8Bu); RECOMP_ABI_CALL(0x0012F650u, sub_0012F650); /* call 0x0012F650 */

loc_0011AF8B: ;
    eax = MEM32(esi + 0x168);
    ecx = esi + 0x13D4;
    MEM32(esi + 0x178) = eax;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011AFA2u); RECOMP_ABI_CALL(0x00127A50u, sub_00127A50); /* call 0x00127A50 */

loc_0011AFA2: ;
    fp_top() = RECOMP_FP_PC(fp_top() * MEMF(0x37615C)); /* fmul dword ptr [0x37615c] */
    edx = MEM32(esi);
    ecx = esi;
    MEMF(ebp + 0x10) = (float)fp_top(); fp_pop(); /* fstp */
    { uint32_t _icall_esp = g_esp;
    { uint32_t _icall_target = MEM32(edx + 0xEC); PUSH32(esp, 0x0011AFB5u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0011AFAFu); } /* indirect call */
    }

loc_0011AFB5: ;
    goto loc_0011AFBF;

loc_0011AFB7: ;
    xmm0 = XMM_ZERO(); /* xorps self = zero */
    MEMF(ebp + 0x10) = xmm0.f[0]; /* movss */

loc_0011AFBF: ;
    ecx = MEM32(esi + 0x1CC);
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, ebx (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0011AFDC; /* je: equal / zero */

loc_0011AFC9: ;
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011AFCEu); RECOMP_ABI_CALL(0x000F3C30u, sub_000F3C30); /* call 0x000F3C30 */

loc_0011AFCE: ;
    fp_push(MEMF(ebp + 0xC)); /* fld float */
    fp_top() = RECOMP_FP_PC(fp_top() * fp_st1()); /* fmul st(1) */
    MEMF(ebp + 0xC) = (float)fp_top(); fp_pop(); /* fstp */
    fp_top() = RECOMP_FP_PC(fp_top() * MEMF(ebp + 8)); /* fmul dword ptr [ebp + 8] */
    MEMF(ebp + 8) = (float)fp_top(); fp_pop(); /* fstp */

loc_0011AFDC: ;
    xmm0 = XMM_MEM(esi + 0x60); /* movaps */
    XMM_STORE(esp + 0x40, xmm0); /* movaps */
    xmm0 = XMM_MEM(esi + 0x70); /* movaps */
    XMM_STORE(esp + 0x50, xmm0); /* movaps */
    xmm0 = XMM_MEM(esi + 0x80); /* movaps */
    xmm1 = XMM_SCALAR(MEMF(esp + 0x50)); /* movss */
    XMM_STORE(esp + 0x60, xmm0); /* movaps */
    xmm0 = XMM_SCALAR(MEMF(esi + 0x1C8)); /* movss */
    xmm0.f[0] = xmm0.f[0] * MEMF(0x2FF020); /* mulss */
    MEMF(esp + 0x10) = xmm1.f[0]; /* movss */
    xmm1 = XMM_SCALAR(MEMF(esp + 0x54)); /* movss */
    PUSH32(esp, ecx);
    MEMF(esp + 0x10) = xmm0.f[0]; /* movss */
    xmm0.f[0] = xmm0.f[0] * MEMF(ebp + 8); /* mulss */
    MEMF(esp + 0x18) = xmm1.f[0]; /* movss */
    xmm1 = XMM_ZERO(); /* xorps self = zero */
    ecx = esp + 0x14;
    MEMF(esp + 0x1C) = xmm1.f[0]; /* movss */
    MEMF(esp) = xmm0.f[0]; /* movss */
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011B045u); RECOMP_ABI_CALL(0x00266200u, sub_00266200); /* call 0x00266200 */

loc_0011B045: ;
    xmm0 = XMM_SCALAR(MEMF(esi + 0x170)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esp + 0x10); /* addss */
    MEMF(esi + 0x170) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x14)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x174); /* addss */
    MEMF(esi + 0x174) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x18)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x178); /* addss */
    MEMF(esi + 0x178) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x40)); /* movss */
    MEMF(esp + 0x10) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x44)); /* movss */
    MEMF(esp + 0x14) = xmm0.f[0]; /* movss */
    xmm0 = XMM_ZERO(); /* xorps self = zero */
    MEMF(esp + 0x18) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0xC)); /* movss */
    xmm0.f[0] = xmm0.f[0] * MEMF(ebp + 0xC); /* mulss */
    PUSH32(esp, ecx);
    ecx = esp + 0x14;
    MEMF(esp) = xmm0.f[0]; /* movss */
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011B0C2u); RECOMP_ABI_CALL(0x00266200u, sub_00266200); /* call 0x00266200 */

loc_0011B0C2: ;
    xmm0 = XMM_SCALAR(MEMF(esi + 0x170)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esp + 0x10); /* addss */
    MEMF(esi + 0x170) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x14)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x174); /* addss */
    MEMF(esi + 0x174) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x18)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x178); /* addss */
    MEMF(esi + 0x178) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x60)); /* movss */
    MEMF(esp + 0x10) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x64)); /* movss */
    MEMF(esp + 0x14) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x68)); /* movss */
    MEMF(esp + 0x18) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0xC)); /* movss */
    xmm0.f[0] = xmm0.f[0] * MEMF(ebp + 0x10); /* mulss */
    PUSH32(esp, ecx);
    ecx = esp + 0x14;
    MEMF(esp) = xmm0.f[0]; /* movss */
    g_ebp = ebp; /* frame stays current across calls */
    g_seh_ebp = ebp;
    PUSH32(esp, 0x0011B142u); RECOMP_ABI_CALL(0x00266200u, sub_00266200); /* call 0x00266200 */

loc_0011B142: ;
    xmm0 = XMM_SCALAR(MEMF(esi + 0x170)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esp + 0x10); /* addss */
    MEMF(esi + 0x170) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x14)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x174); /* addss */
    MEMF(esi + 0x174) = xmm0.f[0]; /* movss */
    xmm0 = XMM_SCALAR(MEMF(esp + 0x18)); /* movss */
    xmm0.f[0] = xmm0.f[0] + MEMF(esi + 0x178); /* addss */
    MEMF(esi + 0x178) = xmm0.f[0]; /* movss */

loc_0011B184: ;
    POP32(esp, esi);
    POP32(esp, ebx);
    esp = ebp;
    POP32(esp, ebp);
    esp += 16; return; /* ret 12 */

    #undef fp_push
    #undef fp_pop
    #undef fp_top
    #undef fp_st
    #undef fp_st1
}

/* LOD-TEST: sub_000F1C90 (LODManager update) turns an object's distance into one of 100 buckets, the bucket gives its LOD level
 * (the table at LODManager+0x148, bucket -> level 0..4). game_lod_scale multiplies the bucket index (hook in recomp_0028.c):
 * a smaller scale reaches each level at a greater distance. The scale is the "Model detail" row (game_lod_set). */
/* Dead soldiers only: the hook at the top of sub_000F8C80 (the kill's fade start) calls game_lod_dead(soldier), the
 * soldier destructor sub_000FC370 calls game_lod_undead. A LOD request object (class vtable 0x316328, created by
 * sub_000F9750 and kept at soldier+0x2584) has its owner soldier at +0x20, so game_lod_scale(request) returns
 * RECOMP_LOD_DEAD_SCALE (off unless set) for a dead soldier's request and the Model detail scale for everything else.
 * Reason: bodies that stay on the floor show stretched spike shapes when their high-detail model is used; the coarse
 * models are fine. */
/* CORPSE-FLING (2026-11-19): at high fps a soldier's body gets a hard kick at the moment of death. Diagnostic + experiment.
 * RECOMP_FLING_LOG=1 logs [DEATH] at each kill, [DDT] for the first updates of each dead soldier and [HKVEL] for every
 * call of the Havok body velocity setter sub_000FEFA0. RECOMP_DEAD_DT=1 runs a dead soldier's animation update (sub_000F9690)
 * only once a whole 59.94 Hz frame (dt >= 1.0) has built up, with the summed dt, as at 60 fps. */
static int fling_log_on(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("RECOMP_FLING_LOG");
        v = e && *e && *e != '0';
    }
    return v;
}
static int dead_dt_on(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("RECOMP_DEAD_DT");
        v = e && *e && *e != '0';
        if (v)
            fprintf(stderr, "[FLING] dead soldiers update at a 60 Hz step (RECOMP_DEAD_DT)\n");
    }
    return v;
}
#define DD_MAX 64
static uint32_t s_dd_obj[DD_MAX];
static float s_dd_acc[DD_MAX];
static int s_dd_cnt[DD_MAX];
/* HAVOK STEP (found 2026-11-19 with the dt hunt): the world update sub_00132EE0 (called each tick with dt in 59.94 Hz
 * frames, clamped to 6) steps Havok (sub_00227D50, dt in seconds) n = (int(dt)/2 + 1) times with dt/n. The game was made for
 * 30/60 fps: steps of 1/60 s (two of them at 30 fps). At 144-165 fps each step is 1/144-1/165 s, and the freshly made ragdoll
 * of a dead soldier (limbs overlapping) is pushed out with a speed that grows as the step shrinks: the kick.
 * RECOMP_HK_STEP=1: for RECOMP_HK_WINDOW_MS (default 1500) after a kill the dt is summed and Havok steps only once a whole
 * 60 Hz frame has built up (with the summed dt), everything else steps every frame as before. =2: always (a test: the
 * player's own physics props may judder). 0/unset: off. Hook at loc_0013302F in recomp_0035.c (game_hk_step_gate). */
static uint64_t s_hk_until;
static int s_hk_m = -1;
static int hk_mode(void)
{
    if (s_hk_m < 0) {
        const char *e = getenv("RECOMP_HK_STEP");
        /* default OFF since 2026-11-19: mode 2 can freeze the game's physics (a spin inside Havok some seconds into a mission).
         * The Recomp Settings row "Corpse fix (60 Hz physics)" / ini corpse_60hz=1 (env RECOMP_CORPSE_60HZ=1) turns mode 2 on. */
        const char *c = getenv("RECOMP_CORPSE_60HZ");
        s_hk_m = e && *e ? atoi(e) : (c && *c && *c != '0') ? 2 : 0;
        if (s_hk_m < 0 || s_hk_m > 2)
            s_hk_m = 0;
        fprintf(stderr, "[HKSTEP] Havok step mode %d\n", s_hk_m);
    }
    return s_hk_m;
}
int game_corpse60_get(void)
{
    return hk_mode() == 2;
}
void game_corpse60_set(int on)
{
    hk_mode();
    s_hk_m = on ? 2 : 0;
}
static void game_hk_note_death(void)
{
    static uint32_t win = 0;
    if (!hk_mode())
        return;
    if (!win) {
        const char *e = getenv("RECOMP_HK_WINDOW_MS");
        win = e && atoi(e) > 0 ? (uint32_t)atoi(e) : 1500u;
    }
    s_hk_until = GetTickCount64() + win;
}
/* Returns 1 = skip Havok this tick. Otherwise *dt (frames) may have been raised to the summed dt. */
static void keep_tick(void);
int game_hk_step_gate(float *dt)
{
    static float acc;
    static int in_win;
    int m;
    keep_tick();                                /* KEEP: release bodies on the game thread (row off / lowered) */
    m = hk_mode();
    if (!m)
        return 0;
    if (m == 1 && GetTickCount64() > s_hk_until) {
        acc = 0.0f;
        in_win = 0;
        return 0;
    }
    if (!in_win && fling_log_on())
        fprintf(stderr, "[HKSTEP] 60 Hz stepping on (frame %u)\n", (unsigned)g_game_frames);
    in_win = 1;
    /* A bad dt (NaN, negative, huge) must not reach the Havok loop: the original loop at loc_0013306E never ends on NaN. */
    if (!(*dt > 0.0f && *dt < 100.0f)) {
        acc = 0.0f;
        return 0;
    }
    acc += *dt;
    if (acc < 1.0f)
        return 1;
    /* 0.9.4 (issue 17): step with WHOLE 60 Hz frames only, as the console did (1 at 60 fps, 2 at 30 fps; the game splits dt
     * itself). Before, the summed dt (1.08, 1.44 ...) went to Havok: steps that vary from tick to tick made tanks too fast,
     * pushed them into walls and could freeze the physics. The fraction stays in acc and is used by the next step. */
    {
        float k = (float)(int)acc;
        if (k > 6.0f)
            k = 6.0f;
        acc -= k;
        if (acc > 6.0f)
            acc = 0.0f;
        *dt = k;
    }
    return 0;
}
static void dd_clear(uint32_t obj)
{
    int i;
    for (i = 0; i < DD_MAX; i++)
        if (s_dd_obj[i] == obj)
            s_dd_obj[i] = 0;
}
/* The dead set is a hash set (2026-12-06): with "Unlimited" bodies it holds hundreds of soldiers and is asked for every LOD request of every
 * object each frame (game_lod_level_impl), so a list scan would cost frames. Open addressing, 0 = empty, 1 = removed (tombstone). */
#define LOD_DEAD_HASH 8192
static uint32_t s_lod_dead[LOD_DEAD_HASH];
static int s_lod_dead_n, s_lod_dead_used;
static unsigned dead_slot(uint32_t obj)
{
    return ((obj >> 3) * 2654435761u) & (LOD_DEAD_HASH - 1);
}
int game_lod_is_dead(uint32_t obj)
{
    unsigned i = dead_slot(obj), k;
    if (!s_lod_dead_n || obj < 2u)
        return 0;
    for (k = 0; k < LOD_DEAD_HASH; k++, i = (i + 1) & (LOD_DEAD_HASH - 1)) {
        if (s_lod_dead[i] == obj)
            return 1;
        if (!s_lod_dead[i])
            return 0;
    }
    return 0;
}
static void dead_put(uint32_t obj)
{
    unsigned i, k;
    if (obj < 2u || game_lod_is_dead(obj))
        return;
    if (s_lod_dead_used >= LOD_DEAD_HASH * 3 / 4) {            /* too many tombstones: rebuild */
        static uint32_t tmp[LOD_DEAD_HASH];
        int n = 0;
        for (k = 0; k < LOD_DEAD_HASH; k++)
            if (s_lod_dead[k] > 1u)
                tmp[n++] = s_lod_dead[k];
        memset(s_lod_dead, 0, sizeof s_lod_dead);
        s_lod_dead_n = s_lod_dead_used = 0;
        if (n >= LOD_DEAD_HASH * 3 / 4)
            n = LOD_DEAD_HASH * 3 / 4 - 1;                      /* (never: more dead soldiers alive at once than any level has) */
        for (k = 0; k < (unsigned)n; k++)
            dead_put(tmp[k]);
    }
    for (i = dead_slot(obj), k = 0; k < LOD_DEAD_HASH; k++, i = (i + 1) & (LOD_DEAD_HASH - 1))
        if (s_lod_dead[i] <= 1u) {
            if (!s_lod_dead[i])
                s_lod_dead_used++;
            s_lod_dead[i] = obj;
            s_lod_dead_n++;
            return;
        }
}
/* a new level starts loading (game_freecam_levelload, not a mission restart): the old level's soldiers go with it, so a new soldier at a
 * reused address must not read as dead (the set is big now and only a soldier's own destructor took him out of it) */
void game_lod_dead_levelload(void)
{
    memset(s_lod_dead, 0, sizeof s_lod_dead);
    s_lod_dead_n = s_lod_dead_used = 0;
}
static int dead_count(void)
{
    return s_lod_dead_n;
}
static int dead_del(uint32_t obj)
{
    unsigned i = dead_slot(obj), k;
    if (!s_lod_dead_n || obj < 2u)
        return 0;
    for (k = 0; k < LOD_DEAD_HASH; k++, i = (i + 1) & (LOD_DEAD_HASH - 1)) {
        if (s_lod_dead[i] == obj) {
            s_lod_dead[i] = 1u;
            s_lod_dead_n--;
            return 1;
        }
        if (!s_lod_dead[i])
            return 0;
    }
    return 0;
}

void game_lod_dead(uint32_t obj)
{
    if (game_lod_is_dead(obj))
        return;
    if (fling_log_on())
        fprintf(stderr, "[DEATH] frame %u dt %.4f soldier %08X\n", (unsigned)g_game_frames, (double)MEMF(0x373268), (unsigned)obj);
    game_hk_note_death();
    if (s_ghost)
        cg_note_death(obj);                     /* CORPSE GHOST */
    else
        mon_event("KILL soldier %08X d8 %u at %.1f %.1f %.1f | bodies kept %d, fm hits %u dmgs %u", (unsigned)obj, (unsigned)MEM32(obj + 0xD8u),
                  (double)MEMF(obj + 0x60u), (double)MEMF(obj + 0x64u), (double)MEMF(obj + 0x68u), s_nkobj, fm_hits(obj), fm_dmgs(obj));
    { extern void game_stain_death(uint32_t); game_stain_death(obj); }   /* BLOOD-STAIN */
    dead_put(obj);
}

int game_lod_dead_count(void)
{
    return s_lod_dead_n;
}

/* the dead set only (no kill log, stain or physics window): a killed soldier kept before his fade start ran */
void game_lod_mark_dead_quiet(uint32_t obj)
{
    dead_put(obj);
}

void game_lod_undead(uint32_t obj)
{
    keep_forget(obj);                           /* KEEP: a destroyed soldier leaves the keep lists */
    kc_soldier_gone(obj);                       /* the soldier destructor: no longer a kill cam target */
    fm_gone(obj);                               /* FREEZE-MON */
    cg_note_gone(obj);                          /* CORPSE GHOST */
    if (dead_del(obj)) {
        dd_clear(obj);
        return;
    }
}

/* SOLDIER MONITOR body: see mon_event above. Called once a frame from cg_poll. */
/* health > 0 and not in the dead state: any team (kc_enemy_alive is for enemies only) */
static int cg_mon_alive(uint32_t s)
{
    float h = MEMF(s + 0x2C60u + 0x9Cu);
    return MEM32(s + 0x2C60u + 0x88u) != 3u && h > 0.0f && h < 100000.0f;
}
/* ---- FREEZE MONITOR (RECOMP_SOLDIER_MON=1; made for RECOMP_KEEP_ALIVE=1, the game's own bodies kept) ----
 * Looks for the real cause of the frozen live soldiers. Each soldier gets a row (soldier_report.txt every 10 s): when he was made and how many
 * bodies were kept then, his spawn id, team, health, fade word, last LOD level asked/given, animation updates (sub_000F9690) in the last 10 s,
 * whether the renderer draws him and for how long his pose has not changed. Allocation failures of the general allocator (sub_00155010) and of
 * the pools are counted with the caller; every pool's fill level is listed. On the first live soldier whose pose stays frozen it writes
 * freeze_dump_N.txt (+ two .bin files: the frozen soldier and a healthy one) and takes a picture. */
#define FM_N 256
typedef struct {
    uint32_t p, lod_in, lod_out;
    ULONGLONG t_ctor;
    int kept_at_ctor, lod_n, dumped;
    unsigned f_cnt, f_last, f_win;                              /* animation updates counted / at the last report / in the last 10 s */
    float frz;                                                  /* seconds the pose has been the same (renderer), -1 = not drawn */
    unsigned hits, dmgs, rayok;                                 /* OnHit calls on him / health-meter subtractions (sub_00016BE0, negative delta) / OnHit ray tests (sub_000FA8C0) that said "hit" */
    float last_pos[3];                                          /* where he was at the last history line */
} FmSol;
static FmSol s_fm[FM_N];
static uint32_t s_fm_pools[96];
static int s_fm_npools, s_fm_ndump;

typedef struct { ULONGLONG t; uint32_t size, pool, ret[4]; int kept; } FmAl;
static FmAl s_fa[4][64];
static unsigned s_fa_n[4], s_fa_win[4];

static FmSol *fm_find(uint32_t p)
{
    int i;
    for (i = 0; i < FM_N; i++)
        if (s_fm[i].p == p)
            return &s_fm[i];
    return NULL;
}
static int fm_kept(uint32_t s)
{
    int i;
    for (i = 0; i < s_nkobj; i++)
        if (s_kobj[i] == s)
            return 1;
    return 0;
}
static void fm_ctor(uint32_t self)
{
    FmSol *e = fm_find(self);
    int i;
    if (s_mon <= 0)
        return;
    if (!e) {
        ULONGLONG old = ~0ull;
        for (i = 0; i < FM_N; i++)
            if (!s_fm[i].p) { e = &s_fm[i]; break; }
        if (!e)
            for (i = 0; i < FM_N; i++)
                if (s_fm[i].t_ctor < old) { old = s_fm[i].t_ctor; e = &s_fm[i]; }
    }
    memset(e, 0, sizeof *e);
    e->p = self;
    e->t_ctor = GetTickCount64();
    e->kept_at_ctor = s_nkobj;
    e->frz = -1.0f;
}
static void fm_gone(uint32_t obj)
{
    FmSol *e = fm_find(obj);
    if (e) {
        mon_event("DESTROY soldier %08X d8 %u %s%s | age %.0f s, made with %d kept, hits %u dmgs %u, bodies kept now %d", (unsigned)obj, (unsigned)MEM32(obj + 0xD8u),
                  cg_mon_alive(obj) ? "ALIVE" : "dead", fm_kept(obj) ? " (kept body)" : "", (double)(GetTickCount64() - e->t_ctor) / 1000.0, e->kept_at_ctor, e->hits, e->dmgs,
                  s_nkobj);
        e->p = 0;
    }
}
static unsigned fm_hits(uint32_t obj)
{
    FmSol *e = fm_find(obj);
    return e ? e->hits : 0u;
}
static unsigned fm_dmgs(uint32_t obj)
{
    FmSol *e = fm_find(obj);
    return e ? e->dmgs : 0u;
}
/* OnHit (sub_000FB7C0) was entered for this soldier: blood, hit sound; the game's own damage should follow */
void game_fm_onhit(uint32_t victim)
{
    FmSol *e;
    if (s_mon <= 0 || !ed_ptr(victim))
        return;
    e = fm_find(victim);
    if (e)
        e->hits++;
}
/* OnHit's ray test against the soldier's hit volumes (sub_000FA8C0) came back: 0 = the bullet missed him (no damage, no hit marker, blood only) */
static unsigned snow8_tests,snow8_hits,snow8_fire,snow8_action,snow8_event,snow8_seq;
void game_fm_ray(uint32_t victim, uint32_t res)
{
    if (victim && victim == s_ff_force_victim) s_ff_confirmed = !!res;
    snow8_tests++;
    if(res)snow8_hits++;
    FmSol *e;
    if (s_mon <= 0 || !ed_ptr(victim))
        return;
    e = fm_find(victim);
    if (e && res)
        e->rayok++;
}
/* sub_00016BE0 (meter add): a health subtraction for a soldier whose health meter (+0x2C60) this is */
void game_fm_meter(uint32_t meter, float delta)
{
    FmSol *e;
    if (s_mon <= 0 || !(delta < -0.0001f) || meter < 0x80002C60u)
        return;
    e = fm_find(meter - 0x2C60u);
    if (e)
        e->dmgs++;
}
/* the spawner's member-event handler (sub_000A1200): who is told what. Counters +0x40 spawned / +0x44 kills / +0x48 remaining of the spawner (iface - 8). */
static void fm_spawner_msg(uint32_t sp)
{
    static unsigned n;
    uint32_t a1 = MEM32(sp + 4), a2 = MEM32(sp + 8), brain, sol, why = 0;
    if (s_mon <= 0 || n >= 4000 || a2 < 0x10000u || a1 < 0x10000u)
        return;
    n++;
    brain = MEM32(a2 + 4);
    sol = brain - 0x2760u;
    if (MEM32(a2 + 8) >= 0x10000u && MEM32(a2 + 8) < 0x90000000u)
        why = MEM32(MEM32(a2 + 8) + 0x18);
    mon_event("SPAWNER %08X msg %05X reason %u soldier %08X (%s%s) counters spawned/kills/remaining %u/%u/%u | bodies kept %d", (unsigned)(a1 - 8u), (unsigned)MEM32(a2 + 0xC),
              (unsigned)why, (unsigned)sol, ed_ptr(sol) && MEM32(sol) == 0x317008u ? (cg_mon_alive(sol) ? "alive" : "dead") : "?", fm_kept(sol) ? ", KEPT" : "",
              (unsigned)MEM32(a1 - 8u + 0x40u), (unsigned)MEM32(a1 - 8u + 0x44u), (unsigned)MEM32(a1 - 8u + 0x48u), s_nkobj);
}
static void fm_f9690(uint32_t obj)
{
    FmSol *e = fm_find(obj);
    if (e)
        e->f_cnt++;
}
static void fm_lod(uint32_t owner, uint32_t in, uint32_t out)
{
    FmSol *e = fm_find(owner);
    if (e) {
        e->lod_in = in; e->lod_out = out; e->lod_n++;
    }
}
static void fm_pool_reg(uint32_t pool)
{
    int i;
    for (i = 0; i < s_fm_npools; i++)
        if (s_fm_pools[i] == pool)
            return;
    if (s_fm_npools < 96)
        s_fm_pools[s_fm_npools++] = pool;
}
/* Size of the game's main heap, one contiguous block at 0x81000000 (sub_00152120 / sub_00152160 -> MmAllocateContiguousMemoryEx).
   The game asks for 0x2A00000 (42 MB); the 64 MB window has ~5.9 MB free above it (only the 128 KB GPU instance block sits at the
   top). A level archive with weapons of other levels (RECOMP_LEVELPATCH=1) needs more: 1_2 + 14 weapons ran out by ~1.1 MB at load.
   RECOMP_ARENA_MB=<42..47> sets it by hand. */
uint32_t game_arena_bytes(void)
{
    static uint32_t v;
    if (!v) {
        const char *m = getenv("RECOMP_ARENA_MB");
        const char *lp = getenv("RECOMP_LEVELPATCH");
        v = 0x2A00000u;
        if (ed_all_weapons()) {
            /* The 47 MiB layout failed a 1,122,704-byte allocation loading
             * 1_2. The test allocator starts this block at 0x80C00000. */
            v = 51u << 20;
        } else if (m && *m) {
            int mb = atoi(m);
            if (mb >= 42 && mb <= 47)
                v = (uint32_t)mb << 20;
        } else if (lp && *lp == '1')
            v = 0x2F00000u;
        fprintf(stderr, "[ARENA] game heap %u KB\n", v >> 10);
    }
    return v;
}
/* kind 1 = the arena had no room (the game falls back to the OS heap), 2 = the OS heap failed too (NULL), 3 = a pool had no free block */
void game_alloc_fail(uint32_t size, uint32_t sp, int kind)
{
    FmAl *e;
    int j, k = 0;
    static int lp = -1;
    static unsigned lp_n[3];
    static unsigned long long lp_bytes[3];
    if (lp < 0) {                               /* cross-level weapon archives: say whether the bigger level still fits the 42 MB arena */
        const char *v = getenv("RECOMP_LEVELPATCH");
        lp = v && *v == '1';
    }
    if (lp && (kind == 1 || kind == 2)) {
        lp_n[kind]++;
        lp_bytes[kind] += size;
        if (lp_n[kind] <= 20 || !(lp_n[kind] & 255))
            fprintf(stderr, "[ARENA] %s: size %u (count %u, total %llu KB)\n", kind == 1 ? "arena full -> OS heap" : "OS heap failed, NULL",
                    (unsigned)size, lp_n[kind], lp_bytes[kind] >> 10);
    }
    if (s_mon <= 0 || kind < 1 || kind > 3)
        return;
    e = &s_fa[kind][s_fa_n[kind] % 64];
    s_fa_n[kind]++;
    s_fa_win[kind]++;
    e->t = GetTickCount64();
    e->size = size;
    e->pool = kind == 3 ? s_fm_poolcur : 0;
    e->kept = s_nkobj;
    memset(e->ret, 0, sizeof e->ret);
    for (j = 0; j < 24 && k < 4; j++) {
        uint32_t v = MEM32(sp + 4u * (uint32_t)j);
        if (v >= 0x11000u && v < 0x2D8000u)
            e->ret[k++] = v;
    }
    if (kind == 2 && s_fa_n[2] <= 40)
        fprintf(stderr, "[ALLOCNULL] size %u kept %d callers %X %X %X %X\n", (unsigned)size, e->kept, (unsigned)e->ret[0], (unsigned)e->ret[1],
                (unsigned)e->ret[2], (unsigned)e->ret[3]);
}

/* the renderer's list of bodies seen in the last 0.3 s with how long each pose has stayed the same, matched to the soldier objects */
static float s_fm_fz[64 * 4];
static int s_fm_nfz;
static void fm_scan(void)
{
    extern int nv2a_cg_frozen(float *out, int max, double minsec);
    int i, k;
    s_fm_nfz = nv2a_cg_frozen(s_fm_fz, 64, -1.0);
    for (i = 0; i < FM_N; i++) {
        FmSol *e = &s_fm[i];
        float bd = 0.7f;
        e->frz = -1.0f;
        if (!e->p || !ed_ptr(e->p) || MEM32(e->p) != 0x317008u)
            continue;
        for (k = 0; k < s_fm_nfz; k++) {
            float dx = MEMF(e->p + 0x60u) - s_fm_fz[k * 4], dy = MEMF(e->p + 0x64u) - s_fm_fz[k * 4 + 1], d = sqrtf(dx * dx + dy * dy);
            if (d < bd) { bd = d; e->frz = s_fm_fz[k * 4 + 3]; }
        }
    }
}
static int fm_id_same(uint32_t a, uint32_t b)
{
    return MEM32(a + 0x1430u) == MEM32(b + 0x1430u) && MEM32(a + 0x1434u) == MEM32(b + 0x1434u);
}
static const char *fm_flags(const FmSol *e, ULONGLONG now, int alive, int kept)
{
    static char buf[96];
    int i, n = 0;
    buf[0] = 0;
    if (alive && !kept && e->frz >= 3.0f)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "FROZEN-ALIVE ");
    if (alive && !kept && now - e->t_ctor > 12000 && e->f_win == 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "NO-ANIM-UPDATE ");
    if (alive && !kept && e->hits >= 3 && e->dmgs == 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "HIT-NO-DAMAGE ");
    if (alive && !kept && (MEM32(e->p + 0x1430u) | MEM32(e->p + 0x1434u)))
        for (i = 0; i < s_nkobj; i++)
            if (fm_id_same(e->p, s_kobj[i])) {
                n += snprintf(buf + n, sizeof buf - (size_t)n, "ID=KEPT-BODY ");
                break;
            }
    if (alive && !kept && (MEM32(e->p + 0x1430u) | MEM32(e->p + 0x1434u)))
        for (i = 0; i < FM_N; i++)
            if (s_fm[i].p && s_fm[i].p != e->p && ed_ptr(s_fm[i].p) && MEM32(s_fm[i].p) == 0x317008u && cg_mon_alive(s_fm[i].p) && fm_id_same(e->p, s_fm[i].p)) {
                n += snprintf(buf + n, sizeof buf - (size_t)n, "ID-DUP ");
                break;
            }
    return buf;
}
static void fm_write(FILE *f, ULONGLONG now)
{
    int i, j, order[FM_N], n = 0, kinds, nlist = 0;
    uint32_t node;
    fprintf(f, "FREEZE MONITOR  mode %s, bodies kept as game objects now %d (cap %d), delete commands held %d | marked ids %d\n",
            s_ghost ? "ghost" : s_keep_mask ? "keep-alive" : "off", s_nkobj, s_keep_n, s_nkept, s_fm_nkm);
    fprintf(f, "  pool multipliers now: animation x%u, ragdoll x%u, playback x%u (1 = the game's own)\n", (unsigned)(MEM32(0x3A7878u + 8) / 40320u),
            (unsigned)(MEM32(0x3A6738u + 8) / 0x168u), (unsigned)(MEM32(0x3A6700u + 8) / 0xABE0u));
    node = MEM32(0x3E8B34u);
    for (j = 0; j < 20000 && node >= 0x10000u && node < 0x90000000u; j++, node = MEM32(node))
        nlist++;
    fprintf(f, "  delayed-command list: %d entries\n", nlist);
    fprintf(f, "\nSOLDIERS (one row each; age = seconds since made; kept@made = bodies kept when he was made; frz = seconds the drawn pose has not changed, - = not drawn)\n");
    fprintf(f, "  %-8s %6s %5s %-17s %2s %6s %-9s %-5s %-9s %7s %6s %9s  flags\n", "soldier", "age", "kept@", "id hi:lo", "d8", "health", "fade/f2594", "KEPT?", "lod in>out", "anim/10s", "frz", "hit/ray/dmg");
    for (i = 0; i < FM_N; i++)
        if (s_fm[i].p && ed_ptr(s_fm[i].p) && MEM32(s_fm[i].p) == 0x317008u) {
            int q = n++;
            while (q > 0 && s_fm[order[q - 1]].t_ctor > s_fm[i].t_ctor) { order[q] = order[q - 1]; q--; }
            order[q] = i;
        }
    for (j = 0; j < n; j++) {
        const FmSol *e = &s_fm[order[j]];
        int alive = cg_mon_alive(e->p), kept = fm_kept(e->p);
        char frz[16];
        if (e->frz >= 0.0f) snprintf(frz, sizeof frz, "%.1f", (double)e->frz); else strcpy(frz, "-");
        char hd[24];
        snprintf(hd, sizeof hd, "%u/%u/%u", e->hits, e->rayok, e->dmgs);
        fprintf(f, "  %08X %6.0f %5d %08X:%08X %2u %6.0f %u/%-6.2f %-5s %2d>%-2d(%d) %7u %6s %9s  %s%s\n", (unsigned)e->p, (double)(now - e->t_ctor) / 1000.0, e->kept_at_ctor,
                (unsigned)MEM32(e->p + 0x1434u), (unsigned)MEM32(e->p + 0x1430u), (unsigned)MEM32(e->p + 0xD8u), (double)MEMF(e->p + 0x2C60u + 0x9Cu),
                (unsigned)MEM32(e->p + 0x2588u), (double)MEMF(e->p + 0x2594u), kept ? "KEPT" : "", (int)e->lod_in, (int)e->lod_out, e->lod_n, e->f_win, frz, hd,
                alive ? "alive " : "dead ", fm_flags(e, now, alive, kept));
    }
    fprintf(f, "\nPOOLS (every pool the game made: name, used / size, peak)\n");
    for (i = 0; i < s_fm_npools; i++) {
        uint32_t p = s_fm_pools[i], nm = MEM32(p + 4);
        char name[40];
        unsigned used = (unsigned)MEM32(p + 0x1C), size = (unsigned)MEM32(p + 8);
        int k = 0;
        if (MEM32(p) != 0x305A68u || nm < 0x10000u || nm >= 0x400000u)
            continue;
        for (; k < 38; k++) { name[k] = (char)MEM8(nm + (uint32_t)k); if (!name[k]) break; }
        name[k] = 0;
        fprintf(f, "  %08X %-34s %8u / %-8u peak %-8u %s\n", (unsigned)p, name, used, size, (unsigned)MEM32(p + 0x20), size && used * 10u >= size * 9u ? "<-- nearly full" : "");
    }
    fprintf(f, "\nALLOCATION FAILURES (since start; window = since the last report)\n");
    fprintf(f, "  general allocator: arena full -> OS heap %u (%u new), OS heap failed = NULL returned %u (%u new) | pools without a free block %u (%u new)\n", s_fa_n[1], s_fa_win[1],
            s_fa_n[2], s_fa_win[2], s_fa_n[3], s_fa_win[3]);
    for (kinds = 1; kinds <= 3; kinds++) {
        static const char *const kn[4] = { "", "arena full", "NULL", "pool full" };
        unsigned total = s_fa_n[kinds], first = total > 64 ? total - 64 : 0, q;
        unsigned lim = (kinds == 2 || kinds == 3) ? 64u : 12u;
        if (total - first > lim)
            first = total - lim;
        for (q = first; q < total; q++) {
            const FmAl *a = &s_fa[kinds][q % 64];
            fprintf(f, "  [%-10s] t=%.1f s size %u kept %d pool %08X callers %X %X %X %X\n", kn[kinds], (double)a->t / 1000.0, (unsigned)a->size, a->kept, (unsigned)a->pool,
                    (unsigned)a->ret[0], (unsigned)a->ret[1], (unsigned)a->ret[2], (unsigned)a->ret[3]);
        }
    }
    fprintf(f, "\nIDS MARKED \"REMOVED\" by keep_mark_record (hi:lo soldier):");
    for (i = s_fm_nkm > 24 ? s_fm_nkm - 24 : 0; i < s_fm_nkm; i++)
        fprintf(f, " %08X:%08X(%08X)", (unsigned)s_fm_km[i][0], (unsigned)s_fm_km[i][1], (unsigned)s_fm_km[i][2]);
    fprintf(f, "\n");
}
static void fm_roll_window(void)
{
    int i;
    for (i = 0; i < FM_N; i++) {
        s_fm[i].f_win = s_fm[i].f_cnt - s_fm[i].f_last;
        s_fm[i].f_last = s_fm[i].f_cnt;
    }
}
/* the first frozen live soldier: files for offline reading */
static void fm_dump(FmSol *bad, FmSol *ok, ULONGLONG now)
{
    char nm[64];
    FILE *f;
    uint32_t bufa[0xC00], bufb[0xC00];
    static const uint32_t ptr_at[2] = { 0x14C0u, 0x2584u };
    int i, k, nd = 0;
    s_fm_ndump++;
    snprintf(nm, sizeof nm, "freeze_dump_%d.txt", s_fm_ndump);
    f = fopen(nm, "w");
    if (!f)
        return;
    fprintf(f, "FROZEN LIVE SOLDIER %08X (age %.0f s, made with %d bodies kept, anim updates last 10 s %u, pose frozen %.1f s)\n", (unsigned)bad->p,
            (double)(now - bad->t_ctor) / 1000.0, bad->kept_at_ctor, bad->f_win, (double)bad->frz);
    if (ok)
        fprintf(f, "healthy comparison soldier %08X (age %.0f s, made with %d kept, anim updates %u)\n", (unsigned)ok->p, (double)(now - ok->t_ctor) / 1000.0, ok->kept_at_ctor, ok->f_win);
    fprintf(f, "\n");
    fm_write(f, now);
    for (i = 0; i < 0xC00; i++) {
        bufa[i] = MEM32(bad->p + 4u * (uint32_t)i);
        bufb[i] = ok ? MEM32(ok->p + 4u * (uint32_t)i) : 0;
    }
    fprintf(f, "\nDIFFERENT DWORDS of the first 0x3000 bytes (offset, frozen, healthy), pointer-like values marked P\n");
    for (i = 0; i < 0xC00 && nd < 1500; i++)
        if (ok && bufa[i] != bufb[i]) {
            nd++;
            fprintf(f, "  +%04X  %08X%s  %08X%s\n", i * 4, (unsigned)bufa[i], ed_ptr(bufa[i]) ? " P" : "  ", (unsigned)bufb[i], ed_ptr(bufb[i]) ? " P" : "");
        }
    for (k = 0; k < 2; k++) {
        uint32_t va = MEM32(bad->p + ptr_at[k]), vb = ok ? MEM32(ok->p + ptr_at[k]) : 0;
        fprintf(f, "\nPOINTEE of +%04X: frozen %08X, healthy %08X (first 0x100 bytes; differing dwords)\n", (unsigned)ptr_at[k], (unsigned)va, (unsigned)vb);
        if (ed_ptr(va) && ed_ptr(vb))
            for (i = 0; i < 0x40; i++) {
                uint32_t x = MEM32(va + 4u * (uint32_t)i), y = MEM32(vb + 4u * (uint32_t)i);
                if (x != y)
                    fprintf(f, "  +%02X  %08X  %08X\n", i * 4, (unsigned)x, (unsigned)y);
            }
    }
    fclose(f);
    snprintf(nm, sizeof nm, "freeze_dump_%d_frozen.bin", s_fm_ndump);
    f = fopen(nm, "wb");
    if (f) { fwrite(bufa, 1, sizeof bufa, f); fclose(f); }
    if (ok) {
        snprintf(nm, sizeof nm, "freeze_dump_%d_healthy.bin", s_fm_ndump);
        f = fopen(nm, "wb");
        if (f) { fwrite(bufb, 1, sizeof bufb, f); fclose(f); }
    }
}
/* once a second: is a live soldier frozen? (returns 1 when a dump was written) */
static int fm_check(ULONGLONG now)
{
    extern volatile LONG g_screenshot_request, g_screenshot_tag;
    int i;
    FmSol *bad = NULL, *ok = NULL;
    fm_scan();
    for (i = 0; i < FM_N; i++) {
        FmSol *e = &s_fm[i];
        if (!e->p || !ed_ptr(e->p) || MEM32(e->p) != 0x317008u || !cg_mon_alive(e->p) || fm_kept(e->p))
            continue;
        if ((e->frz >= 4.0f || (e->hits >= 3 && e->dmgs == 0)) && !e->dumped && !bad)
            bad = e;
        else if (e->frz >= 0.0f && e->frz < 0.5f && now - e->t_ctor > 8000 && !ok)
            ok = e;
    }
    if (!bad || s_fm_ndump >= 6)
        return 0;
    bad->dumped = 1;
    mon_event("FROZEN/UNKILLABLE ALIVE soldier %08X: made with %d bodies kept, anim updates %u in 10 s, pose frozen %.1f s, hits %u dmgs %u (dump %d written)", (unsigned)bad->p,
              bad->kept_at_ctor, bad->f_win, (double)bad->frz, bad->hits, bad->dmgs, s_fm_ndump + 1);
    fm_dump(bad, ok, now);
    g_screenshot_tag = 900 + s_fm_ndump;
    InterlockedExchange(&g_screenshot_request, 1);
    return 1;
}

/* one line per live soldier every 10 s, appended to freeze_history.txt (the whole session, not only the last report) */
static void fm_history(ULONGLONG now)
{
    FILE *h = fm_hist();
    int i, na = 0;
    if (!h)
        return;
    for (i = 0; i < FM_N; i++)
        if (s_fm[i].p && ed_ptr(s_fm[i].p) && MEM32(s_fm[i].p) == 0x317008u && cg_mon_alive(s_fm[i].p) && !fm_kept(s_fm[i].p))
            na++;
    fprintf(h, "[%8.1f s] TICK live soldiers %d, bodies kept %d (delete cmds %d), allocation failures this window: pool-full %u, NULL %u, arena->OS %u\n", (double)now / 1000.0, na,
            s_nkobj, s_nkept, s_fa_win[3], s_fa_win[2], s_fa_win[1]);
    for (i = 0; i < FM_N; i++) {
        FmSol *e = &s_fm[i];
        float dx, dy, dz, mv;
        if (!e->p || !ed_ptr(e->p) || MEM32(e->p) != 0x317008u || !cg_mon_alive(e->p) || fm_kept(e->p))
            continue;
        dx = MEMF(e->p + 0x60u) - e->last_pos[0]; dy = MEMF(e->p + 0x64u) - e->last_pos[1]; dz = MEMF(e->p + 0x68u) - e->last_pos[2];
        mv = sqrtf(dx * dx + dy * dy + dz * dz);
        fprintf(h, "    %08X d8 %u hp %.0f age %.0f kept@made %d pos %.1f %.1f %.1f moved %.2f m frz %.1f anim %u hits %u rayok %u dmgs %u lod %d>%d%s\n", (unsigned)e->p, (unsigned)MEM32(e->p + 0xD8u),
                (double)MEMF(e->p + 0x2C60u + 0x9Cu), (double)(now - e->t_ctor) / 1000.0, e->kept_at_ctor, (double)MEMF(e->p + 0x60u), (double)MEMF(e->p + 0x64u),
                (double)MEMF(e->p + 0x68u), (double)mv, (double)e->frz, e->f_win, e->hits, e->rayok, e->dmgs, (int)e->lod_in, (int)e->lod_out,
                (e->hits >= 3 && e->dmgs == 0) ? "  <-- HIT-NO-DAMAGE" : "");
        e->last_pos[0] = MEMF(e->p + 0x60u); e->last_pos[1] = MEMF(e->p + 0x64u); e->last_pos[2] = MEMF(e->p + 0x68u);
    }
    fflush(h);
    s_fa_win[1] = s_fa_win[2] = s_fa_win[3] = 0;
}
/* Numpad 0: the player says "this soldier is frozen": the live soldier nearest to the camera (a drawn one first) is dumped with a healthy one, and a picture is taken */
static void fm_hotkey(ULONGLONG now)
{
    extern volatile LONG g_screenshot_request, g_screenshot_tag;
    int i;
    FmSol *bad = NULL, *ok = NULL;
    float bd = 1e30f;
    if (s_fm_ndump >= 12)
        return;
    fm_scan();
    for (i = 0; i < FM_N; i++) {
        FmSol *e = &s_fm[i];
        float dx, dy, d;
        if (!e->p || !ed_ptr(e->p) || MEM32(e->p) != 0x317008u || !cg_mon_alive(e->p) || fm_kept(e->p))
            continue;
        dx = MEMF(e->p + 0x60u) - s_kc_c0[0]; dy = MEMF(e->p + 0x64u) - s_kc_c0[1];
        d = sqrtf(dx * dx + dy * dy) + (e->frz >= 0.0f ? 0.0f : 1000.0f);        /* a soldier that is drawn counts as nearer than any that is not */
        if (d < bd) { bd = d; bad = e; }
    }
    if (!bad) {
        mon_event("HOTKEY: no live soldier known");
        return;
    }
    for (i = 0; i < FM_N; i++) {
        FmSol *e = &s_fm[i];
        if (e != bad && e->p && ed_ptr(e->p) && MEM32(e->p) == 0x317008u && cg_mon_alive(e->p) && !fm_kept(e->p) && e->hits == 0 && now - e->t_ctor > 8000 &&
            MEM32(e->p + 0xD8u) == MEM32(bad->p + 0xD8u) && (!ok || (e->frz >= 0.0f && e->frz < ok->frz)))
            ok = e;
    }
    mon_event("HOTKEY (Numpad 0): soldier %08X d8 %u hp %.0f made with %d kept, anim %u, frz %.1f, hits %u dmgs %u (dump %d)", (unsigned)bad->p, (unsigned)MEM32(bad->p + 0xD8u),
              (double)MEMF(bad->p + 0x2C60u + 0x9Cu), bad->kept_at_ctor, bad->f_win, (double)bad->frz, bad->hits, bad->dmgs, s_fm_ndump + 1);
    bad->dumped = 1;
    fm_dump(bad, ok, now);
    g_screenshot_tag = 950 + s_fm_ndump;
    InterlockedExchange(&g_screenshot_request, 1);
}

static void cg_mon_tick(void)
{
    static ULONGLONG t_rep, t_shot, t_phase, t_fm;
    static int hk_down;
    static int phase, shots;
    extern int nv2a_cg_close(void);
    extern void nv2a_cg_skip_set(int on);
    extern int nv2a_cg_frozen(float *out, int max, double minsec);
    extern void nv2a_cg_timing(double *, double *, double *, double *, unsigned *, unsigned *, unsigned *, unsigned *);
    extern volatile LONG g_screenshot_request, g_screenshot_tag;
    ULONGLONG now;
    if (s_mon <= 0)
        return;
    now = GetTickCount64();
    {
        int k = (GetAsyncKeyState(VK_NUMPAD0) & 0x8000) != 0;
        if (k && !hk_down) {
            fm_hotkey(now);
            t_rep = 0;
        }
        hk_down = k;
    }
    if (now - t_fm >= 1000u) {                                  /* FREEZE-MON: a live soldier with a pose that does not change? */
        t_fm = now;
        if (fm_check(now))
            t_rep = 0;                                          /* write the report at once */
    }
    if (s_ghost) {                                              /* two pictures of the same place, with the ghosts and without, a few times */
        if (phase == 0) {
            if (shots < 6 && now - t_shot > 6000 && nv2a_cg_close() > 0) {
                g_screenshot_tag = shots * 2 + 1;
                InterlockedExchange(&g_screenshot_request, 1);
                t_phase = now;
                phase = 1;
                mon_event("PICTURE %d requested: with the ghosts (%d close)", shots * 2 + 1, nv2a_cg_close());
            }
        } else if (phase == 1 && now - t_phase > 250) {
            nv2a_cg_skip_set(1);
            t_phase = now;
            phase = 2;
        } else if (phase == 2 && now - t_phase > 150) {
            g_screenshot_tag = shots * 2 + 2;
            InterlockedExchange(&g_screenshot_request, 1);
            t_phase = now;
            phase = 3;
            mon_event("PICTURE %d requested: same place WITHOUT the ghosts", shots * 2 + 2);
        } else if (phase == 3 && now - t_phase > 400) {
            nv2a_cg_skip_set(0);
            g_screenshot_tag = 0;
            shots++;
            t_shot = now;
            phase = 0;
        }
    }
    if (now - t_rep >= 10000u) {
        FILE *f;
        int i, g, t, nalive = 0, ndead = 0, nother = 0, nfz, fa = 0, fd = 0;
        unsigned cap, com, ng, dr, tb, ps, pf, pn, rp;
        double ra, rm, ca, cm;
        float fz[16 * 4];
        static const uint32_t pools[3] = { 0x3A7878u, 0x3A6738u, 0x3A6700u };
        static const char *const pname[3] = { "animation", "ragdoll", "playback" };
        t_rep = now;
        fm_roll_window();
        fm_scan();
        f = fopen("soldier_report.txt", "w");
        if (!f)
            return;
        nv2a_cg_stats(&g, &t, &cap, &com, &ng, &dr, &tb);
        nv2a_cg_timing(&ra, &rm, &ca, &cm, &ps, &pf, &pn, &rp);
        fprintf(f, "SOLDIER REPORT  uptime %.0f s  mode: %s\n\n", (double)now / 1000.0, s_ghost ? "ghost" : s_keep_mask ? "keep-alive (old)" : "off (vanilla)");
        for (i = 0; i < s_kc_nsol; i++) {
            uint32_t s = s_kc_sol[i];
            if (s < 0x10000u || s >= 0x90000000u || MEM32(s) != 0x317008u) { nother++; continue; }
            if (cg_mon_alive(s)) nalive++; else ndead++;
        }
        fprintf(f, "CENSUS  soldier objects known %d: alive %d, dead (not yet deleted) %d, other %d | dead set %d\n", s_kc_nsol, nalive, ndead, nother, s_lod_dead_n);
        fprintf(f, "POOLS   ");
        for (i = 0; i < 3; i++)
            fprintf(f, "%s used %u / %u (peak %u)   ", pname[i], (unsigned)MEM32(pools[i] + 0x1C), (unsigned)MEM32(pools[i] + 8), (unsigned)MEM32(pools[i] + 0x20));
        fprintf(f, "\n");
        fprintf(f, "GHOSTS  alive copies %d, soldiers followed %d | snapshots taken %u, ghosts made %u, deleted without a snapshot %u, drawn %u times, texture-bad %u\n",
                g, t, cap, com, ng, dr, tb);
        fprintf(f, "COST    ghost draw %.3f ms average, %.3f ms worst (last 10 s) over %u frames | snapshot copy %.3f ms average, %.3f ms worst\n", ra, rm, rp, ca, cm);
        fprintf(f, "TRIGGER ghosts drawn after a body %u times, by the fallback %u times, frames with ghosts but NO draw %u\n", ps, pf, pn);
        nfz = nv2a_cg_frozen(fz, 16, 2.0);
        fprintf(f, "\nFROZEN POSES (a body drawn with exactly the same pose for >= 2 s): %d\n", nfz);
        for (i = 0; i < nfz; i++) {
            int k, hit = -1;
            float bd = 0.7f;
            for (k = 0; k < s_kc_nsol; k++) {
                uint32_t s = s_kc_sol[k];
                float p[3], dx, dy;
                if (s < 0x10000u || s >= 0x90000000u || MEM32(s) != 0x317008u || !kc_pos(s, p))
                    continue;
                dx = p[0] - fz[i * 4]; dy = p[1] - fz[i * 4 + 1];
                if (sqrtf(dx * dx + dy * dy) < bd) { bd = sqrtf(dx * dx + dy * dy); hit = k; }
            }
            if (hit >= 0) {
                uint32_t s = s_kc_sol[hit];
                int alive = cg_mon_alive(s), dead = game_lod_is_dead(s);
                if (alive) fa++; else fd++;
                fprintf(f, "  at %.1f %.1f %.1f for %.1f s: soldier %08X %s%s, state(+D8) %u, health %.0f\n", (double)fz[i * 4], (double)fz[i * 4 + 1], (double)fz[i * 4 + 2],
                        (double)fz[i * 4 + 3], (unsigned)s, alive ? "ALIVE  <-- a frozen live soldier" : "dead (resting body, normal)", dead ? " [in dead set]" : "",
                        (unsigned)MEM32(s + 0xD8u), (double)MEMF(s + 0x2C60u + 0x9Cu));
            } else
                fprintf(f, "  at %.1f %.1f %.1f for %.1f s: no soldier object there (a prop, a weapon, or a soldier the monitor has not seen created)\n",
                        (double)fz[i * 4], (double)fz[i * 4 + 1], (double)fz[i * 4 + 2], (double)fz[i * 4 + 3]);
        }
        fprintf(f, "  => frozen LIVE soldiers: %d   resting dead bodies: %d\n", fa, fd);
        fprintf(f, "\n");
        fm_write(f, now);
        fprintf(f, "\nEVENTS (newest last)\n");
        {
            int n = s_nmon < MON_LINES ? s_nmon : MON_LINES, first = s_nmon - n;
            for (i = 0; i < n; i++)
                fprintf(f, "  %s\n", s_monlog[(first + i) % MON_LINES]);
        }
        fclose(f);
        fm_history(now);
    }
}

/* Model detail (Recomp settings row "Model detail", launcher lod=0..2, env RECOMP_LOD): 0 = the game's own distances (the
 * default), 1 = Higher, 2 = Highest. Its scale multiplies every bucket index: 0.75 reaches each level at 1.33 times the
 * distance, 0.5 at twice. Both values are a first guess: play_log.txt shows the level table to tune them. */
/* Hook at the top of sub_000F9690 (soldier animation update; this = soldier, arg = dt in 59.94 Hz frames).
 * Returns 1 = skip this update. Otherwise *dt may have been raised to the summed dt. */
int game_dead_dt_gate(uint32_t obj, float *dt)
{
    static int logged;
    int i, slot = -1, dead = 0;
    float acc;
    if (s_mon > 0)
        fm_f9690(obj);                          /* FREEZE-MON: one more animation update of this soldier */
    if (!fling_log_on() && !dead_dt_on())
        return 0;
    dead = game_lod_is_dead(obj);
    if (!dead)
        return 0;
    for (i = 0; i < DD_MAX; i++) {
        if (s_dd_obj[i] == obj) { slot = i; break; }
        if (slot < 0 && s_dd_obj[i] == 0) slot = i;
    }
    if (slot < 0)
        slot = 0;
    if (s_dd_obj[slot] != obj) {
        s_dd_obj[slot] = obj;
        s_dd_acc[slot] = 0.0f;
        s_dd_cnt[slot] = 0;
    }
    if (fling_log_on() && s_dd_cnt[slot] < 12 && logged < 600) {
        logged++;
        fprintf(stderr, "[DDT] soldier %08X update %d frame %u dt %.4f acc %.4f\n", (unsigned)obj, s_dd_cnt[slot],
                (unsigned)g_game_frames, (double)*dt, (double)s_dd_acc[slot]);
    }
    s_dd_cnt[slot]++;
    if (!dead_dt_on())
        return 0;
    acc = s_dd_acc[slot] + *dt;
    if (acc < 0.999f) {
        s_dd_acc[slot] = acc;
        return 1;
    }
    s_dd_acc[slot] = 0.0f;
    *dt = acc;
    return 0;
}

/* Hook at the top of sub_000FEFA0 (Havok body: set linear + angular velocity; this = the object, args = two vec3). */
void game_hkvel_log(uint32_t self, uint32_t lin, uint32_t ang, uint32_t ret)
{
    static int n;
    if (!fling_log_on() || n >= 300)
        return;
    n++;
    fprintf(stderr, "[HKVEL] frame %u self %08X lin %.2f %.2f %.2f ang %.2f %.2f %.2f ret %08X\n", (unsigned)g_game_frames,
            (unsigned)self, (double)MEMF(lin), (double)MEMF(lin + 4), (double)MEMF(lin + 8), (double)MEMF(ang),
            (double)MEMF(ang + 4), (double)MEMF(ang + 8), (unsigned)ret);
}

static const float k_lod_scale[5] = { 1.0f, 0.75f, 0.5f, 0.25f, 0.06f };
static const char *const k_lod_name[5] = { "Game", "Higher", "Highest", "Maximum", "Unlimited" };
static int s_lod_idx = -1;

static void lod_idx_init(void)
{
    if (s_lod_idx < 0) {
        const char *e = getenv("RECOMP_LOD");
        s_lod_idx = e && *e ? atoi(e) : 0;
        if (s_lod_idx < 0 || s_lod_idx > 4)
            s_lod_idx = 0;
    }
}

int game_lod_get(void)
{
    lod_idx_init();
    return s_lod_idx;
}

const char *game_lod_name(int idx)
{
    return k_lod_name[idx < 0 ? 0 : idx > 4 ? 4 : idx];
}

void game_lod_set(int idx)
{
    lod_idx_init();
    s_lod_idx = idx < 0 ? 0 : idx > 4 ? 4 : idx;
    fprintf(stderr, "[LOD] model detail now %s (bucket scale x%g)\n", k_lod_name[s_lod_idx], (double)k_lod_scale[s_lod_idx]);
}

/* The distance buckets' level table (LODManager+0x148). It is filled when a level loads, so game_lod_scale tries it every
 * 64 calls until it has an entry, and logs it once: play_log.txt then shows the distance where each level starts. */
static int lod_table_text(char *out, size_t n)
{
    uint32_t mgr = MEM32(0x3DB614), b, last = 0xFFFFFFFFu;
    int len, nz = 0;
    if (!mgr || mgr < 0x10000u || mgr >= 0xFD000000u)
        return 0;
    for (b = 0; b < 100; b++)
        if (MEM32(mgr + 0x148 + b * 4))
            nz++;
    if (!nz)
        return 0;
    len = snprintf(out, n, "level table by distance bucket (first bucket of each run):");
    for (b = 0; b < 100 && len < (int)n - 24; b++) {
        uint32_t v = MEM32(mgr + 0x148 + b * 4);
        if (v != last)
            len += snprintf(out + len, n - len, " %u:L%d", (unsigned)b, (int)v);
        last = v;
    }
    return 1;
}

/* The LOD distance of a request that follows the view angle (flag +0x39 of the manager's request and +0x1E of the
 * object) is multiplied by s = view angle * K, which is 1 at the game's 70 degrees. A wide view (our 90) made every
 * model drop to a coarser level 1.29 times sooner, like the draw distance did. With Model detail above Game, s is held
 * at 1 at most (zooming in, s < 1, still keeps detail farther). Game = untouched. */
float game_lod_fovscale(float s)
{
    lod_idx_init();
    if (s_lod_idx > 0 && !(s < 1.0f))               /* also catches NaN */
        return 1.0f;
    return s;
}

int game_lod_idx_now(void)
{
    lod_idx_init();
    return s_lod_idx;
}

float game_lod_scale(uint32_t req)
{
    static float dead_env = -1.0f;
    static unsigned calls;
    static int table_logged;
    float all, dead;
    int i;
    lod_idx_init();
    all = k_lod_scale[s_lod_idx];
    { extern int game_rtest_get(void); if (game_rtest_get() == 7) return 0.0f; }   /* DIAGNOSTIC Render test 7: every model at the finest level */
    if (dead_env < 0.0f) {
        const char *d = getenv("RECOMP_LOD_DEAD_SCALE");
        dead_env = d && *d ? (float)atof(d) : 0.0f;
    }
    if (!table_logged && !(++calls & 63)) {
        char text[400];
        if (lod_table_text(text, sizeof text)) {
            table_logged = 1;
            fprintf(stderr, "[LOD] %s; model detail %s\n", text, k_lod_name[s_lod_idx]);
        }
    }
    dead = dead_env > 0.0f ? dead_env : 1.0f;      /* (only an explicit RECOMP_LOD_DEAD_SCALE: the bucket scale jumps straight to the flat billboard level) */
    if (dead != 1.0f && req > 0x10000u && req < 0xFD000000u && s_lod_dead_n) {
        if (game_lod_is_dead(MEM32(req + 0x20)))
            return dead;
    }
    return all;
}

/* Dead soldiers (while corpses are kept) get a FIXED level of detail instead of the distance's: the highest level
 * shows spike shapes on bodies, the lowest one is a flat billboard picture of a standing soldier (what the global
 * bucket test showed). RECOMP_LOD_DEAD_LEVEL=<n> (default 1) is the level; the bucket table (LODManager+0x148, one
 * level per distance bucket) is logged once as "[LOD] table ..." so the number of levels is known. */
static int s_dead_level = -2;
static void lod_dead_level_init(void)
{
    if (s_dead_level == -2) {
        const char *e = getenv("RECOMP_LOD_DEAD_LEVEL");
        s_dead_level = e && *e ? atoi(e) : 0;      /* 0 = full detail since 2026-12-15 (his order; if the spikes come back they are hidden another way) */
    }
}

/* [ and ] (while the game window is in front, corpses kept): the dead soldiers' level of detail down / up, shown on
 * screen, so the right one can be found by eye (0 = highest detail ... 4 = the flat billboard). */
extern void recomp_osd_show(const char *msg);
static void lod_dead_keys(void)
{
    static int down;
    DWORD pid = 0;
    int up, dn, cur;
    char msg[48];
    if (!game_keep_corpses(8) || !game_dev_keys())
        return;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid != GetCurrentProcessId())
        return;
    up = (GetAsyncKeyState(VK_OEM_6) & 0x8000) != 0;
    dn = (GetAsyncKeyState(VK_OEM_4) & 0x8000) != 0;
    if ((up || dn) && !down) {
        lod_dead_level_init();
        cur = s_dead_level + (up ? 1 : -1);
        s_dead_level = cur < 0 ? 0 : cur > 4 ? 4 : cur;
        snprintf(msg, sizeof msg, "Dead bodies detail: %d  ( [ ] )", s_dead_level);
        recomp_osd_show(msg);
        fprintf(stderr, "[LOD] dead soldiers level now %d\n", s_dead_level);
    }
    down = up || dn;
}

int game_impact_cap(void)
{
    static int cap = -1;
    if (cap < 0) {
        const char *e = getenv("RECOMP_IMPACT_CAP");
        cap = e && *e ? atoi(e) : 3;       /* the game's own (was 1000: unproven, and more impacts = more sounds) */
        if (cap != 3)
            fprintf(stderr, "[IMPACT] per-object impact effect cap %d (the game's own: 3)\n", cap);
    }
    return cap;
}

/* IMPACT-DBG: why is blood missing on some hits? Counts every call of the impact spawner sub_001497B0 by caller and
 * outcome (1 entered, 2 global flag skip, 3 short-vector skip, 4 per-object cap skip, 5 effect event posted).
 * RECOMP_IMPACT_DBG=1 -> [IMPACTDBG] lines in play_log.txt. */
/* HIT-DBG: soldier hit handler sub_000FB7C0 (spawns Pls_impactBodyBlood01 near its end). 20 entered, 25 damage value
 * (blood needs > 0), 26 fade alpha of the victim (blood needs >= 0.75), 27 blood path reached, 21/22/23/24 = exits
 * (21 early out after the first checks, 22 skipped the effects, 23 no damage / fading, 24 no target). */
void game_hit_dbg(int id, uint32_t bits)
{
    static int on = -1;
    static uint32_t cnt[48], last, nd, nf;
    float v;
    uint32_t now;
    if (on < 0) {
        const char *e = getenv("RECOMP_IMPACT_DBG");
        on = e && *e && *e != '0';
    }
    if (!on || id < 20 || id > 40)
        return;
    cnt[id]++;
    memcpy(&v, &bits, 4);
    if (id == 25 && nd++ < 120)
        fprintf(stderr, "[HITDBG] damage %g\n", (double)v);
    if (id == 26 && nf++ < 120)
        fprintf(stderr, "[HITDBG] victim fade value %g\n", (double)v);
    now = GetTickCount();
    if (now - last >= 5000) {
        last = now;
        fprintf(stderr, "[HITDBG] entered %u damage-checked %u fade-checked %u BLOOD-PATH %u | exits: early %u noeffects %u nodamage-or-fading %u notarget %u\n",
                cnt[20], cnt[25], cnt[26], cnt[27], cnt[21], cnt[22], cnt[23], cnt[24]);
        fprintf(stderr, "[HITDBG] noeffects reasons: no-owner-flag %u owner-flag2000 %u soldier-no-D8 %u D8-state!=2 %u victim-flag13 %u | blood-all bypasses %u\n",
                cnt[30], cnt[31], cnt[32], cnt[33], cnt[34], cnt[35]);
    }
}

/* SHOT-PROBE: RECOMP_SHOT_PROBE=1 logs each shot (the spawn matrix and the owner, sub_000F5180), each soldier hit
 * test (the shot's segment, +0x1C0 to +0x60 of its object, and the victim, sub_000FA8C0) and the test's result
 * (sub_000FB7C0), with the game's step. Off by default; a flag test per call when off. */
static int shot_probe_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_SHOT_PROBE");
        on = e && *e && *e != '0';
    }
    return on;
}

static float shot_f(uint32_t va)
{
    uint32_t w = MEM32(va);
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static unsigned shot_lines;
static FILE *shot_fp;

/* Own file (shot_probe_<date>_<time>.txt), so a .bat log that is overwritten or rotated cannot lose the run. */
static FILE *shot_out(void)
{
    if (!shot_fp) {
        char name[64];
        SYSTEMTIME t;
        GetLocalTime(&t);
        snprintf(name, sizeof name, "shot_probe_%04d%02d%02d_%02d%02d%02d.txt",
                 t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        shot_fp = fopen(name, "w");
        if (!shot_fp)
            shot_fp = stderr;
    }
    return shot_fp;
}

static unsigned traceFire,traceTests,traceHits,traceReload,traceBlocked;
void game_shot_fire(uint32_t m, uint32_t owner)
{
    traceFire++;
    int k;
    FILE *f;
    if (!shot_probe_on() || shot_lines++ >= 30000)
        return;
    f = shot_out();
    fprintf(f, "[SHOT] fire frame %u step %g owner %08X matrix", (unsigned)g_game_frames, (double)shot_f(0x373268), owner);
    for (k = 0; k < 16; k++)
        fprintf(f, " %g", (double)shot_f(m + 4 * k));
    fprintf(f, "\n");
    fflush(f);
}

/* One line per soldier hit test: the object (its vtable tells the bullet class), the step, the segment. A bullet
 * shows as a chain of lines with the same obj where the next "from" equals the previous "to". */
void game_shot_hit(uint32_t obj, uint32_t victim)
{
    traceTests++;
    FILE *f;
    if (!shot_probe_on() || shot_lines++ >= 30000)
        return;
    f = shot_out();
    fprintf(f, "[SHOT] hit test t %u frame %u step %g obj %08X vt %08X victim %08X from %g %g %g to %g %g %g\n",
            (unsigned)GetTickCount(), (unsigned)g_game_frames, (double)shot_f(0x373268), obj, (unsigned)MEM32(obj), victim,
            (double)shot_f(obj + 0x1C0), (double)shot_f(obj + 0x1C4), (double)shot_f(obj + 0x1C8),
            (double)shot_f(obj + 0x60), (double)shot_f(obj + 0x64), (double)shot_f(obj + 0x68));
    fflush(f);
}

void game_shot_result(uint32_t r)
{
    if(r)traceHits++;
    FILE *f;
    if (!shot_probe_on() || shot_lines++ >= 30000)
        return;
    f = shot_out();
    fprintf(f, "[SHOT] hit test result %u\n", r);
    fflush(f);
}

/* RELOAD-PROBE (RECOMP_RELOAD_PROBE=1): each look update of the player, compare 0x200 bytes of the player object
 * (+0x1100) and 0x300 bytes of the held weapon object (pointer at player+0x1128) with the last snapshot and log the
 * words that changed (at most 60 lines per word), to reload_probe_<time>.txt. Shows what a reload changes. */
static FILE *rl_fp;
static uint32_t rl_prev_p[0x200 / 4], rl_prev_w[0x300 / 4], rl_wobj;
static unsigned short rl_cnt_p[0x200 / 4], rl_cnt_w[0x300 / 4];
static unsigned rl_cap = 60, rl_line_cap = 40000;   /* RECOMP_RELOAD_PROBE=2: per word 3000 changes, 300000 lines (fire-rate hunt) */
static double rl_ms(void) { LARGE_INTEGER q, f; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f); return 1000.0 * (double)q.QuadPart / (double)f.QuadPart; }
static unsigned rl_lines;
static uint32_t rl_base;
/* FIRE-RATE (new in 0.9.1): the game's own cooldown is frame-rate bound (the MP40 shoots every 41 ms from 60 fps up, 67 ms at
 * 30 fps). The shot cadence is therefore held at the trigger: after each bullet of an AUTOMATIC weapon the right trigger
 * reads released for the chosen number of ms (mkb_input.c), then the held button counts as a fresh press. A weapon is
 * automatic when two of its bullets come < 100 ms apart without a new press. */
static const int k_fire_gate[4] = { 0, 67, 90, 120 };    /* ms between an automatic weapon's shots: Fast (the game's own) / Normal (30 fps) / Slow / Slowest */      /* Fast (the game's own) / Normal (30 fps feel) / Slow / Slowest */
static const char *const k_fire_name[4] = { "Fast", "Normal", "Slow", "Slowest" };
static int s_fire_idx = -1;
static void fire_idx_init(void)
{
    if (s_fire_idx < 0) {
        const char *e = getenv("RECOMP_FIRE_CAP");
        s_fire_idx = e && *e ? atoi(e) : 1;
        if (s_fire_idx < 0 || s_fire_idx > 3)
            s_fire_idx = 1;
    }
}
int game_fire_get(void) { fire_idx_init(); return s_fire_idx; }
void game_fire_set(int i) { fire_idx_init(); s_fire_idx = i < 0 ? 0 : i > 3 ? 3 : i; }
const char *game_fire_name(int i) { return k_fire_name[i < 0 ? 0 : i > 3 ? 3 : i]; }

static int fire_cap_skip(uint32_t self, uint32_t ev, uint32_t pc)
{
    (void)self; (void)ev; (void)pc;
    return 0;
}

/* PHANTOM SHOT: the bullet is an event inside the Fire animation (type C804 -> weapon event 49), and the shot cooldown only starts
 * with the bullet. The held trigger asks for a shot every frame, so an automatic weapon (def flag 87B71023) restarted its animation
 * every frame until that event had passed. MP40 / Thompson / PPSH carry it on animation frame 0 and always got through; the Stg and
 * the multiplayer MP28 / Sten / Bar carry it on frame 1 (33 ms), which a game above 30 fps never reached: the gun played Fire, no bullet
 * and no ammo used (his log 2026-12-22: 33 restarts in 457 ms). Now a restart waits until the running animation has fired its bullet.
 * After 400 ms without one the restart is let through, so nothing can lock the trigger. Hooks in recomp_0020.c: sub_000A4190 (refire),
 * sub_000A3F40 and sub_000A42E0 (Fire / AimFire started); the bullet event comes from game_wevent. RECOMP_PHANTOM_FIX=0 = off. */
static struct { uint32_t sol; double t0; unsigned held; } s_fw[4];
void game_fire_begin(uint32_t sol)
{
    static unsigned next;
    int i;
    for (i = 0; i < 4 && s_fw[i].sol != sol; i++)
        ;
    if (i == 4)
        i = (int)(next++ & 3u);
    s_fw[i].sol = sol;
    s_fw[i].t0 = rl_ms();
    s_fw[i].held = 0;
}
static void fire_bullet_event(uint32_t sol)
{
    static unsigned n;
    int i;
    for (i = 0; i < 4; i++)
        if (s_fw[i].sol == sol) {
            if (s_fw[i].held && n++ < 40)
                fprintf(stderr, "[PHANTOM] shot saved: %u restarts held back, bullet %.1f ms after the start\n", s_fw[i].held, rl_ms() - s_fw[i].t0);
            s_fw[i].sol = 0;
        }
}
int game_refire_block(uint32_t sol)     /* 1 = the running Fire animation still owes its bullet, do not restart it */
{
    static int on = -1;
    static unsigned n;
    int i;
    if (on < 0) {
        const char *e = getenv("RECOMP_PHANTOM_FIX");
        on = !(e && *e == '0');
    }
    if (!on || !sol)
        return 0;
    for (i = 0; i < 4; i++)
        if (s_fw[i].sol == sol) {
            if (rl_ms() - s_fw[i].t0 < 400.0) {
                s_fw[i].held++;
                return 1;
            }
            if (n++ < 20)
                fprintf(stderr, "[PHANTOM] no bullet within 400 ms (%u restarts held back), restart let through\n", s_fw[i].held);
        }
    return 0;
}

int game_wevent(uint32_t self, uint32_t ev, uint32_t sp)
{
    extern uint32_t game_pc_get(void);
    uint32_t pc = game_pc_get();
    int near_pc, skip = fire_cap_skip(self, ev, pc);
    if (ev == 49)
        fire_bullet_event(self);
    if(pc>=0x80000000u && self==MEM32(pc+0x1CC) && ev!=65 && ev!=4){
        snow8_event=ev; snow8_seq++;
        if(ev==49)snow8_fire++;
        if(ev==5)snow8_action++;
        { extern void game_tp_wevent(uint32_t); game_tp_wevent(ev); }
    }
    if (ev == 49 && pc >= 0x80000000u && self == MEM32(pc + 0x1CC)) {   /* FIRE-CALLERS: who delivers the player's shot event */
        static unsigned nfc;
        if (nfc < 25) {
            uint32_t k, v;
            nfc++;
            fprintf(stderr, "[FIRECALL] t %.3f ret %08X chain:", rl_ms(), MEM32(sp));
            for (k = 4; k < 0x100; k += 4) {
                v = MEM32(sp + k);
                if (v > 0x10000u && v < 0x340000u)
                    fprintf(stderr, " %08X", v);
            }
            fprintf(stderr, "\n");
        }
    }
    if (pc >= 0x80000000u && self == MEM32(pc + 0x1CC) && ev != 65 && ev != 4)   /* the player soldier's events, to tell a reload from a pin pull */
        fprintf(stderr, "[GRENTIMER] t %.2f player event %u (end=%.2f)\n", s_gt, (unsigned)ev, s_gren_end);

    if (!rl_fp)
        return skip;
    near_pc = pc && self + 0x3000u > pc && self < pc + 0x3000u;
    if (near_pc && MEM32(self + 0x1128) >= 0x80000000u)
        rl_base = self;
    if (rl_lines < rl_line_cap) {
        fprintf(rl_fp, "[RLP] t %.3f EVENT %u this %08X (pc%+d) near %d\n", rl_ms(), (unsigned)ev, self, (int)(self - pc), near_pc);
        rl_lines++;
    }
    return skip;
}


void game_reload_poll(uint32_t pc)
{
    static int on = -1;
    uint32_t wobj, i;
    if (on < 0) {
        const char *e = getenv("RECOMP_RELOAD_PROBE");
        on = e && *e && *e != '0';
        if (on && *e == '2') { rl_cap = 3000; rl_line_cap = 300000; }
    }
    if (!on || pc < 0x80000000u || rl_lines > rl_line_cap)
        return;
    if (!rl_fp) {
        char name[64];
        SYSTEMTIME t;
        GetLocalTime(&t);
        snprintf(name, sizeof name, "reload_probe_%04d%02d%02d_%02d%02d%02d.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        rl_fp = fopen(name, "w");
        if (!rl_fp)
            return;
        fprintf(rl_fp, "[RLP] start player %08X\n", pc);
    }
    for (i = 0; i < 0x200 / 4; i++) {
        uint32_t v = MEM32(pc + 0x1100 + 4 * i);
        if (v != rl_prev_p[i]) {
            rl_prev_p[i] = v;
            if (rl_cnt_p[i] < rl_cap) {
                float f; memcpy(&f, &v, 4);
                rl_cnt_p[i]++;
                fprintf(rl_fp, "[RLP] t %.3f step %g player+%X = %08X (%g)\n", rl_ms(), (double)shot_f(0x373268), 0x1100 + 4 * i, v, (double)f);
                rl_lines++;
            }
        }
    }
    if (!rl_base) {
        uint32_t cand[3], k;
        cand[0] = MEM32(pc + 0x1CC); cand[1] = MEM32(pc + 0x1FC); cand[2] = pc;
        for (k = 0; k < 3; k++)
            if (cand[k] >= 0x80000000u && MEM32(cand[k] + 0x1128) >= 0x80000000u) {
                rl_base = cand[k];
                fprintf(rl_fp, "[RLP] soldier base candidate %u = %08X (weapon %08X)\n", k, rl_base, MEM32(rl_base + 0x1128));
                break;
            }
    }
    if (!rl_base) {
        static unsigned nextlog;
        if ((int)(GetTickCount() - nextlog) > 0) {
            nextlog = GetTickCount() + 3000;
            fprintf(rl_fp, "[RLP] no weapon holder yet: pc+1CC=%08X pc+1FC=%08X pc+1128=%08X\n", MEM32(pc + 0x1CC), MEM32(pc + 0x1FC), MEM32(pc + 0x1128));
        }
    }
    if (rl_base)
        pc = rl_base;
    wobj = MEM32(pc + 0x1128);
    if (wobj != rl_wobj) {
        rl_wobj = wobj;
        fprintf(rl_fp, "[RLP] t %u held weapon object now %08X\n", (unsigned)GetTickCount(), wobj);
        memset(rl_cnt_w, 0, sizeof rl_cnt_w);
        if (wobj >= 0x80000000u)
            for (i = 0; i < 0x300 / 4; i++)
                rl_prev_w[i] = MEM32(wobj + 4 * i);
        rl_lines++;
    }
    if (wobj >= 0x80000000u) {
        for (i = 0; i < 0x300 / 4; i++) {
            uint32_t v = MEM32(wobj + 4 * i);
            if (v != rl_prev_w[i]) {
                rl_prev_w[i] = v;
                if (rl_cnt_w[i] < rl_cap) {
                    float f; memcpy(&f, &v, 4);
                    rl_cnt_w[i]++;
                    fprintf(rl_fp, "[RLP] t %.3f step %g weapon+%X = %08X (%g)\n", rl_ms(), (double)shot_f(0x373268), 4 * i, v, (double)f);
                    rl_lines++;
                }
            }
        }
    }
    fflush(rl_fp);
}

/* PROJ-PROBE: the projectile class (vtable 0x323930). sub_00183C90 builds one (def pointer, speed, position, direction,
 * owner), sub_00183610 is its per-update call (arg = step). Logs creation and up to 120 updates of each of the last
 * 24 objects created, into the same shot_probe file. */
static uint32_t game_pc_val;
uint32_t game_pc_get(void) { return game_pc_val; }

/* FIRST-PERSON BODY: the roots (+0x60) of the living squad mates (team 6, American like the player) within 40 m, nearest first. The renderer copies
 * the body from one of them (a German would be the wrong uniform). Returns how many were written. */
int game_fp_friends(float (*out)[3], int max)
{
    float pp[3], best_d[8];
    int n = 0, i;
    uint32_t pl = game_pc_val;
    if (max > 8) max = 8;
    if (!ed_ptr(pl))
        return 0;
    pp[0] = ed_f(pl + 0x90u); pp[1] = ed_f(pl + 0x94u); pp[2] = ed_f(pl + 0x98u);
    for (i = 0; i < s_kc_nsol; i++) {
        uint32_t s = s_kc_sol[i];
        float p[3], dx, dy, d;
        int k, at;
        if (!ed_ptr(s) || MEM32(s) != 0x317008u || MEM32(s + 0xD8u) != 6u || !cg_mon_alive(s) || !kc_pos(s, p))
            continue;
        dx = p[0] - pp[0]; dy = p[1] - pp[1];
        d = dx * dx + dy * dy;
        if (d > 1600.0f)
            continue;
        for (at = 0; at < n && best_d[at] <= d; at++) {}
        if (at >= max)
            continue;
        for (k = (n < max ? n : max - 1); k > at; k--) {
            best_d[k] = best_d[k - 1];
            out[k][0] = out[k - 1][0]; out[k][1] = out[k - 1][1]; out[k][2] = out[k - 1][2];
        }
        best_d[at] = d;
        out[at][0] = p[0]; out[at][1] = p[1]; out[at][2] = p[2];
        if (n < max) n++;
    }
    return n;
}

/* AUTO-SWITCH (Recomp Settings "Auto switch weapon"): when the player's magazine runs dry the port presses Change weapon
 * (B) by itself, so the other gun comes up instead of the long reload. Read from the game: the held weapon object is
 * MEM32(MEM32(pc + 0x1CC) + 0x1128); its ammo word at +0x1CC is clip (high 16 bits) | reserve (low 16 bits), and the clip
 * only changes by shooting (a reload moves rounds at its end, measured 2026-11-04; the Karabiner's moves at once). A clip
 * that goes 1 -> 0 (or 1 -> full) within 400 ms of the player's own bullet starts it (a grenade has a 300-frame fuse life
 * in its row, so it never counts as a bullet). B is pulsed (40 ms down / 40 ms up, console B in mkb_input.c via
 * g_mkb_inject_weapon_until_ms) until the held weapon object changes, 2.5 s at most. Switching to an empty gun never starts a new round
 * (the clip is re-read when the weapon object changes). RECOMP_AUTO_SWITCH=1 turns it on (ini auto_switch). */
extern volatile double g_mkb_inject_weapon_until_ms;
static int s_autosw = -1;
static double s_ab_last_bullet_ms;
static volatile unsigned s_player_shots;      /* counts the player's own gun bullets (SNIPER RECOIL in game_sfx.c reads it) */
int game_autoswitch_get(void)
{
    if (s_autosw < 0) {
        const char *e = getenv("RECOMP_AUTO_SWITCH");
        s_autosw = e && e[0] == '2' ? 2 : e && e[0] == '1' ? 1 : 0;
    }
    return s_autosw;
}
/* 0 = off, 1 = when the magazine runs empty, 2 = only when the weapon is out of ammo altogether (clip and reserve) */
void game_autoswitch_set(int mode) { game_autoswitch_get(); s_autosw = mode == 2 ? 2 : mode == 1 ? 1 : 0; }

/* MANUAL RELOAD (Recomp Settings "Manual reload", ini manual_reload, env RECOMP_MANUAL_RELOAD): with an empty magazine the game
 * does not start the reload by itself, it waits for the Reload button. The auto reload is an Action event (5) that the gun's Idle
 * and AimIdle state-enter functions (sub_000A32B0 / sub_000A38F0, recomp_0020.c, marked MANUAL-RELOAD) build when the clip is 0 and the
 * reserve is not; they ask game_manreload_block() first. A real Action press (g_recomp_a_press) opens a short window in which the
 * event is let through, so pressing Reload at the moment the gun settles still works. Only the player's soldier is held back. While
 * it is on, Auto switch weapon mode 1 (magazine empty) acts as mode 2 (clip and reserve empty): an empty magazine is for the
 * player to reload, the switch comes when the weapon has nothing left. */
static int s_manrel = -1;
static double s_mr_last_a_ms = -1e9;
static uint32_t s_mr_player_sol;
int game_manreload_get(void)
{
    if (s_manrel < 0) {
        const char *e = getenv("RECOMP_MANUAL_RELOAD");
        s_manrel = e && *e && atoi(e) != 0 ? 1 : 0;
    }
    return s_manrel;
}
void game_manreload_set(int on) { game_manreload_get(); s_manrel = on ? 1 : 0; }

static void manrel_poll(uint32_t pc)
{
    static unsigned seen_a;
    uint32_t sol;
    if (pc < 0x80000000u)
        return;
    sol = MEM32(pc + 0x1CC);
    s_mr_player_sol = sol >= 0x80000000u ? sol : 0;
    if (g_recomp_a_press != seen_a) {
        seen_a = g_recomp_a_press;
        s_mr_last_a_ms = rl_ms();
    }
}

/* 1 = skip the automatic reload event for this soldier (called from the gun state-enter functions) */
extern unsigned game_held_weapon_mag(void);
int game_manreload_block(uint32_t soldier)
{
    static unsigned n;
    if(soldier && soldier==s_mr_player_sol)traceReload++;
    if (!game_manreload_get() || !soldier || soldier != s_mr_player_sol)
        return 0;
    if (rl_ms() - s_mr_last_a_ms < 400.0)
        return 0;
    traceBlocked++;
    if (n++ < 8)
        fprintf(stderr, "[MANRELOAD] auto reload held back (soldier %08X)\n", soldier);
    return 1;
}

static void autoswitch_poll(uint32_t pc)
{
    static uint32_t prev_w;
    static unsigned prev_clip;
    static int pending, tries;
    static double t_start, t_check;
    uint32_t sol, w, ammo;
    unsigned clip;
    double now;

    if (!game_autoswitch_get() || pc < 0x80000000u)
        return;
    sol = MEM32(pc + 0x1CC);
    if (sol < 0x80000000u)
        return;
    w = MEM32(sol + 0x1128);
    if (w < 0x80000000u)
        return;
    ammo = MEM32(w + 0x1CC);
    clip = ammo >> 16;
    now = rl_ms();
    if (w != prev_w) {
        if (pending)
            fprintf(stderr, "[AUTOSWITCH] held weapon object %08X -> %08X (clip %u reserve %u) after %.0f ms, %d pulse(s)\n",
                    prev_w, w, clip, ammo & 0xFFFFu, now - t_start, tries);
        prev_w = w;
        prev_clip = clip;
        pending = 0;
        return;
    }
    if (pending) {
        /* the game ignores a Change weapon press for the first part of the reload / shot recovery (measured: the press 40 ms
         * after the empty clip was dropped, one 740 ms later worked), so B is pulsed (40 ms down, 40 ms up) until the held
         * weapon object changes: the switch happens as early as the game allows. The Karabiner's clip is refilled within
         * a frame of the last shot, so a refill does not stop it. */
        if (now - t_start > 2500.0) {
            fprintf(stderr, "[AUTOSWITCH] gave up after %d pulses (weapon %08X stayed)\n", tries, w);
            pending = 0;
        } else if (now >= t_check) {
            g_mkb_inject_weapon_until_ms = now + 40.0;
            t_check = now + 80.0;
            tries++;
        }
        prev_clip = clip;
        return;
    }
    /* the last round of the clip was fired: the clip reads 0, or (a Karabiner-style reload that moves the rounds at once)
     * it already jumped back up within the same moment; either way within 400 ms of the player's own gun bullet */
    /* mode 2 (out of ammo altogether): only a clip that is empty with nothing left in the reserve counts; a clip that
     * refills at once (the Karabiner's) has rounds left, so it never starts a switch */
    if (game_autoswitch_get() == 2 || game_manreload_get()) {
        if (prev_clip > 0 && clip == 0 && (ammo & 0xFFFFu) == 0 && now - s_ab_last_bullet_ms < 400.0) {
            pending = 1;
            tries = 0;
            t_start = now;
            t_check = now;
            fprintf(stderr, "[AUTOSWITCH] out of ammo on weapon %08X (clip 0, reserve 0): switching\n", w);
        }
        prev_clip = clip;
        return;
    }
    if (((prev_clip > 0 && clip == 0) || (prev_clip == 1 && clip > 1)) && now - s_ab_last_bullet_ms < 400.0) {
        pending = 1;
        tries = 0;
        t_start = now;
        t_check = now;
        fprintf(stderr, "[AUTOSWITCH] clip empty on weapon %08X (clip %u, reserve %u): switching\n", w, clip, ammo & 0xFFFFu);
    }
    prev_clip = clip;
}

/* RELOAD WHILE AIMING (Recomp Settings "Reload while aiming", ini aim_reload, env RECOMP_AIM_RELOAD): the game does not reload
 * while the soldier is in the aim state, and the aim has to stay up, so the port does the reload itself: Action pressed with Aim
 * held and the magazine not full starts a 1.5 s reload (the Karabiner's measured reload time; the trigger reads released
 * meanwhile), at its end the rounds move from the reserve to the clip in the weapon's ammo word (+0x1CC: clip high 16 bits,
 * reserve low 16 bits; magazine size = +0x114 low 16 bits). A weapon change cancels it. No reload animation or sound. */
extern volatile int g_mkb_aimreload_on, g_mkb_aimreload_block;
extern volatile unsigned g_mkb_aimreload_press;
static double t_end;                    /* QPC ms the running aim reload ends; 0 = none */
#define AIMRELOAD_MS 1500.0
/* How far the aim reload is, 0..1; -1 when none runs (game_sfx.c moves the view with it). */
float game_aimreload_progress(void)
{
    double now = rl_ms();
    if (t_end <= 0.0 || now >= t_end)
        return -1.0f;
    return (float)(1.0 - (t_end - now) / AIMRELOAD_MS);
}
unsigned game_held_weapon_mag(void);   /* recomp_manual.c: magazine size from the weapon definition */
static unsigned reloadStarts,inputResets,reloadRepairs;
extern volatile DWORD g_stg_release_until;
extern volatile int g_stg_input;
extern volatile unsigned g_stg_masked;
extern unsigned snow_surface_redirects;
/* Observe the active first-person state instead of the world soldier update.
 * No simulated attack or damage event. A stuck held input gets a release
 * interval only while the physical button is still held. */
static void animation_recovery(uint32_t sol,uint32_t w,uint32_t ammo,double now){
    extern const char *snow6_item_label(void);
    extern volatile int g_mkb_fmode;
    static double releaseStart;
    static unsigned beforeMask,prevFire,stallFrame;
    static int firedDuringHold;
    static uint32_t prevW,prevSol,original,prevKind,prevClip;
    static unsigned prevAction,prevAuto,prevShots;
    static double since,stall,last;
    static int pending,requested,retries;
    unsigned flags=MEM8(sol+0x115b)|((unsigned)MEM8(sol+0x115c)<<8);
    uint32_t kind=MEM32(sol+0x1120);
    int changed=prevW!=w || prevSol!=sol || prevKind!=kind || now-last>250 || recomp_menu_up();
    int imported=ed_all_weapons() && ed_native &&
                 (kind==0x7468B3BEu || kind==0xD0CE0389u) && !ed_native_weapon(kind);
    int shot=prevShots!=s_player_shots || (imported && !changed && (ammo>>16)<prevClip);
    /* An animation event can arrive even when the fire gate rejected it.
     * On the two imported guns require a shot or ammunition change. */
    int progress=shot || (!imported && prevFire!=snow8_fire);
    prevKind=kind;prevClip=ammo>>16;
    if(changed || g_stg_input<=40 || t_end>0 || g_mkb_fmode)firedDuringHold=0;
    else if(progress)firedDuringHold=1;
    if(changed || progress || g_stg_input<=40 || t_end>0 || g_mkb_fmode){
        retries=0;stall=releaseStart=0;g_stg_release_until=0;
    }
    prevFire=snow8_fire;
    if(changed || shot){pending=requested=0;}
    if(!changed && (prevAction!=snow8_action || prevAuto!=traceReload))requested=1;
    prevAction=snow8_action;prevAuto=traceReload;prevShots=s_player_shots;
    prevSol=sol;prevW=w;last=now;
    if(changed || t_end>0 || game_split_mode())return;
    const char *label=snow6_item_label();
    if(!imported && !_stricmp(label,"Gewehr")){
        if(requested && flags==256 && !pending && (ammo>>16)<10 && (ammo&65535)){
            original=ammo;since=now;pending=1;requested=0;reloadStarts++;
        }
        if(pending && (ammo!=original || flags!=256))pending=0;
        if(pending && now-since>=3030){
            /* Both recorded runs returned to Idle at 3060-3100 ms, sometimes
             * missing event 53. Only complete the unchanged transfer once. */
            unsigned clip=ammo>>16,res=ammo&65535,move=10-clip;
            if(move>res)move=res;
            if(move && now-since<3250){
                MEM32(w+0x1cc)=((clip+move)<<16)|(res-move);
                reloadRepairs++;
            }
            pending=0;
        }
        if(flags==257)requested=0;
    }else if((imported || !_stricmp(label,"Stg")) && g_stg_input>40 && !g_mkb_fmode &&
             (ammo>>16)>0 && !shot && (flags==0 || flags==257)){
        /* Wait for idle acknowledgement instead of assuming 85 ms was enough.
         * Only mask input, never assert it. Hard timeout even if polling stops. */
        if(releaseStart){
            if((flags==257 && g_stg_masked!=beforeMask && now-releaseStart>=55) ||
               now-releaseStart>=300){
                g_stg_release_until=0;releaseStart=stall=0;
            }
        }else if(!stall){
            if(flags==0 || imported){stall=now;stallFrame=g_game_frames;}
        /* Snow12 first events took 46-78 ms. Give subsequent events more
         * time and require multiple simulation frames even on a slow host. */
        }else if(now-stall>=(firedDuringHold || retries ? 175 : 100) &&
                 (unsigned)g_game_frames-stallFrame>=5 && retries<3){
            beforeMask=g_stg_masked;releaseStart=now;
            g_stg_release_until=GetTickCount()+300;
            if (imported && s_ed_dbg)
                fprintf(stderr, "[FIRE-RECOVERY] %08X clip %u flags %u retry %d\n", kind, ammo>>16, flags, retries+1);
            retries++;inputResets++;
        }
    }else{
        stall=releaseStart=0;g_stg_release_until=0;
    }
}
static void snow8_trace(uint32_t w,uint32_t ammo,uint32_t sol){
    extern const char *snow6_item_label(void);
    extern volatile int g_mkb_fmode,g_mkb_aim_held;
    static FILE *log;
    static unsigned lastW,lastAmmo,lastPress,lastShots,lastReload,lines;
    static unsigned lastSeq,lastUpdated,lastState;
    unsigned state=MEM8(sol+0x115b)|((unsigned)MEM8(sol+0x115c)<<8);
    static DWORD stamp,flush;
    static int lastRT;
    DWORD t=GetTickCount();
    unsigned press=g_recomp_a_press;
    int rt=g_recomp_rt_last>40;
    static int enabled=-1;
    if(enabled<0)enabled=getenv("MOH_SNOW_TRACE")!=NULL;
    if(!enabled)return;
    if(lines>=65000 || (t-stamp<200 && lastW==w && lastAmmo==ammo && lastPress==press &&
        lastShots==s_player_shots && lastRT==rt && lastReload==traceReload &&
        lastSeq==snow8_seq && lastState==state && lastUpdated==snow8_updated))return;
    if(!log){
        char path[MAX_PATH];
        if(!GetModuleFileNameA(NULL,path,sizeof path))return;
        char *tail=strrchr(path,'\\');
        if(!tail || sizeof path-(tail-path)<40)return;
        SYSTEMTIME st;GetLocalTime(&st);
        snprintf(tail+1,sizeof path-(tail+1-path),"Snow13_%02d%02d%02d_%02d%02d%02d.csv",st.wYear%100,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);
        log=fopen(path,"w");
        if(!log){lines=65000;return;}
        fputs("ms,frame,item,changed,clip,reserve,trigger,action_count,aim,mode,manual,aim_reload,auto_requests,blocked,player_shots,player_fire_events,scene_tests,scene_hits,action_events,event_seq,last_event,state_flags,created,first_update,reload_starts,input_resets,recoveries,input_before_mask,masked_reads,surface_redirects\n",log);
    }
    fprintf(log,"%lu,%u,%s,%d,%u,%u,%d,%u,%d,%d,%d,%.3f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%u,%u\n",
        (unsigned long)t,(unsigned)g_game_frames,snow6_item_label(),w!=lastW,ammo>>16,ammo&65535,
        rt,press,g_mkb_aim_held,g_mkb_fmode,game_manreload_get(),game_aimreload_progress(),
        traceReload,traceBlocked,s_player_shots,snow8_fire,snow8_tests,snow8_hits,
        snow8_action,snow8_seq,snow8_event,state,snow8_created,snow8_updated,reloadStarts,inputResets,reloadRepairs,
        g_stg_input,g_stg_masked,snow_surface_redirects);
    lastSeq=snow8_seq;lastUpdated=snow8_updated;lastState=state;
    if(t-flush>750){fflush(log);flush=t;}
    lines++;stamp=t; lastW=w;lastAmmo=ammo;lastPress=press;lastShots=s_player_shots;lastRT=rt;lastReload=traceReload;
}
static void aimreload_poll(uint32_t pc)
{
    extern volatile int g_mkb_aim_held;
    extern volatile double g_mkb_gate_until_ms;
    static unsigned aseen;
    static int init;
    static uint32_t pw;
    uint32_t sol, w, ammo, mag;
    unsigned clip, res, take;
    double now;

    if (pc < 0x80000000u || game_split_mode())
        return;
    sol = MEM32(pc + 0x1CC);
    if (sol < 0x80000000u)
        return;
    w = MEM32(sol + 0x1128);
    if (w < 0x80000000u)
        return;
    now = rl_ms();
    {   /* Confirm an actual transfer, including ordinary non-aimed reloads. */
        extern volatile LONG winter_reload;
        static uint32_t lastW,lastAmmo;
        uint32_t a=MEM32(w+0x1cc);
        animation_recovery(sol,w,a,now);
        a=MEM32(w+0x1cc);
        snow8_trace(w,a,sol);
        if(w==lastW && (a>>16)>(lastAmmo>>16) && (a&65535)<(lastAmmo&65535))
            InterlockedIncrement(&winter_reload);
        lastW=w;lastAmmo=a;
    }
    if (!init) {
        init = 1;
        aseen = g_mkb_aimreload_press;
    }
    {   /* can a reload start? then mkb_input keeps Action from the game while Aim is held (the game would drop the aim) */
        uint32_t am = MEM32(w + 0x1CC), mg = game_held_weapon_mag();
        g_mkb_aimreload_block = t_end > 0.0 || ((am >> 16) < mg && (am & 0xFFFFu) > 0 && mg < 1000u && game_held_weapon_grenade() != 1);
        if (g_mkb_aim_held) {   /* diagnostic: what the poll sees while Aim is held (changes only) */
            static uint32_t lw, la; static unsigned lm, ln;
            if ((w != lw || am != la || mg != lm) && ln < 40) {
                lw = w; la = am; lm = mg; ln++;
                fprintf(stderr, "[AIMRELOAD] aim held: weapon %08X ammo %08X (clip %u reserve %u) mag %u grenade %d block %d\n", w, am,
                        am >> 16, am & 0xFFFFu, mg, game_held_weapon_grenade(), g_mkb_aimreload_block);
            }
        }
    }
    if (t_end > 0.0) {
        if (w != pw) {
            t_end = 0.0;
            fprintf(stderr, "[AIMRELOAD] cancelled: weapon changed\n");
        } else if (now >= t_end) {
            ammo = MEM32(w + 0x1CC);
            clip = ammo >> 16;
            res = ammo & 0xFFFFu;
            mag = game_held_weapon_mag();
            take = clip < mag ? mag - clip : 0;
            if (take > res)
                take = res;
            MEM32(w + 0x1CC) = ((clip + take) << 16) | (res - take);
            t_end = 0.0;
            fprintf(stderr, "[AIMRELOAD] done: clip %u -> %u, reserve %u -> %u\n", clip, clip + take, res, res - take);
        } else if (g_mkb_gate_until_ms < t_end) {
            g_mkb_gate_until_ms = t_end;        /* no shots while the reload runs */
        }
        aseen = g_mkb_aimreload_press;
        return;
    }
    if (g_mkb_aimreload_press != aseen) {
        aseen = g_mkb_aimreload_press;
        if (g_mkb_aimreload_on && g_mkb_aim_held && game_held_weapon_grenade() != 1) {
            ammo = MEM32(w + 0x1CC);
            clip = ammo >> 16;
            res = ammo & 0xFFFFu;
            mag = game_held_weapon_mag();
            if (mag > 0 && mag < 1000u && clip < mag && res > 0) {
                pw = w;
                t_end = now + AIMRELOAD_MS;
                { extern void game_tp_aimreload(int); game_tp_aimreload(1); }
                fprintf(stderr, "[AIMRELOAD] start: clip %u/%u reserve %u\n", clip, mag, res);
            }
        }
    }
}

/* MMG BELT LIMIT (2026-12-11 request): every mounted MG42 of a level has its own belt of MMG_BELT rounds, counted on the player's shots
 * only (bullet row id B179C6C4, owner = the player object; AI gunners and vehicle guns never match). A spent gun stays empty for good,
 * even after he leaves it and comes back; the other guns of the level keep their own belts. The game's mounted gun has no ammo (it runs
 * on a heat meter), so the count is ours: a gun is told apart by where the player stands (he is rooted at it), the trigger is held
 * released while he is on a spent gun (the same gate the aim reload uses) and a toast says so. RECOMP_MMG_BELT=0 turns it off,
 * =<n> sets the belt. Logs: [MMGBELT]. Found with MMG-PROBE: the mounted gun is its own held weapon object (not the player's gun). */
#define MMG_MAX 24
static struct { float pos[3]; unsigned shots; int dead; int belt; } s_mmg[MMG_MAX];
static int s_mmg_n;
static uint32_t s_mmg_pc, s_mmg_objs[8];
static int s_mmg_nobj;
static unsigned s_mmg_last_ms;
static int mmg_belt(void)
{
    static int belt = -1;
    if (belt < 0) {
        const char *e = getenv("RECOMP_MMG_BELT");
        belt = e && *e ? atoi(e) : 80;
        if (belt < 0)
            belt = 0;
    }
    return belt;
}
/* the belt of one gun: a random number around the base (65%..135%, 52..108 for 80), fixed when the gun is first met, so every gun of a level differs */
static int mmg_roll(void)
{
    static uint32_t s;
    int base = mmg_belt(), lo = base * 65 / 100, hi = base * 135 / 100;
    LARGE_INTEGER q;
    if (!s) {
        QueryPerformanceCounter(&q);
        s = (uint32_t)q.LowPart ^ (uint32_t)GetTickCount() ^ 0x9E3779B9u;
        if (!s)
            s = 1;
    }
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return hi > lo ? lo + (int)(s % (uint32_t)(hi - lo + 1)) : base;
}
static int mmg_find(const float *p)
{
    int i;
    for (i = 0; i < s_mmg_n; i++) {
        float dx = s_mmg[i].pos[0] - p[0], dy = s_mmg[i].pos[1] - p[1], dz = s_mmg[i].pos[2] - p[2];
        if (dx * dx + dy * dy + dz * dz < 2.5f * 2.5f)
            return i;
    }
    return -1;
}
/* a level was loaded or the mission restarted (game_cg_levelload): every mounted gun gets a new belt, the player object may keep its address */
void game_mmg_levelreset(void)
{
    s_mmg_n = 0;
    s_mmg_nobj = 0;
}
static void mmg_player_pos(uint32_t pc, float *p)
{
    uint32_t a = MEM32(pc + 0x90), b = MEM32(pc + 0x94), c = MEM32(pc + 0x98);
    memcpy(&p[0], &a, 4);
    memcpy(&p[1], &b, 4);
    memcpy(&p[2], &c, 4);
}
extern int game_held_weapon_smg(char *name_out, size_t name_sz);
static void mmg_poll(uint32_t pc)
{
    extern volatile double g_mkb_gate_until_ms;
    extern volatile int g_recomp_hud_hidden;
    extern void recomp_screenfx_prompt(const char *pre, const char *key, const char *post, int ms);
    uint32_t sol, w;
    int i, on = 0, k;
    float p[3];
    double now;
    if (!mmg_belt() || pc < 0x80000000u || game_split_mode())
        return;
    if (s_mmg_pc != pc) {                                /* a new level / player object: every gun has its full belt again */
        s_mmg_pc = pc;
        s_mmg_n = 0;
        s_mmg_nobj = 0;
    }
    sol = MEM32(pc + 0x1CC);
    if (sol < 0x80000000u || sol >= 0x84000000u)
        return;
    w = MEM32(sol + 0x1128);
    if (w < 0x80000000u || w >= 0x84000000u)
        return;
    for (i = 0; i < s_mmg_nobj; i++)
        if (s_mmg_objs[i] == w)
            on = 1;
    if (!on) {
        char nm[32];
        on = game_held_weapon_smg(nm, sizeof nm) && !_stricmp(nm, "MG42");
    }
    if (!on)
        return;
    mmg_player_pos(pc, p);
    k = mmg_find(p);
    if (k < 0) {                                         /* first time on this gun: roll its belt now so the number shows before the first shot */
        if (s_mmg_n >= MMG_MAX)
            return;
        k = s_mmg_n++;
        memcpy(s_mmg[k].pos, p, sizeof p);
        s_mmg[k].shots = 0;
        s_mmg[k].dead = 0;
        s_mmg[k].belt = mmg_roll();
        fprintf(stderr, "[MMGBELT] gun %d at %.2f %.2f %.2f: belt %d\n", k, (double)p[0], (double)p[1], (double)p[2], s_mmg[k].belt);
    }
    if (!g_recomp_hud_hidden && !game_meleeqte_active()) {
        extern void recomp_screenfx_rounds(float x, float y, float h, int left);
        extern float recomp_wide_hud_k(void);
        float hk = recomp_wide_hud_k(), x = 547.0f / 640.0f, y = 396.5f / 480.0f, h = 0.032f, al = 1.0f;
        if (hudlay_apply(15, &x, &y, &h, &al)) {         /* Customize HUD element 15: moves / scales / hides the number */
            if (hk > 0.0f)
                x = 1.0f - (1.0f - x) * hk;              /* ultrawide: the HUD is pulled toward the centre */
            recomp_screenfx_rounds(x, y, h, s_mmg[k].belt - (int)s_mmg[k].shots);
        }
    }
    if (!s_mmg[k].dead)
        return;
    now = rl_ms();
    if (g_mkb_gate_until_ms < now + 150.0)
        g_mkb_gate_until_ms = now + 150.0;               /* trigger held released while he is on a spent gun */
    if (!game_meleeqte_active() && !g_recomp_hud_hidden && GetTickCount() - s_mmg_last_ms >= 100u) {
        s_mmg_last_ms = GetTickCount();
        recomp_screenfx_prompt("MG42 BELT EMPTY", "", "", 300);
    }
}

/* BODY-PROBE (RECOMP_BODY_PROBE=1, research for third person): does the player object own a body object (the class with vtable
 * 0x3157F0 from AvatarBody.cpp, which every soldier body uses)? 4 s and 40 s after the player is first seen (and every 40 s after), scan the
 * player object (+0x0..+0x1400) for pointers to objects whose vtable is in .rdata, log offset / target / vtable, and mark the 0x3157F0 ones.
 * Also follows one level into each target (+0..+0x200). Lines: [BODYPROBE] in play_log.txt. */
static void body_probe(uint32_t pc)
{
    static int on = -1;
    static DWORD t0, next;
    DWORD now = GetTickCount();
    uint32_t o, o2, tgt, vt, n = 0;
    if (on < 0) { const char *e = getenv("RECOMP_BODY_PROBE"); on = (e && *e == '1') ? 1 : 0; t0 = now; next = now + 4000; }
    if (!on || (int)(now - next) < 0 || pc < 0x80000000u || pc >= 0x84000000u)
        return;
    next = now + 40000;
    fprintf(stderr, "[BODYPROBE] player %08X vtable %08X\n", pc, MEM32(pc));
    for (o = 4; o < 0x1400; o += 4) {
        tgt = MEM32(pc + o);
        if (tgt < 0x80000000u || tgt >= 0x84000000u || (tgt & 3)) continue;
        vt = MEM32(tgt);
        if (vt < 0x2FE5C0u || vt >= 0x3554C0u) continue;
        fprintf(stderr, "[BODYPROBE]  pc+%04X -> %08X vt %08X%s\n", o, tgt, vt, vt == 0x3157F0u ? "  <== BODY CLASS (AvatarBody)" : "");
        if (++n > 120) break;
        for (o2 = 4; o2 < 0x200; o2 += 4) {
            uint32_t t2 = MEM32(tgt + o2);
            uint32_t v2;
            if (t2 < 0x80000000u || t2 >= 0x84000000u || (t2 & 3)) continue;
            v2 = MEM32(t2);
            if (v2 == 0x3157F0u)
                fprintf(stderr, "[BODYPROBE]     pc+%04X -> %08X +%03X -> %08X vt %08X  <== BODY CLASS (AvatarBody)\n", o, tgt, o2, t2, v2);
        }
    }
    fprintf(stderr, "[BODYPROBE] scan done, %u object pointers\n", n);
}

/* The game's own cheat codes (sub_0015BF40..., the six-button codes entered on the pad), as switches in the Cheats group.
 * Invincible = byte 0x37279C, Unlimited Ammo = byte 0x37279E (the game's own messages: the 0x37279C branch prints "PlayerIsInvincible",
 * the 0x37279E branch "Unlimited Ammo"), Disable shellshock = byte 0x51D6C4 (sub_00129640 returns early while it is set), Disable HUD =
 * byte 0x3785A5 (copied from bit 4 of the profile's option byte +0x12): the game's code toggles them and many places read them, so while
 * the switch is on the byte is forced to 1 on every look-update (the player's frame), and set back once when the switch goes off.
 * The codes as pad presses (CheatCC list, mapped to the tables at 0x31F088: L=1 White=2 R=4 Black=8 Y=16 B=32 X=64 A=128 Down=256
 * Up=512 Left=1024 Right=2048): 0x31F088 Cheat mode, 0x31F0A0 Invincible, 0x31F0B8 Ammo, 0x31F0D0 Full adrenaline meter, 0x31F0DC Kill
 * nemesis, 0x31F0E8 Pickup OSS document, 0x31F0F4 Disable shellshock, 0x31F0C4 Disable HUD, 0x31F0AC Suicide; 0x31F094 (A Y B Down A
 * White, sets profile word +0x1354) is on no list and is not used.
 * Suicide = the cheat's own call: if the player count (0x3E8D54) is 1, virtual call +0x50 of the object at 0x3E8D08 with argument 0
 * (generated code at 0x0015C0E6..0x0015C109). The menu only sets a request; it is run on the game thread here, and dropped after 2 s. */
static int s_cheat_ammo = -1, s_cheat_god = -1;
int game_cheat_ammo_get(void)
{
    if (s_cheat_ammo < 0) { const char *e = getenv("RECOMP_CHEAT_AMMO"); s_cheat_ammo = e && e[0] == '1'; }
    return s_cheat_ammo;
}
void game_cheat_ammo_set(int on) { game_cheat_ammo_get(); s_cheat_ammo = on ? 1 : 0; }
int game_cheat_god_get(void)
{
    if (s_cheat_god < 0) { const char *e = getenv("RECOMP_CHEAT_GOD"); s_cheat_god = e && e[0] == '1'; }
    return s_cheat_god;
}
void game_cheat_god_set(int on) { game_cheat_god_get(); s_cheat_god = on ? 1 : 0; }
static int s_cheat_noshock = -1, s_cheat_nohud = -1;
int game_cheat_noshock_get(void)
{
    if (s_cheat_noshock < 0) { const char *e = getenv("RECOMP_CHEAT_NOSHOCK"); s_cheat_noshock = e && e[0] == '1'; }
    return s_cheat_noshock;
}
void game_cheat_noshock_set(int on) { game_cheat_noshock_get(); s_cheat_noshock = on ? 1 : 0; }
int game_cheat_nohud_get(void)
{
    if (s_cheat_nohud < 0) { const char *e = getenv("RECOMP_CHEAT_NOHUD"); s_cheat_nohud = e && e[0] == '2' ? 2 : e && e[0] == '1' ? 1 : 0; }
    return s_cheat_nohud;
}
/* 0 = Show, 1 = Hide, 2 = Auto (hidden until a throw / reload / weapon change, then 3 s) */
void game_cheat_nohud_set(int mode) { game_cheat_nohud_get(); s_cheat_nohud = mode == 2 ? 2 : mode == 1 ? 1 : 0; if (mode == 2) game_hud_wake(); }


/* Full adrenaline meter ("Rally Bar Filled" in the game's message; the adrenaline meter is the game's rally bar) = the game's code
 * 0x31F0D0 (recomp_0040.c 0x0015C164..): single player path (byte 0x1ED4 of the object at 0x3888C0 has bit 0x10 clear): player = virtual
 * call +0x24 of the object at 0x3E8D08 (no arguments); sub_00127B50 on player + 0x13D4 with 100.0f. */
static volatile LONG s_rally_req;
static volatile double s_rally_req_ms;
void game_cheat_rally_request(void) { s_rally_req_ms = rl_ms(); s_rally_req = 1; }

/* Kill nemesis = the game's code 0x31F0DC (recomp_0040.c 0x0015C208..): player = virtual call +0x24 of the object at 0x3E8D08 (no
 * arguments), then sub_00079250 on the object at 0x3888C0 with the stack arguments (player, 3, 0, 1) (a "nemesis killed" record for
 * that player). (Pickup OSS document, code 0x31F0E8 = stat 0xD + 1, was tried and removed: no visible effect.) */
static volatile LONG s_nem_req;
static volatile double s_nem_req_ms;
void game_cheat_nemesis_request(void) { s_nem_req_ms = rl_ms(); s_nem_req = 1; }

static void nemesis_kill_run(void)
{
    uint32_t sv_eax = eax, sv_ecx = ecx, sv_edx = edx;
    uint32_t prof = MEM32(0x3888C0), obj = MEM32(0x3E8D08), vt = obj ? MEM32(obj) : 0, player;
    if (prof < 0x10000u || prof >= 0x84000000u)
        fprintf(stderr, "[CHEAT] kill nemesis ignored: no profile (%08X)\n", prof);
    else if (vt < 0x2FE5C0u || vt >= 0x3554C0u)
        fprintf(stderr, "[CHEAT] kill nemesis ignored: no player manager (obj %08X vtable %08X)\n", obj, vt);
    else {
        ecx = obj;
        { uint32_t _icall_esp = g_esp;
        { uint32_t _icall_target = MEM32(vt + 0x24); PUSH32(esp, 0x0015C1D9u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0015C1D6u); } /* indirect call */
        }
        player = eax;
        fprintf(stderr, "[CHEAT] kill nemesis: player %08X\n", player);
        if (player >= 0x80000000u) {
            PUSH32(esp, 1);
            PUSH32(esp, 0);
            PUSH32(esp, 3);
            PUSH32(esp, player);
            ecx = 0x3888C0;
            PUSH32(esp, 0x0015C223u); RECOMP_ABI_CALL(0x00079250u, sub_00079250); /* call 0x00079250 (ret 16) */
        }
    }
    eax = sv_eax; ecx = sv_ecx; edx = sv_edx;
}

static void rally_fill_run(void)
{
    uint32_t sv_eax = eax, sv_ecx = ecx, sv_edx = edx;
    uint32_t prof = MEM32(0x3888C0), obj = MEM32(0x3E8D08), vt = obj ? MEM32(obj) : 0, player;
    /* the profile object is a static one (0x3864D8 in .data), not a 0x8xxxxxxx heap pointer */
    if (prof < 0x10000u || prof >= 0x84000000u || (MEM8(prof + 0x1ED4) & 0x10))
        fprintf(stderr, "[CHEAT] rally bar ignored: no single-player profile (profile %08X)\n", prof);
    else if (vt < 0x2FE5C0u || vt >= 0x3554C0u)
        fprintf(stderr, "[CHEAT] rally bar ignored: no player manager (obj %08X vtable %08X)\n", obj, vt);
    else {
        ecx = obj;
        { uint32_t _icall_esp = g_esp;
        { uint32_t _icall_target = MEM32(vt + 0x24); PUSH32(esp, 0x0015C1D9u); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0015C1D6u); } /* indirect call */
        }
        player = eax;
        fprintf(stderr, "[CHEAT] rally bar: player %08X (vtable call +0x24 target %08X)\n", player, MEM32(vt + 0x24));
        if (player >= 0x80000000u) {
            ecx = player + 0x13D4;
            PUSH32(esp, 0x42C80000);
            PUSH32(esp, 0x0015C1F1u); RECOMP_ABI_CALL(0x00127B50u, sub_00127B50); /* call 0x00127B50 */
        }
    }
    eax = sv_eax; ecx = sv_ecx; edx = sv_edx;
}

static void cheats_poll(uint32_t pc)
{
    static int last_ammo, last_god, last_shock;
    static double god_log_ms;
    int a = game_cheat_ammo_get(), g = game_cheat_god_get(), s = game_cheat_noshock_get(), h = game_cheat_nohud_get();
    if (g) MEM8(0x37279C) = 1; else if (last_god) MEM8(0x37279C) = 0;       /* Invincible */
    if (a) MEM8(0x37279E) = 1; else if (last_ammo) MEM8(0x37279E) = 0;      /* Unlimited ammo */
    if (s) MEM8(0x51D6C4) = 1; else if (last_shock) MEM8(0x51D6C4) = 0;     /* Disable shellshock */
    /* Disable HUD: byte 0x3785A5 is 1 while the HUD is shown (initialised to 1; sub_001590B0 skips the HUD update when it is 0), and
     * the cheat flips bit 4 of the profile option byte, which is copied into it. So hide = 0, show = 1. */
    {   /* HUD Auto: what wakes it. Action / Change weapon / grenade control presses, a different weapon in the hands, and a magazine
         * that fills (a reload ends) or runs empty (the game starts one). The throw itself wakes it in grenade_cd_spawn. */
        static unsigned seen_a, seen_b, seen_d, seen_shots;
        static uint32_t seen_w;
        static unsigned seen_clip;
        static int seen_init;
        if (h == 2 && pc >= 0x80000000u) {
            uint32_t sol = MEM32(pc + 0x1CC), w = 0;
            unsigned clip = 0;
            if (sol >= 0x80000000u && sol < 0x84000000u) {
                w = MEM32(sol + 0x1128);
                if (w >= 0x80000000u && w < 0x84000000u)
                    clip = MEM32(w + 0x1CC) >> 16;
                else
                    w = 0;
            }
            if (!seen_init) {
                seen_init = 1;
                seen_a = g_recomp_a_press; seen_b = g_recomp_b_press; seen_d = g_recomp_dup_press;
                seen_w = w; seen_clip = clip;
                seen_shots = s_player_shots;
                game_hud_wake();                             /* a mission / a switch to Auto shows it once */
            }
            if (s_player_shots != seen_shots) {              /* the player fires */
                seen_shots = s_player_shots;
                game_hud_wake();
            }
            if (g_recomp_a_press != seen_a || g_recomp_b_press != seen_b || g_recomp_dup_press != seen_d) {
                seen_a = g_recomp_a_press; seen_b = g_recomp_b_press; seen_d = g_recomp_dup_press;
                game_hud_wake();
            }
            if (w != seen_w || (w && (clip > seen_clip || (clip == 0 && seen_clip > 0))))
                game_hud_wake();
            seen_w = w;
            seen_clip = clip;
        } else {
            seen_init = 0;
        }
    }
    {   /* the HUD pieces the port draws itself follow the same state as the game's HUD */
        extern volatile int g_recomp_hud_hidden;
        static int was_hidden;
        int vis = h == 0 || (h == 2 && (int)(s_hud_until - GetTickCount()) > 0);
        g_recomp_hud_hidden = !vis;
        if (!vis)
            MEM8(0x3785A5) = 0;
        else if (was_hidden)
            MEM8(0x3785A5) = 1;                 /* the game's byte: 1 = shown */
        was_hidden = !vis;
    }
    if (g && pc >= 0x80000000u) {
        /* Invincible: the game's own byte floors health at 5.0 in its setter (sub_00116770), but a test showed he still died, so the
         * health is also held above a floor on every look-update. The values are logged every 3 s to prove the fields are right. */
        uint32_t sol = MEM32(0x3E8D08);     /* the player object: health at +0x3B0, adrenaline at +0x13D4 (pc+0x1CC is not it) */
        if (sol >= 0x80000000u && sol < 0x84000000u) {
            float hp = MEMF(sol + 0x3B0), mx = player_health_cap(sol, hp);
            double now = rl_ms();
            if (now - god_log_ms > 3000.0) {
                god_log_ms = now;
                fprintf(stderr, "[CHEAT] invincible: player %08X health %.2f max %.2f (byte %u)\n", sol, hp, mx, (unsigned)MEM8(0x37279C));
            }
            /* no damage at all (his request 2026-11-19): the health is put back to the maximum on every look-update */
            if (mx > 1.0f && mx < 100000.0f && hp < mx) {
                if (hp < mx * 0.5f)
                    fprintf(stderr, "[CHEAT] invincible: health was %.2f of %.2f, refilled\n", hp, mx);
                { extern void game_pain_god_drop(float); game_pain_god_drop(mx - hp); }   /* blood / pain still show on a hit */
                MEMF(sol + 0x3B0) = mx;
            }
        }
    }
    last_ammo = a;
    last_god = g;
    last_shock = s;

    health_regen_poll();

    if (s_nem_req) {
        s_nem_req = 0;
        if (rl_ms() - s_nem_req_ms < 2000.0)
            nemesis_kill_run();
    }
    if (s_rally_req) {
        s_rally_req = 0;
        if (rl_ms() - s_rally_req_ms < 2000.0)
            rally_fill_run();
    }
}

/* FIRE MODE (Controls row "Fire mode (SMG)", key B / any pad button): Auto -> Burst (3 shots per trigger pull) -> Single (one shot per
 * pull) for the sub-machine guns only (Thompson, MP40, MP28, Sten, PPSh, StG, BAR, MG42). Each gun keeps its own mode. The limit itself
 * is applied to the trigger in mkb_input.c (g_mkb_fmode + the player's bullet count); this side cycles the mode on a press, tells the
 * input side which mode counts for the gun in the hands (0 = auto for every other gun) and shows the icon for 3 seconds. */
extern volatile int g_mkb_fmode;
extern volatile unsigned g_mkb_fmode_shots;
extern volatile unsigned g_mkb_fmode_press;
extern int game_held_weapon_smg(char *name_out, size_t name_sz);
extern void recomp_screenfx_firemode(int mode, int ms);
extern void recomp_screenfx_fm_xf(float dxf, float dyf, float scale, float alpha);
/* Customize HUD: where the badge goes (the plate's centre at 0.5 / 0.831, 0.062 of the height tall); also used by the smoke badge */
static void fm_place(void)
{
    float cx = 0.5f, cy = 0.831f, hh = 0.062f, al = 1.0f;
    int vis = hudlay_apply(12, &cx, &cy, &hh, &al);
    recomp_screenfx_fm_xf(cx - 0.5f, cy - 0.831f, hh / 0.062f, vis ? al : 0.0f);
}
static void fmode_poll(uint32_t pc)
{
    fm_place();
    static unsigned seen_press;
    static int init;
    static char names[16][32];
    static int modes[16], nn;
    char nm[32] = "";
    int smg, i, idx = -1, mode = 0;
    if (!init) {
        init = 1;
        seen_press = g_mkb_fmode_press;
    }
    smg = pc >= 0x80000000u && !game_split_mode() && game_held_weapon_smg(nm, sizeof nm);
    if (smg) {
        for (i = 0; i < nn; i++)
            if (!strcmp(names[i], nm))
                idx = i;
        if (idx < 0 && nn < 16) {
            idx = nn++;
            snprintf(names[idx], sizeof names[idx], "%s", nm);
            modes[idx] = 0;
        }
        mode = idx >= 0 ? modes[idx] : 0;
    }
    if (g_mkb_fmode_press != seen_press) {
        seen_press = g_mkb_fmode_press;
        if (smg && idx >= 0) {
            mode = (mode + 1) % 3;
            modes[idx] = mode;
            recomp_screenfx_firemode(mode, 3000);
            game_hud_wake();
            fprintf(stderr, "[FIREMODE] '%s' -> %s\n", nm, mode == 0 ? "auto" : mode == 1 ? "burst" : "single");
        }
    }
    g_mkb_fmode = mode;
}

void game_pc_note(uint32_t pc) { extern void game_reload_poll(uint32_t); game_pc_val = pc; game_deadeye_poll(pc); game_qte_poll(pc); game_reload_poll(pc); manrel_poll(pc); autoswitch_poll(pc); combat_msgs_poll(pc); fmode_poll(pc); aimreload_poll(pc); mmg_poll(pc); body_probe(pc); cheats_poll(pc); armor_tick(pc); smoke_tick(pc); heal_poll(pc); radio_poll(pc); }
static uint32_t proj_obj[24];
static unsigned proj_cnt[24];
static unsigned proj_made;

/* AIM-FIX (Karabiner and its class): from 60 fps up the player's fast bullet leaves along the camera pitch, but at
 * 30 fps it leaves along (camera pitch - the pending kick at player+0x14C), which is what the crosshair really
 * shows; at 144 the bullet rides about 2 degrees high and passes over targets at range. Measured in
 * shot_probe logs (2026-11-04). The direction is set to the 30 fps value at every frame rate (idempotent).
 * Only the player's bullets with muzzle speed above 6.5 (Karabiner 8). RECOMP_AIM_FIX=0 turns it off. */
extern float game_view_fov_deg(void);               /* recomp_manual.c: the game's own world fov, degrees (70 = normal view, ~20 = scope) */
int game_fire_get(void);
static int aim_mode(void)
{
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("RECOMP_AIM_MODE");
        m = e && *e ? atoi(e) : 3;
    }
    return m;
}

static float s_dyaw;
static void aimfix_log(int why, float spd, float ang, float np, float pitch, uint32_t pc)
{
    static unsigned lines;
    if (lines >= 400)
        return;
    lines++;
    fprintf(stderr, "[AIMFIX2] yaw110 %g diryaw %g ", (double)shot_f(pc + 0x110), (double)s_dyaw);
    fprintf(stderr, "[AIMFIX2] why %d speed %g fov %.1f dirpitch %g -> %g pitch108 %g f13C %g f140 %g f144 %g f148 %g f14C %g step %g\n",
            why, (double)spd, (double)game_view_fov_deg(), (double)ang, (double)np, (double)pitch, (double)shot_f(pc + 0x13C),
            (double)shot_f(pc + 0x140), (double)shot_f(pc + 0x144), (double)shot_f(pc + 0x148), (double)shot_f(pc + 0x14C),
            (double)shot_f(0x373268));
}

extern volatile unsigned g_mkb_rt_presses;
extern volatile double g_mkb_gate_until_ms;
static void fire_gate_note(uint32_t weapon, float spd)
{
    static uint32_t autow[8];
    static unsigned nauto, last_press;
    static double last_ms;
    double now = rl_ms();
    int i, is_auto = 0, ms;
    if (spd >= 6.5f)
        return;
    if (!weapon)
        weapon = 1;
    for (i = 0; i < (int)nauto && i < 8; i++)
        if (autow[i] == weapon)
            is_auto = 1;
    if (!is_auto && now - last_ms < 100.0 && g_mkb_rt_presses == last_press && nauto < 8) {
        autow[nauto++] = weapon;
        is_auto = 1;
        fprintf(stderr, "[FIREGATE] weapon %08X is automatic\n", weapon);
    }
    last_ms = now;
    last_press = g_mkb_rt_presses;
    ms = k_fire_gate[game_fire_get()];
    if (is_auto && ms > 0)
        g_mkb_gate_until_ms = now + (double)ms;
}

/* TEAM-PROBE (RECOMP_TEAM_PROBE=1): which soldiers are friends? sub_000F9480 stores the def's Team value into obj+0xD8
 * (Team 1 -> 6, Team 2 -> 3, else 0). One [TEAM] line per owner at its first bullet and then every 10th, up to 700 lines:
 * owner, vtable, +0xD8, distance to the player, angle between the bullet and the line to the player (enemies aim at the player,
 * friends do not), player's own +0xD8. Player position = player object +0x90. */
static void team_probe(uint32_t sp, uint32_t owner)
{
    static int on = -1;
    static uint32_t seen[96];
    static unsigned cnt[96], nseen, lines;
    uint32_t dir, pos, row, i;
    float t[3], d[3], dist, dn, dot, ang;
    if (on < 0) {
        const char *e = getenv("RECOMP_TEAM_PROBE");
        on = e && *e && *e != '0';
    }
    if (!on || lines >= 700 || game_pc_val < 0x80000000u || owner < 0x80000000u || (owner >= game_pc_val && owner < game_pc_val + 0x100))
        return;
    dir = MEM32(sp + 0x14);
    pos = MEM32(sp + 0x10);
    row = MEM32(sp + 0xC);
    if (dir < 0x1000u || pos < 0x1000u)
        return;
    for (i = 0; i < nseen; i++)
        if (seen[i] == owner)
            break;
    if (i == nseen) {
        if (nseen >= 96)
            return;
        seen[nseen++] = owner;
    }
    if (cnt[i]++ % 10u)
        return;
    t[0] = shot_f(game_pc_val + 0x90) - shot_f(pos);
    t[1] = shot_f(game_pc_val + 0x94) - shot_f(pos + 4);
    t[2] = shot_f(game_pc_val + 0x98) - shot_f(pos + 8);
    d[0] = shot_f(dir); d[1] = shot_f(dir + 4); d[2] = shot_f(dir + 8);
    dist = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
    dn = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist < 0.5f || dn < 0.01f)
        return;
    dot = (t[0] * d[0] + t[1] * d[1] + t[2] * d[2]) / (dist * dn);
    ang = acosf(dot > 1.0f ? 1.0f : (dot < -1.0f ? -1.0f : dot)) * 57.29578f;
    lines++;
    fprintf(stderr, "[TEAM] owner %08X vt %08X d8 %u dist %.1f angle %.1f shot %u def %08X damage %g player_d8 %u\n", owner, MEM32(owner),
            MEM32(owner + 0xD8), (double)dist, (double)ang, cnt[i], row >= 0x80000000u ? MEM32(row) : 0u,
            row >= 0x80000000u ? (double)shot_f(row + 8) : 0.0, MEM32(game_pc_val + 0xD8));
}

/* The simulation can spawn shots for any seat, including on a worker
 * without a local camera. Use the shooter's native angles and controller,
 * never the viewing player's scope state. Leave hip fire and throws alone. */
void game_online_shot(uint32_t sp)
{
    extern int netplay_view, netplay_seats, netplay_aiming(unsigned);
    if (!netplay_active || !netplay_view) return;
    /* USA 183CA7 copies the second argument to projectile +E4.
     * Record it before any optional ADS, speed or trajectory gates. */
    extern void netplay_launch(unsigned,uint32_t);
    for (int i=0;i<netplay_seats;i++) {
        uint32_t actor=game_online_actor(i);
        if (actor>=0x80000000u && actor<0x83fffc00u && MEM32(sp+0x24)-actor<0x100u) {
            netplay_launch(i,MEM32(sp+8));
            break;
        }
    }
    if (aim_mode()<2) return;
    float speed=shot_f(sp+0x18);
    uint32_t owner=MEM32(sp+0x24), dir=MEM32(sp+0x14);
    uint32_t row=MEM32(sp+0xC);
    /* MP SMG speed is 5, also used by throws. Check the ballistics
     * range rather than using the campaign speed threshold alone. */
    if (row<0x1000u || dir<0x1000u || !(speed>.5f && speed<50.f)) return;
    float range=shot_f(row+0x14);
    if (!(range>0 && range<250.f)) return;
    for (int i=0;i<netplay_seats;i++) {
        uint32_t pc=game_online_actor(i);
        if (pc<0x80000000u || pc>=0x83fffc00u || owner-pc>=0x100u) continue;
        extern int netplay_shot_angles(unsigned, float *, float *);
        float sample_pitch, sample_yaw;
        int sampled=netplay_shot_angles(i,&sample_pitch,&sample_yaw);
        if (!sampled && !netplay_aiming(i)) return;
        float pitch=shot_f(pc+0x108), kick=shot_f(pc+0x14C);
        float yaw=shot_f(pc+0x110)+1.5707963f;
        /* The camera was sampled before this shot's recoil was applied. */
        if (sampled) { pitch=sample_pitch; yaw=sample_yaw+1.5707963f; kick=0; }
        if (!(fabsf(pitch)<1.57f && kick>=0 && kick<.5f && isfinite(yaw))) return;
        float c=cosf(pitch-kick);
        float x=c*cosf(yaw), y=c*sinf(yaw), z=sinf(pitch-kick);
        if (!(x*shot_f(dir)+y*shot_f(dir+4)+z*shot_f(dir+8)>.96f)) return;
        MEMF(dir)=x;
        MEMF(dir+4)=y;
        MEMF(dir+8)=z;
        return;
    }
}

/* MMG BELT LIMIT, the shot side (state and poll above, next to aimreload_poll): called for every bullet the game spawns. The mounted
 * MG42's bullets have row id B179C6C4 and the player object as owner; each one is counted against the gun he stands at. The first
 * mount of a gun and every 50th shot are logged, and the moment a belt is spent. The held weapon object of a mounted gun is its own
 * object (found with the old MMG-PROBE), remembered here so the poll knows he is on a gun even if the name lookup fails. */
static void mmg_probe(uint32_t sp)
{
    extern unsigned game_held_weapon_obj(void);
    uint32_t owner = MEM32(sp + 0x24), row = MEM32(sp + 0xC), held;
    float p[3];
    int k, i, belt = mmg_belt();
    if (!belt || game_pc_val < 0x80000000u || row < 0x80000000u || MEM32(row) != 0xB179C6C4u)
        return;
    if (owner < game_pc_val || owner >= game_pc_val + 0x100)
        return;                                         /* an AI gunner or a vehicle gun */
    if (s_mmg_pc != game_pc_val) {                      /* a new level / a new player object: every gun has its full belt again */
        s_mmg_pc = game_pc_val;
        s_mmg_n = 0;
        s_mmg_nobj = 0;
    }
    held = game_held_weapon_obj();
    if (held) {
        for (i = 0; i < s_mmg_nobj; i++)
            if (s_mmg_objs[i] == held)
                break;
        if (i == s_mmg_nobj && s_mmg_nobj < 8)
            s_mmg_objs[s_mmg_nobj++] = held;
    }
    mmg_player_pos(game_pc_val, p);
    k = mmg_find(p);
    if (k < 0) {
        if (s_mmg_n >= MMG_MAX)
            return;
        k = s_mmg_n++;
        memcpy(s_mmg[k].pos, p, sizeof p);
        s_mmg[k].shots = 0;
        s_mmg[k].dead = 0;
        s_mmg[k].belt = mmg_roll();
        fprintf(stderr, "[MMGBELT] gun %d at %.2f %.2f %.2f (weapon object %08X): belt %d\n", k, (double)p[0], (double)p[1], (double)p[2], held, s_mmg[k].belt);
    }
    if (s_mmg[k].dead)
        return;
    belt = s_mmg[k].belt;
    s_mmg[k].shots++;
    if (s_mmg[k].shots % 50u == 0)
        fprintf(stderr, "[MMGBELT] gun %d: %u of %d rounds\n", k, s_mmg[k].shots, belt);
    if (s_mmg[k].shots >= (unsigned)belt) {
        s_mmg[k].dead = 1;
        fprintf(stderr, "[MMGBELT] gun %d: belt spent after %u rounds, the trigger is held released from now on\n", k, s_mmg[k].shots);
    }
}

static void proj_fix_main(uint32_t sp);
static int s_pf_gun;                                    /* the projectile proj_fix_main looked at is the player's gun bullet (not a grenade, not a Dead Eye shot) */
void game_proj_fix(uint32_t sp)
{
    int tps = 0;
    s_pf_gun = 0;
    proj_fix_main(sp);
    if (s_pf_gun) {                                     /* THIRD PERSON: the damage along the crosshair, the streak from the muzzle in the soldier's hand */
        extern int game_third_shot(float P[3], float D[3]);
        uint32_t pp = MEM32(sp + 0x10), dp = MEM32(sp + 0x14), wv;
        if (pp >= 0x1000u && dp >= 0x1000u) {
            float P[3], D[3];
            uint32_t k;
            for (k = 0; k < 3; k++) {
                P[k] = shot_f(pp + 4u * k);
                D[k] = shot_f(dp + 4u * k);
            }
            if ((tps = game_third_shot(P, D)) != 0)
                for (k = 0; k < 3; k++) {
                    memcpy(&wv, &P[k], 4); MEM32(pp + 4u * k) = wv;
                    memcpy(&wv, &D[k], 4); MEM32(dp + 4u * k) = wv;
                }
        }
    }
    /* Visual event only. Read the final origin after camera lean, including NPCs. */
    uint32_t p=MEM32(sp+0x10), owner=MEM32(sp+0x24), row=MEM32(sp+0xc);
    if (game_pc_val>=0x80000000u && owner>=0x80000000u && p>=0x1000u && p<=0xfffffff3u &&
        row>=0x80000000u && row<=0xffffffe7u) {
        float span=shot_f(row+0x14);
        if (span>0 && span<250 && shot_f(sp+0x18)>0) {
            extern void nv2a_gpu_flash_event(const float *origin, int local);
            extern float g_tp_shot_muzzle[3];
            float origin[3]={shot_f(p),shot_f(p+4),shot_f(p+8)};
            if(tps)memcpy(origin,g_tp_shot_muzzle,sizeof origin);
            nv2a_gpu_flash_event(origin,owner-game_pc_val<0x100u);
        }
    }
}

static void proj_fix_main(uint32_t sp)
{
    static int on = -1;
    static unsigned n;
    uint32_t owner, dir;
    float spd, nx, ny, nz, h, pitch, kick, np, ang;
    uint32_t w;
    int heavy = 0, gunshot = 0;
    team_probe(sp, MEM32(sp + 0x24));
    if (game_coop_shooter_view(MEM32(sp + 0x24)) == 2) {
        extern void game_coop_p2_shot(void);
        game_coop_p2_shot();
    }
    mmg_probe(sp);
    { extern void game_friend_aim(uint32_t owner, uint32_t dir); game_friend_aim(MEM32(sp + 0x24), MEM32(sp + 0x14)); }
    if (on < 0) {
        const char *e = getenv("RECOMP_AIM_FIX");
        on = !(e && *e == '0');
    }
    if (!on || game_pc_val < 0x80000000u)
        return;
    owner = MEM32(sp + 0x24);
    if (owner < game_pc_val || owner >= game_pc_val + 0x100)
        return;
    {   /* AUTO LEAN: the player's projectile starts where the leaned gun shows its muzzle (the game made it at the un-leaned one) */
        extern int game_autolean_map(const float *P, float *out);
        extern int game_autolean_map_far(const float *P, float *out);
        float P[3], Q[3];
        uint32_t p0 = MEM32(sp + 0x10);
        if (p0 >= 0x1000u) {
            int k;
            for (k = 0; k < 3; k++)
                P[k] = shot_f(p0 + 4u * (uint32_t)k);
            if (game_autolean_map(P, Q)) {
                for (k = 0; k < 3; k++) {
                    uint32_t wv;
                    memcpy(&wv, &Q[k], 4);
                    MEM32(p0 + 4u * (uint32_t)k) = wv;
                }
                {   /* the bullet flies along the LEANED barrel: a point 3 m down the old line is carried with the gun (the same map as the muzzle) and the new line runs muzzle -> that point */
                    uint32_t dp = MEM32(sp + 0x14);
                    if (dp >= 0x1000u) {
                        float d[3], n[3], len, F[3], G[3];
                        for (k = 0; k < 3; k++) {
                            d[k] = shot_f(dp + 4u * (uint32_t)k);
                            F[k] = P[k] + d[k] * 3.0f;
                        }
                        if (!game_autolean_map_far(F, G))
                            G[0] = G[1] = G[2] = 0.0f;
                        for (k = 0; k < 3; k++)
                            n[k] = G[k] - Q[k];
                        len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                        if (len > 2.0f && len < 4.0f && fabsf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] - 1.0f) < 0.05f)
                            for (k = 0; k < 3; k++) {
                                uint32_t wv;
                                float nv = n[k] / len;
                                memcpy(&wv, &nv, 4);
                                MEM32(dp + 4u * (uint32_t)k) = wv;
                            }
                    }
                }
            }
        }
    }
    w = MEM32(sp + 0x18);
    memcpy(&spd, &w, 4);
    {   /* the bullet's ballistics row (sp + 0xC): row +0 = the weapon's id, +8 damage, +0x14 range. A heavy single-shot rifle
         * (by name, see game_weapon_is_heavy) gets the same aim fix as the Karabiner whatever its muzzle speed is. */
        extern int game_weapon_is_heavy(uint32_t row_id, char *name_out, size_t name_sz);
        static uint32_t seen[48];
        static int nseen;
        uint32_t row = MEM32(sp + 0xC), id = row >= 0x80000000u ? MEM32(row) : 0;
        char nm[32] = "";
        int i;
        heavy = id && game_weapon_is_heavy(id, nm, sizeof nm);
        {   /* a gun shot for the auto switch: not a grenade (Stick, Brit, Frag, ... by name; with no name the grenade's row has
             * the 300-frame fuse where a bullet has a range under 250). A bazooka rocket counts. */
            int gren = !_stricmp(nm, "Stick") || !_stricmp(nm, "Brit") || !_stricmp(nm, "Frag") || strstr(nm, "renade");
            if (!gren && (nm[0] || (row >= 0x80000000u && shot_f(row + 0x14) < 250.0f)))
            {
                s_ab_last_bullet_ms = rl_ms();
                { extern void game_tp_shot(void); game_tp_shot(); }
                s_player_shots++;
                g_mkb_fmode_shots = s_player_shots;
                gunshot = 1;
                s_pf_gun = 1;
            }
        }
        for (i = 0; i < nseen; i++)
            if (seen[i] == id)
                break;
        if (i == nseen && nseen < 48) {
            seen[nseen++] = id;
            fprintf(stderr, "[WEAPON] id %08X name '%s' speed %g damage %g range %g -> %s\n", id, nm, (double)spd,
                    row >= 0x80000000u ? (double)shot_f(row + 8) : 0.0, row >= 0x80000000u ? (double)shot_f(row + 0x14) : 0.0,
                    heavy || (spd > 6.5f && spd < 50.0f) ? "aim fix" : "no aim fix");
        }
    }
    if (gunshot) {      /* DEAD EYE volley: the bullet leaves straight from the muzzle to the live mark, nothing else touches its direction */
        extern int game_deadeye_aim(float *tg, const float *muzzle, float spd);
        float tg[3], mz[3];
        uint32_t d2 = MEM32(sp + 0x14), p2 = MEM32(sp + 0x10);
        if (d2 >= 0x1000u && p2 >= 0x1000u && (mz[0] = shot_f(p2), mz[1] = shot_f(p2 + 4), mz[2] = shot_f(p2 + 8), game_deadeye_aim(tg, mz, spd))) {
            float px = mz[0], py = mz[1], pz = mz[2];
            float dx = tg[0] - px, dy = tg[1] - py, dz = tg[2] - pz, len = sqrtf(dx * dx + dy * dy + dz * dz);
            if (len > 0.5f && len < 2000.0f) {
                static unsigned nde;
                s_pf_gun = 0;
                float ox = shot_f(d2), oy = shot_f(d2 + 4), oz = shot_f(d2 + 8), nx2 = dx / len, ny2 = dy / len, nz2 = dz / len;
                uint32_t wv;
                memcpy(&wv, &nx2, 4); MEM32(d2) = wv;
                memcpy(&wv, &ny2, 4); MEM32(d2 + 4) = wv;
                memcpy(&wv, &nz2, 4); MEM32(d2 + 8) = wv;
                {   /* real-time bullet: the integrator runs on the slowed frame time, so the muzzle speed is raised by 1 / time scale */
                    extern float game_deadeye_bullet_boost(void);
                    float bst = game_deadeye_bullet_boost();
                    if (bst > 1.001f) {
                        float ns = spd * bst;
                        memcpy(&wv, &ns, 4);
                        MEM32(sp + 0x18) = wv;
                    }
                }
                if (nde++ < 60)
                    fprintf(stderr, "[DEADEYE] bullet aimed: muzzle %.2f %.2f %.2f -> mark %.2f %.2f %.2f (%.1f m), game dir %.3f %.3f %.3f -> %.3f %.3f %.3f\n",
                            (double)px, (double)py, (double)pz, (double)tg[0], (double)tg[1], (double)tg[2], (double)len, (double)ox, (double)oy,
                            (double)oz, (double)nx2, (double)ny2, (double)nz2);
                return;
            }
        }
    }
    if (!heavy) {
        uint32_t sol = MEM32(game_pc_val + 0x1CC);
        fire_gate_note(sol >= 0x80000000u ? MEM32(sol + 0x1128) : 0, spd);
    }
    {   /* BULLET: when each of the player's projectiles is made (fire cadence), ms on a high-resolution clock */
        static unsigned nb;
        if (nb < 800) {
            uint32_t pp = MEM32(sp + 0x10);
            nb++;
            fprintf(stderr, "[BULLET] t %.3f speed %g pos %g %g %g step %g fire %d\n", rl_ms(), (double)spd,
                    pp >= 0x1000u ? (double)shot_f(pp) : 0.0, pp >= 0x1000u ? (double)shot_f(pp + 4) : 0.0,
                    pp >= 0x1000u ? (double)shot_f(pp + 8) : 0.0, (double)shot_f(0x373268), game_fire_get());
        }
    }
    if (!(spd > 6.5f && spd < 50.0f) && !(heavy && spd > 0.5f && spd < 50.0f))
        return;
    dir = MEM32(sp + 0x14);
    if (dir < 0x1000u) { aimfix_log(1, spd, 0, 0, 0, game_pc_val); return; }
    nx = shot_f(dir); ny = shot_f(dir + 4); nz = shot_f(dir + 8);
    h = sqrtf(nx * nx + ny * ny);
    s_dyaw = atan2f(ny, nx);
    ang = asinf(nz);
    pitch = shot_f(game_pc_val + 0x108);
    kick = shot_f(game_pc_val + 0x14C);
    if (h < 0.3f) { aimfix_log(2, spd, ang, ang, pitch, game_pc_val); return; }
    if (!(kick >= 0.0f && kick < 0.5f) || !(pitch > -1.4f && pitch < 1.4f)) { aimfix_log(3, spd, ang, ang, pitch, game_pc_val); return; }
    {   /* mode 3 (default): in a scope the game's own direction carries a random sideways / up-down error four times the hip
         * one (yaw 0.02 rad against 0.005, measured), so there the bullet leaves exactly along the camera, lowered by the kick */
        extern int game_scope_up(void);
        int m = aim_mode();
        if (m == 2 || (m == 3 && game_scope_up())) {
            float yaw = shot_f(game_pc_val + 0x110) + 1.5707963f, c0 = cosf(pitch - kick);
            np = pitch - kick;
            nx = c0 * cosf(yaw);
            ny = c0 * sinf(yaw);
            h = c0;
        } else
            np = ang - kick;
    }
    if (0)
        np = ang - kick;            /* only the pending kick is added to the game's own direction; its own offset (larger in a scope) stays */
    /* sanity: only fix when the stored direction is near the camera pitch (within 0.25 rad) */
    if (fabsf(ang - pitch) > 0.25f) { aimfix_log(4, spd, ang, np, pitch, game_pc_val); return; }
    {
        float c = cosf(np), s = sinf(np), fx = nx / h, fy = ny / h;
        float ox = c * fx, oy = c * fy, oz = s;
        memcpy(&w, &ox, 4); MEM32(dir) = w;
        memcpy(&w, &oy, 4); MEM32(dir + 4) = w;
        memcpy(&w, &oz, 4); MEM32(dir + 8) = w;
    }
    aimfix_log(0, spd, ang, np, pitch, game_pc_val);
    if (n++ < 20)
        fprintf(stderr, "[AIMFIX] bullet pitch %g -> %g (camera %g, kick %g)\n", (double)ang, (double)np, (double)pitch, (double)kick);
}

/* RECOMP_GRENADE_PROBE=1: log only the player's projectiles (owner inside the player object), with up to 1500 updates each */
static int grenade_probe_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_GRENADE_PROBE");
        on = e && *e && *e != '0';
    }
    return on;
}

/* GRENADE-PROBE: every call of the projectile spawner sub_00182050 (the player's gun bullets, casings, and whatever else
 * goes through it): return address and the ten stack words; for words that look like a definition pointer the fields at
 * +08..+14 as floats. */
void game_spawn_log(uint32_t sp)
{
    FILE *f;
    unsigned k;
    static unsigned n;
    grenade_cd_spawn(sp);
    if (!grenade_probe_on() || n >= 3000)
        return;
    n++;
    f = shot_out();
    fprintf(f, "[SPAWN] t %u ret %08X args", (unsigned)GetTickCount(), MEM32(sp));
    for (k = 0; k < 10; k++) {
        uint32_t v = MEM32(sp + 4 + 4 * k);
        fprintf(f, " %08X", v);
    }
    for (k = 0; k < 10; k++) {
        uint32_t v = MEM32(sp + 4 + 4 * k);
        if (v >= 0x82000000u && v < 0x83000000u)
            fprintf(f, " | arg%u def +08 %g +0C %g +10 %g +14 %g", k, (double)shot_f(v + 8), (double)shot_f(v + 12), (double)shot_f(v + 16), (double)shot_f(v + 20));
    }
    fprintf(f, "\n");
    fflush(f);
}

void game_proj_new(uint32_t self, uint32_t sp)
{
    FILE *f;
    uint32_t def, pos, dir, owner;
    unsigned slot;
    int gp = grenade_probe_on();
    if (!(shot_probe_on() || gp) || proj_made >= 4000)
        return;
    owner = MEM32(sp + 0x24);
    if (gp) {
        float life = shot_f(MEM32(sp + 0xC) + 20);
        int mine = game_pc_val >= 0x80000000u && owner >= game_pc_val && owner < game_pc_val + 0x100;
        if (!mine && !(life > 280.0f && life < 400.0f))   /* a 5 s fuse is about 299.7 frames */
            return;
    }
    f = shot_out();
    def = MEM32(sp + 0xC);
    pos = MEM32(sp + 0x10);
    dir = MEM32(sp + 0x14);
    slot = proj_made++ % 24;
    proj_obj[slot] = self;
    proj_cnt[slot] = 0;
    fprintf(f, "[PROJ] new #%u t %u frame %u step %g obj %08X owner %08X type %u def %08X def: +04 %08X +08 %g +0C %g +10 %g +14 %g speedarg %g pos %g %g %g dir %g %g %g\n",
            slot, (unsigned)GetTickCount(), (unsigned)g_game_frames, (double)shot_f(0x373268), self, owner,
            (unsigned)MEM32(sp + 8), def, (unsigned)MEM32(def + 4), (double)shot_f(def + 8), (double)shot_f(def + 12),
            (double)shot_f(def + 16), (double)shot_f(def + 20), (double)shot_f(sp + 0x18),
            (double)shot_f(pos), (double)shot_f(pos + 4), (double)shot_f(pos + 8),
            (double)shot_f(dir), (double)shot_f(dir + 4), (double)shot_f(dir + 8));
    if (game_pc_val >= 0x80000000u)
        fprintf(f, "[PROJ] player #%u pc %08X pitch108 %g yaw110 %g f13C %g f140 %g f144 %g f14C %g f1C8 %g dirpitch %g\n", slot, game_pc_val,
                (double)shot_f(game_pc_val + 0x108), (double)shot_f(game_pc_val + 0x110), (double)shot_f(game_pc_val + 0x13C),
                (double)shot_f(game_pc_val + 0x140), (double)shot_f(game_pc_val + 0x144), (double)shot_f(game_pc_val + 0x14C),
                (double)shot_f(game_pc_val + 0x1C8), asin((double)shot_f(dir + 8)));
    fflush(f);
}

void game_proj_tick(uint32_t self, uint32_t dtbits)
{
    unsigned i;
    float dt;
    FILE *f;
    if (!(shot_probe_on() || grenade_probe_on()))
        return;
    for (i = 0; i < 24 && i < proj_made; i++)
        if (proj_obj[i] == self)
            break;
    if (i == 24 || i >= proj_made || proj_cnt[i] >= (grenade_probe_on() ? 1500u : 120u))
        return;
    proj_cnt[i]++;
    memcpy(&dt, &dtbits, 4);
    f = shot_out();
    fprintf(f, "[PROJ] tick #%u n %u t %u dt %g life %g pos %g %g %g vel %g %g %g\n", i, proj_cnt[i],
            (unsigned)GetTickCount(), (double)dt, (double)shot_f(self + 0xE8),
            (double)shot_f(self + 0x60), (double)shot_f(self + 0x64), (double)shot_f(self + 0x68),
            (double)shot_f(self + 0x40), (double)shot_f(self + 0x44), (double)shot_f(self + 0x48));
    fflush(f);
}

/* BLOOD-ALL: sub_000FB7C0 (hit effects of a soldier) rejects many bullet hits before the blood block (gates 30 / 31 / 34,
 * ~90% of the ray hits in play logs). With Blood amount above Normal those hits jump to the blood-only part (damage > 0
 * test done here, fade check and spawn follow in the game's code); the hit-reaction sounds stay skipped. Gate 33 (the
 * player's own soldier) is never bypassed. RECOMP_BLOOD_ALL=0 turns it off. */
extern int game_blood_get(void);
int game_blood_all(float dmg)
{
    static int on = -1;
    static unsigned n;
    if (on < 0) {
        const char *e = getenv("RECOMP_BLOOD_ALL");
        on = !(e && *e == '0');
    }
    if (!on || game_blood_get() <= 0 || !(dmg > 0.0f))
        return 0;
    game_hit_dbg(35, 0);
    if (n++ < 5)
        fprintf(stderr, "[BLOOD] bypassed an effects gate (damage %g)\n", (double)dmg);
    return 1;
}

/* SCREEN-FX: called from the soldier hit handler (sub_000FB7C0) when its blood block runs, with the world position of
 * the hit. A hit within RECOMP_SCREENFX_DIST (default 3.0 world units, metres) of the camera (player view, object at
 * [0x3E8D08], position at +0x90) splatters blood on the screen, the closer the stronger. Melee kills are always that
 * close. The first 40 hits are logged with their distance so the range can be tuned. */
extern void recomp_screenfx_trigger(int kind, float strength);
void game_screen_blood(float hx, float hy, float hz)
{
    static int inited;
    static float range = 3.0f;
    static int logged;
    uint32_t cam = lan_local_actor(MEM32(0x3E8D08));
    float cx, cy, cz, dx, dy, dz, d;
    if (!inited) {
        const char *e = getenv("RECOMP_SCREENFX_DIST");
        inited = 1;
        if (e && atof(e) > 0.0)
            range = (float)atof(e);
    }
    if (!((cam >= 0x10000u && cam < 0x00800000u) || (cam >= 0x80010000u && cam < 0x83FF0000u)))
        return;
    cx = MEMF(cam + 0x90);
    cy = MEMF(cam + 0x94);
    cz = MEMF(cam + 0x98);
    dx = hx - cx;
    dy = hy - cy;
    dz = hz - cz;
    d = sqrtf(dx * dx + dy * dy + dz * dz);
    if (logged < 40) {
        logged++;
        fprintf(stderr, "[SCREENFX] hit distance %.2f (camera %.1f %.1f %.1f, hit %.1f %.1f %.1f, range %.1f)\n",
                (double)d, (double)cx, (double)cy, (double)cz, (double)hx, (double)hy, (double)hz, (double)range);
    }
    if (!(d < range))
        return;
    recomp_screenfx_trigger(0, 1.0f - d / range);
}

/* BLOOD-EVERY: a soldier hit picks its effect at random in sub_000FB7C0 (sub_000E70F0 roll 0..99 against 0x28: 40% blood
 * [soldier+0x14AC], else one of three dust puffs [+0x14A0/A4/A8]; confirmed by play logs: 25 blood vs 45 dust). With Blood
 * amount above Normal every hit that reaches the effect picks blood. RECOMP_BLOOD_EVERY=0 keeps the game's roll. */
int game_blood_every(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_BLOOD_EVERY");
        on = !(e && *e == '0');
    }
    return on && game_blood_get() > 0;
}

uint32_t g_dbg_last_mat = 0xFFFFFFFFu;

/* sub_00072E90 (surface hit handler): material id of the hit, effect object found for it (sub_00070810, 0 = no effect
 * will be posted), result of the sub_000707F0 predicate. Histogram per material every 5 s: [MATDBG]. */
void game_impact_mat(uint32_t mat, uint32_t fx, uint32_t pass)
{
    static int on = -1;
    static uint32_t m[48], n[48], nofx[48], nopass[48];
    static int nm;
    static uint32_t last;
    int i;
    uint32_t now;
    if (on < 0) {
        const char *e = getenv("RECOMP_IMPACT_DBG");
        on = e && *e && *e != '0';
    }
    if (!on)
        return;
    g_dbg_last_mat = mat;
    for (i = 0; i < nm; i++)
        if (m[i] == mat)
            break;
    if (i == nm) {
        if (nm >= 48)
            return;
        m[nm++] = mat;
    }
    n[i]++;
    if (fx == 0)
        nofx[i]++;
    if (pass == 0)
        nopass[i]++;
    now = GetTickCount();
    if (now - last >= 5000) {
        last = now;
        for (i = 0; i < nm; i++)
            fprintf(stderr, "[MATDBG] material %u: hits %u, no effect object %u, predicate-0 %u\n", m[i], n[i], nofx[i], nopass[i]);
    }
}

void game_impact_dbg(int stage, uint32_t a, uint32_t b, uint32_t c)
{
    static int on = -1;
    static uint32_t cnt[6][8], callers[8], ncallers;
    static uint32_t last, detail;
    uint32_t i, now;
    if (on < 0) {
        const char *e = getenv("RECOMP_IMPACT_DBG");
        on = e && *e && *e != '0';
    }
    if (!on)
        return;
    for (i = 0; i < ncallers; i++)
        if (callers[i] == a)
            break;
    if (i == ncallers) {
        if (ncallers >= 8)
            i = 7;
        else
            callers[ncallers++] = a;
    }
    cnt[stage][i]++;
    if (detail < 300 && stage >= 3) {
        detail++;
        fprintf(stderr, "[IMPACTDBG] stage %d caller %08X a=%08X b=%08X\n", stage, a, b, c);
    }
    now = GetTickCount();
    if (now - last >= 5000) {
        last = now;
        for (i = 0; i < ncallers; i++)
            fprintf(stderr, "[IMPACTDBG] caller %08X: entered %u flagskip %u shortskip %u capskip %u posted %u\n",
                    callers[i], cnt[1][i], cnt[2][i], cnt[3][i], cnt[4][i], cnt[5][i]);
    }
}

static uint32_t game_lod_level_impl(uint32_t req, uint32_t level);
uint32_t game_lod_level(uint32_t req, uint32_t level)
{
    uint32_t out = game_lod_level_impl(req, level);
    if (s_mon > 0 && req >= 0x10000u && req < 0xFD000000u)
        fm_lod(MEM32(req + 0x20), level, out);  /* FREEZE-MON: the level asked for and the one handed out, per owner */
    return out;
}
static uint32_t game_lod_level_impl(uint32_t req, uint32_t level)
{
    static int logged;
    int fixed, far_level;
    if (!s_lod_dead_n || !(game_keep_corpses(8) || s_ghost) || req < 0x10000u || req >= 0xFD000000u)
        return level;                           /* (ghost mode too: a copy of a far body must not be the flat billboard) */
    lod_dead_level_init();
    fixed = s_dead_level;
    if (!game_lod_is_dead(MEM32(req + 0x20)))
        return level;
    /* near: the fixed level (L1 smooth, never the spiky L0); farther: the game's own coarser L2, but never its flat picture (L3) nor
     * nothing (L4), so a far body stays a body and many far bodies stay cheap */
    far_level = fixed > 2 ? fixed : 2;
    if (level <= (uint32_t)fixed)
        level = (uint32_t)fixed;
    else if (level > (uint32_t)far_level)
        level = (uint32_t)far_level;
    if (!logged) {
        uint32_t mgr = MEM32(0x3DB614), b, last = 0xFFFFFFFFu;
        char line[400];
        int len = 0;
        logged = 1;
        len += snprintf(line + len, sizeof line - len, "[LOD] level table by distance bucket (first bucket of each run):");
        for (b = 0; mgr && b < 100 && len < (int)sizeof line - 24; b++) {
            uint32_t v = MEM32(mgr + 0x148 + b * 4);
            if (v != last)
                len += snprintf(line + len, sizeof line - len, " %u:L%d", (unsigned)b, (int)v);
            last = v;
        }
        fprintf(stderr, "%s; dead soldiers use level %d near, at most %d far\n", line, fixed, far_level);
    }
    return level;
}

/* The AI tuning and aim code is in its own files but compiled as part of this one: the profile-guided build only
 * links the object files that existed when the profile was recorded. */
#include "ai_tuning.c"
#include "game_sfx.c"
float game_holt_air_request(void);
float game_holt_hq(int denied);
#define AS_ACT_INDEX 18                                             /* "airstrike" in mkb_input.c k_act */
#include "holt_voice.c"                                            /* HOLT: the player shouts the squad orders, with the echo of the place */
#include "radio_call.c"                                            /* RADIO CALL: his left hand brings the SC-536 to his ear while he calls */
#include "airstrike.c"                                             /* AIR STRIKE: Holt calls a bombing run on the mark */
#include "ai_aim.c"
#include "blood_stain.c"                                           /* BLOOD-STAIN: stains on walls and floor (decal system) */
/* THIRD-PERSON CAMERA COLLISION (recomp_manual.c third_view): the world ray from a to b, soldiers passed through (his own body included).
 * Returns the hit fraction 0..1 along a->b, or 1 when nothing is in the way. */
/* the first thing on the way from a to b, soldiers too: 1 = hit, its point in p */
int game_tp_ray(const float a[3], const float b[3], float p[3])
{
    float n[3];
    int nok;
    return st_ray(a, b, p, n, &nok);
}
float game_cam_ray(const float a[3], const float b[3])
{
    float s[3] = { a[0], a[1], a[2] }, p[3], n[3], L = st_len(b[0] - a[0], b[1] - a[1], b[2] - a[2]);
    int k, nok;
    if (L < 1e-3f)
        return 1.0f;
    for (k = 0; k < 4; k++) {
        float d;
        if (!st_ray(s, b, p, n, &nok))
            return 1.0f;
        d = st_len(p[0] - a[0], p[1] - a[1], p[2] - a[2]);
        if (!st_hit_is_soldier())
            return d / L;
        d += 0.05f;                             /* a soldier: go on from just past him */
        if (d >= L)
            return 1.0f;
        s[0] = a[0] + (b[0] - a[0]) * d / L; s[1] = a[1] + (b[1] - a[1]) * d / L; s[2] = a[2] + (b[2] - a[2]) * d / L;
    }
    return 1.0f;
}
#include "combat_msgs.c"                                           /* COMBAT MESSAGES: LOW AMMO, YOU ARE HURT / GET TO COVER (one setting with the melee counter) */
#include "pickup_sound.c"                                        /* the sounds of taking a shield / a smoke grenade */
#include "armor.c"                                               /* ARMOR: shield pickups, absorbing damage, the grey layer on the health ring */
#include "smoke.c"                                                 /* SMOKE GRENADES: own throw, clouds, dropped canisters, enemy aim error */
#include "crate_lock.c"
#include "weight.c"                                                /* WEIGHT: carried ammo, grenades and medkits slow the player down */
#include "heal_anim.c"                                             /* HEAL ANIMATION: morphine syrette / bandage in first person, the heal lands when it ends */
#include "high_recoil.c"                                           /* HIGH RECOIL + WEAPON MOUNTING: per-bullet aim climb, steadier gun when resting on a ledge */
#include "gibs.c"                                                   /* GIBS: a blast right beside him takes him apart completely */
#include "blast_gore.c"                                             /* BLAST GORE: explosions take enemies apart and throw their blood about */
