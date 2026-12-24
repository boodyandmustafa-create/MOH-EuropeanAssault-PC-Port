/* ECHO: room reverb for every sound (shots, voices, grenades). The audio side is in apu_dsp.c (apu_echo_*); this file only works out WHERE the
 * player is: a few rays of the game's own physics cast (ed_cast, mask 0x4006, the same as bullets and the kill camera) from the player's head,
 * eight round the horizon and five up, tell how close the walls and the ceiling are. Enclosed + close = a small room (short ring), enclosed + far
 * = a hall (long ring), open sky = almost nothing. Three rays a frame, a full scan every ~5 frames at 120 fps, nothing at all when Echo is Off.
 * Included by game_patches.c after map_editor.c (ed_cast is static there). */

extern int  apu_echo_get(void);
extern void apu_echo_room(float room, float size_m, float rt60);

#define EC_NH 8
#define EC_NU 5
#define EC_LH 40.0f                             /* horizontal ray length, metres */
#define EC_LU 20.0f                             /* upward ray length */

static float s_ec_h[EC_NH];                     /* distance to the hit, EC_LH = nothing hit */
static float s_ec_u[EC_NU];                     /* height of the hit above the head, EC_LU = open sky */
static int   s_ec_i;
static float s_ec_room, s_ec_size = 8.0f, s_ec_rt = 0.5f;
static int   s_ec_log = -1;
static LARGE_INTEGER s_ec_t0;

/* SKY PLANES OCCLUSION: how shut the sky is in 17 directions round the player's head (planes.c turns this into volume and a low-pass for the plane sounds):
 * 0..7 = eight sectors round the horizon, a ray 20 degrees up; 8..15 = the same eight sectors, 55 degrees up; 16 = straight up. The game's own physics rays
 * (ed_cast, mask 0x4006, soldiers ignored), four a frame, each value follows its ray over a few visits. Nothing is cast when the planes are Off. */
extern volatile float g_pl_occ[17];
extern volatile int   g_pl_occ_on;
extern volatile int   g_gpu_planes;

/* Sample visibility on the game thread, even with echo and planes disabled.
 * One atomic word publishes mission, result and a wrapping millisecond stamp. */
static volatile LONG s_day_sample;
static float game_light_ray(const float *eye,const float *to)
{
    uint32_t ob=0;
    return ed_cast(eye,to,0x4006u,&ob);
}
void game_lamp_probe(void)
{
    extern void nv2a_gpu_lamp_probe(const char *,float (*)(const float *,const float *));
    if(ed_ptr(game_pc_get()) && ed_ptr(MEM32(0x3DEA20u)))
        nv2a_gpu_lamp_probe(s_ed_level,game_light_ray);
}
int game_sun_visibility(int mission)
{
    unsigned word=(unsigned)InterlockedCompareExchange(&s_day_sample,0,0);
    return (word>>24)==(unsigned)mission && (word&0x800000u) &&
           ((GetTickCount()-word)&0x7fffffu)<250;
}
void game_sun_probe(void)
{
    extern int nv2a_gpu_sun_direction(const char *,float *);
    static DWORD last;
    DWORD now=GetTickCount();
    if(now-last<16) return;
    last=now;
    float dir[3],eye[3],to[3];
    int id=nv2a_gpu_sun_direction(s_ed_level,dir);
    uint32_t pc=game_pc_get(),ob=0;
    if(!ed_ptr(pc) || !ed_ptr(MEM32(0x3DEA20u))) goto invalid;
    for(int i=0;i<3;i++){
        eye[i]=ed_f(pc+0x90+4*i);
        if(!(fabsf(eye[i])<100000)) goto invalid;
    }
    if(fabsf(eye[0])+fabsf(eye[1])<.001f) goto invalid;
    eye[2]+=1.28f;
    extern int recomp_menu_up(void);
    if(recomp_menu_up()) return;
    if(!id) goto invalid;
    for(int i=0;i<3;i++) to[i]=eye[i]+dir[i]*100;
    {
        float f=ed_cast(eye,to,0x4006u,&ob);
        int open=f>=.999f;
        InterlockedExchange(&s_day_sample,(LONG)((id<<24)|(open?0x800000u:0)|(now&0x7fffffu)));
        return;
    }
invalid:
    InterlockedExchange(&s_day_sample,0);
}

void game_planes_probe(void)
{
    static int idx;
    static LARGE_INTEGER t0;
    uint32_t pc;
    float p[3], eye[3], to[3];
    int n, i;

    if (g_gpu_planes <= 0) {
        g_pl_occ_on = 0;
        return;
    }
    pc = game_pc_get();
    if (!ed_ptr(pc) || !ed_ptr(MEM32(0x3DEA20u))) {     /* menus, loading: everything open */
        for (i = 0; i < 17; i++) g_pl_occ[i] = 0.0f;
        g_pl_occ_on = 0;
        return;
    }
    p[0] = ed_f(pc + 0x90); p[1] = ed_f(pc + 0x94); p[2] = ed_f(pc + 0x98);
    if (!(fabsf(p[0]) > 0.001f || fabsf(p[1]) > 0.001f) || p[0] != p[0] || p[1] != p[1] || p[2] != p[2]) {
        g_pl_occ_on = 0;
        return;
    }
    eye[0] = p[0]; eye[1] = p[1]; eye[2] = p[2] + 1.6f;
    for (n = 0; n < 4; n++) {
        float len, f, tgt, hit, a, ce, se;
        uint32_t ob = 0;
        i = idx;
        idx = (idx + 1) % 17;
        if (i < 8) {                                    /* horizon, 20 degrees up */
            a = (float)i * 0.7853982f; len = 36.0f; ce = 0.9397f; se = 0.3420f;
        } else if (i < 16) {                            /* 55 degrees up */
            a = (float)(i - 8) * 0.7853982f; len = 26.0f; ce = 0.5736f; se = 0.8192f;
        } else {
            a = 0.0f; len = 26.0f; ce = 0.0f; se = 1.0f;
        }
        to[0] = eye[0] + cosf(a) * ce * len; to[1] = eye[1] + sinf(a) * ce * len; to[2] = eye[2] + se * len;
        f = ed_cast(eye, to, 0x4006u, &ob);
        if (f < 0.0f || f >= 0.999f || (ed_ptr(ob) && MEM32(ob) == 0x317008u)) {
            tgt = 0.0f;                                 /* nothing in the way */
        } else {
            hit = f * len;                              /* a roof or wall right here shuts it; one far off only dulls it */
            tgt = 1.3f - hit / len;
            tgt = tgt < 0.0f ? 0.0f : tgt > 1.0f ? 1.0f : tgt;
            if (hit > 4.0f) tgt *= 0.8f;
        }
        g_pl_occ[i] = g_pl_occ[i] + (tgt - g_pl_occ[i]) * 0.55f;
    }
    (void)t0;
    g_pl_occ_on = 1;
}

/* ECHO SEND from the game's software mixer. Speech and many of the positioned sounds are not APU voices: the game mixes them itself, together with
 * the music, into one 6-channel stream, so the audio side cannot tell them apart (it used to echo only what landed in the centre channel, i.e. in
 * front of the player). Positioned sounds are one-channel, music and ambience beds are two or more, and the stream's LFE channel is empty for them
 * (five speakers only). So a one-channel sound's total loudness, whatever its direction, is also written to the LFE channel; apu_vp.c takes that
 * channel as the echo send and keeps it out of the speakers. Nothing changes while Echo is Off.
 * Hooks (hand-inserted in gen/recomp_0046.c): game_snd_group where a sound's channels get their slots, game_snd_echo_send after sub_00196ACA
 * has written a software voice's gains. */
static unsigned char s_snd_group[256];          /* slot -> channel count of the sound using it (0 = not seen = one) */

void game_snd_group(uint32_t slot_va, uint32_t channels)
{
    uint32_t i = (slot_va - MEM32(0x523BF4u)) / 0x90u;
    if (i < 256u)
        s_snd_group[i] = (unsigned char)(channels < 255u ? channels : 255u);
}

void game_snd_echo_send(uint32_t slot)
{
    uint32_t vo, k, w;
    float g, sq = 0.0f;
    if (apu_echo_get() <= 0 || slot >= 256u || MEM8(0x523C74u) != 6u || s_snd_group[slot] > 1u || slot < MEM8(0x523A4Du))
        return;
    vo = MEM32(0x523EA8u) + (slot - MEM8(0x523A4Du)) * 0x5Cu;     /* the mixer's voice: six float gains at +0x1C (FC FR RR RL FL LFE) */
    for (k = 0; k < 5u; k++) {
        g = ed_f(vo + 0x1Cu + 4u * k);
        sq += g * g;
    }
    g = sqrtf(sq) * 0.7071f;
    if (!(g >= 0.0f && g < 100.0f))
        return;
    memcpy(&w, &g, 4);
    MEM32(vo + 0x30u) = w;
    {
        static int log_on = -1;
        static unsigned n;
        if (log_on < 0) {
            const char *e = getenv("RECOMP_ECHO_LOG");
            log_on = e && *e == '1';
        }
        if (log_on && g > 0.0f && (n++ % 500u) == 0u)
            fprintf(stderr, "[ECHO] send slot %u gain %.3f (FC %.2f FR %.2f RR %.2f RL %.2f FL %.2f)\n", (unsigned)slot, (double)g,
                    (double)ed_f(vo + 0x1Cu), (double)ed_f(vo + 0x20u), (double)ed_f(vo + 0x24u), (double)ed_f(vo + 0x28u), (double)ed_f(vo + 0x2Cu));
    }
}

extern volatile int snow_level, snow_map;
volatile int snow_cover;
volatile float snow_hush;
/* Game-thread roof probes. A packed cell tag prevents old rows following the camera. */
static volatile LONG winter_roof[32][32];
static LONG roof_tag(int x,int y) { return (LONG)(((x&32767)<<16)|((y&32767)<<1)); }
static int winter_blocked(float x,float y) {
    int a=(int)floorf(x/1.25f),b=(int)floorf(y/1.25f);
    LONG tag=winter_roof[a&31][b&31];
    if((tag&~1L)!=roof_tag(a,b)) return snow_cover!=0;
    return (tag&1)!=0;
}
static void winter_scan(float *eye){
    static unsigned cursor;
    int a=(int)floorf(eye[0]/1.25f), b=(int)floorf(eye[1]/1.25f);
    for(int j=0;j<8;j++){
        unsigned k=cursor++;
        int w=j<3?7:23;
        int x=a+(int)(k%w)-w/2,y=b+(int)((k/w)%w)-w/2;
        float p[3]={(x+.5f)*1.25f,(y+.5f)*1.25f,eye[2]};
        float q[3]={p[0],p[1],p[2]+EC_LU};
        uint32_t ob=0;
        float f=ed_cast(p,q,0x4006u,&ob);
        winter_roof[x&31][y&31]=roof_tag(x,y)|(f>=0 && f<.999f && !(ed_ptr(ob)&&MEM32(ob)==0x317008u));
    }
}
static void winter_step(float,float,float,float,float);
void game_echo_tick(void)
{
    uint32_t pc;
    LARGE_INTEGER now, fq;
    float dt, a, p[3], eye[3], to[3], rm = 0.0f, size = 8.0f, rt = 0.5f, k;
    int n, j;

    if (apu_echo_get() <= 0 && !(snow_level && snow_map))
        return;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&fq);
    dt = s_ec_t0.QuadPart ? (float)((double)(now.QuadPart - s_ec_t0.QuadPart) / (double)fq.QuadPart) : 0.0f;
    s_ec_t0 = now;
    if (dt < 0.0f || dt > 0.5f)
        dt = 0.0f;
    pc = game_pc_get();
    if (!ed_ptr(pc) || !ed_ptr(MEM32(0x3DEA20u))) {
        rm = 0.0f;                              /* menus, loading: no room */
    } else {
        p[0] = ed_f(pc + 0x90); p[1] = ed_f(pc + 0x94); p[2] = ed_f(pc + 0x98);
        if (!(fabsf(p[0]) > 0.001f || fabsf(p[1]) > 0.001f) || p[0] != p[0] || p[1] != p[1] || p[2] != p[2]) {
            rm = 0.0f;
        } else {
            eye[0] = p[0]; eye[1] = p[1]; eye[2] = p[2] + 0.9f;
            if(snow_map && snow_level) winter_scan(eye);
            if(snow_map && snow_level){
                extern void winter_burst(float,float,float,int);
                extern volatile int snow_effort;
                static float prev[2],walked;
                float dx=p[0]-prev[0],dy=p[1]-prev[1],dist=sqrtf(dx*dx+dy*dy);
                prev[0]=p[0];prev[1]=p[1];
                if(dist<1.2f)walked+=dist;else walked=0;
                float stride=snow_effort==1?1.32f:.82f;
                if(walked>=stride && dist>.0001f){
                    walked=fmodf(walked,stride);
                    if(!snow_cover && !winter_blocked(p[0],p[1])){
                        uint32_t ob=0;
                        float end[3]={p[0],p[1],eye[2]-2.4f};
                        float f=ed_cast(eye,end,0x4006u,&ob);
                        if(f>.08f && f<.99f && dist>.0001f && !(ed_ptr(ob)&&MEM32(ob)==0x317008u)){
                            winter_step(p[0],p[1],eye[2]-2.4f*f,dx/dist,dy/dist);
                            winter_burst(p[0],p[1],eye[2]-2.4f*f,snow_effort==1?2:0);
                        }
                    }
                }
            }
            for (n = 0; n < 3; n++) {           /* three rays this frame */
                float f, len;
                uint32_t ob = 0;
                int i = s_ec_i;
                s_ec_i = (s_ec_i + 1) % (EC_NH + EC_NU);
                if (i < EC_NH) {
                    a = (float)i * (6.2831853f / (float)EC_NH);
                    to[0] = eye[0] + cosf(a) * EC_LH; to[1] = eye[1] + sinf(a) * EC_LH; to[2] = eye[2];
                    len = EC_LH;
                } else {
                    j = i - EC_NH;              /* 0 = straight up, 1..4 = 50 degrees up towards the four sides */
                    if (j == 0) {
                        to[0] = eye[0]; to[1] = eye[1]; to[2] = eye[2] + EC_LU;
                    } else {
                        a = (float)(j - 1) * 1.5707963f;
                        to[0] = eye[0] + cosf(a) * EC_LU * 0.6428f; to[1] = eye[1] + sinf(a) * EC_LU * 0.6428f; to[2] = eye[2] + EC_LU * 0.7660f;
                    }
                    len = EC_LU;
                }
                f = ed_cast(eye, to, 0x4006u, &ob);
                if (f < 0.0f || f >= 0.999f || (ed_ptr(ob) && MEM32(ob) == 0x317008u))
                    f = 1.0f;                   /* nothing, or a soldier: open */
                if (i < EC_NH)
                    s_ec_h[i] = f * len;
                else
                    s_ec_u[i - EC_NH] = f * len * (i == EC_NH ? 1.0f : 0.7660f);   /* height of the hit */
            }
            {
                float hc = 0.0f, mean = 0.0f, ce = 0.0f;
                for (j = 0; j < EC_NH; j++) {
                    hc += 1.0f - s_ec_h[j] / EC_LH;     /* closeness of the walls: 1 touching, 0 nothing within 40 m */
                    mean += s_ec_h[j];
                }
                hc /= (float)EC_NH;
                mean /= (float)EC_NH;
                for (j = 0; j < EC_NU; j++) {
                    float c = 1.0f - s_ec_u[j] / 12.0f; /* a ceiling within 12 m counts; 3 m = 0.75 */
                    ce += (c < 0.0f ? 0.0f : c) * (j == 0 ? 2.0f : 1.0f);
                }
                ce /= 6.0f;
                rm = 1.25f * (0.6f * ce + 0.4f * hc) - 0.1f;
                rm = rm < 0.0f ? 0.0f : rm > 1.0f ? 1.0f : rm;
                size = mean < 3.0f ? 3.0f : mean;
                rt = 0.3f + 0.045f * size;
                rt = rt > 2.0f ? 2.0f : rt;
                if (s_ec_log < 0) {
                    const char *e = getenv("RECOMP_ECHO_LOG");
                    s_ec_log = e && *e == '1';
                }
                if (s_ec_log && s_ec_i == 0) {
                    static unsigned lc;
                    if ((lc++ % 20u) == 0)
                        fprintf(stderr, "[ECHO] room %.2f (ceiling %.2f walls %.2f) size %.1f m rt60 %.2f s\n", (double)rm, (double)ce, (double)hc, (double)size, (double)rt);
                }
            }
        }
    }
    k = dt / 0.45f;                             /* follow the place over about half a second */
    k = k > 1.0f ? 1.0f : k;
    s_ec_room += (rm - s_ec_room) * k;
    s_ec_size += (size - s_ec_size) * k;
    s_ec_rt   += (rt - s_ec_rt) * k;
    snow_cover = s_ec_u[0] > 0 && s_ec_u[0] < EC_LU * 0.99f;
    if (apu_echo_get() <= 0) return;
    apu_echo_room(s_ec_room, s_ec_size, s_ec_rt);
}
