/* planes.c -- SKY PLANES (2026-12-11). Fighters that cross the sky, a high formation of slow bombers or transports, flak bursts, anti-aircraft
 * tracers climbing from the ground, a burning plane that goes down, and their sounds. All of it is scenery: nothing here touches the game's own
 * objects, nothing can be hit, nothing hits the player.
 *
 * The picture side is a list of small textured quads built here every frame (the GPU stage is in nv2a_gpu.c, planes_draw: it draws them over the
 * sky pixels only, in the same early slot as the sky pass, so smoke and fire still draw over them and buildings hide them). Everything is kept as
 * a position in metres RELATIVE TO THE EYE (the planes are far enough away that the player's own walking changes nothing) and projected with the
 * camera the GPU side passes in. A plane is two textured cards crossed in space (the top view and the side view of the same plane, true
 * perspective, so a plane that banks or climbs shows more of one and then the other); a plane with only one picture is a card that faces the camera.
 *
 * The sound side uses the plane voice bank of the XAudio2 backend (xa2_pl_*): its own voices, not the game's APU, so the Echo setting never
 * touches them and the pain / whiz sounds never run out of voices because of them. The fighter passes are real recordings with their own swell and
 * Doppler: the clip starts when the plane spawns and the plane is at its closest at the clip's measured peak time, so eye and ear agree. A boom is
 * delayed by distance / 343 m/s after its flash. Nothing runs while the game clock stands still (pause menu) and every plane voice is stopped
 * when no world is being drawn.
 *
 * Settings: g_gpu_planes (nv2a_gpu.c) 0 Off, 1 Few, 2 Normal, 3 Many; g_planes_vol 0..150 (percent). RECOMP_PLANES_LOG=1 logs, RECOMP_PLANES_TEST=1
 * sends a plane across the view every few seconds. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include "plane_tab.h"

extern volatile int g_gpu_planes;
extern int  recomp_menu_up(void);
extern int  game_clock_paused(void);
extern int  xa2_pl_play(const int16_t *mono32k, int frames, float vol, float pan, float pitch, int loop);
extern void xa2_pl_set(int handle, float vol, float pan, float pitch);
extern void xa2_pl_filter(int handle, float hz);
extern int  xa2_pl_busy(int handle);
extern void xa2_pl_stop(int handle);
extern void xa2_pl_stop_all(void);
extern void xa2_pl_mute(int on);

typedef struct { float x, y, z, u, v, r, g, b, a, e, bl; } PlVert;   /* the same layout as nv2a_gpu.c: ndc position, view depth (ground shadows), uv, tint (rgb gain, alpha), emissive (no night darkening), belly (pale underside) */

volatile int g_planes_vol = 80;
volatile int g_planes_nback;       /* vertices at the start of the plane list that belong behind the clouds (the GPU stage draws them first) */
float g_pl_dp_a = 1.0f, g_pl_dp_b = -0.1f;   /* the camera's depth mapping d = a + b / metres (the GPU stage sets it): the ground shadows need it */

/* ---- the explosion flip-books (mods\recomp\planes\fx.bin: 3x2 clips of 8x8 cells of 128 px; planes_fxmeta.json) ---- */
typedef struct { int frames; float spf; int peak; } FxClip;
static const FxClip k_fx[6] = {
    { 54, 0.05005f, 8 }, { 45, 0.03337f, 11 }, { 45, 0.03337f, 10 }, { 55, 0.03337f, 20 }, { 54, 0.05005f, 9 }, { 54, 0.05005f, 9 },
};

/* ---- sounds (mods\recomp\sounds\planes: mono 32 kHz WAVs + catalog.txt) ---- */
enum { SR_FLYBY, SR_ENGINE, SR_SIREN, SR_BOOM, SR_AA, SR_FALL, SR_FLAK, SR_MG, SR_WHIZ, SR_BLAST, SR_SCREAM, SR_JET, SR_HIT, SR_RAID, SR_RAIDCITY, SR_WAR, SR_N };
#define SND_MAX 128
typedef struct { char name[24]; int role; float dur, pk; int loop; int16_t *pcm; int frames, tried; } SndClip;
static SndClip s_snd[SND_MAX];
static int     s_nsnd, s_snd_scanned;
static int     s_byrole[SR_N][SND_MAX], s_nrole[SR_N];

static const char *pl_dir(void)
{
    static char d[MAX_PATH];
    const char *m = getenv("RECOMP_MODS_DIR");
    snprintf(d, sizeof d, "%s\\recomp\\sounds\\planes", m && m[0] ? m : "mods");
    return d;
}

static void snd_scan(void)
{
    char path[MAX_PATH * 2], line[200];
    FILE *f;
    s_snd_scanned = 1;
    snprintf(path, sizeof path, "%s\\catalog.txt", pl_dir());
    f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[PLANES] no %s: the planes are silent\n", path);
        return;
    }
    while (fgets(line, sizeof line, f) && s_nsnd < SND_MAX) {
        char nm[40], rl[16];
        float dur, pk;
        int lp, r;
        if (line[0] == '#' || sscanf(line, "%39s %15s %f %f %d", nm, rl, &dur, &pk, &lp) != 5)
            continue;
        r = !strcmp(rl, "flyby") ? SR_FLYBY : !strcmp(rl, "engine") ? SR_ENGINE : !strcmp(rl, "siren") ? SR_SIREN :
            !strcmp(rl, "boom") ? SR_BOOM : !strcmp(rl, "aa") ? SR_AA : !strcmp(rl, "fall") ? SR_FALL :
            !strcmp(rl, "flak") ? SR_FLAK : !strcmp(rl, "mg") ? SR_MG : !strcmp(rl, "whiz") ? SR_WHIZ : !strcmp(rl, "blast") ? SR_BLAST : !strcmp(rl, "scream") ? SR_SCREAM : !strcmp(rl, "jet") ? SR_JET : !strcmp(rl, "hit") ? SR_HIT : !strcmp(rl, "raid") ? SR_RAID : !strcmp(rl, "raidcity") ? SR_RAIDCITY : -1;
        if (r < 0)
            continue;
        snprintf(s_snd[s_nsnd].name, sizeof s_snd[s_nsnd].name, "%s", nm);
        s_snd[s_nsnd].role = r; s_snd[s_nsnd].dur = dur; s_snd[s_nsnd].pk = pk; s_snd[s_nsnd].loop = lp;
        if (r==SR_FLAK) s_snd[s_nsnd].dur=30.0f;
        s_byrole[r][s_nrole[r]++] = s_nsnd;
        s_nsnd++;
    }
    fclose(f);
    for(int i=1;i<=4 && s_nsnd<SND_MAX;i++){
        SndClip *c=&s_snd[s_nsnd];
        snprintf(c->name,sizeof c->name,"war_%02d.wav",i);
        c->role=SR_WAR; c->dur=30;
        s_byrole[SR_WAR][s_nrole[SR_WAR]++]=s_nsnd++;
    }
    fprintf(stderr, "[PLANES] sounds: %d catalogued (%d flyby, %d engine, %d siren, %d boom, %d aa, %d fall)\n", s_nsnd, s_nrole[0], s_nrole[1], s_nrole[2], s_nrole[3], s_nrole[4], s_nrole[5]);
}

static unsigned rd16(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }
static unsigned rd32(const unsigned char *p) { return rd16(p) | (rd16(p + 2) << 16); }

/* a clip is read the first time it is wanted (25 MB of sound is not paid for at start-up) */
static SndClip *snd_get(int i)
{
    SndClip *c;
    char path[MAX_PATH * 2];
    FILE *f;
    unsigned char *b;
    long sz, pos;
    if (i < 0 || i >= s_nsnd) return NULL;
    c = &s_snd[i];
    if (c->pcm) return c;
    if (c->tried) return NULL;
    c->tried = 1;
    if (c->role==SR_FLAK || c->role==SR_WAR) snprintf(path,sizeof path,"%s\\raid_trial\\%s",pl_dir(),c->name);
    else snprintf(path, sizeof path, "%s\\%s", pl_dir(), c->name);
    f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz < 64 || sz > 64L * 1024 * 1024 || !(b = (unsigned char *)malloc((size_t)sz))) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(b); return NULL; }
    fclose(f);
    if (memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) { free(b); return NULL; }
    for (pos = 12; pos + 8 <= sz;) {
        size_t len = rd32(b + pos + 4), body = (size_t)pos + 8;
        if (len > (size_t)sz - body) len = (size_t)sz - body;
        if (!memcmp(b + pos, "data", 4)) {
            c->pcm = (int16_t *)malloc(len & ~(size_t)1);
            if (c->pcm) { memcpy(c->pcm, b + body, len & ~(size_t)1); c->frames = (int)(len / 2); }
            break;
        }
        pos = (long)(body + len + (len & 1u));
    }
    free(b);
    return c->pcm ? c : NULL;
}

/* ---- small helpers ---- */
static float frand(float a, float b) { return a + (b - a) * ((float)rand() / (float)RAND_MAX); }
static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static float sstep(float a, float b, float x) { float t = clampf((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }
static void  v3norm(float *v) { float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); if (l > 1e-6f) { v[0] /= l; v[1] /= l; v[2] /= l; } }
static float v3dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void  v3cross(const float *a, const float *b, float *o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
static float v3len(const float *a) { return sqrtf(v3dot(a, a)); }

static int s_log = -1, s_test = -1;

/* ---- the level profile ---- */
typedef struct {
    const char *name;
    int sprites;                       /* 0: sound, flak and tracers only (St Nazaire's rainy night) */
    int fighters[6], nf;               /* plane types of the passing fighters */
    int cruisers[4], nc;               /* plane types of the high slow formations */
} Profile;
enum { T_BF109, T_HE111, T_JU87, T_JU52, T_P40RU, T_SPITRU, T_P47, T_C47, T_P40US, T_SPITRAF, T_ME262 };
static const Profile k_prof[] = {
    { "default",  1, { T_BF109, T_P47, T_SPITRAF, T_JU87, T_ME262 }, 5, { T_C47, T_HE111 }, 2 },
    { "stnazaire", 1, { T_BF109, T_JU87, T_BF109 }, 3, { T_HE111, T_JU52 }, 2 },   /* a night raid: the planes are dark shapes, the flak and tracers carry it */
    { "africa",   1, { T_BF109, T_JU87, T_P40US, T_SPITRAF }, 4, { T_JU52, T_HE111, T_C47 }, 3 },
    { "russia",   1, { T_P40RU, T_SPITRU, T_BF109, T_JU87, T_ME262 }, 5, { T_HE111, T_JU52 }, 2 },
    { "bulge",    1, { T_P47, T_BF109, T_SPITRAF, T_ME262 }, 4, { T_C47, T_C47, T_JU52 }, 3 },
};
static const Profile *s_prof = &k_prof[0];
/* sides: the German types (BF109, HE111, JU87, JU52) are the Axis, everything else the Allies. A dogfight pairs one of each; the Allied fighter of the level comes from its own pool (the night raid's list is all German) */
static int is_axis(int t) { return t == T_ME262 || t == T_BF109 || t == T_HE111 || t == T_JU87 || t == T_JU52; }
static int ally_fighter(void)
{
    static const int pool[5][2] = { { T_P47, T_SPITRAF }, { T_SPITRAF, T_P47 }, { T_P40US, T_SPITRAF }, { T_P40RU, T_SPITRU }, { T_P47, T_SPITRAF } };
    int i = (int)(s_prof - k_prof);
    if (i < 0 || i > 4) i = 0;
    return pool[i][rand() & 1];
}
static volatile int s_reset, s_mp, s_night, s_raidcity;       /* s_night: a night level (searchlights) */

volatile int g_trial_port_lighting;
/* Four takes per layer, overlapping by three seconds. Audio buffers live as
   long as XAudio voices can reference them, including across level changes. */
static int16_t *winter_pcm[12];
static int16_t *breaths[12];
static int breath_len[12],breath_voice;
extern volatile float snow_hush;
static int shiverCount;
int winter_has_shiver(void){return shiverCount>0;}
extern int xa2_breath_play(const int16_t*,int,float,int);
static int16_t sprintLoop[4*19200];
static int sprintFrames;
static int16_t *runLoop[4];
static int runFrames[4],runCount;
/* Resampled offline at 32 kHz mono, with no time cuts. */
static int16_t *winter_clip(const char *root,const char *group,int take,int frames){
    char path[MAX_PATH*2];
    snprintf(path,sizeof path,"%s\\recomp\\sounds\\snow_trial\\snow8_%s%d.pcm",root&&*root?root:"mods",group,take);
    FILE *f=fopen(path,"rb");
    if(!f)return NULL;
    int16_t *p=malloc(frames*sizeof *p);
    if(p && fread(p,sizeof *p,frames,f)!=(size_t)frames){free(p);p=NULL;}
    fclose(f);
    return p;
}
void winter_breathe(int mode,float volume,int cycle){
    static unsigned take[4];
    static int playing=-1,waiting;
    static const float gain[12]={3.4f,3.3f,3.1f,3.8f,1,1,1,1,12,10.5f,11.2f,15};
    int busy=breath_voice && xa2_pl_busy(breath_voice);
    if(playing==3 && busy && mode>=0 && mode!=1)return;
    if(mode==2 || mode<0 || volume<.015f){
        if(busy)xa2_pl_stop(breath_voice);
        playing=-1;breath_voice=waiting=0;return;
    }
    if(mode!=playing){
        if(busy)xa2_pl_stop(breath_voice);
        playing=mode;waiting=1;busy=0;
    }
    if(mode==1 && (runCount || sprintFrames)){
        if(!busy){
            if(runCount){
                int n=take[1]%runCount;
                breath_voice=xa2_breath_play(runLoop[n],runFrames[n],volume,1);
                if(breath_voice)take[1]++;
            }else breath_voice=xa2_breath_play(sprintLoop,sprintFrames,volume,1);
        }
        else xa2_pl_set(breath_voice,volume,0,1);
        return;
    }
    if(cycle && mode==0)waiting=1;
    if(!waiting || busy || (mode==3 && !shiverCount))return;
    int i=mode==3?8+take[3]%shiverCount:take[0]&3;
    breath_voice=xa2_breath_play(breaths[i],breath_len[i],volume*gain[i],0);
    if(breath_voice){waiting=0;take[mode]++;}
}
static void winter_load(void) {
    const char *root=getenv("RECOMP_MODS_DIR");
    if(!shiverCount)for(int i=1;i<=4;i++){
        int16_t *p=winter_clip(root,"chill",i,256000);
        if(p){breaths[8+shiverCount]=p;breath_len[8+shiverCount++]=256000;}
    }
    if(!runCount)for(int i=1;i<=4;i++){
        char path[MAX_PATH*2];
        snprintf(path,sizeof path,"%s\\recomp\\sounds\\snow_trial\\snow11_run%d.pcm",root&&*root?root:"mods",i);
        FILE *f=fopen(path,"rb");
        if(!f)continue;
        if(!fseek(f,0,SEEK_END)){
            long bytes=ftell(f);
            if(bytes>=64000 && bytes<=32000*2*60 && !(bytes&1)){
                rewind(f);
                int16_t *pcm=malloc(bytes);
                if(pcm && fread(pcm,1,bytes,f)==(size_t)bytes){
                    runLoop[runCount]=pcm;
                    runFrames[runCount++]=bytes/2;
                }else free(pcm);
            }
        }
        fclose(f);
    }
    for(int i=0;i<(runCount?4:8);i++) if(!breaths[i]){
        char path[MAX_PATH*2];
        snprintf(path,sizeof path,"%s\\recomp\\sounds\\snow_trial\\%s%d.pcm",root&&*root?root:"mods",i>=4&&i<8?"short":"breath",i);
        FILE *f=fopen(path,"rb");
        if(!f) continue;
        int16_t *p=malloc(192000);
        if(p) { breath_len[i]=(int)fread(p,2,96000,f); breaths[i]=p; }
        fclose(f);
    }
    if(!runCount && !sprintFrames){
        static const float level[4]={1.7f,1.25f,1.f,1.45f};
        for(int i=4;i<8;i++)if(breaths[i]){
            int count=breath_len[i]<19200?breath_len[i]:19200;
            for(int j=0;j<count;j++){
                float env=fminf(1,fminf(j,count-1-j)/240.f);
                sprintLoop[sprintFrames++]=(int16_t)(breaths[i][j]*env*level[i-4]);
            }
        }
    }
    for(int i=0;i<12;i++) if(!winter_pcm[i]){
        char path[MAX_PATH*2];
        snprintf(path,sizeof path,"%s\\recomp\\sounds\\snow_trial\\wind%d.pcm",root&&*root?root:"mods",i);
        FILE *f=fopen(path,"rb");
        if(!f) continue;
        int16_t *p=malloc(1920000);
        if(p && fread(p,1,1920000,f)==1920000) winter_pcm[i]=p;
        else free(p);
        fclose(f);
    }
}
void winter_mix(float dt,float open,float power,float gust) {
    static float clock;
    static int h[12];
    clock+=dt;
    if(clock>=108) clock-=108;
    float gain[3]={.54f*(1-open),.53f*open*gust*power,.86f*open};
    for(int i=0;i<12;i++){
        float age=clock-27*(i%4);
        if(age<0) age+=108;
        float vol=power*gain[i/4]*fminf(1,fminf(age,30-age)/3);
        if(vol<=.0001f || !winter_pcm[i]){
            if(h[i]) xa2_pl_stop(h[i]);
            h[i]=0; continue;
        }
        int offset=(int)(age*32000);
        if(!xa2_pl_busy(h[i]) && offset<960000)
            h[i]=xa2_pl_play(winter_pcm[i]+offset,960000-offset,vol,0,1,0);
        else if(h[i]) xa2_pl_set(h[i],vol,0,1);
    }
}
void game_planes_level(const char *lowpath)
{
    {extern void winter_reset_marks(void);winter_reset_marks();}
    g_trial_port_lighting = lowpath && strstr(lowpath,"\\1_4\\") != NULL;
    const Profile *p = &k_prof[0];
    if (lowpath) {
        if (strstr(lowpath, "\\1_11\\") || strstr(lowpath, "\\1_15\\")) p = &k_prof[3];
        else if (strstr(lowpath, "\\1_21\\") || strstr(lowpath, "\\1_22\\") || strstr(lowpath, "\\1_24\\")) p = &k_prof[4];
        else if (strstr(lowpath, "\\1_8\\") || strstr(lowpath, "\\1_9\\")) p = &k_prof[2];
        else if (strstr(lowpath, "\\1_1\\") || strstr(lowpath, "\\1_2\\") || strstr(lowpath, "\\1_4\\") || strstr(lowpath, "\\1_5\\")) p = &k_prof[1];   /* St. Nazaire: rain and night, so sound, flak and tracers only */
    }
    { extern volatile int snow_map; snow_map = p == &k_prof[3] || p == &k_prof[4]; }
    if(p==&k_prof[3] || p==&k_prof[4]) winter_load();
    s_prof = p;
    /* the night levels: Operation Chariot 1_1, Raid on St. Nazaire 1_2, Lights Out in the Port City 1_4, Road to Stalingrad 1_11, Farmhouse Liberation 1_22 (1_5 is dawn) */
    s_night = lowpath && (strstr(lowpath, "\\1_1\\") || strstr(lowpath, "\\1_2\\") || strstr(lowpath, "\\1_4\\") || strstr(lowpath, "\\1_11\\") || strstr(lowpath, "\\1_22\\"));
    s_mp = lowpath && strstr(lowpath, "\\2_");
    s_raidcity = p == &k_prof[1]; /* St Nazaire port. Farmhouse uses the open-country bank. */
    xa2_pl_stop_all();
    s_reset = 1;                       /* the render thread clears the previous level's sky at its next build */
}

/* ---- the simulation ---- */
typedef struct {
    int on, type, kind;                /* kind 0 fighter pass, 1 cruiser, 2 burning plane going down */
    int ghost;                         /* a sound without a picture (the profile has no sprites) */
    int hz;                            /* 1: a very far plane on the horizon band (counted apart, never a gun target) */
    float turn;                        /* hz planes: radians per second the heading curves by */
    float p[3], v[3];                  /* metres from the eye, metres per second */
    float age, life, bank, bank_t, scale, alpha_in;
    int snd;                           /* plane voice handle */
    float vol, dist0;
    float smoke_t;
    float crash_t;                     /* kind 2: the age at which it hits the ground */
    float lit, litg, flak_t;           /* held in a searchlight beam: 0..1 (goal / smoothed), time to the next flak burst round it */
    float cone_t, cone_max;            /* seconds held in the beams, and how long until a flak shell kills it */
    int dfn;                           /* a close dogfight (near the player): tighter leash, lower altitudes */
    int gunned;                        /* a gun was started on it when it was first coned */
    int df, mate;                      /* dogfight: 1 chaser, 2 target; the other plane's slot + 1 */
    float wt, wd, ft, burst, hits;     /* dogfight: weave timer, weave direction, fire timer, rounds left in the burst, rounds that found the target */
    float dfl;                         /* dogfight: lifetime left; at its end the pair flies off */
    int sdive;                         /* a Stuka in its dive: steep, then pulls up */
    int hiw;                           /* a fighter of the high-war raid: its fight is up in the sky (2-5 km away, 1-4 km high) */
    int limp, dfb;                     /* a damaged plane trailing smoke; a bomber that is the target of a chase (flies straight and fires back) */
    float sd_t, wv_a, wv_p;            /* dive: the age at which it pulls up; an escort's weave: sideways speed amplitude and phase */
    int raid, lamp, cargo, under;
    float replyAt, dropAt, wind[2], escortAngle, escortRadius;
    int strike; float wp[3];             /* the air strike's low plane: its place from the eye as it was when it started */
} Plane;
typedef struct {
    int on, clip, kind;                /* kind 0 explosion / flame, 1 smoke puff (a late frame, fades) */
    float p[3], v[3];
    float age, life, rad0, rad1, rate, alpha;
    int start;
} Fx;
typedef struct { int on, kind; float p[3], v[3], age, life, len, wid, grav, fx_t; } Trc;   /* kind: 0 orange, 1 green, 2 white-yellow, 3 red; wid: line width factor (0 = 1) */
typedef struct { int on; double at; int clip; float vol; float dir[3]; } Snd;
typedef struct { int on, behind; float p[3], rad, k, age, life; } Glow;                 /* the orange light an explosion throws on the sky and the clouds round it */
typedef struct { int on, tp, kind, pat, shots, eng; float g[3], tpos[3], tvel[3], t, dur, next, spd, len, wid, gap; } Gun;   /* an anti-aircraft gun that follows a plane, one tracer after another */
/* a searchlight: a ground lamp throwing a long pale beam that sweeps the night sky and now and then follows a plane */
typedef struct { int on, tp; float g[3], az, el, taz, tel, az0, el0, saz, a1, a2, w1, w2, p1, p2, age, life, track_t, next_pick, len, w0, wk, gain, wait; int farsite, master, remote, blackout; float hitAt, power; } Slt;     /* master: the radar-guided blue lamp that catches a plane first; wait: a lamp that joins it a moment later */
#define BASE_LIGHTS 24
#define MAXSL 32
static Slt s_sl[MAXSL];
/* a lasting light on the sky: a parachute flare (kind 0, drifts down, flickers) or the glow of a fire behind the horizon (kind 1, slow flicker) */
typedef struct { int on, kind; float p[3], v[3], rad, k, age, life, ph, trail_t; int var, doom, crate; float tint[3]; } Pg;     /* kind 2: a parachute (var picture, doom = burning / torn canopy falling fast with screams, crate = a supply drop) */
#define MAXPG 40
static Pg s_pg[MAXPG];
#define MAXGL 90
#define MAXGUN 6
#define MAXP 150
#define MAXFX 220
#define MAXTR 260
#define MAXSND 48
static Glow  s_gl[MAXGL];
static Gun   s_gun[MAXGUN];
#define PL_CAP 8100                    /* vertices a list may hold (nv2a_gpu.c PLG_MAXV is 8190); every emit stops with a margin */
static float s_m = 1.0f;               /* how much goes on: Few 2, Normal 5, Many 10 (times what the first version showed at Normal) */
static Plane s_p[MAXP];
static Fx    s_fx[MAXFX];
static Trc   s_tr[MAXTR];
static Snd   s_ev[MAXSND];
static double s_t;                     /* simulation seconds (stands still when paused) */
static struct { double fly, cruise, aa, boom, flak, fall, test, gun; } s_next;
static int   s_started;
static LARGE_INTEGER s_q0;
static double s_last_build_real;       /* real seconds of the last build call */
static int   s_muted;


static double real_now(void)
{
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    return (double)q.QuadPart / (double)f.QuadPart;
}

static Plane *p_alloc(void) { int i; for (i = 0; i < MAXP; i++) if (!s_p[i].on) { memset(&s_p[i], 0, sizeof s_p[i]); return &s_p[i]; } return NULL; }
static Fx    *fx_alloc(void) { int i; for (i = 0; i < MAXFX; i++) if (!s_fx[i].on) { memset(&s_fx[i], 0, sizeof s_fx[i]); return &s_fx[i]; } return NULL; }
static Trc   *tr_alloc(void) { int i; for (i = 0; i < MAXTR; i++) if (!s_tr[i].on) { memset(&s_tr[i], 0, sizeof s_tr[i]); return &s_tr[i]; } return NULL; }

static void sched_snd(double delay, int clip, float vol, const float *pos)
{
    if(clip<0 || clip>=s_nsnd) return;
    int i;
    for (i = 0; i < MAXSND; i++)
        if (!s_ev[i].on) {
            float l = v3len(pos);
            s_ev[i].on = 1; s_ev[i].at = s_t + delay; s_ev[i].clip = clip; s_ev[i].vol = vol;
            s_ev[i].dir[0] = pos[0] / (l > 1e-3f ? l : 1.0f); s_ev[i].dir[1] = pos[1] / (l > 1e-3f ? l : 1.0f); s_ev[i].dir[2] = pos[2] / (l > 1e-3f ? l : 1.0f);
            return;
        }
}

static int pick_clip(int role) { return s_nrole[role] ? s_byrole[role][rand() % s_nrole[role]] : -1; }

/* a pan from a world direction, with the camera of this frame (set by build) */
static float s_R[3][3];
static void tov(const float *d, float *v)
{
    v[0] = d[0] * s_R[0][0] + d[1] * s_R[1][0] + d[2] * s_R[2][0];
    v[1] = d[0] * s_R[0][1] + d[1] * s_R[1][1] + d[2] * s_R[2][1];
    v[2] = d[0] * s_R[0][2] + d[1] * s_R[1][2] + d[2] * s_R[2][2];
}
static float pan_of(const float *dir)
{
    float v[3], l;
    tov(dir, v);
    l = sqrtf(v[0] * v[0] + v[2] * v[2]);
    return l > 1e-4f ? clampf(v[0] / l * 0.95f, -1.0f, 1.0f) : 0.0f;
}

static float master(void) { return clampf((float)g_planes_vol*.01f,0,1.5f)*(g_gpu_planes==1?.39f:.8f)*(1-snow_hush); }

/* ---- OCCLUSION: walls, roofs and the inside of buildings between the player and a sound in the sky. The game thread (echo.c, game_planes_probe) casts the
 * game's own physics rays round the player's head and keeps how blocked each direction is: 8 sectors round the horizon at two heights (20 and 55 degrees up)
 * and one straight up (0 open .. 1 shut). A plane voice looks its direction up here: blocked = quieter and duller (a low-pass), open = untouched. Only the
 * sounds of this feature go through it; the game's own sounds are not touched. ---- */
volatile float g_pl_occ[17];
volatile int   g_pl_occ_on;
static float occ_of(const float *d)
{
    float t[17], el, s, fr, b0, b1, z, v, ind = 0.0f;
    int i, i0, i1;
    if (!g_pl_occ_on) return 0.0f;
    for (i = 0; i < 17; i++) t[i] = g_pl_occ[i];
    el = asinf(clampf(d[2], -1.0f, 1.0f)) * 57.29578f;
    s = atan2f(d[1], d[0]) * (4.0f / 3.14159265f);
    if (s < 0.0f) s += 8.0f;
    i0 = (int)s & 7; fr = s - floorf(s); i1 = (i0 + 1) & 7;
    b0 = t[i0] + (t[i1] - t[i0]) * fr;
    b1 = t[8 + i0] + (t[8 + i1] - t[8 + i0]) * fr;
    z = t[16];
    v = el <= 20.0f ? b0 : el < 55.0f ? b0 + (b1 - b0) * ((el - 20.0f) / 35.0f) : b1 + (z - b1) * clampf((el - 55.0f) / 35.0f, 0.0f, 1.0f);
    for (i = 0; i < 8; i++) ind += t[8 + i];
    ind = 0.5f * z + 0.5f * (ind * 0.125f);            /* a roof over the head: inside, whatever the direction */
    ind = clampf((ind - 0.25f) * 1.35f, 0.0f, 1.0f);
    return clampf(v > ind * 0.85f ? v : ind * 0.85f, 0.0f, 1.0f);
}

/* volume, pan and the low-pass of a plane voice from its world direction */
static void voice_set(int h, float vol, const float *dir, float pitch)
{
    float o = occ_of(dir);
    xa2_pl_set(h, vol * (1.0f - 0.78f * o), pan_of(dir), pitch);
    xa2_pl_filter(h, (g_gpu_planes==1?2050.f:5300.f) * powf(0.085f, o));
}

/* the one-shots in the air (booms, guns): their direction is fixed, so only the player's place changes what he hears */
typedef struct { int h; float dir[3], vol; } Os;
static Os s_os[16];

static int play_clip(int clip, float vol, const float *dir, float pitch, int loop)
{
    SndClip *c = snd_get(clip);
    int h, i;
    if (!c) return 0;
    h = xa2_pl_play(c->pcm, c->frames, vol * master(), dir ? pan_of(dir) : 0.0f, pitch, loop);
    if (h && dir && !loop) {
        for (i = 0; i < 16; i++)
            if (!s_os[i].h || !xa2_pl_busy(s_os[i].h)) {
                s_os[i].h = h; s_os[i].vol = vol * master();
                s_os[i].dir[0] = dir[0]; s_os[i].dir[1] = dir[1]; s_os[i].dir[2] = dir[2];
                break;
            }
        voice_set(h, vol * master(), dir, pitch);
    }
    return h;
}

/* Each raid follows a world-space route. Existing flights keep their own clocks. */
enum { REST, WARNING, RISE, PEAK, EBB, TAIL };
enum { WARNED, SURPRISE, DISTANT, HIGHWAR };   /* HIGHWAR: the raid is right over the player but the whole battle (bombers, dogfights, flak) is far up in the sky; only now and then a plane passes close */
static int s_hiwar, s_force_far;                /* set around a spawn call while a high-war raid builds its sky */
typedef struct { int handle, role; float dir[3], gain, length; double start; } Alarm;
static struct {
    int phase, type, rare, lastClip;
    float age, span, bearing, sign, az, nearRate, farRate, duck, rareAt, returnAt;
    float rise, peak, ebb, strength, elapsed, engineAt;
    Alarm alarm[6];
    int layout, nearCount, farCount, warHandle, warIndex, sirenIndex[3];
    float farAz[2], range[2], flightAt[2], flashAt[2], transitAt, nearAt[2], nearAz[2], warGain, warAz;
    double warRetry, sirenRetry[3];
    float balloonAz;
    int motor;
    double retry;
    double flakFree;
    float motorGain;
    float raidRange, hiRate;
} wave;

/* If the bank is full, yield one expendable one-shot, never a flight or alarm. */
static int ambience_voice(const SndClip *c,float vol,float pan)
{
    int h=xa2_pl_play(c->pcm,c->frames,vol,pan,1,0);
    if(h) return h;
    int pick=-1;
    for(int i=0;i<16;i++)
        if(s_os[i].h && xa2_pl_busy(s_os[i].h) &&
           (pick<0 || s_os[i].vol<s_os[pick].vol)) pick=i;
    if(pick<0) return 0;
    xa2_pl_stop(s_os[pick].h);
    s_os[pick].h=0;
    return xa2_pl_play(c->pcm,c->frames,vol,pan,1,0);
}

static void alarm_start(int slot, float angle, float gain)
{
    int role = slot>=2 || !s_raidcity ? SR_RAID : SR_RAIDCITY;
    Alarm *a = &wave.alarm[slot];
    int clip = pick_clip(role);
    if (clip < 0 || s_mp || (a->handle && xa2_pl_busy(a->handle))) return;
    if (clip == wave.lastClip && s_nrole[role] > 1)
        for (int i=0; i<s_nrole[role]; ++i)
            if (s_byrole[role][i] != clip) { clip=s_byrole[role][i]; break; }
    SndClip *c = snd_get(clip);
    if (!c) return;
    a->dir[0]=cosf(angle); a->dir[1]=sinf(angle); a->dir[2]=0.05f;
    v3norm(a->dir);
    a->start=s_t; a->length=c->frames/32000.0f; a->gain=gain;
    a->role=role;
    a->handle=ambience_voice(c,master()*gain,pan_of(a->dir));
    wave.lastClip=clip;
}

static void alarm_mix(void)
{
    int active=wave.phase>=WARNING && wave.phase<=EBB;
    int remoteCount=active && wave.farCount==2?2:1;
    /* Two alternating voices per site allow the next alarm to enter over the tail. */
    for(int site=0;site<=remoteCount;site++){
        if(!site && (!active || !wave.nearCount || !s_raidcity)) continue;
        int slot=site*2+wave.sirenIndex[site];
        Alarm *cur=&wave.alarm[slot];
        if(cur->handle && xa2_pl_busy(cur->handle) &&
           s_t-cur->start<cur->length-(cur->role==SR_RAIDCITY?3.6f:2.8f)) continue;
        if(s_t<wave.sirenRetry[site]) continue;
        static float remote_angle;
        if(site) remote_angle=fmodf(remote_angle+2.4f,6.283185f);
        float az=site?remote_angle:wave.bearing+(slot?1.3f:-1.3f);
        alarm_start(slot^1,az,site?1.06f:1.13f);
        if(wave.alarm[slot^1].handle) wave.sirenIndex[site]^=1;
        wave.sirenRetry[site]=s_t+.25;
    }
    wave.duck=1.0f;
    for(int i=0;i<6;i++) {
        Alarm *a=&wave.alarm[i];
        if (!a->handle) continue;
        float t=(float)(s_t-a->start);
        if (!xa2_pl_busy(a->handle)) { a->handle=0; continue; }
        /* Leave the source's natural fade intact, gently lift the quiet tail. */
        float env=1+(a->role==SR_RAIDCITY?1.35f:.65f)*sstep(.49f,.90f,t/a->length);
        if(i<2) env*=active && wave.nearCount?(s_raidcity?1.22f:.9f):remoteCount?.38f:.58f;
        else if(remoteCount==2) env*=.8f;
        float o=occ_of(a->dir);
        float gain=master();
        if(a->role==SR_RAIDCITY) gain/=fmaxf(.01f,1-snow_hush);
        xa2_pl_set(a->handle,gain*env*a->gain*(1-0.52f*o),pan_of(a->dir),1);
        xa2_pl_filter(a->handle,4300.0f-3400.0f*o);
        if(i<2) wave.duck=.86f;
    }
}

static void war_mix(float dt)
{
    int active=wave.farCount && wave.phase>=WARNING && wave.phase<=EBB;
    wave.warGain+=clampf((active?.48f:0)-wave.warGain,-dt*.15f,dt*.26f);
    if(wave.warHandle && !xa2_pl_busy(wave.warHandle)) wave.warHandle=0;
    if(active && !wave.warHandle && s_t>=wave.warRetry && s_nrole[SR_WAR]) {
        int n=s_nrole[SR_WAR], index=wave.warIndex%n;
        SndClip *c=snd_get(s_byrole[SR_WAR][index]);
        wave.warAz=wave.farAz[wave.warIndex%wave.farCount];
        if(c) wave.warHandle=ambience_voice(c,0,0);
        if(wave.warHandle || !c) ++wave.warIndex;
        wave.warRetry=s_t+.2;
    }
    if(wave.warHandle){
        float dir[3]={cosf(wave.warAz),sinf(wave.warAz),.04f};
        voice_set(wave.warHandle,master()*wave.warGain,dir,1);
        if(!active && wave.warGain<=0){xa2_pl_stop(wave.warHandle);wave.warHandle=0;}
    }
}

static void phase_begin(int phase, float span)
{
    wave.phase=phase; wave.age=0; wave.span=span;
    wave.returnAt=phase==REST ? frand(.16f,.42f)*span : -1;
    if (phase==REST || phase==TAIL) {
        wave.rareAt=span*frand(.24f,.78f);
        wave.rare=phase==TAIL ? rand()%5 : rand()%9;
    }
    if (s_log>0) fprintf(stderr,"[PLANES] phase=%d type=%d duration=%.1f bearing=%.2f\n",phase,wave.type,span,wave.az);
}

static void start_wave(void)
{
    int roll=rand()%100;
    /* Single local, single remote, mixed, double remote, double local. */
    wave.layout=roll<20?0:roll<43?1:roll<68?2:roll<85?3:4;
    if (rand()%100<35) wave.layout=5;       /* the high war: about a third of the raids */
    wave.nearCount=wave.layout==5?0:wave.layout==4?2:(wave.layout==0||wave.layout==2);
    wave.farCount=wave.layout==5?1:wave.layout==3?2:(wave.layout==1||wave.layout==2);
    wave.type=wave.layout==5?HIGHWAR:wave.nearCount?(rand()%100<30?SURPRISE:WARNED):DISTANT;
    wave.raidRange=frand(5500,9200);
    wave.sign=(rand()&1)?1.0f:-1.0f;
    wave.bearing=wave.az=atan2f(s_R[1][2],s_R[0][2])+wave.sign*frand(.55f,1.45f);
    wave.transitAt=frand(2,6);
    for(int j=0;j<2;j++){
        wave.farAz[j]=wave.bearing-wave.sign*(j?frand(1.9f,3.2f):wave.layout==2?1.35f:0);
        wave.nearAz[j]=wave.bearing-wave.sign*j*1.95f;
        wave.range[j]=j?frand(5500,9200):wave.raidRange;
        wave.flightAt[j]=frand(.5f,2)+j*4; wave.flashAt[j]=frand(2,4)+j*4;
        wave.nearAt[j]=frand(3,7)+j*6;
    }
    wave.rise=frand(20,40); wave.peak=frand(35,90); wave.ebb=frand(25,50);
    wave.strength=frand(.82f,1.06f);
    wave.elapsed=0;
    wave.engineAt=frand(5,10);
    if (wave.type==SURPRISE && !wave.farCount) { phase_begin(RISE,wave.rise); return; }
    phase_begin(WARNING,s_raidcity && !wave.farCount?8.5f:14.5f);


}

static void wave_step(float dt)
{
    wave.age+=dt;
    if (wave.age>=wave.span) {
        switch(wave.phase) {
        case REST: start_wave(); break;
        case WARNING: phase_begin(RISE,wave.rise); break;
        case RISE: phase_begin(PEAK,wave.peak); break;
        case PEAK: phase_begin(EBB,wave.ebb); break;
        case EBB: phase_begin(TAIL,frand(10,30)); break;
        default: phase_begin(REST,frand(25,65)); break;
        }
    }



    if (wave.phase>=WARNING && wave.phase<=EBB) {
        if (wave.phase!=WARNING) wave.elapsed+=dt;
        float u=wave.elapsed/(wave.rise+wave.peak+wave.ebb);
        wave.az=wave.bearing-wave.sign*(wave.type==DISTANT||wave.type==HIGHWAR?1.05f:3.14159f)*sstep(0,1,u);
        if (wave.engineAt>0 && (wave.phase==WARNING?wave.age:wave.elapsed)>=wave.engineAt) {
            float pos[3]={3900*cosf(wave.az),3900*sinf(wave.az),360};
            int clip=pick_clip(SR_FLYBY);
            if (clip>=0) sched_snd(0,clip,wave.type==DISTANT?.14f:.28f,pos);
            wave.engineAt=-1;
        }
    }
    float u=wave.age/wave.span;
    float level=wave.phase==RISE?sstep(0,1,u):wave.phase==PEAK?1:wave.phase==EBB?1-sstep(0,1,u):0;
    float activity=clampf(level*(wave.strength+.07f*sinf((float)s_t*.31f)+.04f*sinf((float)s_t*.76f)),0,1);
    wave.nearRate=wave.type==DISTANT||wave.type==HIGHWAR?0:activity;
    wave.hiRate=wave.type==HIGHWAR?activity:0;
    float lead=wave.phase==WARNING?sstep(0,1,u):wave.phase==RISE && wave.type!=SURPRISE?1-sstep(0,1,u):0;
    wave.farRate=.055f+.945f*activity+.16f*lead;
    if (wave.type==DISTANT) wave.farRate*=.65f;
    if (wave.type==HIGHWAR) wave.farRate*=.55f;      /* the horizon traffic stays, but the show is the sky above */
    alarm_mix();
    war_mix(dt);
    /* One low engine bed crosses the sky with the formation, independent of yaw. */
    float target=0;
    if (wave.phase==WARNING) target=.15f*sstep(.12f,1,u);
    if (wave.phase==RISE) target=(wave.type==SURPRISE?0:.15f)*(1-u)+.26f*u;
    if (wave.phase==PEAK) target=.26f-.14f*sstep(0,.55f,u);
    if (wave.phase==EBB) target=.12f*(1-sstep(0,1,u));
    if (wave.type==DISTANT) target*=.48f;
    if (wave.type==HIGHWAR) target*=.8f;
    wave.motorGain+=(target-wave.motorGain)*clampf(dt*.65f,0,1);
    if (wave.motor && !xa2_pl_busy(wave.motor)) wave.motor=0;
    if (!wave.motor && target>.01f && s_t>=wave.retry) {
        wave.retry=s_t+1;
        wave.motor=play_clip(pick_clip(SR_ENGINE),0,NULL,1,1);
    }
    if (wave.motor) {
        float dir[3]={cosf(wave.az),sinf(wave.az),.15f+.75f*(wave.nearRate>wave.hiRate?wave.nearRate:wave.hiRate)};
        v3norm(dir);
        voice_set(wave.motor,wave.motorGain*master()*wave.duck,dir,1);
        if (!target && wave.motorGain<.001f) { xa2_pl_stop(wave.motor); wave.motor=0; }
    }
}

/* Advance independent event clocks only while their layer is active. */
static int due(double *left,float dt,float rate,float lo,float hi)
{
    if (rate<=0) return 0;
    *left-=dt*rate;
    if (*left>0) return 0;
    *left=frand(lo,hi);
    return 1;
}


/* a direction in the world's flat plane, mostly in front of the camera (the planes would be missed behind the player), now and then anywhere for the sound */
static float view_az(float spread, float anywhere)
{
    float yaw = atan2f(s_R[1][2], s_R[0][2]);
    if (wave.phase!=REST && (wave.type==DISTANT || frand(0,1)>.35f*anywhere))
        return wave.az+frand(-.42f,.42f)*spread;
    if (frand(0.0f, 1.0f) < anywhere) return frand(0.0f, 6.2831853f);
    return yaw + frand(-spread, spread);
}

/* ---- spawning ---- */
static Fx *spawn_fx(int clip, const float *pos, float rad0, float rad1, float rate, float life, int start, int kind, float alpha, const float *vel)
{
    Fx *f = fx_alloc();
    if (!f) return NULL;
    f->on = 1; f->clip = clip; f->kind = kind; f->p[0] = pos[0]; f->p[1] = pos[1]; f->p[2] = pos[2];
    if (vel) { f->v[0] = vel[0]; f->v[1] = vel[1]; f->v[2] = vel[2]; }
    f->rad0 = rad0; f->rad1 = rad1; f->rate = rate; f->life = life; f->start = start; f->alpha = alpha;
    return f;
}

/* the orange light of an explosion on the sky and the clouds round it: a wide soft glow that blooms fast and fades slowly (delay: seconds before it starts) */
static void spawn_glow(const float *pos, float rad, float k, float life, float delay)
{
    int i;
    for (i = 0; i < MAXGL; i++)
        if (!s_gl[i].on) {
            Glow *g = &s_gl[i];
            g->on = 1; g->p[0] = pos[0]; g->p[1] = pos[1]; g->p[2] = pos[2]; g->rad = rad; g->k = k; g->life = life; g->age = -delay;
            g->behind=pos[0]*pos[0]+pos[1]*pos[1]>=5000.f*5000.f;
            return;
        }
}

/* a far explosion on the horizon: a fireball, a glow that lights the sky and the clouds, the boom a few seconds after the flash. Now and then two or three in a row (a battle). */
static void horizon_flash(float az, float range);
static void spawn_horizon_boom(void)
{
    if(wave.type==DISTANT || g_gpu_planes==1) {
        horizon_flash(wave.az,wave.raidRange>0?wave.raidRange:7400);
        return;
    }
    float d = frand(2600.0f, 5200.0f), az = view_az(1.5f, 0.2f), el = frand(0.0f, 0.07f);
    int k = 1 + (rand() % 3 == 0 ? 1 + rand() % 2 : 0), j, b = pick_clip(SR_BOOM);
    for (j = 0; j < k; j++) {
        float a2 = az + frand(-0.14f, 0.14f), d2 = d * frand(0.9f, 1.1f), q[3], rad = frand(110.0f, 190.0f), delay = (float)j * frand(0.3f, 1.3f);
        Fx *f;
        q[0] = d2 * cosf(a2); q[1] = d2 * sinf(a2); q[2] = d2 * sinf(el) + frand(0.0f, 50.0f);
        spawn_glow(q, frand(1000.0f, 1900.0f), frand(0.8f, 1.0f), frand(2.8f, 4.2f), delay);
        f = spawn_fx(4 + (rand() & 1), q, rad * 0.6f, rad, 0.8f, 3.0f, 0, 0, 1.0f, NULL);
        if (f) { f->age = -delay; f->life = k_fx[f->clip].frames * k_fx[f->clip].spf / f->rate; }
        if (b >= 0) sched_snd(d2 / 343.0f * 0.5f + delay, b, frand(0.3f, 0.6f), q);
    }
}

/* A short, coherent line crossing the horizon. The entire flight stays in the 5-10 km band. */
static void distant_flight(float az,float d)
{
    float x=cosf(az),y=sinf(az);
    int count=g_gpu_planes==1?2:g_gpu_planes==2?4:6;
    for(int i=0;i<count;i++){
        Plane *p=p_alloc();
        if(!p) break;
        float r=d+frand(-160,160), side=wave.sign*(1300+i*135);
        p->on=p->hz=p->raid=p->kind=1;
        p->type=T_HE111; p->life=36; p->scale=5.1f;
        p->p[0]=x*r-y*side; p->p[1]=y*r+x*side; p->p[2]=frand(750,940);
        p->v[0]=y*wave.sign*83; p->v[1]=-x*wave.sign*83;
        p->dist0=r;
    }
    if(s_night) {
        int need=g_gpu_planes==1?1:3;
        for(int i=BASE_LIGHTS;i<MAXSL;i++){
            Slt *s=&s_sl[i];
            if(s->on) continue;
            memset(s,0,sizeof *s);
            s->on=s->farsite=s->remote=1; s->life=37; s->len=3600; s->gain=1.24f; s->power=1;
            s->w0=5; s->wk=.04f;
            float along=(need-2)*850.f+frand(-120,120);
            s->g[0]=x*(d-520)-y*along; s->g[1]=y*(d-520)+x*along;
            s->az=s->az0=az+frand(-.6f,.6f); s->el=s->el0=.73f;
            s->w1=.21f; s->w2=.32f; s->a1=.45f; s->a2=.28f;
            if(!--need) break;
        }
    }
}

static void horizon_flash(float az, float range)
{
    int count=2+rand()%3;
    for(int i=0;i<count;i++){
        float a=az+frand(-.12f,.12f), d=range+frand(-250,250);
        float q[3]={cosf(a)*d,sinf(a)*d,frand(95,260)}, delay=i*.73f;
        spawn_glow(q,frand(760,1100),1.28f,3.2f,delay);
        q[2]+=335;
        spawn_glow(q,frand(1250,1800),.66f,5.8f,delay+.11f);
        q[2]-=335;
        Fx *f=spawn_fx(4+rand()%2,q,55,155,1,2.4f,0,0,.88f,NULL);
        if(f) f->age=-delay;
        q[2]=frand(620,1040);
        f=spawn_fx(1+rand()%3,q,24,60,1,.92f,0,0,.78f,NULL);
        if(f) f->age=-delay-.35f;
        if(!i){
            int clip=pick_clip(SR_BOOM);
            q[2]=125;
            if(clip>=0) sched_snd(d/343.0f,clip,1150/d,q);
        }
    }
}

static void spawn_gun(int forced, float ahead);

static void spawn_flyby(int ghost)
{
    Plane *p = p_alloc();
    float dc = frand(210.0f, 620.0f), az = view_az(1.3f, 0.12f), el = frand(0.10f, 0.50f), side = (rand() & 1) ? 1.0f : -1.0f;   /* close, and in front of the player most of the time */
    float c[3], f[3], speed = frand(115.0f, 175.0f);
    int ftype = s_prof->fighters[rand() % s_prof->nf];
    int clip = (ftype == T_JU87 && s_nrole[SR_SIREN] && rand() % 100 < 75) ? pick_clip(SR_SIREN) : (ftype == T_ME262 && s_nrole[SR_JET]) ? pick_clip(SR_JET) : pick_clip(SR_FLYBY);     /* a Stuka dives with its siren */
    float pk = 3.0f, dur = 9.0f;
    int sdive = 0;
    SndClip *sc;
    if (!p) return;
    if (clip >= 0) { pk = s_snd[clip].pk; dur = s_snd[clip].dur; }
    if (g_gpu_planes==1) {
        dc=frand(1650,2350); el=frand(.22f,.42f);
        clip=pick_clip(SR_FLYBY);
        if(clip>=0) {pk=s_snd[clip].pk;dur=s_snd[clip].dur;}
    }
    int over = g_gpu_planes>1 && rand()%100<35;
    if (over) {
        float yaw = (wave.phase>=RISE && wave.phase<=EBB && rand()%2 ? wave.bearing+3.14159f : atan2f(s_R[1][2], s_R[0][2])), fa = yaw + (rand() % 5 == 0 ? 3.14159265f : 0.0f) + frand(-0.4f, 0.4f), lat = frand(-25.0f, 25.0f), ahead = frand(0.0f, 50.0f);
        c[0] = cosf(yaw) * ahead - sinf(yaw) * lat; c[1] = sinf(yaw) * ahead + cosf(yaw) * lat; c[2] = frand(50.0f, 75.0f);
        dc = v3len(c); az = fa; el = atan2f(c[2], sqrtf(c[0] * c[0] + c[1] * c[1])); speed = frand(125.0f, 165.0f);
        f[0] = cosf(fa); f[1] = sinf(fa); f[2] = frand(-0.02f, 0.04f);
        (void)side;
    } else {
        c[0] = dc * cosf(el) * cosf(az); c[1] = dc * cosf(el) * sinf(az); c[2] = dc * sinf(el);
        f[0] = -sinf(az) * side; f[1] = cosf(az) * side; f[2] = frand(-0.10f, 0.12f);
    }
    if (g_gpu_planes>1 && ftype == T_JU87 && !over && !ghost && s_prof->sprites && rand() % 100 < 60) {      /* a Stuka dive: it comes down steeply with its siren and pulls out near the ground, a bomb bursting below */
        float hd = frand(320.0f, 720.0f), sd2 = (rand() & 1) ? 1.0f : -1.0f;
        c[0] = hd * cosf(az); c[1] = hd * sinf(az); c[2] = frand(260.0f, 420.0f); dc = v3len(c);
        f[0] = -sinf(az) * sd2 * 0.5f - cosf(az) * 0.35f; f[1] = cosf(az) * sd2 * 0.5f - sinf(az) * 0.35f; f[2] = -0.78f;
        speed = frand(135.0f, 160.0f);
        sdive = 1;
    }
    v3norm(f);
    if (ftype == T_ME262) speed *= 1.7f;                  /* a jet: much faster than the piston fighters */
    p->on = 1; p->kind = 0; p->ghost = ghost || !s_prof->sprites;
    p->type = ftype;
    p->scale = over ? 2.0f : 2.4f;
    if (k_pl_type[p->type].role == 2) p->scale = over ? 1.7f : 2.0f;
    p->v[0] = f[0] * speed; p->v[1] = f[1] * speed; p->v[2] = f[2] * speed;
    p->p[0] = c[0] - p->v[0] * pk; p->p[1] = c[1] - p->v[1] * pk; p->p[2] = c[2] - p->v[2] * pk;
    p->life = dur > 0.5f ? dur : 9.0f;
    p->bank = frand(-0.5f, 0.5f); p->bank_t = frand(0.0f, 6.28f);
    p->dist0 = dc; p->sdive = sdive;
    sc = clip >= 0 ? snd_get(clip) : NULL;
    if (sc) {
        float dir[3] = { c[0], c[1], c[2] };
        v3norm(dir);
        p->vol = clampf(1.2f - dc / 1700.0f, 0.38f, 1.0f) * 0.85f;
        p->snd = xa2_pl_play(sc->pcm, sc->frames, p->vol * master(), pan_of(dir), 1.0f, 0);
        if (p->snd) voice_set(p->snd, p->vol * master(), dir, 1.0f);
    }
    if (wave.nearRate>.2f && !p->ghost && !over && c[2] >= 90.0f && rand() % 100 < 45) spawn_gun((int)(p - s_p), pk);        /* a gun opens up on a fighter that passes close: a fast, near target the tracers visibly follow */
    if (s_log > 0) fprintf(stderr, "[PLANES] fighter pass: %s closest %.0f m az %.0f el %.0f clip %s peak %.1f s%s\n", k_pl_type[p->type].name, (double)dc, (double)(az * 57.3f), (double)(el * 57.3f), clip >= 0 ? s_snd[clip].name : "-", (double)pk, p->ghost ? " (sound only)" : "");
}





/* over = 0: a far formation up in the sky in front of the player; over = 1: a big formation high up that crosses right over his head (he looks up and sees many) */
/* Independent traffic continues during remote raids. */
static void transport_crossing(void)
{
    int high=g_gpu_planes>1 && rand()%100<48;
    float az=frand(0,6.2831853f), d=high?frand(10,290):frand(2800,5300);
    float side=rand()%2?1.f:-1.f;
    Plane *p=p_alloc();
    if(!p) return;
    p->on=p->kind=1; p->type=s_prof==&k_prof[1]?T_JU52:T_C47;
    p->scale=high?2.5f:4.3f; p->life=54; p->dist0=d;
    p->v[0]=-sinf(az)*side*85; p->v[1]=cosf(az)*side*85;
    p->p[0]=d*cosf(az)-27*p->v[0]; p->p[1]=d*sinf(az)-27*p->v[1];
    p->p[2]=high?frand(830,1420):frand(440,1550);
    if(high) p->snd=play_clip(pick_clip(SR_ENGINE),0,NULL,1,1);
}

static void local_flight(float az)
{
    float x=cosf(az),y=sinf(az),z=frand(560,960);
    int count=g_gpu_planes==2?2:3;
    for(int j=0;j<count;j++){
        Plane *p=p_alloc();
        if(!p) return;
        float offset=j==0?0:j==1?-165:165;
        p->on=p->kind=1; p->type=T_HE111; p->life=38;
        p->scale=2.2f; p->dist0=z;
        p->p[0]=x*(1750+130*j)-y*offset;
        p->p[1]=y*(1750+130*j)+x*offset; p->p[2]=z+25*j;
        p->v[0]=-x*100; p->v[1]=-y*100;
        if(!j) p->snd=play_clip(pick_clip(SR_ENGINE),0,NULL,1,1);
    }
}
static void spawn_cruisers(int over)
{
    int rr = rand() % 100, pat = !over ? 8 : rr < 20 ? 8 : rr < 50 ? 5 : rr < 75 ? 6 : 0;     /* far ones are lone planes; the ones overhead: a lone plane, a scattered stream, two pairs side by side, a squadron (wedge) */
    float dist = over ? frand(1400.0f, 2800.0f) : frand(2800.0f, 4800.0f), az = view_az(over ? 1.6f : 0.9f, over ? 0.4f : 0.08f);
    float el = over ? frand(0.85f, 1.45f) : frand(0.25f, 0.70f), side = (rand() & 1) ? 1.0f : -1.0f;
    if (pat == 8) {
        /* a lone plane: anywhere in the whole sky, literally: any direction round him, any height from just above the horizon to straight up (equal chance per
         * degree of height, so as many near the horizon as high up); the altitude is fixed (0.5-2.3 km) so the low ones are far away, small and behind the mountains */
        float sn;
        az = frand(0.0f, 6.2831853f);
        el = frand(0.04f, 1.45f);
        sn = sinf(el);
        dist = clampf(frand(500.0f, 2300.0f) / sn, 1400.0f, 5200.0f);
    } else if (over) {
        /* spread evenly over the whole dome: any direction round him, and the height by equal area of sky (sin(el) uniform, so not a heap at the zenith);
         * the altitude is what is fixed (about 0.9-2.3 km), so the low ones are farther away */
        float sn = frand(0.30f, 0.98f), alt = frand(900.0f, 2300.0f);
        az = frand(0.0f, 6.2831853f);
        el = asinf(sn);
        dist = clampf(alt / sn, 1400.0f, 4200.0f);
    }
    float speed = clampf(frand(0.0175f, 0.05f) * dist, 35.0f, 170.0f), f[3], r[3], up[3] = { 0, 0, 1 }, base[3], sc0 = over ? 4.4f : 5.2f, sc2;
    if (wave.phase>=RISE && wave.phase<=EBB && rand()%100<72) {
        az=wave.az+frand(-.65f,.65f);
        if (over && wave.phase==RISE) el=frand(.28f,.80f);
    }
    float ob[24], ol[24], oz[24], osc[24], ospd[24], odr[24], obank[24];
    int ot[24];
    /* every formation has its own speed, tied to its distance (the angular speed is what he sees: 0.0175-0.05 rad/s, so a near one is slower in metres than a far one);
     * tc = seconds from its start to its closest point: it crosses a fixed stretch of sky, and lives twice that so it stays high instead of drifting to the horizon */
    float tc = clampf((over ? frand(1300.0f, 1900.0f) : frand(1900.0f, 2900.0f)) / speed, over ? 12.0f : 14.0f, 55.0f);
    int n_main = 0;
    float orbit = 0.0f;
    int n = 0, i, k, cnt, type = s_prof->cruisers[rand() % s_prof->nc], type2 = s_prof->cruisers[rand() % s_prof->nc], eng = -1, nown = 0, esc = 0, sweep = 0;
    float sp1 = frand(60.0f, 130.0f), sp2 = frand(55.0f, 120.0f), dir = (rand() & 1) ? 1.0f : -1.0f, thin = s_m < 3.0f ? 0.55f : 1.0f;
    if (!s_prof->sprites) return;
    for (i = 0; i < MAXP; i++) if (s_p[i].on && s_p[i].kind == 1 && s_p[i].snd) nown++;
    if (nown < 4) eng = pick_clip(SR_ENGINE);      /* the voice bank is small: only the first few formations have their own engine loop */
#define FM_ADD(B, L, Z, T) do { if (n < 24) { ob[n] = (B); ol[n] = (L); oz[n] = (Z); ot[n] = (T); osc[n] = frand(0.94f, 1.06f); ospd[n] = 1.0f; odr[n] = 0.0f; obank[n] = frand(-0.05f, 0.05f); n++; } } while (0)
    /* the shape of the formation: wedge, line abreast, column, echelon, box of three groups, a scattered bomber stream, widely spaced pairs, a fast fighter sweep */
    if (pat == 0) {
        cnt = (int)((3 + rand() % 4) * thin + 0.5f);
        for (i = 0; i < cnt; i++) FM_ADD((float)((i + 1) / 2) * sp1, (i == 0 ? 0.0f : (i & 1) ? 1.0f : -1.0f) * (float)((i + 1) / 2) * sp2, frand(-8.0f, 8.0f), (rand() % 5 == 0) ? type2 : type);
        esc = rand() % 100 < 45;
    } else if (pat == 1) {
        cnt = (int)((3 + rand() % 5) * thin + 0.5f);
        for (i = 0; i < cnt; i++) FM_ADD(frand(-15.0f, 15.0f), ((float)i - (float)(cnt - 1) * 0.5f) * sp2 * 1.2f, frand(-6.0f, 6.0f), (rand() % 6 == 0) ? type2 : type);
        esc = rand() % 100 < 40;
    } else if (pat == 2) {
        cnt = (int)((4 + rand() % 6) * thin + 0.5f);
        for (i = 0; i < cnt; i++) FM_ADD((float)i * sp1 * 0.9f, frand(-22.0f, 22.0f), frand(-10.0f, 10.0f), (rand() % 6 == 0) ? type2 : type);
        esc = rand() % 100 < 40;
    } else if (pat == 3) {
        cnt = (int)((4 + rand() % 5) * thin + 0.5f);
        for (i = 0; i < cnt; i++) FM_ADD((float)i * sp1 * 0.7f, dir * (float)i * sp2 * 0.9f, (float)i * dir * 4.0f, type);
        esc = rand() % 100 < 40;
    } else if (pat == 4) {
        int g;
        for (g = 0; g < (s_m < 3.0f ? 2 : 3); g++) {
            float gb = (float)g * frand(260.0f, 340.0f), gz = g == 1 ? 45.0f : g == 2 ? -45.0f : 0.0f;
            FM_ADD(gb, 0.0f, gz, type); FM_ADD(gb + 70.0f, -80.0f, gz + 4.0f, type); FM_ADD(gb + 70.0f, 80.0f, gz - 4.0f, type);
        }
        esc = rand() % 100 < 55;
    } else if (pat == 5) {
        cnt = (int)((6 + rand() % 7) * thin + 0.5f);
        for (i = 0; i < cnt; i++) {
            FM_ADD(frand(0.0f, 900.0f), frand(-350.0f, 350.0f), frand(-120.0f, 120.0f), (rand() % 3 == 0) ? type2 : type);
            ospd[n - 1] = frand(0.93f, 1.07f); odr[n - 1] = frand(-4.0f, 4.0f); obank[n - 1] = frand(-0.2f, 0.2f);
        }
    } else if (pat == 6) {
        /* two pairs side by side: a pair on the left, a pair on the right (a second set behind them at the higher settings) */
        int sets = s_m < 3.0f ? 1 : 1 + rand() % 2, q;
        for (q = 0; q < sets; q++) {
            float qb = (float)q * frand(380.0f, 520.0f), sd = frand(130.0f, 270.0f), qz = frand(-25.0f, 25.0f);
            int tt = (rand() & 1) ? type : type2;
            FM_ADD(qb, -sd - 40.0f, qz, tt); FM_ADD(qb + 35.0f, -sd + 40.0f, qz + 3.0f, tt);
            FM_ADD(qb, sd - 40.0f, qz - 3.0f, tt); FM_ADD(qb + 35.0f, sd + 40.0f, qz, tt);
        }
    } else if (pat == 8) {
        FM_ADD(0.0f, 0.0f, frand(-30.0f, 30.0f), type);       /* a lone plane (sometimes with escorts) */
        osc[0] = frand(0.95f, 1.15f); obank[0] = frand(-0.06f, 0.06f);
        esc = rand() % 100 < 35;
    } else {
        /* a fast sweep of fighters: they cross the sky quickly, wedge or abreast */
        int wedge = rand() & 1;
        sweep = 1;
        cnt = (int)((3 + rand() % 5) * thin + 0.5f);
        speed = frand(95.0f, 135.0f); sc0 = over ? 3.4f : 4.0f; sp1 = frand(35.0f, 55.0f); sp2 = frand(40.0f, 65.0f);
        for (i = 0; i < cnt; i++) {
            FM_ADD(wedge ? (float)((i + 1) / 2) * sp1 : frand(-8.0f, 8.0f), wedge ? (i == 0 ? 0.0f : (i & 1) ? 1.0f : -1.0f) * (float)((i + 1) / 2) * sp2 : ((float)i - (float)(cnt - 1) * 0.5f) * sp2, frand(-6.0f, 6.0f), s_prof->fighters[rand() % s_prof->nf]);
            obank[n - 1] = frand(-0.3f, 0.3f);
        }
    }
    n_main = n;
    if (g_gpu_planes==1) {
        n=n_main=1; esc=0; sweep=0; dist=frand(3200,4700); el=frand(.13f,.38f);
        speed=frand(68,110); tc=frand(18,30);
    }
    orbit = g_gpu_planes>1 && (pat == 8 || rand() % 100 < 30) && rand() % 100 < 30 ? (rand() & 1 ? 0.018f : -0.018f) : 0.0f;       /* some formations circle slowly over the area */
    if (esc) {                                     /* fighter escorts flying round the bombers, a little above them */
        int ne = (int)((2 + rand() % 4) * thin + 0.5f);
        for (i = 0; i < ne; i++) {
            float sd = (i & 1) ? 1.0f : -1.0f;
            FM_ADD(frand(-150.0f, 450.0f), sd * frand(170.0f, 340.0f), frand(40.0f, 170.0f), is_axis(type)?T_BF109:ally_fighter());
            obank[n - 1] = frand(-0.3f, 0.3f);
        }
    }
#undef FM_ADD
    if (pat == 8) sc0 = 4.4f + 2.1f * clampf((dist - 1400.0f) / 3800.0f, 0.0f, 1.0f);      /* the far ones a little larger so they can still be seen at the horizon */
    sc2 = sc0;
    base[0] = dist * cosf(el) * cosf(az); base[1] = dist * cosf(el) * sinf(az); base[2] = dist * sinf(el);
    f[0] = -sinf(az) * side; f[1] = cosf(az) * side; f[2] = 0.0f;
    if (g_gpu_planes>1 && wave.phase>=RISE && wave.phase<=EBB && rand()%100<70) {
        float course=wave.bearing+3.14159f+frand(-.33f,.33f);
        f[0]=cosf(course); f[1]=sinf(course);
    }
    v3cross(f, up, r);
    base[0] -= f[0] * speed * (sweep ? 24.0f : tc); base[1] -= f[1] * speed * (sweep ? 24.0f : tc);      /* it starts before its closest point, so it crosses the view while it lives */
    for (k = 0; k < n; k++) {
        Plane *p = p_alloc();
        int j;
        if (!p) break;
        p->on = 1; p->kind = 1; p->type = ot[k]; p->scale = sc2 * osc[k];
        for (j = 0; j < 3; j++) {
            p->v[j] = f[j] * speed * ospd[k] + r[j] * odr[k];
            p->p[j] = base[j] - f[j] * ob[k] + r[j] * ol[k];
        }
        p->p[2] += oz[k] + frand(-5.0f, 5.0f);
        p->life = 2.0f * tc + frand(0.0f, 8.0f);
        p->bank = obank[k];
        p->bank_t = frand(0.0f, 6.28f);
        p->dist0 = dist;
        p->sd_t = orbit;
        if (esc && k>=n_main) {
            p->escortAngle=6.2831853f*(k-n_main)/(n-n_main);
            p->escortRadius=frand(165,235);
            for(j=0;j<3;j++) {
                p->v[j]=f[j]*speed;
                p->p[j]=base[j]+p->escortRadius*(f[j]*cosf(p->escortAngle)+r[j]*sinf(p->escortAngle));
            }
            p->p[2]+=frand(55,115);
        }
        if (k == 0 && eng >= 0) {                 /* one engine loop for the whole formation, from its leader */
            SndClip *sc = snd_get(eng);
            if (sc) p->snd = xa2_pl_play(sc->pcm, sc->frames, 0.0f, 0.0f, frand(0.96f, 1.05f), 1);
        }
    }
    if (over && n > 0) {                       /* every formation that crosses overhead is heard passing, at its closest point, whatever the engine loops are doing */
        int fb = pick_clip(SR_FLYBY);
        if (fb >= 0) {
            float cp[3] = { dist * cosf(el) * cosf(az), dist * cosf(el) * sinf(az), dist * sinf(el) };
            sched_snd((double)clampf(tc - s_snd[fb].pk, 0.2f, 60.0f), fb, clampf(1.25f - dist / 3200.0f, 0.4f, 0.95f), cp);
        }
    }

    if (s_log > 0) fprintf(stderr, "[PLANES] formation: pattern %d, %d planes (%s...), dist %.0f m, az %.0f el %.0f, %.0f m/s%s\n", pat, n, k_pl_type[ot[0]].name, (double)dist, (double)(az * 57.3f), (double)(el * 57.3f), (double)speed, esc ? ", escorts" : "");
}

/* a lone plane on the very far horizon band (5.8-8.2 km away, a few degrees above the horizon, mostly in front of the camera): small, silent, extra to everything else.
 * Two kinds of flight: across the view (parallel to the horizon), or slanting toward / away from him (it rises as it comes nearer, sinks as it goes). */
static void spawn_horizon_planes(void)
{
    /* tier 0: 5.8-8.2 km (lone planes, pairs, small groups); tier 1: 15-20 km (whole formations, seen as tiny specks) */
    int far_t = s_force_far || rand() % 100 < 45, mode = rand() % 100, pat, n = 0, i, cnt, esc = 0, k, nbomb = s_prof->nc, nfi = s_prof->nf;
    float az = view_az(1.5f, 0.3f), dist = far_t ? frand(15000.0f, 20000.0f) : frand(5800.0f, 8200.0f);
    float alt = far_t ? frand(500.0f, 1800.0f) : frand(250.0f, 800.0f), speed = far_t ? frand(90.0f, 170.0f) : frand(70.0f, 120.0f);
    float dmin = far_t ? 12500.0f : 3400.0f, dmax = far_t ? 21500.0f : 8500.0f, K = dist / (far_t ? 4500.0f : 3000.0f);
    float L = far_t ? frand(70.0f, 120.0f) : frand(50.0f, 80.0f), off, ang, turn = 0.0f, vz, hd[2], m[3], sp1 = frand(60.0f, 110.0f), sp2 = frand(55.0f, 90.0f), dir = (rand() & 1) ? 1.0f : -1.0f;
    float ob[16], ol[16], oz[16], ospd[16], odr[16];
    int ot[16];
    int type, type2;
    int mid_t = !far_t && rand() % 100 < 55;
    float hdist = dist;                                /* horizontal distance of the flight's middle point */
    if (!s_prof->sprites || nbomb < 1 || nfi < 1) return;
    if (far_t) {                                         /* the far formations sit about half way up the sky (roughly 45 degrees), not on the horizon */
        float el = s_force_far ? frand(0.70f, 1.25f) : frand(0.60f, 0.95f);      /* the high war: right up over his head */
        hdist = dist * cosf(el); alt = dist * sinf(el);
        dmin = hdist * 0.78f; dmax = hdist * 1.25f;
    } else if (mid_t) {                                  /* a middle band: 9-19 degrees up, 10-14 km away, whole formations, just above the far horizon */
        float el = frand(0.15f, 0.33f);
        dist = frand(10000.0f, 14000.0f); hdist = dist * cosf(el); alt = dist * sinf(el);
        speed = frand(80.0f, 150.0f); K = dist / 4000.0f; L = frand(60.0f, 100.0f);
        dmin = hdist * 0.78f; dmax = hdist * 1.25f;
    }
    type =s_prof->cruisers[rand() % nbomb]; type2 = s_prof->cruisers[rand() % nbomb];
    if (mode < 40) off = (rand() & 1 ? 1.0f : -1.0f) * (1.5707963f + frand(-0.25f, 0.25f));      /* across the view */
    else if (mode < 65) off = 3.1415927f + frand(-0.55f, 0.55f);                                    /* slanting toward him */
    else if (mode < 90) off = frand(-0.55f, 0.55f);                                                  /* slanting away */
    else off = frand(0.0f, 6.2831853f);                                                              /* any heading at all */
    if (rand() % 100 < 35) turn = (rand() & 1 ? 1.0f : -1.0f) * frand(0.004f, 0.013f);              /* a gentle curve */
    vz = frand(-3.0f, 3.0f) * (far_t ? 1.0f : 0.5f);
    ang = az + off;
    hd[0] = cosf(ang); hd[1] = sinf(ang);
    m[0] = hdist * cosf(az); m[1] = hdist * sinf(az); m[2] = alt;
    for (;;) {                                          /* keep the whole flight inside the visible band (the curve is simulated) */
        float x = m[0] - hd[0] * speed * L * 0.5f, y = m[1] - hd[1] * speed * L * 0.5f, a = ang, t, d;
        int ok = 1;
        for (t = 0.0f; t <= L; t += 2.0f) {
            d = sqrtf(x * x + y * y);
            if (d > dmax || d < dmin) { ok = 0; break; }
            x += cosf(a) * speed * 2.0f; y += sinf(a) * speed * 2.0f; a += turn * 2.0f;
        }
        if (ok || L <= 16.0f) break;
        L -= 4.0f;
    }
    /* the shape: offsets in metres at 3 km (tier 0) / 4.5 km (tier 1), multiplied by K so the angular size stays the same */
#define HZ_ADD(B, Lt, Z, T) do { if (n < 16) { ob[n] = (B); ol[n] = (Lt); oz[n] = (Z); ot[n] = (T); ospd[n] = 1.0f; odr[n] = 0.0f; n++; } } while (0)
    if (!far_t && !mid_t) {
        pat = rand() % 100 < 60 ? 7 : rand() % 100 < 50 ? 9 : rand() & 1 ? 1 : 2;
    } else {
        int r = rand() % 100;
        pat = r < 12 ? 7 : r < 22 ? 9 : r < 40 ? 0 : r < 50 ? 1 : r < 62 ? 2 : r < 72 ? 3 : r < 80 ? 4 : r < 90 ? 5 : r < 95 ? 6 : 8;
    }
    if (pat == 7) HZ_ADD(0.0f, 0.0f, 0.0f, type);
    else if (pat == 9) { HZ_ADD(0.0f, -30.0f, 0.0f, type); HZ_ADD(25.0f, 30.0f, 3.0f, type); }
    else if (pat == 0) {
        cnt = 5 + rand() % 5;
        for (i = 0; i < cnt; i++) HZ_ADD((float)((i + 1) / 2) * sp1, (i == 0 ? 0.0f : (i & 1) ? 1.0f : -1.0f) * (float)((i + 1) / 2) * sp2, frand(-6.0f, 6.0f), (rand() % 5 == 0) ? type2 : type);
        esc = rand() % 100 < 40;
    } else if (pat == 1) {
        cnt = 3 + rand() % 4;
        for (i = 0; i < cnt; i++) HZ_ADD(frand(-12.0f, 12.0f), ((float)i - (float)(cnt - 1) * 0.5f) * sp2 * 1.2f, frand(-5.0f, 5.0f), type);
    } else if (pat == 2) {
        cnt = 4 + rand() % 5;
        for (i = 0; i < cnt; i++) HZ_ADD((float)i * sp1 * 0.9f, frand(-20.0f, 20.0f), frand(-8.0f, 8.0f), type);
        esc = rand() % 100 < 35;
    } else if (pat == 3) {
        cnt = 4 + rand() % 4;
        for (i = 0; i < cnt; i++) HZ_ADD((float)i * sp1 * 0.7f, dir * (float)i * sp2 * 0.9f, (float)i * dir * 4.0f, type);
    } else if (pat == 4) {
        int g;
        for (g = 0; g < 3; g++) {
            float gb = (float)g * frand(260.0f, 340.0f), gz = g == 1 ? 45.0f : g == 2 ? -45.0f : 0.0f;
            HZ_ADD(gb, 0.0f, gz, type); HZ_ADD(gb + 70.0f, -80.0f, gz + 4.0f, type); HZ_ADD(gb + 70.0f, 80.0f, gz - 4.0f, type);
        }
        esc = rand() % 100 < 50;
    } else if (pat == 5) {
        cnt = 7 + rand() % 7;
        for (i = 0; i < cnt; i++) {
            HZ_ADD(frand(0.0f, 900.0f), frand(-350.0f, 350.0f), frand(-120.0f, 120.0f), (rand() % 3 == 0) ? type2 : type);
            ospd[n - 1] = frand(0.94f, 1.06f); odr[n - 1] = frand(-4.0f, 4.0f);
        }
    } else if (pat == 6) {
        float sd = frand(130.0f, 270.0f);
        HZ_ADD(0.0f, -sd - 40.0f, 0.0f, type); HZ_ADD(35.0f, -sd + 40.0f, 3.0f, type);
        HZ_ADD(0.0f, sd - 40.0f, -3.0f, type); HZ_ADD(35.0f, sd + 40.0f, 0.0f, type);
    } else {
        int wedge = rand() & 1;                                   /* a fast sweep of fighters */
        speed *= 1.45f;
        cnt = 3 + rand() % 4;
        for (i = 0; i < cnt; i++) HZ_ADD(wedge ? (float)((i + 1) / 2) * 45.0f : frand(-8.0f, 8.0f), wedge ? (i == 0 ? 0.0f : (i & 1) ? 1.0f : -1.0f) * (float)((i + 1) / 2) * 50.0f : ((float)i - (float)(cnt - 1) * 0.5f) * 55.0f, frand(-6.0f, 6.0f), s_prof->fighters[rand() % nfi]);
    }
    if (esc) {                                                    /* fighter escorts round the bombers */
        int ne = 2 + rand() % 3;
        for (i = 0; i < ne; i++) HZ_ADD(frand(-150.0f, 450.0f), ((i & 1) ? 1.0f : -1.0f) * frand(170.0f, 340.0f), frand(40.0f, 170.0f), s_prof->fighters[rand() % nfi]);
    }
#undef HZ_ADD
    if(g_gpu_planes==1 && n>2) n=2;
    {
        float f[3] = { hd[0], hd[1], 0.0f }, r[3] = { -hd[1], hd[0], 0.0f };
        for (k = 0; k < n; k++) {
            Plane *p = p_alloc();
            int j;
            if (!p) break;
            p->on = 1; p->kind = 1; p->hz = 1; p->type = ot[k]; p->turn = turn;
            p->scale = dist * frand(1.15e-3f, 1.45e-3f);
            p->v[0] = f[0] * speed * ospd[k] + r[0] * odr[k]; p->v[1] = f[1] * speed * ospd[k] + r[1] * odr[k]; p->v[2] = vz;
            for (j = 0; j < 2; j++) p->p[j] = m[j] - f[j] * (speed * L * 0.5f) - f[j] * ob[k] * K + r[j] * ol[k] * K;
            p->p[2] = m[2] - vz * L * 0.5f + oz[k] * K * 0.5f + frand(-5.0f, 5.0f);
            p->life = L + frand(0.0f, 6.0f); p->bank = frand(-0.06f, 0.06f); p->bank_t = frand(0.0f, 6.28f); p->dist0 = dist;
        }
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] horizon: %s, pattern %d, %d planes, dist %.0f m, alt %.0f m, az %.0f, %.0f m/s, turn %.3f, mode %s, %.0f s\n", far_t ? "far" : mid_t ? "mid" : "near", pat, n, (double)dist, (double)alt, (double)(az * 57.3f), (double)speed, (double)turn, mode < 40 ? "across" : mode < 65 ? "toward" : mode < 90 ? "away" : "any", (double)L);
}

/* a site of one to three searchlights close together (they search the same patch of sky, so their beams cross) */
static void spawn_searchlights(int far_site, int room)
{
    int nl = 1 + (rand() & 1), i, tries;                       /* never more than two lamps close together */
    float az = 0.0f, dist = 0.0f, life = frand(70.0f, 160.0f), cx = 0.0f, cy = 0.0f, az0 = frand(0.0f, 6.2831853f), el0 = far_site ? frand(0.85f, 1.2f) : frand(0.95f, 1.2f);
    if (nl > room) nl = room;
    if (nl < 1) return;
    for (tries = 0; tries < 10; tries++) {                    /* a free spot: not near another site (near ones 600 m apart at least, far ones 0.35 rad apart in direction) */
        int j, clear = 1;
        az = far_site ? view_az(2.2f, 0.45f) : view_az(1.7f, 0.3f); dist = far_site ? frand(7000.0f, 16000.0f) : frand(350.0f, 2000.0f);
        cx = dist * cosf(az); cy = dist * sinf(az);
        for (j = 0; j < MAXSL; j++) {
            float dx, dy, da;
            if (!s_sl[j].on || s_sl[j].farsite != far_site) continue;
            dx = s_sl[j].g[0] - cx; dy = s_sl[j].g[1] - cy;
            da = atan2f(s_sl[j].g[1], s_sl[j].g[0]) - az; while (da > 3.1415927f) da -= 6.2831853f; while (da < -3.1415927f) da += 6.2831853f;
            if (far_site ? fabsf(da) < 0.35f : dx * dx + dy * dy < 600.0f * 600.0f) { clear = 0; break; }
        }
        if (clear) break;
        if (tries == 9) return;
    }
    float saz = frand(-0.05f, 0.05f), a1 = frand(0.5f, 1.1f), a2 = frand(0.2f, 0.35f), w1 = frand(0.15f, 0.33f), w2 = frand(0.2f, 0.4f);
    for (i = 0; i < nl; i++) {
        int j;
        Slt *s = NULL;
        for (j = 0; j < BASE_LIGHTS; j++) if (!s_sl[j].on) { s = &s_sl[j]; break; }
        if (!s) return;
        memset(s, 0, sizeof *s);
        s->on = 1;
        s->power=1;
        s->farsite = far_site;
        if (far_site) {   /* a lamp far away on the horizon: its beam looks short because of the distance, and it searches the far sky */
            s->len = frand(3200.0f, 4800.0f); s->w0 = 4.0f; s->wk = frand(0.032f, 0.042f); s->gain = 0.95f;
        } else {   /* the kinds: one or two big 150 cm lamps at a time (the only long beams), then 90 cm, 60 cm and small ones: shorter, thinner, dimmer */
            int nbig = 0, r = rand() % 100;
            for (j = 0; j < MAXSL; j++) if (s_sl[j].on && !s_sl[j].farsite && s_sl[j].len > 3400.0f) nbig++;
            if (nbig < 2 && r < 20) { s->len = frand(3800.0f, 4500.0f); s->w0 = 7.0f; s->wk = frand(0.050f, 0.060f); s->gain = 1.15f; }
            else if (r < 50) { s->len = frand(2000.0f, 2700.0f); s->w0 = 4.5f; s->wk = frand(0.040f, 0.048f); s->gain = 1.0f; }
            else if (r < 78) { s->len = frand(1300.0f, 1800.0f); s->w0 = 3.2f; s->wk = frand(0.032f, 0.040f); s->gain = 0.92f; }
            else { s->len = frand(700.0f, 1100.0f); s->w0 = 2.4f; s->wk = frand(0.026f, 0.034f); s->gain = 0.85f; }
        }
        s->g[0] = cx + frand(-110.0f, 110.0f); s->g[1] = cy + frand(-110.0f, 110.0f); s->g[2] = -1.0f;
        s->az0 = az0 + frand(-0.5f, 0.5f); s->el0 = el0 + frand(-0.15f, 0.15f); s->saz = saz;
        s->a1 = a1 * frand(0.85f, 1.15f); s->a2 = a2; s->w1 = w1 * frand(0.9f, 1.1f); s->w2 = w2;
        s->p1 = frand(0.0f, 6.28f) * (float)i; s->p2 = frand(0.0f, 6.28f);
        s->az = s->taz = s->az0; s->el = s->tel = s->el0;
        s->life = life + frand(-10.0f, 10.0f);
        s->next_pick = frand(6.0f, 14.0f);
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] searchlights: %d at az %.0f, %.0f m, %.0f s\n", nl, (double)(az * 57.3f), (double)dist, (double)life);
}

static void step_searchlights(float dt)
{
    int i, j;
    for (i = 0; i < MAXSL; i++) {
        Slt *s = &s_sl[i];
        float t, d, rate = .15f+.15f*wave.farRate, da, de;
        if (!s->on) continue;
        s->age += dt;
        if (s->age >= s->life) { s->on = 0; continue; }
        s->power=1;
        if(s->hitAt>0 && s->age>=s->hitAt) {
            float t=s->age-s->hitAt;
            if(t<1.25f) s->power=.04f+.96f*sstep(-.4f,.4f,sinf(t*39)+.56f*sinf(t*66));
            else if(s->blackout) { s->power=0; continue; }
            else s->hitAt=0;
        }
        if(s->power<.2f) continue;
        t = s->age;
        s->taz = s->az0 + s->saz * t + s->a1 * sinf(s->w1 * t + s->p1);
        s->tel = s->el0 + s->a2 * sinf(s->w2 * t + s->p2);
        if (s->tp) {            /* following a plane: aim at it, give up after a while or when it is gone */
            Plane *p = &s_p[s->tp - 1];
            s->track_t -= dt;
            if (!p->on || s->track_t <= 0.0f) { s->tp = 0; s->master = 0; s->wait = 0.0f; s->next_pick = frand(3.0f, 9.0f); }
            else if (s->wait > 0.0f) s->wait -= dt;                    /* the other lamps come over a moment after the blue master beam has the plane */
            else {
                float hx = p->p[0] - s->g[0], hy = p->p[1] - s->g[1], hz = p->p[2] - s->g[2], hh = sqrtf(hx * hx + hy * hy);
                s->taz = atan2f(hy, hx); s->tel = atan2f(hz, hh);
                rate = 0.4f;
            }
        } else {
            s->next_pick -= dt;
            if (s->next_pick <= 0.0f) {
                int c = 0, pick = -1, cf = 0, pickf = -1;
                for (j = 0; j < MAXP; j++) {
                    Plane *p = &s_p[j];
                    float hx, hy, hh, el;
                    if (!p->on || (p->hz && !p->raid) || p->ghost || p->kind == 2) continue;
                    hx = p->p[0] - s->g[0]; hy = p->p[1] - s->g[1]; hh = sqrtf(hx * hx + hy * hy);
                    el = atan2f(p->p[2] - s->g[2], hh);
                    if (hh < (s->len > 100.0f ? s->len : 3000.0f) * 0.8f && el > 0.22f && el < 1.45f) {
                        if (++c && rand() % c == 0) pick = j;
                        if (p->kind == 0 && !p->strike && ++cf && rand() % cf == 0) pickf = j;      /* fighters and dogfighters are the lamps' favourite */
                    }
                }
                if (pickf >= 0 && rand() % 100 < 30) pick = pickf;
                if (pick >= 0) {
                    float tt = frand(8.0f, 22.0f);
                    int o;
                    s->tp = pick + 1; s->track_t = tt; s->master = 1; s->wait = 0.0f;
                    for (o = 0; o < MAXSL; o++) {              /* the neighbouring lamps swing onto the same plane: the cone of beams */
                        Slt *u = &s_sl[o];
                        if (o == i || !u->on || u->tp || u->remote != s->remote || u->farsite != s->farsite) continue;
                        if (rand() % 100 < 75) { u->tp = pick + 1; u->track_t = tt * frand(0.8f, 1.1f); u->master = 0; u->wait = frand(2.2f, 3.8f); }
                    }
                }
                else s->next_pick = frand(2.0f, 5.0f);
            }
        }
        s->tel = clampf(s->tel, s->tp ? 0.2f : 0.4f, 1.48f);
        da = s->taz - s->az; while (da > 3.1415927f) da -= 6.2831853f; while (da < -3.1415927f) da += 6.2831853f;
        de = s->tel - s->el;
        d = rate * dt;
        s->az += clampf(da, -d, d); s->el += clampf(de, -d, d);
        {   /* a plane inside the beam (the angle between the beam and the line lamp -> plane is under its half width) is lit, tracked or caught by chance */
            float bd[3] = { cosf(s->el) * cosf(s->az), cosf(s->el) * sinf(s->az), sinf(s->el) }, thr = (s->wk > 0.0f ? s->wk : 0.04f) * 1.3f + 0.012f;
            for (j = 0; j < MAXP; j++) {
                Plane *p = &s_p[j];
                float v[3], L, c;
                if (!p->on || (p->hz && !p->raid) || p->kind == 2 || p->ghost) continue;
                v[0] = p->p[0] - s->g[0]; v[1] = p->p[1] - s->g[1]; v[2] = p->p[2] - s->g[2];
                L = v3len(v);
                if (L < 30.0f || L > (s->len > 100.0f ? s->len : 3000.0f)) continue;
                c = v3dot(v, bd) / L;
                if (c > cosf(thr)) {p->litg=1; p->lamp=i+1;}
            }
        }
    }
}

static void spawn_flak(const float *center)
{
    int n = s_hiwar ? 3 + rand() % 4 + (int)(s_m * 0.3f) : 2 + rand() % 3 + (int)(s_m * 0.8f), i, b = pick_clip(SR_BOOM);
    for (i = 0; i < n; i++) {   /* every burst on its own place round the sky (a few near the formation when there is one), not a cluster */
        float q[3], rad = frand(45.0f, 85.0f), delay = (float)i * frand(0.12f, 0.4f);
        Fx *f;
        int clip = 1 + rand() % 3;                         /* the compact clips (1, 2, 3) */
        if (center && rand() % 100 < (s_hiwar ? 75 : 30)) {
            float sp = s_hiwar ? 2.0f : 1.0f;
            q[0] = center[0] + frand(-260.0f, 260.0f) * sp; q[1] = center[1] + frand(-260.0f, 260.0f) * sp; q[2] = center[2] + frand(-120.0f, 120.0f) * sp;
        } else if (s_hiwar) {                              /* high war: bursts high in the sky, 2.6-5.2 km away */
            float dist = frand(2600.0f, 5200.0f), az = frand(0.0f, 6.2831853f), el = frand(0.45f, 1.2f);
            q[0] = dist * cosf(el) * cosf(az); q[1] = dist * cosf(el) * sinf(az); q[2] = dist * sinf(el);
        } else {
            float dist = frand(1100.0f, 3400.0f), az = view_az(1.45f, 0.12f), el = frand(0.08f, 0.75f);
            q[0] = dist * cosf(el) * cosf(az); q[1] = dist * cosf(el) * sinf(az); q[2] = dist * sinf(el);
        }
        if (s_hiwar) rad *= clampf(v3len(q) / 2200.0f, 1.0f, 2.6f);      /* the same angular size as a near burst */
        f = spawn_fx(clip, q, rad * 0.55f, rad, frand(0.9f, 1.25f), 1.0f, 0, 0, 0.95f, NULL);
        if (!f) break;
        f->age = -delay;                                   /* a negative age waits */
        f->life = k_fx[clip].frames * k_fx[clip].spf / f->rate;
        if (b >= 0 && i % 2 == 0) sched_snd(v3len(q) / 343.0f * 0.5f + delay, b, frand(0.34f, 0.62f), q);
    }
}

/* an anti-aircraft gun on the ground that follows a plane: a tracer every 85 ms aimed a little behind where the plane is going, so the line of tracers sweeps
 * sideways across the sky after it. With no plane in the sky it follows one we cannot see. */
static void spawn_gun(int forced, float ahead)
{
    Gun *g = NULL;
    int i, c = 0, pick = forced, a;
    float az, gd, ref[3];
    for (i = 0; i < MAXGUN; i++)
        if (!s_gun[i].on) { g = &s_gun[i]; break; }
    if (!g) return;
    memset(g, 0, sizeof *g);
    if (pick < 0) {                              /* fighters first (fast and near: the tracers visibly chase them), the high slow planes when there is none */
        for (i = 0; i < MAXP; i++)
            if (s_p[i].on && s_p[i].kind == 0 && !s_p[i].ghost && !s_p[i].strike && s_p[i].p[2] > 40.0f && v3len(s_p[i].p) > 150.0f && ++c && rand() % c == 0) pick = i;
        if (pick < 0)
            for (i = 0, c = 0; i < MAXP; i++)
                if (s_p[i].on && s_p[i].kind == 1 && !s_p[i].hz && !s_p[i].ghost && s_p[i].p[2] > 250.0f && v3len(s_p[i].p) > 400.0f && ++c && rand() % c == 0) pick = i;
    }
    if (pick >= 0) {
        g->tp = pick + 1;
        memcpy(g->tpos, s_p[pick].p, sizeof g->tpos); memcpy(g->tvel, s_p[pick].v, sizeof g->tvel);
    } else {
        float d = frand(1200.0f, 2600.0f), ta = view_az(1.2f, 0.1f), el = frand(0.6f, 1.0f), sp = frand(90.0f, 130.0f) * ((rand() & 1) ? 1.0f : -1.0f);
        g->tpos[0] = d * cosf(el) * cosf(ta); g->tpos[1] = d * cosf(el) * sinf(ta); g->tpos[2] = d * sinf(el);
        g->tvel[0] = -sinf(ta) * sp; g->tvel[1] = cosf(ta) * sp; g->tvel[2] = 0.0f;
    }
    /* the gun stands on the ground away from the target, but near enough that the line to it climbs at 50 degrees or more; the plane then moves and the line of
     * tracers sweeps after it (the gun stops when the line gets too flat, see step) */
    /* to the side of the plane as the player sees it (not in front or behind), so the streaks are seen crossing the sky and not coming straight at him */
    for (i = 0; i < 3; i++) ref[i] = g->tpos[i] + g->tvel[i] * (pick >= 0 ? ahead : 0.0f);        /* where the plane will be at its closest (for a fresh fighter pass) */
    az = atan2f(ref[1], ref[0]) + ((rand() & 1) ? 1.5708f : -1.5708f) + frand(-0.5f, 0.5f);
    gd = frand(0.3f, 1.0f) * ref[2] / 1.2f;
    if (gd < 70.0f) gd = 70.0f;
    if (gd > 1700.0f) gd = 1700.0f;
    g->g[0] = ref[0] + gd * cosf(az); g->g[1] = ref[1] + gd * sinf(az); g->g[2] = -1.5f;
    gd = sqrtf(g->g[0] * g->g[0] + g->g[1] * g->g[1]);
    if (gd < 150.0f) { g->g[0] += 220.0f; gd = sqrtf(g->g[0] * g->g[0] + g->g[1] * g->g[1]); }
    {
        int r = rand() % 10;
        g->kind = 0;                                                                                         /* one colour only */
        /* a dash must be much shorter than the gap between two rounds (speed x gap), or the dashes join into one still beam and nothing is seen to move */
        if (r < 4)      { g->pat = 0; g->gap = 0.19f; g->spd = frand(680.0f, 760.0f); g->len = frand(75.0f, 105.0f); g->wid = 1.0f; }     /* steady stream: ~135 m between rounds, dashes of 75-105 m */
        else if (r < 7) { g->pat = 1; g->gap = 0.15f; g->spd = frand(700.0f, 800.0f); g->len = frand(60.0f, 85.0f);  g->wid = 0.9f; }     /* bursts of four: ~110 m, then a pause */
        else            { g->pat = 2; g->gap = 0.38f; g->spd = frand(520.0f, 620.0f); g->len = frand(105.0f, 145.0f); g->wid = 1.5f; }    /* slow heavy shells: ~215 m */
    }
    g->dur = (forced >= 0 ? ahead : 0.0f) + frand(3.5f, 7.0f);
    g->on = 1;
    a = s_nrole[SR_FLAK] && rand() % 100 < 70 ? pick_clip(SR_FLAK) : pick_clip(SR_AA);       /* the 20 mm quad is the gun's own voice */
    if (a>=0 && s_snd[a].role==SR_FLAK && s_t<wave.flakFree) a=pick_clip(SR_AA);
    if (a>=0) {
        float delay=gd/343.0f*.3f+(forced>=0?ahead*.6f:0);
        if (s_snd[a].role==SR_FLAK) wave.flakFree=s_t+delay+31;
        sched_snd(delay,a,s_snd[a].role==SR_FLAK?.40f:frand(.5f,.8f),g->g);
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] gun follows %s: %.1f s\n", pick >= 0 ? k_pl_type[s_p[pick].type].name : "a plane out of sight", (double)g->dur);
}

/* no tracer flies flat: the direction is lifted to at least atan(k) above the horizon (k 1.9 = 62 degrees), d is a unit vector */
static void steepen(float *d, float k)
{
    float h = sqrtf(d[0] * d[0] + d[1] * d[1]), z = d[2] < 0.0f ? 0.0f : d[2];
    if (z < h * k) z = h * k;
    d[2] = z;
    v3norm(d);
}

static void gun_fire(const Gun *g)
{
    Trc *t = tr_alloc();
    float sp = g->spd * frand(0.96f, 1.04f), d[3], aim[3], D, ft;
    int k;
    if (!t) return;
    for (k = 0; k < 3; k++) d[k] = g->tpos[k] - g->g[k];
    D = v3len(d);
    ft = D / sp;
    for (k = 0; k < 3; k++) aim[k] = g->tpos[k] + g->tvel[k] * ft * frand(0.35f, 0.85f) + frand(-7.0f, 7.0f) - g->g[k];
    v3norm(aim);
    steepen(aim, 0.6f);                 /* only a safety: the gun itself stops before the line gets this flat */
    t->on = 1; t->age = 0.0f; t->life = 3.2f; t->len = g->len * frand(0.9f, 1.1f); t->kind = g->kind; t->wid = g->wid;
    for (k = 0; k < 3; k++) { t->p[k] = g->g[k]; t->v[k] = aim[k] * sp; }
}

static void spawn_tracers(int distant)
{
    float D = distant ? frand(3200.0f, 6500.0f) : frand(900.0f, 2400.0f), az = view_az(1.4f, 0.15f);
    int n = distant ? 3 + rand() % 4 : 4 + rand() % 6 + (int)(s_m * 1.5f), i;
    int bk = 0;
    float bw = frand(0.8f, 1.5f), bsp0 = frand(620.0f, 880.0f), bgap = frand(0.20f, 0.40f), blen = frand(70.0f, 140.0f);
    if (blen > bsp0 * bgap * 0.7f) blen = bsp0 * bgap * 0.7f;      /* a dash stays clearly shorter than the spacing, so the dashes stay apart and are seen to fly */
    float g[3] = { D * cosf(az), D * sinf(az), -1.5f };
    /* the streaks climb steeply and drift sideways across the player's view (a line towards him would look like a still dot) */
    float ha = az + 3.14159265f + ((rand() & 1) ? 1.0f : -1.0f) * frand(1.0f, 1.45f), el = frand(1.1f, 1.5f);
    float sw = frand(-0.05f, 0.05f), dir[3];                  /* each streak turns a little more than the one before: the line of fire sweeps */
    for (i = 0; i < n; i++) {
        Trc *tr = tr_alloc();
        if (!tr) break;
        dir[0] = cosf(el) * cosf(ha + sw * (float)i); dir[1] = cosf(el) * sinf(ha + sw * (float)i); dir[2] = sinf(el);
        tr->on = 1;
        tr->age = -(float)i * bgap * frand(0.7f, 1.3f);
        tr->life = frand(2.2f, 3.0f);
        tr->len = blen * frand(0.85f, 1.15f);
        tr->kind = bk;
        tr->wid = bw;
        {
            float sp = bsp0 * frand(0.92f, 1.08f), j[3] = { frand(-0.012f, 0.012f), frand(-0.012f, 0.012f), frand(-0.008f, 0.008f) }, d[3];
            d[0] = dir[0] + j[0]; d[1] = dir[1] + j[1]; d[2] = dir[2] + j[2];
            v3norm(d);
            steepen(d, 1.9f);
            tr->p[0] = g[0]; tr->p[1] = g[1]; tr->p[2] = g[2];
            tr->v[0] = d[0] * sp; tr->v[1] = d[1] * sp; tr->v[2] = d[2] * sp;
        }
    }
    {
        int a = pick_clip(SR_AA);
        if (a >= 0 && s_snd[a].dur < 17.0f) sched_snd(D / 343.0f * 0.35f, a, distant ? frand(0.10f, 0.18f) : frand(0.25f, 0.45f), g);   /* the guns' sound arrives with the tracers, a little later */
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] tracer burst: %d streaks from az %.0f at %.0f m\n", n, (double)(az * 57.3f), (double)D);
}

static void spawn_chutes(const float *pos);

static void spawn_fall(void)
{
    Plane *p;
    int low = g_gpu_planes <= 1;                   /* the low setting: nothing goes down near him */
    int nf = !low && rand() % 100 < 55;            /* more than half of them go down close to the player */
    float dist = nf ? frand(550.0f, 850.0f) : frand(1300.0f, 2100.0f), az = nf ? view_az(1.4f, 0.1f) : frand(0.0f, 6.2831853f), side = (rand() & 1) ? 1.0f : -1.0f;
    float h0 = nf ? frand(220.0f, 450.0f) : frand(700.0f, 1100.0f), f[3], clipk[1];
    int clip = pick_clip(SR_FALL);
    float pk = 14.0f;
    (void)clipk;
    if (!s_prof->sprites && clip < 0) return;
    p = p_alloc();
    if (!p) return;
    pk = clampf(h0 / (nf ? frand(75.0f, 105.0f) : frand(120.0f, 165.0f)), 2.0f, 9.0f);       /* a plane that is going down dives fast: the closer, the sooner it hits the ground */
    f[0] = -sinf(az) * side; f[1] = cosf(az) * side; f[2] = 0.0f;
    p->on = 1; p->kind = 2; p->type = s_prof->fighters[rand() % s_prof->nf]; p->scale = 3.0f; p->ghost = !s_prof->sprites;
    p->crash_t = pk;
    p->p[0] = dist * cosf(az) - f[0] * 40.0f * pk * 0.5f; p->p[1] = dist * sinf(az) - f[1] * 40.0f * pk * 0.5f; p->p[2] = h0;
    p->v[0] = f[0] * 40.0f; p->v[1] = f[1] * 40.0f; p->v[2] = -h0 / pk;
    p->life = pk + 0.2f; p->bank = 1.1f; p->bank_t = 0.0f; p->dist0 = dist;
    if (clip >= 0) {
        SndClip *sc = snd_get(clip);
        float dir[3] = { p->p[0], p->p[1], p->p[2] };
        v3norm(dir);
        p->vol = clampf(1.1f - dist / 3200.0f, 0.3f, 0.9f);
        if (sc) { int sk = s_snd[clip].pk > pk ? (int)((s_snd[clip].pk - pk) * 32000.0f) : 0; if (sk > sc->frames - 8000) sk = 0; p->snd = xa2_pl_play(sc->pcm + sk, sc->frames - sk, p->vol * master(), pan_of(dir), 1.0f, 0); }      /* the clip is started late so its crash lands when the plane does */
        if (p->snd) voice_set(p->snd, p->vol * master(), dir, 1.0f);
    }
    if (rand() % 100 < 35) spawn_chutes(p->p);
    if (s_log > 0) fprintf(stderr, "[PLANES] a plane goes down:%s from %.0f m, hits the ground after %.1f s\n", k_pl_type[p->type].name, (double)dist, (double)pk);
}

/* ---- a parachute flare: fired up from the ground, lights at its height, drifts down flickering, lights the clouds round it ---- */
static Pg *pg_alloc(void) { int i; for (i = 0; i < MAXPG; i++) if (!s_pg[i].on) { memset(&s_pg[i], 0, sizeof s_pg[i]); return &s_pg[i]; } return NULL; }

/* the crew of a plane that goes down far away: 1-5 parachutes (kind 2) open one after another, drift down with the wind and sway; seen as pale canopies on the sky only */
static void spawn_chutes(const float *pos)
{
    int near_c = v3len(pos) < 700.0f, n = near_c ? 1 + rand() % 3 : 1 + rand() % 5, i;     /* a second system for planes that go down close to him: fewer, and drawn large */
    float wind[2] = { frand(-3.5f, 3.5f), frand(-3.5f, 3.5f) };
    float pull = g_gpu_planes <= 1 ? 1.0f : 0.62f;      /* the crew comes down nearer the player (the low setting keeps every chute far away) */
    float farAz=atan2f(pos[1],pos[0]);
    for (i = 0; i < n; i++) {
        Pg *g = pg_alloc();
        if (!g) return;
        g->on = 1; g->kind = 2; g->k = near_c ? 1.0f : 0.0f;
        g->p[0] = pos[0] * pull + frand(-40.0f, 40.0f); g->p[1] = pos[1] * pull + frand(-40.0f, 40.0f); g->p[2] = pos[2] + frand(-15.0f, 10.0f);
        if (g_gpu_planes==1 && hypotf(g->p[0],g->p[1])<1300) {
            g->p[0]=1650*cosf(farAz)+frand(-50,50); g->p[1]=1650*sinf(farAz)+frand(-50,50);
            g->p[2]=fmaxf(g->p[2],420); g->k=0;
        }
        {   /* never land near the player: a close canopy ends up outside the real world */
            float hr = hypotf(g->p[0], g->p[1]);
            if (hr < 450.0f) { float s = hr > 1.0f ? 450.0f / hr : 0.0f; if (s > 0.0f) { g->p[0] *= s; g->p[1] *= s; } else { g->p[0] = 450.0f; } }
        }
        g->v[0] = wind[0] + frand(-0.6f, 0.6f); g->v[1] = wind[1] + frand(-0.6f, 0.6f); g->v[2] = -frand(4.5f, 6.5f);
        g->rad = frand(5.5f, 7.5f); g->ph = frand(0.0f, 6.28f);
        g->var = rand() % PL_NCHUTE; g->tint[0] = g->tint[1] = g->tint[2] = 1.0f;
        g->age = -(0.8f + (float)i * frand(0.8f, 2.4f));
        g->doom = g_gpu_planes>1 && wave.nearRate>.20f && wave.phase>=RISE && wave.phase<=EBB && rand()%100<45;
        if (g->doom) {                                  /* a burning canopy: the soldier is close to the player (100-300 m out, 180-320 m up) and falls fast, so his scream makes sense */
            int sc = pick_clip(SR_SCREAM);
            float ra = frand(0.0f, 6.2831853f), rr = frand(450.0f, 700.0f);
            g->p[0] = rr * cosf(ra); g->p[1] = rr * sinf(ra); g->p[2] = frand(180.0f, 320.0f);
            g->k = 1.0f;
            g->v[0] *= 0.4f; g->v[1] *= 0.4f; g->v[2] = -frand(30.0f, 44.0f);
            if (sc >= 0) sched_snd((double)(-g->age) + 0.3, sc, frand(0.30f, 0.50f), g->p);
        }
        g->trail_t = frand(0.0f, 0.1f);
        /* the life ends when the canopy reaches the ground, so a fast falling one is seen all the way down and does not fade out in the air */
        g->life = clampf((g->p[2] + 1.0f) / -g->v[2], g->doom ? 2.0f : 20.0f, 100.0f);
        if (s_log > 0) fprintf(stderr, "[PLANES] parachute %d of %d from %.0f m\n", i + 1, n, (double)v3len(pos));
    }
}

/* a bomber drops a chain of illuminating flares: 3-5 soft lights (white, some green or red) falling slowly, one after the other along a line */
static void spawn_flare_drop(void)
{
    float d = frand(700.0f, 2600.0f), az = view_az(1.7f, 0.25f), alt = frand(650.0f, 1000.0f), dir = frand(0.0f, 6.2831853f);
    int n = 3 + rand() % 3, i;
    for (i = 0; i < n; i++) {
        Pg *g = pg_alloc();
        if (!g) return;
        g->on = 1; g->kind = 0;
        g->p[0] = d * cosf(az) + cosf(dir) * i * 160.0f; g->p[1] = d * sinf(az) + sinf(dir) * i * 160.0f; g->p[2] = alt + frand(-40.0f, 40.0f);
        g->v[0] = frand(-4.0f, 4.0f); g->v[1] = frand(-4.0f, 4.0f); g->v[2] = -frand(5.5f, 8.0f);
        g->age = -(0.6f + i * frand(0.7f, 1.4f)); g->life = frand(22.0f, 38.0f); g->rad = frand(260.0f, 380.0f); g->k = 1.0f; g->ph = frand(0.0f, 6.28f);
        if (i == 0 || rand() % 3 == 0) { g->tint[0] = 1.0f; g->tint[1] = 1.0f; g->tint[2] = 1.0f; }
        else if (rand() & 1) { g->tint[0] = 0.55f; g->tint[1] = 1.0f; g->tint[2] = 0.55f; }
        else { g->tint[0] = 1.0f; g->tint[1] = 0.45f; g->tint[2] = 0.40f; }
    }
    { int b = pick_clip(SR_BOOM); if (b >= 0 && s_snd[b].dur < 3.0f) { float p[3] = { d * cosf(az), d * sinf(az), alt }; sched_snd(0.8f + d / 343.0f * 0.3f, b, frand(0.08f, 0.14f), p); } }
    if (s_log > 0) fprintf(stderr, "[PLANES] flare drop: %d flares, %.0f m away\n", n, (double)d);
}

/* Bastogne: a C-47 of the supply formations drops its load, a string of coloured crate parachutes (the colours told the paratroopers what was in them) */
static void spawn_supply_drop(void)
{
    /* Keep a single transport on a level crossing. Its own clock releases each crate. */
    for(int i=0;i<MAXP;i++) if(s_p[i].on && s_p[i].cargo) return;
    Plane *p=p_alloc();
    if (!p) return;
    float az=view_az(1.1f,.15f), side=(rand()&1)?1.f:-1.f;
    float d=g_gpu_planes==1?frand(1750,2300):frand(620,1100);
    p->on=p->kind=1; p->type=T_C47; p->life=37; p->scale=2.4f;
    p->v[0]=-sinf(az)*side*78; p->v[1]=cosf(az)*side*78;
    p->p[0]=cosf(az)*d-18*p->v[0]; p->p[1]=sinf(az)*d-18*p->v[1];
    p->p[2]=frand(320,450); p->dist0=d;
    p->cargo=g_gpu_planes==1?3:4+rand()%4; p->dropAt=14;
    p->wind[0]=frand(-3,3); p->wind[1]=frand(-3,3);
    p->snd=play_clip(pick_clip(SR_ENGINE),0,NULL,1,1);
}

static void release_crate(Plane *p)
{
    static const float pal[6][3] = { { 1.0f, 0.35f, 0.30f }, { 1.0f, 0.85f, 0.25f }, { 0.35f, 0.55f, 1.0f }, { 0.40f, 0.95f, 0.45f }, { 1.0f, 1.0f, 1.0f }, { 1.0f, 0.55f, 0.15f } };
    Pg *g=pg_alloc();
    if (!g) {p->dropAt+=1;return;}
    --p->cargo;
    p->dropAt+=frand(.8f,1.25f);
    g->on=g->crate=1; g->kind=2; g->var=rand()%PL_NCHUTE;
    memcpy(g->tint,pal[rand()%6],sizeof g->tint);
    memcpy(g->p,p->p,sizeof g->p);
    g->p[2]-=6;
    g->v[0]=p->wind[0]; g->v[1]=p->wind[1]; g->v[2]=-frand(5.8f,7.2f);
    g->rad=6; g->ph=frand(0,6.28f); g->life=g->p[2]/-g->v[2];


}

static void spawn_flare(void)
{
    float d = frand(500.0f, 2400.0f), az = view_az(1.7f, 0.25f), alt = frand(550.0f, 900.0f), up = 300.0f, delay = alt / up;
    Pg *g = pg_alloc();
    Trc *t = tr_alloc();
    int b = pick_clip(SR_BOOM);
    if (!g) return;
    g->on = 1; g->kind = 0;
    g->p[0] = d * cosf(az); g->p[1] = d * sinf(az); g->p[2] = alt;
    g->v[0] = frand(-6.0f, 6.0f); g->v[1] = frand(-6.0f, 6.0f); g->v[2] = -frand(5.5f, 8.0f);
    g->age = -delay; g->life = frand(30.0f, 48.0f); g->rad = frand(330.0f, 480.0f); g->k = 1.0f; g->ph = frand(0.0f, 6.28f);
    if (t) {                                            /* the climb: a short white-yellow streak up from the ground */
        t->on = 1; t->age = 0.0f; t->life = delay; t->len = 38.0f; t->kind = 2; t->wid = 0.8f;
        t->p[0] = g->p[0]; t->p[1] = g->p[1]; t->p[2] = -1.5f; t->v[0] = 0.0f; t->v[1] = 0.0f; t->v[2] = up;
    }
    if (b >= 0 && s_snd[b].dur < 3.0f) sched_snd(delay + d / 343.0f * 0.3f, b, frand(0.10f, 0.16f), g->p);
    if (s_log > 0) fprintf(stderr, "[PLANES] flare: %.0f m away, lights at %.0f m, %.0f s\n", (double)d, (double)alt, (double)g->life);
}

/* the glow of a fire behind the horizon (a burning town or harbour): a wide orange light on the low sky and the cloud bases, flickering slowly */
static void spawn_fire_glow(void)
{
    float d = frand(4500.0f, 9000.0f), az = view_az(1.7f, 0.3f);
    Pg *g = pg_alloc();
    if (!g) return;
    g->on = 1; g->kind = 1;
    g->p[0] = d * cosf(az); g->p[1] = d * sinf(az); g->p[2] = d * frand(0.0f, 0.02f) + 20.0f;
    g->age = 0.0f; g->life = frand(90.0f, 200.0f); g->rad = frand(900.0f, 1800.0f); g->k = frand(0.30f, 0.50f); g->ph = frand(0.0f, 6.28f);
    if (s_log > 0) fprintf(stderr, "[PLANES] fire glow: az %.0f at %.0f m, %.0f s\n", (double)(az * 57.3f), (double)d, (double)g->life);
}

/* a battery far away firing (a volley of flashes at the horizon, their thuds a moment later and faint; the delay is capped, the true 343 m/s at this range would be 20+ s) */
static void spawn_far_battery(void)
{
    float d = frand(6000.0f, 12000.0f), az = view_az(1.7f, 0.3f);
    int n = 3 + rand() % 6, i, b = pick_clip(SR_BOOM);
    float t0 = 0.0f;
    for (i = 0; i < n; i++) {
        float a2 = az + frand(-0.12f, 0.12f), q[3], rad = frand(300.0f, 600.0f);
        t0 += frand(0.25f, 0.9f);
        q[0] = d * cosf(a2); q[1] = d * sinf(a2); q[2] = d * frand(0.0f, 0.025f);
        spawn_glow(q, rad, frand(0.55f, 0.9f), frand(0.30f, 0.5f), t0);
        if (b >= 0 && rand() % 3 != 0) sched_snd(t0 + 1.2f + frand(0.0f, 1.6f), b, frand(0.05f, 0.12f), q);
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] far battery: %d flashes at az %.0f, %.0f m\n", n, (double)(az * 57.3f), (double)d);
}

/* ---- a dogfight: an Allied and an Axis fighter, one chasing the other; the chased one weaves, the chaser leads it and fires bursts of tracer. Now and then the target is hit and goes down. ---- */
static void spawn_dogfight(int nearp)
{
    Plane *a = p_alloc(), *b;
    const int over = nearp == 2;                         /* 2: a fight that crosses right over his head: both planes arrive from far back and the chaser opens fire as they pass above him */
    float D = nearp ? frand(70.0f, 150.0f) : frand(900.0f, 2000.0f), az = view_az(1.2f, 0.1f), alt = nearp ? frand(55.0f, 100.0f) : frand(500.0f, 1100.0f), hd = frand(0.0f, 6.2831853f), spd = frand(115.0f, 150.0f), h[3], T[3], sc;
    int ally_chases = rand() & 1, ta, tx, i, slot_a, slot_b;
    int below = 0, hiw = s_hiwar && !nearp;
    if (hiw) {                                           /* the high war: the fight is 2.6-5 km away and well up in the sky, anywhere round him */
        float dd = frand(2600.0f, 5000.0f), el = frand(0.45f, 1.15f);
        D = dd * cosf(el); alt = dd * sinf(el); az = frand(0.0f, 6.2831853f); spd = frand(150.0f, 200.0f);
    }
    if (over) nearp = 1;
    if (s_night && !nearp && !hiw && rand() % 100 < 45) { ally_chases = 0; below = 1; }       /* a night fighter climbs on its victim from below */
    if (!a) return;
    a->on = 1;                                          /* reserve it so the second allocation gets another slot */
    b = p_alloc();
    if (!b) { a->on = 0; return; }
    b->on = 1;
    slot_a = (int)(a - s_p); slot_b = (int)(b - s_p);
    ta = ally_fighter(); tx = T_BF109;
    T[0] = D * cosf(az); T[1] = D * sinf(az); T[2] = alt;
    if (over) { T[0] = frand(-25.0f, 25.0f); T[1] = frand(-25.0f, 25.0f); T[2] = frand(70.0f, 110.0f); spd = frand(125.0f, 150.0f); }
    h[0] = cosf(hd); h[1] = sinf(hd); h[2] = 0.0f;
    sc = nearp ? 2.0f : 1.6f + (hiw ? v3len(T) : D) * 0.0017f;
    for (i = 0; i < 2; i++) {                            /* i 0 = the chaser, 1 = the target */
        Plane *p = i ? b : a;
        int ax = ally_chases ? (i == 1) : (i == 0);      /* is this plane the Axis one */
        float back = over ? (i ? 430.0f : 540.0f) : i ? 0.0f : nearp ? 110.0f : 260.0f;
        memset(p, 0, sizeof *p);
        p->on = 1; p->kind = 0; p->type = ax ? tx : ta; p->scale = sc; p->ghost = !s_prof->sprites;
        p->p[0] = T[0] - h[0] * back + (i ? 0.0f : frand(-25.0f, 25.0f)); p->p[1] = T[1] - h[1] * back; p->p[2] = T[2] + (i ? 0.0f : frand(-30.0f, 30.0f));
        p->v[0] = h[0] * spd; p->v[1] = h[1] * spd; p->v[2] = 0.0f;
        p->dfn = nearp; p->hiw = hiw; p->df = i ? 2 : 1; p->mate = (i ? slot_a : slot_b) + 1;
        p->dfl = frand(30.0f, 55.0f); p->life = p->dfl + 12.0f;
        p->bank_t = frand(0.0f, 6.28f); p->dist0 = D; p->wt = frand(0.5f, 2.0f); p->wd = (rand() & 1) ? 1.0f : -1.0f; p->ft = over ? (i ? 4.0f : frand(2.4f, 3.2f)) : frand(2.0f, 5.0f);
    }
    if (below) {
        a->p[2]-=frand(160,220); a->under=1; a->ft=3;
        a->v[2]=32; b->type=T_C47; b->scale*=.86f;
    }
    {   /* the chaser's engine, if the voice bank has room */
        int e = pick_clip(SR_ENGINE), busy = 0;
        for (i = 0; i < MAXP; i++) if (s_p[i].on && s_p[i].snd) busy++;
        if (e >= 0 && busy < (nearp ? 14 : 8)) {
            SndClip *sc2 = snd_get(e);
            if (sc2) a->snd = xa2_pl_play(sc2->pcm, sc2->frames, 0.0f, 0.0f, frand(1.05f, 1.25f), 1);
        }
        if (nearp && busy < 12) {                       /* a close fight: the target's engine as well, a different one and pitch, so the two are heard */
            int e2 = pick_clip(SR_ENGINE);
            SndClip *sc3 = e2 >= 0 ? snd_get(e2) : NULL;
            if (sc3) b->snd = xa2_pl_play(sc3->pcm, sc3->frames, 0.0f, 0.0f, frand(0.9f, 1.05f), 1);
        }
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] dogfight: %s chases %s, at %.0f m, %.0f s\n", k_pl_type[a->type].name, k_pl_type[b->type].name, (double)D, (double)a->dfl);
}

/* turn a plane's heading toward a wanted direction at a limited rate (radians per second); keeps the speed */
static void df_turn(Plane *p, const float *want, float rate, float dt)
{
    float sp = v3len(p->v), h[3], c, ang, st, h2[3], dpsi;
    if (sp < 1.0f) return;
    h[0] = p->v[0] / sp; h[1] = p->v[1] / sp; h[2] = p->v[2] / sp;
    c = clampf(v3dot(h, want), -1.0f, 1.0f);
    ang = acosf(c);
    if (ang < 1e-4f) return;
    st = rate * dt;
    if (st > ang) st = ang;
    {
        float k = st / ang;                            /* a straight blend then renormalised: close enough at these small steps */
        h2[0] = h[0] + (want[0] - h[0]) * k; h2[1] = h[1] + (want[1] - h[1]) * k; h2[2] = h[2] + (want[2] - h[2]) * k;
    }
    v3norm(h2);
    if (h2[2] > 0.35f) { h2[2] = 0.35f; v3norm(h2); }  /* a fighter does not climb like a rocket */
    if (h2[2] < -0.45f) { h2[2] = -0.45f; v3norm(h2); }
    dpsi = atan2f(h[0] * h2[1] - h[1] * h2[0], h[0] * h2[0] + h[1] * h2[1]) / dt;
    p->turn += (dpsi - p->turn) * clampf(dt * 5.0f, 0.0f, 1.0f);
    p->v[0] = h2[0] * sp; p->v[1] = h2[1] * sp; p->v[2] = h2[2] * sp;
}

static void df_fire(Plane *p, const Plane *q, const float *h)
{
    Trc *t = tr_alloc();
    float aim[3], D, sp = 800.0f;
    int j;
    if (!t) return;
    for (j = 0; j < 3; j++) aim[j] = q->p[j] - p->p[j];
    D = v3len(aim);
    for (j = 0; j < 3; j++) aim[j] = q->p[j] + q->v[j] * (D / sp) * 0.8f - p->p[j] + frand(-9.0f, 9.0f);
    v3norm(aim);
    {   float k = clampf(v3len(p->p) / 1500.0f, 1.0f, 3.5f);      /* far fights: longer, thicker tracers so they are still seen */
        t->on = 1; t->age = 0.0f; t->life = clampf(D / sp + 0.5f, 0.6f, 2.0f); t->len = 13.0f * k; t->kind = 2; t->wid = 0.9f * k; }
    for (j = 0; j < 3; j++) { t->p[j] = p->p[j] + h[j] * 12.0f; t->v[j] = aim[j] * sp + p->v[j]; }
}

/* the hit: the target starts to burn and goes down (the same state as the falling plane) */
static void plane_blast(Plane *q)
{
    float c[3] = { q->p[0], q->p[1], q->p[2] };
    int b = s_nrole[SR_BLAST] ? pick_clip(SR_BLAST) : pick_clip(SR_BOOM);
    float dd = clampf(v3len(c) / 1500.0f, 1.0f, 3.0f);        /* a far hit is drawn larger so it still reads in the sky */
    spawn_glow(c, 650.0f * dd, 1.0f, 2.6f, 0.0f);
    if (!q->ghost) {
        spawn_fx(4, c, 40.0f * dd, 95.0f * dd, 0.9f, 2.6f, 0, 0, 1.0f, NULL);
        spawn_fx(0, c, 50.0f * dd, 120.0f * dd, 0.5f, 5.0f, 22, 1, 0.9f, NULL);
    }
    if (b >= 0) sched_snd(0.4 + (double)v3len(c) / 343.0 * 0.6, b, clampf(1.2f - v3len(c) / 3500.0f, 0.3f, 0.9f), c);
    {   /* wreckage: glowing pieces fly out and arc down */
        int nd = 6 + rand() % 7, i;
        for (i = 0; i < nd; i++) {
            Trc *t = tr_alloc();
            float a = frand(0.0f, 6.2831853f), sp = frand(25.0f, 85.0f);
            if (!t) break;
            t->on = 1; t->kind = 0; t->age = 0.0f; t->life = frand(3.0f, 6.0f); t->len = frand(5.0f, 12.0f); t->wid = frand(0.8f, 1.3f); t->grav = frand(22.0f, 34.0f);
            t->p[0] = c[0]; t->p[1] = c[1]; t->p[2] = c[2];
            t->v[0] = q->v[0] * 0.6f + cosf(a) * sp; t->v[1] = q->v[1] * 0.6f + sinf(a) * sp; t->v[2] = frand(-5.0f, 55.0f);
        }
    }
}

static void df_down(Plane *q)
{
    if (q->limp) return;
    if (g_gpu_planes==1 && hypotf(q->p[0],q->p[1])<1450) return;
    int clip = pick_clip(SR_FALL);
    float pk = 12.0f;
    plane_blast(q);                                             /* the hit: a blast in the air, then the wreck burns and falls */
    if (!q->hz && rand() % 100 < 40) spawn_chutes(q->p);       /* the crew bail out only now and then: far ones small, near ones large */
    pk = clampf(q->p[2] / (v3len(q->p) < 300.0f ? frand(55.0f, 80.0f) : frand(110.0f, 160.0f)), 1.6f, 9.0f);       /* the wreck dives fast; the closer to him, the faster it reaches the ground */
    if (q->snd) { xa2_pl_stop(q->snd); q->snd = 0; }
    q->df = 0; q->mate = 0; q->kind = 2; q->age = 0.0f; q->crash_t = pk; q->life = pk + 0.2f; q->bank = 1.1f; q->bank_t = 0.0f; q->smoke_t = 0.0f;
    q->v[0] *= 0.5f; q->v[1] *= 0.5f; q->v[2] = -(q->p[2] > 40.0f ? q->p[2] : 40.0f) / pk;
    if (clip >= 0) {
        SndClip *sc = snd_get(clip);
        float dir[3] = { q->p[0], q->p[1], q->p[2] };
        v3norm(dir);
        q->vol = clampf(1.1f - v3len(q->p) / 3200.0f, 0.3f, 0.9f);
        if (sc) { int sk = s_snd[clip].pk > pk ? (int)((s_snd[clip].pk - pk) * 32000.0f) : 0; if (sk > sc->frames - 8000) sk = 0; q->snd = xa2_pl_play(sc->pcm + sk, sc->frames - sk, q->vol * master(), pan_of(dir), 1.0f, 0); }
        if (q->snd) voice_set(q->snd, q->vol * master(), dir, 1.0f);
    }
}

/* the metal ricochet: the whole recording (rounds ringing off a fighter's skin), not a cut of it. It plays only while a close dogfight pair is
 * 50-250 m away, and its volume follows that distance: the nearer the two fighters fire at each other, the clearer the ringing. */
static int   s_ric_h, s_ric_pl;
static float s_ric_p[3];
static double s_next_ric;
static void ricochet_play(const float *pos, int slot)
{
    if(g_gpu_planes==1) return;
    int clip = pick_clip(SR_HIT);
    SndClip *c;
    float dir[3], dist = v3len(pos);
    if (clip < 0 || s_t < s_next_ric || dist < 50.0f || dist > 250.0f) return;
    c = snd_get(clip);
    if (!c) return;
    if (s_ric_h && xa2_pl_busy(s_ric_h)) xa2_pl_stop(s_ric_h);
    dir[0] = pos[0]; dir[1] = pos[1]; dir[2] = pos[2];
    v3norm(dir);
    s_ric_h = xa2_pl_play(c->pcm, c->frames, 0.9f * master(), pan_of(dir), 1.0f, 0);
    s_ric_pl = slot + 1;
    memcpy(s_ric_p, pos, sizeof s_ric_p);
    s_next_ric = s_t + (double)clampf(s_snd[clip].dur * 0.85f, 2.0f, 8.0f) + (double)frand(0.5f, 2.0f);
}

static void df_steer(Plane *p, float dt)
{
    Plane *q = p->mate ? &s_p[p->mate - 1] : NULL;
    float want[3], hh = sqrtf(p->p[0] * p->p[0] + p->p[1] * p->p[1]), sp = v3len(p->v);
    if (!q || !q->on || (!q->df && !q->dfb) || q->kind != 0) {          /* the other one is gone: fly off */
        p->df = 0; p->mate = 0; p->life = p->age + 9.0f;
        return;
    }
    p->dfl -= dt;
    if (p->dfl <= 0.0f) { p->df = 0; p->mate = 0; p->life = p->age + 10.0f; return; }
    if (p->df == 1) {                                       /* the chaser: lead pursuit */
        float d[3] = { q->p[0] - p->p[0], q->p[1] - p->p[1], q->p[2] - p->p[2] }, D = v3len(d), h[3], lead = clampf(D / (sp > 1.0f ? sp : 120.0f), 0.0f, 1.5f) * 0.6f;
        want[0] = d[0] + q->v[0] * lead; want[1] = d[1] + q->v[1] * lead; want[2] = d[2] + q->v[2] * lead;
        if(p->under && p->age<2.5f) want[2]*=.48f;
        v3norm(want);
        if (p->p[2] < (p->dfn ? 40.0f : p->hiw ? 1000.0f : 220.0f) && want[2] < 0.1f) { want[2] = 0.1f; v3norm(want); }
        df_turn(p, want, 0.50f, dt);
        h[0] = p->v[0] / sp; h[1] = p->v[1] / sp; h[2] = p->v[2] / sp;
        d[0] /= (D > 1.0f ? D : 1.0f); d[1] /= (D > 1.0f ? D : 1.0f); d[2] /= (D > 1.0f ? D : 1.0f);
        {
            float ang = acosf(clampf(v3dot(h, d), -1.0f, 1.0f));
            p->ft -= dt;
            if (p->burst > 0.0f) {
                if (p->ft <= 0.0f) {                         /* one round every 70 ms */
                    df_fire(p, q, h);
                    p->burst -= 1.0f; p->ft = 0.07f;
                    if (D < 900.0f && ang < 0.07f && ++q->hits > (q->dfb ? 40.0f : 16.0f) + (float)(rand() % 14)) { df_down(q); p->df = 0; p->mate = 0; p->life = p->age + 12.0f; return; }
                    if (p->burst <= 0.0f) p->ft = frand(1.0f, 2.4f);
                }
            } else if (p->ft <= 0.0f && D < 1600.0f && ang < 0.17f) {
                int a = s_nrole[SR_MG] ? pick_clip(SR_MG) : pick_clip(SR_AA);
                p->burst = (float)(8 + rand() % 9); p->ft = 0.0f;
                if (p->dfn && s_nrole[SR_WHIZ] && rand() % 100 < 60) sched_snd(0.25, pick_clip(SR_WHIZ), frand(0.5f, 0.9f), p->p);       /* rounds going past his ear */
                if (p->dfn) {                                   /* a close fight: a second gun layer, and the metal ricochet while the pair is 50-250 m away */
                    if (s_nrole[SR_MG]) sched_snd(0.35, pick_clip(SR_MG), frand(0.5f, 0.8f), p->p);
                    ricochet_play(q->p, (int)(q - s_p));
                }
                if (a >= 0 && s_snd[a].dur < 17.0f && rand() % 100 < 90) sched_snd(p->dfn ? 0.05f : 0.3f + D / 343.0f * 0.25f, a, p->dfn ? frand(0.65f, 0.95f) : frand(0.35f, 0.6f), p->p);     /* the guns of a fight: loud when it is close */
            }
        }
    } else {                                               /* the target: breaks left and right, dives and climbs, stays over the player's sky */
        float h[3] = { p->v[0] / sp, p->v[1] / sp, p->v[2] / sp }, a, ca, sa;
        p->wt -= dt;
        if (p->wt <= 0.0f) { p->wd = -p->wd; p->wt = frand(1.5f, 3.6f); }
        a = p->wd * 0.9f; ca = cosf(a); sa = sinf(a);
        want[0] = h[0] * ca - h[1] * sa; want[1] = h[0] * sa + h[1] * ca; want[2] = h[2] + 0.25f * sinf(p->age * 0.9f);
        if (hh > (p->dfn ? 170.0f : p->hiw ? 3800.0f : 2600.0f)) { want[0] += -p->p[0] / hh * 1.6f; want[1] += -p->p[1] / hh * 1.6f; }
        if (p->p[2] < (p->dfn ? 55.0f : p->hiw ? 1200.0f : 300.0f)) want[2] += 0.5f;
        if (p->p[2] > (p->dfn ? 150.0f : p->hiw ? 4300.0f : 1500.0f)) want[2] -= 0.4f;
        v3norm(want);
        df_turn(p, want, 0.75f, dt);
    }
}

static void plane_end(Plane *p)
{
    if (p->snd) xa2_pl_stop(p->snd);
    p->snd = 0;
    p->on = 0;
}

/* ---- smoke columns: where a plane crashed, a black column of smoke rises for a minute or more ---- */
typedef struct { int on; float p[3], t, life, next; } Smk;
#define MAXSMK 6
static Smk s_sm[MAXSMK];
static void spawn_smoke_col(const float *pos)
{
    int i;
    if (!s_prof->sprites || v3len(pos) < 150.0f) return;
    for (i = 0; i < MAXSMK; i++)
        if (!s_sm[i].on) {
            s_sm[i].on = 1; s_sm[i].p[0] = pos[0]; s_sm[i].p[1] = pos[1]; s_sm[i].p[2] = 4.0f;
            s_sm[i].t = 0.0f; s_sm[i].life = frand(50.0f, 100.0f); s_sm[i].next = 1.0f;
            return;
        }
}

/* a damaged fighter limping home: slow, trailing black smoke and a little flame, its engine labouring */
static void spawn_limper(void)
{
    Plane *p = p_alloc();
    float dc = frand(380.0f, 900.0f), az = view_az(1.3f, 0.12f), el = frand(0.18f, 0.45f), side = (rand() & 1) ? 1.0f : -1.0f, speed = frand(70.0f, 90.0f), c[3], f[3], pk = 3.0f, dur = 12.0f;
    int clip = pick_clip(SR_FLYBY);
    SndClip *sc;
    if (!p || !s_prof->sprites) return;
    if (clip >= 0) { pk = s_snd[clip].pk; dur = s_snd[clip].dur; }
    if (g_gpu_planes==1) dc=frand(1550,2200);
    c[0] = dc * cosf(el) * cosf(az); c[1] = dc * cosf(el) * sinf(az); c[2] = dc * sinf(el);
    f[0] = -sinf(az) * side; f[1] = cosf(az) * side; f[2] = 0;
    v3norm(f);
    p->on = 1; p->kind = 0; p->limp = 1; p->type = (rand() & 1) ? ally_fighter() : s_prof->fighters[rand() % s_prof->nf]; p->scale = 2.4f;
    p->v[0] = f[0] * speed; p->v[1] = f[1] * speed; p->v[2] = f[2] * speed;
    p->p[0] = c[0] - p->v[0] * pk; p->p[1] = c[1] - p->v[1] * pk; p->p[2] = c[2] - p->v[2] * pk;
    p->life = (dur > 0.5f ? dur : 12.0f) + 6.0f; p->bank = frand(-0.3f, 0.3f); p->bank_t = frand(0.0f, 6.28f); p->dist0 = dc;
    sc = clip >= 0 ? snd_get(clip) : NULL;
    if (sc) {
        float dir[3] = { c[0], c[1], c[2] };
        v3norm(dir);
        p->vol = clampf(1.2f - dc / 1700.0f, 0.38f, 1.0f) * 0.8f;
        p->snd = xa2_pl_play(sc->pcm, sc->frames, p->vol * master(), pan_of(dir), 0.86f, 0);      /* lower pitch: a sick engine */
        if (p->snd) voice_set(p->snd, p->vol * master(), dir, 1.0f);
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] limping plane: %.0f m\n", (double)dc);
}

/* Short downward streaks anchored to the actual light which illuminated this sprite. */
static void reply_streaks(const Plane *p,const float end[3])
{
    for(int j=0;j<6;j++){
        Trc *t=tr_alloc();
        if(!t) break;
        float delay=j*.115f;
        t->on=1; t->kind=2; t->age=-delay; t->wid=.94f;
        for(int k=0;k<3;k++){
            t->p[k]=p->p[k]+delay*p->v[k];
            t->v[k]=end[k]-t->p[k];
        }
        t->life=clampf(v3len(t->v)/1200,.42f,2.5f);
        t->len=v3len(t->v)*.043f/t->life;
        for(int k=0;k<3;k++) t->v[k]/=t->life;
    }
}

static void spawn_bomber_fire(void)
{
    int i, nb = 0, pick = -1, nt = 0, n, j, mg;
    float tp[3] = { 0.0f, 0.0f, 0.0f }, aim[3], h[3], D, sp = 800.0f, bp[3];
    for (i = 0; i < MAXP; i++)
        if (s_p[i].on && s_p[i].kind == 1 && s_p[i].type==T_HE111 && !s_p[i].hz && !s_p[i].ghost && v3len(s_p[i].p) < 4500.0f && s_p[i].p[2] > 150.0f) { if (rand() % ++nb == 0) pick = i; }
    if (pick < 0) return;

    for (i = 0; i < MAXP; i++)
        if (s_p[i].on && s_p[i].kind == 0 && !s_p[i].ghost && s_p[i].df && is_axis(s_p[i].type)!=is_axis(s_p[pick].type) && v3len(s_p[i].p) < 3500.0f) {
            float d[3] = { s_p[i].p[0] - s_p[pick].p[0], s_p[i].p[1] - s_p[pick].p[1], s_p[i].p[2] - s_p[pick].p[2] };
            if (v3len(d) > 250.0f && v3len(d) < 2500.0f && rand() % ++nt == 0) { tp[0] = s_p[i].p[0]; tp[1] = s_p[i].p[1]; tp[2] = s_p[i].p[2]; }
        }
    if (nt == 0) return;
    bp[0] = s_p[pick].p[0]; bp[1] = s_p[pick].p[1]; bp[2] = s_p[pick].p[2];
    h[0] = s_p[pick].v[0]; h[1] = s_p[pick].v[1]; h[2] = s_p[pick].v[2]; v3norm(h);
    n = 8 + rand() % 9;
    for (j = 0; j < n; j++) {
        Trc *t = tr_alloc();
        int k;
        if (!t) break;
        for (k = 0; k < 3; k++) aim[k] = tp[k] - bp[k] + frand(-30.0f, 30.0f);
        D = v3len(aim);
        v3norm(aim);
        t->on = 1; t->age = -(float)j * 0.07f; t->life = clampf(D / sp + 0.5f, 0.6f, 2.2f); t->len = 13.0f; t->kind = 2; t->wid = 0.9f;
        for (k = 0; k < 3; k++) { t->p[k] = bp[k]; t->v[k] = aim[k] * sp + s_p[pick].v[k]; }
    }
    mg = s_nrole[SR_MG] ? pick_clip(SR_MG) : pick_clip(SR_AA);
    if (mg >= 0 && s_snd[mg].dur < 17.0f) sched_snd((double)v3len(bp) / 343.0 * 0.3 + 0.05, mg, clampf(0.55f - v3len(bp) / 9000.0f, 0.15f, 0.5f), bp);
    if (s_log > 0) fprintf(stderr, "[PLANES] bomber fire: %d rounds\n", n);
}

/* a red signal flare fired from the ground by a survivor: a short climb, then a small red light that drifts down */
static void spawn_rescue_flare(void)
{
    float d = frand(250.0f, 1100.0f), az = view_az(1.7f, 0.25f), alt = frand(180.0f, 320.0f), up = 160.0f, delay = alt / up;
    Pg *g = pg_alloc();
    Trc *t = tr_alloc();
    if (!g) return;
    g->on = 1; g->kind = 0;
    g->p[0] = d * cosf(az); g->p[1] = d * sinf(az); g->p[2] = alt;
    g->v[0] = frand(-3.0f, 3.0f); g->v[1] = frand(-3.0f, 3.0f); g->v[2] = -frand(3.0f, 5.0f);
    g->age = -delay; g->life = frand(10.0f, 16.0f); g->rad = frand(130.0f, 210.0f); g->k = 1.0f; g->ph = frand(0.0f, 6.28f);
    g->tint[0] = 1.0f; g->tint[1] = 0.22f; g->tint[2] = 0.18f;
    if (t) {
        t->on = 1; t->age = 0.0f; t->life = delay; t->len = 22.0f; t->kind = 3; t->wid = 0.7f;
        t->p[0] = g->p[0]; t->p[1] = g->p[1]; t->p[2] = -1.5f; t->v[0] = 0.0f; t->v[1] = 0.0f; t->v[2] = up;
    }
    { int b = pick_clip(SR_BOOM); if (b >= 0 && s_snd[b].dur < 3.0f) sched_snd(delay + d / 343.0f * 0.3f, b, frand(0.08f, 0.14f), g->p); }
    if (s_log > 0) fprintf(stderr, "[PLANES] rescue flare: %.0f m\n", (double)d);
}

/* an interception: a German fighter dives on a lone bomber, the bomber's gunners fire back, and an Allied escort dives on the German */
static void spawn_intercept(void)
{
    Plane *a = p_alloc(), *b, *e;
    float D = frand(900.0f, 1800.0f), az = view_az(1.2f, 0.1f), alt = frand(500.0f, 900.0f), hd = frand(0.0f, 6.2831853f), h[3], T[3], sc, dfl = frand(28.0f, 42.0f);
    int i, sa, sb;
    if (!a || !s_prof->sprites) { if (a) a->on = 0; return; }
    a->on = 1;
    b = p_alloc();
    if (!b) { a->on = 0; return; }
    b->on = 1;
    e = p_alloc();
    if (!e) { a->on = 0; b->on = 0; return; }
    e->on = 1;
    sa = (int)(a - s_p); sb = (int)(b - s_p);
    T[0] = D * cosf(az); T[1] = D * sinf(az); T[2] = alt;
    h[0] = cosf(hd); h[1] = sinf(hd); h[2] = 0.0f;
    sc = 1.6f + D * 0.0017f;
    for (i = 0; i < 3; i++) {                            /* 0 the bomber, 1 the German attacker, 2 the Allied escort */
        Plane *p = i == 0 ? b : i == 1 ? a : e;
        float back = i == 0 ? 0.0f : i == 1 ? 230.0f : 440.0f, spd = i == 0 ? frand(88.0f, 105.0f) : i == 1 ? frand(135.0f, 150.0f) : frand(140.0f, 155.0f);
        memset(p, 0, sizeof *p);
        p->on=1; p->kind=0; p->type=i==0?s_prof->cruisers[rand()%s_prof->nc]:
            ((i==1)==is_axis(b->type)?ally_fighter():T_BF109);
        p->scale = i == 0 ? sc * 0.9f : sc;
        p->p[0] = T[0] - h[0] * back; p->p[1] = T[1] - h[1] * back; p->p[2] = T[2] + (i == 0 ? 0.0f : frand(20.0f, 60.0f));
        if (i==1 && s_night && rand()%2) {p->p[2]=alt-190; p->under=1;}
        p->v[0] = h[0] * spd; p->v[1] = h[1] * spd; p->v[2] = 0.0f;
        if(p->under) p->v[2]=32;
        if (i == 0) { p->dfb = 1; p->mate = sa + 1; }
        else { p->df = 1; p->mate = (i == 1 ? sb : sa) + 1; }
        p->dfl = dfl; p->life = dfl + 12.0f; p->bank_t = frand(0.0f, 6.28f); p->dist0 = D; p->wt = 1.0f; p->wd = 1.0f; p->ft = i == 0 ? frand(1.0f, 2.5f) : frand(1.5f, 3.5f);
    }
    {
        int en = pick_clip(SR_ENGINE), busy = 0;
        for (i = 0; i < MAXP; i++) if (s_p[i].on && s_p[i].snd) busy++;
        if (en >= 0 && busy < 8) { SndClip *sc2 = snd_get(en); if (sc2) a->snd = xa2_pl_play(sc2->pcm, sc2->frames, 0.0f, 0.0f, frand(1.05f, 1.25f), 1); }
    }
    if (s_log > 0) fprintf(stderr, "[PLANES] interception: %s attacked by %s, escort %s, %.0f m\n", k_pl_type[b->type].name, k_pl_type[a->type].name, k_pl_type[e->type].name, (double)D);
}

/* the bomber under attack: it flies straight and its gunners fire back at the chaser in bursts */
static void bomber_return_fire(Plane *p, float dt)
{
    Plane *q = p->mate ? &s_p[p->mate - 1] : NULL;
    float h[3], sp = v3len(p->v);
    if (!q || !q->on || q->kind != 0 || (!q->df && !q->dfb)) { p->dfb = 0; p->mate = 0; p->life = p->age + 12.0f; return; }
    p->dfl -= dt;
    if (p->dfl <= 0.0f) { p->dfb = 0; p->mate = 0; p->life = p->age + 12.0f; return; }
    if (sp < 1.0f) return;
    h[0] = p->v[0] / sp; h[1] = p->v[1] / sp; h[2] = p->v[2] / sp;
    p->ft -= dt;
    if (p->burst > 0.0f) {
        if (p->ft <= 0.0f) { if (p->type==T_HE111) df_fire(p, q, h); p->burst -= 1.0f; p->ft = 0.09f; if (p->burst <= 0.0f) p->ft = frand(1.2f, 3.0f); }
    } else if (p->type==T_HE111 && p->ft <= 0.0f) {
        int a = s_nrole[SR_MG] ? pick_clip(SR_MG) : pick_clip(SR_AA);
        float D = v3len(p->p);
        p->burst = (float)(6 + rand() % 7); p->ft = 0.0f;
        if (a >= 0 && s_snd[a].dur < 17.0f) sched_snd(0.2 + (double)D / 343.0 * 0.25, a, clampf(0.5f - D / 5000.0f, 0.15f, 0.5f), p->p);
    }
}

/* the extras that run every frame: smoke columns, a limping plane's smoke */
static void step_extras(float dt)
{
    int i;
    for (i = 0; i < MAXSMK; i++) {
        Smk *s = &s_sm[i];
        if (!s->on) continue;
        s->t += dt; s->next -= dt;
        if (s->t > s->life) { s->on = 0; continue; }
        if (s->next <= 0.0f) {
            float q[3] = { s->p[0] + frand(-12.0f, 12.0f), s->p[1] + frand(-12.0f, 12.0f), s->p[2] + frand(0.0f, 20.0f) };
            float sv[3] = { frand(-1.5f, 1.5f), frand(-1.5f, 1.5f), frand(9.0f, 14.0f) };
            s->next = 0.35f;
            spawn_fx(0, q, 22.0f, 95.0f, 0.0f, 14.0f, 30 + rand() % 12, 1, 0.8f * (1.0f - sstep(s->life - 12.0f, s->life, s->t)), sv);
        }
    }
    for (i = 0; i < MAXP; i++) {
        Plane *p = &s_p[i];
        if (!p->on || !p->limp || p->ghost) continue;
        p->smoke_t -= dt;
        if (p->smoke_t <= 0.0f) {
            float sv[3] = { frand(-2.0f, 2.0f), frand(-2.0f, 2.0f), frand(1.0f, 3.0f) };
            p->smoke_t = 0.10f;
            spawn_fx(0, p->p, 7.0f, 26.0f, 0.0f, 6.0f, 30 + rand() % 12, 1, 0.75f, sv);
            spawn_fx(1 + (rand() & 1), p->p, 7.0f, 11.0f, 1.0f, 0.28f, 12 + rand() % 6, 0, 0.95f, NULL);
        }
    }
}

static void fire_sound_events(void)
{
    int i;
    for (i = 0; i < MAXSND; i++)
        if (s_ev[i].on && s_t >= s_ev[i].at) {
            s_ev[i].on = 0;
            if (s_snd[s_ev[i].clip].role!=SR_SCREAM || wave.nearRate>0)
                play_clip(s_ev[i].clip, s_ev[i].vol, s_ev[i].dir, 1.0f, 0);
        }
}

static void step(float dt)
{
    int i, ncr = 0, nfly = 0, nhz = 0;
    static struct { double hz,sl,slf,fire,bat,sup,limp,bf,resc,intercept,over,df,nearFight,farTrail,hiDf,hiForm,hiFlak,hiClose; } timers;
    float m;
    if (dt <= 0.0f) return;
    s_t += (double)dt;
    m = g_gpu_planes == 1 ? 1.12f : g_gpu_planes == 2 ? 5.0f : 10.0f;     /* Few is what Many was in the first version */
    s_m=m;
    if (!s_started) {
        s_started = 1;
        memset(&wave,0,sizeof wave);
        wave.lastClip=-1;
        wave.az=atan2f(s_R[1][2],s_R[0][2]);
        wave.balloonAz=wave.bearing=wave.az;
        phase_begin(REST,frand(9,15));
        timers.hz=frand(1,4); timers.sl=frand(.3f,2); timers.slf=frand(.5f,3);
        timers.fire=frand(2,8); timers.bat=frand(8,20); timers.sup=frand(14,44);
        timers.limp=frand(35,100); timers.bf=frand(9,22); timers.resc=frand(20,70);
        timers.intercept=frand(25,65); timers.over=frand(20,40); timers.df=frand(8,16);
        timers.nearFight=frand(12,24); timers.farTrail=frand(4,12);
        timers.hiDf=frand(2,6); timers.hiForm=frand(2,7); timers.hiFlak=frand(1,4); timers.hiClose=frand(30,70);
        s_next.fly=frand(5,13); s_next.cruise=frand(1,4); s_next.aa=frand(8,20);
        s_next.boom=frand(4,12); s_next.flak=frand(8,20); s_next.fall=frand(40,90);
        s_next.test=s_t+2; s_next.gun=frand(8,16);
    }
    wave_step(dt);
    s_m=m*(.2f+.8f*(wave.nearRate>wave.hiRate?wave.nearRate:wave.hiRate));
    for (i = 0; i < MAXP; i++) {
        Plane *p = &s_p[i];
        if (!p->on) continue;
        p->age += dt;
        if (p->dfb) bomber_return_fire(p, dt);
        if (p->df) df_steer(p, dt);          /* a dogfight: the chaser leads its target and fires, the target weaves */
        if (p->lit>.54f && p->lamp && p->age>=p->replyAt && !p->limp &&
            p->kind!=2 && p->type!=T_C47 && p->type!=T_JU52 && v3len(p->p)>900 &&
            wave.phase>=RISE && wave.phase<=EBB) {
            Slt *light=&s_sl[p->lamp-1];
            if(light->on && p->litg>0) {
                const float *end=light->g;
                for(int j=0;j<MAXGUN;j++) if(s_gun[j].on && s_gun[j].tp==i+1 && rand()%2) {
                    end=s_gun[j].g; break;
                }
                reply_streaks(p,end);
                if(end==light->g && p->type==T_HE111 && light->hitAt==0 && rand()%100<28){
                    float v[3]={p->p[0]-end[0],p->p[1]-end[1],p->p[2]-end[2]};
                    light->hitAt=light->age+clampf(v3len(v)/1200,.42f,2.5f);
                    light->blackout=rand()%100<33;
                }
                p->replyAt=p->age+frand(6,11);
            }
        }
        p->lit += (p->litg - p->lit) * clampf(dt * 4.0f, 0.0f, 1.0f); p->litg = 0.0f;     /* held in a searchlight beam (the lamps set litg) */
        if (p->lit > 0.6f && !p->limp && !p->hz && !p->ghost && !p->strike && p->kind != 2) {
            p->flak_t -= dt;
            if (p->flak_t <= 0.0f) { spawn_flak(p->p); p->flak_t = frand(1.0f, 2.2f); }
            if (!p->gunned) { p->gunned = 1; spawn_gun(i, 0.0f); }
            if (p->cone_max <= 0.0f) p->cone_max = frand(3.5f, 8.0f);
            p->cone_t += dt;
            if (p->cone_t > p->cone_max) { p->cone_t = 0.0f; p->cone_max = 0.0f; p->df = 0; p->mate = 0; df_down(p); }     /* a shell finds it */
        }
        if (p->kind == 1 && !p->hz && (p->wv_a > 0.0f || p->sd_t != 0.0f)) p->turn = p->sd_t + p->wv_a * sinf(p->age * p->wv_p + p->bank_t);       /* a formation circling, escorts weaving */
        if ((p->hz || (p->kind == 1 && !p->df)) && p->turn != 0.0f) {      /* a curving heading: the velocity turns round the vertical */
            float c = cosf(p->turn * dt), s = sinf(p->turn * dt), vx = p->v[0], vy = p->v[1];
            p->v[0] = vx * c - vy * s; p->v[1] = vx * s + vy * c;
        }
        if (p->escortRadius>0 && p->kind==1) {
            float ang=p->escortAngle+p->age*.38f;
            float speed=hypotf(p->v[0],p->v[1]);
            float k=p->escortRadius*.38f*dt/fmaxf(speed,1);
            p->p[0]+=k*(-sinf(ang)*p->v[0]+cosf(ang)*p->v[1]);
            p->p[1]+=k*(-sinf(ang)*p->v[1]-cosf(ang)*p->v[0]);
        }
        p->p[0] += p->v[0] * dt; p->p[1] += p->v[1] * dt; p->p[2] += p->v[2] * dt;
        p->bank_t += dt;
        if (p->kind==1 && p->cargo && p->age>=p->dropAt) release_crate(p);
        if (p->sdive == 1 && p->p[2] < 170.0f) {            /* the Stuka's bomb bursts below it and it pulls out of the dive */
            float q[3] = { p->p[0] + p->v[0] * 0.7f, p->p[1] + p->v[1] * 0.7f, 6.0f };
            int bb = s_nrole[SR_BLAST] ? pick_clip(SR_BLAST) : pick_clip(SR_BOOM);
            p->sdive = 2;
            spawn_glow(q, clampf(v3len(q) * 1.2f, 350.0f, 1000.0f), 1.0f, 3.0f, 0.0f);
            if (!p->ghost) { spawn_fx(4, q, 50.0f, 110.0f, 0.9f, 3.0f, 0, 0, 1.0f, NULL); spawn_fx(0, q, 60.0f, 130.0f, 0.5f, 5.0f, 22, 1, 0.9f, NULL); }
            if (bb >= 0) sched_snd(0.3 + (double)v3len(q) / 343.0 * 0.6, bb, clampf(1.2f - v3len(q) / 3000.0f, 0.3f, 0.9f), q);
        }
        if (p->sdive == 2 && p->v[2] < 38.0f) p->v[2] += 240.0f * dt;
        if (p->hz) nhz++; else if (p->kind == 1) ncr++; else nfly++;
        if (p->kind == 2) {   /* burning: a flame and a smoke puff now and then, a last big blast at the ground */
            p->smoke_t -= dt;
            if (p->smoke_t <= 0.0f && p->age < p->crash_t) {
                float q[3] = { p->p[0], p->p[1], p->p[2] };
                p->smoke_t = 0.09f;
                if (!p->ghost) {
                    float sv[3] = { frand(-3.0f, 3.0f), frand(-3.0f, 3.0f), frand(2.0f, 6.0f) };
                    spawn_fx(0, q, 14.0f, 52.0f, 0.0f, 9.0f, 30 + rand() % 12, 1, 0.8f, sv);
                    spawn_fx(1 + (rand() & 1), q, 16.0f, 22.0f, 1.0f, 0.55f, 12 + rand() % 6, 0, 0.9f, NULL);
                }
            }
            if (p->age >= p->crash_t) {
                float q[3] = { p->p[0], p->p[1], p->p[2] < 5.0f ? 5.0f : p->p[2] };
                spawn_glow(q, clampf(v3len(q) * 1.2f, 350.0f, 1100.0f), 1.0f, 4.0f, 0.0f);
                if (!p->ghost) {
                    spawn_fx(4, q, 60.0f, 120.0f, 0.9f, 3.4f, 0, 0, 1.0f, NULL);
                    spawn_fx(0, q, 80.0f, 150.0f, 0.5f, 6.0f, 22, 1, 0.9f, NULL);
                    spawn_smoke_col(q);
                }
                plane_end(p);
                continue;
            }
        }
        if (p->age >= p->life || v3len(p->p) > (p->hz ? 28000.0f : 9000.0f)) { plane_end(p); continue; }
    }
    for (i = 0; i < MAXFX; i++) {
        Fx *f = &s_fx[i];
        if (!f->on) continue;
        f->age += dt;
        if (f->age < 0.0f) continue;
        f->p[0] += f->v[0] * dt; f->p[1] += f->v[1] * dt; f->p[2] += f->v[2] * dt;
        if (f->age > f->life) f->on = 0;
    }
    for (i = 0; i < MAXGL; i++) {
        Glow *g = &s_gl[i];
        if (!g->on) continue;
        g->age += dt;
        if (g->age > g->life) g->on = 0;
    }
    for (i = 0; i < MAXGUN; i++) {
        Gun *g = &s_gun[i];
        if (!g->on) continue;
        g->t += dt;
        if (g->tp && s_p[g->tp - 1].on) {
            memcpy(g->tpos, s_p[g->tp - 1].p, sizeof g->tpos); memcpy(g->tvel, s_p[g->tp - 1].v, sizeof g->tvel);
        } else {
            int k;
            g->tp = 0;
            for (k = 0; k < 3; k++) g->tpos[k] += g->tvel[k] * dt;
        }
        {
            float hx = g->tpos[0] - g->g[0], hy = g->tpos[1] - g->g[1], hz = g->tpos[2] - g->g[2];
            if (hz >= 0.6f * sqrtf(hx * hx + hy * hy)) g->eng = 1;          /* the plane is in the gun's steep cone: it fires */
            else if (g->eng || g->t > 14.0f) { g->on = 0; continue; }       /* it has left the cone (too low and far): this gun loses it */
            else { g->next = 0.0f; continue; }                              /* not yet there (a fresh pass still coming in): wait */
        }
        g->next -= dt;
        while (g->next <= 0.0f && g->t < g->dur) {
            gun_fire(g);
            if (g->pat == 1 && ++g->shots >= 4) { g->shots = 0; g->next += g->gap + frand(0.0f, 0.5f); }   /* bursts: a few shots, a pause */
            else g->next += g->gap;
        }
        if (g->t >= g->dur) g->on = 0;
    }
    for (i = 0; i < MAXTR; i++) {
        Trc *t = &s_tr[i];
        if (!t->on) continue;
        t->age += dt;
        if (t->age < 0.0f) continue;
        if (t->grav > 0.0f) {                                      /* wreckage: it arcs and falls, burning: a tiny flame and a smoke puff behind it, like a falling plane */
            t->v[2] -= t->grav * dt;
            t->fx_t -= dt;
            if (t->fx_t <= 0.0f && s_prof->sprites) {
                t->fx_t = frand(0.10f, 0.18f);
                spawn_fx(1 + (rand() & 1), t->p, 3.0f, 8.0f, 1.0f, 0.38f, 12 + rand() % 6, 0, 0.9f, NULL);
                spawn_fx(0, t->p, 3.0f, 10.0f, 0.0f, 3.2f, 30 + rand() % 12, 1, 0.7f, NULL);
            }
        }
        t->p[0] += t->v[0] * dt; t->p[1] += t->v[1] * dt; t->p[2] += t->v[2] * dt;
        if (t->age > t->life || t->p[2] > 3000.0f || (t->grav > 0.0f && t->p[2] < -5.0f)) t->on = 0;
    }
    for (i = 0; i < MAXPG; i++) {                         /* flares drift down and sway, fires just burn */
        Pg *g = &s_pg[i];
        if (!g->on) continue;
        g->age += dt;
        if (g->age > g->life) { g->on = 0; continue; }
        if (g->doom && (wave.phase==REST || wave.phase==TAIL || wave.phase==WARNING)) {
            g->doom=0; g->k=0; g->v[2]=-5.6f; g->life=g->age+g->p[2]/5.6f;
        }
        if (g->age > 0.0f && (g->kind == 0 || g->kind == 2)) {
            g->p[0] += (g->v[0] + sinf(g->age * 0.7f + g->ph) * (g->kind == 2 ? 0.8f : 3.0f)) * dt; g->p[1] += g->v[1] * dt; g->p[2] += g->v[2] * dt;
            if (g->kind == 2 && g->doom && !g->crate) {        /* a burning canopy drags the same flame and smoke the falling plane has */
                g->trail_t -= dt;
                if (g->trail_t <= 0.0f) {
                    float sv[3] = { frand(-1.5f, 1.5f), frand(-1.5f, 1.5f), frand(1.0f, 4.0f) };
                    g->trail_t = 0.11f;
                    spawn_fx(1 + (rand() & 1), g->p, 3.5f, 7.5f, 1.0f, 0.40f, 12 + rand() % 6, 0, 0.85f, NULL);
                    spawn_fx(0, g->p, 4.0f, 15.0f, 0.0f, 3.5f, 30 + rand() % 12, 1, 0.62f, sv);
                }
            }
            if (g->p[2] < (g->kind == 2 ? 1.0f : 60.0f)) g->on = 0;
        }
    }
    step_searchlights(dt);
    fire_sound_events();
    if (s_test > 0) {
        if (s_t >= s_next.test) { spawn_flyby(0); s_next.test = s_t + 6.0f; }
        return;
    }
    /* Only new arrivals follow the wave. Never retire an active plane here. */
    float local=m*wave.nearRate, horizon=m*wave.farRate;
    float closeRate=local*sstep(.20f,.70f,wave.nearRate);
    int cap=m<3?3:m<7?22:40;
    if (wave.phase>=RISE && wave.phase<=EBB) {
        for(int j=0;j<wave.farCount;j++) {
            float az=wave.farAz[j], range=wave.range[j];
            wave.flightAt[j]-=dt; wave.flashAt[j]-=dt;
            if(wave.flightAt[j]<=0){
                distant_flight(az,range);
                wave.flightAt[j]=frand(38,45);
            }
            if(wave.flashAt[j]<=0){
                horizon_flash(az,range);
                wave.flashAt[j]=frand(5,11)*(m<3?2:1);
            }
        }
        if(wave.farCount && (wave.transitAt-=dt)<=0){
            transport_crossing();
            wave.transitAt=m<3?frand(32,50):frand(13,23);
        }
        if(m>=3) for(int j=0;j<wave.nearCount;j++){
            if((wave.nearAt[j]-=dt)<=0) {
                local_flight(wave.nearAz[j]);
                wave.nearAt[j]=frand(26,39);
            }
        }
    }


    if (wave.phase==REST || wave.phase==TAIL) {
        if (wave.returnAt>0 && wave.age>=wave.returnAt) {
            spawn_limper();
            wave.returnAt=-1;
        }
        if (wave.rareAt>0 && wave.age>=wave.rareAt) {
            float pos[3]={2600*cosf(wave.az),2600*sinf(wave.az),380};
            wave.rareAt=-1;
            switch(wave.rare) {
            case 0: if (s_prof->sprites) spawn_limper(); break;
            case 1: spawn_horizon_boom(); break;
            case 2: if (s_prof->sprites && nhz<cap) spawn_horizon_planes(); break;
            case 3: if (wave.phase==TAIL && wave.type!=DISTANT) spawn_chutes(pos); break;
            case 4: { int clip=pick_clip(SR_FLYBY); if(clip>=0) sched_snd(0,clip,.18f,pos); break; }
            case 5: spawn_flyby(0); break;
            case 6: spawn_horizon_planes(); break;
            }
        }
    }
    /* The high war: the raid is over his head but its battle is far up in the sky: bomber streams, dogfights, flak and wrecks 2.6-5 km away (or farther);
     * only now and then (every 1-2 minutes) a plane passes close. The other layers stay quiet because nearRate is 0 in this raid. */
    if (wave.type==HIGHWAR && wave.phase>=RISE && wave.phase<=EBB && s_prof->sprites) {
        float hs=wave.hiRate*(m<3?.5f:m<7?1.f:1.4f);
        int ndh=0;
        for(i=0;i<MAXP;i++) if(s_p[i].on && s_p[i].hiw && s_p[i].df==1) ndh++;
        if (due(&timers.hiDf,dt,hs,6,13) && ndh<(m<3?1:m<7?3:6)) { s_hiwar=1; spawn_dogfight(0); s_hiwar=0; }
        if (due(&timers.hiForm,dt,hs,7,16) && nhz<(m<3?6:cap)) { s_force_far=1; spawn_horizon_planes(); s_force_far=0; }
        if (due(&timers.hiFlak,dt,hs,4,9)) {
            float c[3]; int have=0, tries=0;
            for(i=rand()%MAXP;tries<MAXP;tries++,i=(i+1)%MAXP) if(s_p[i].on && s_p[i].hiw) { memcpy(c,s_p[i].p,sizeof c); have=1; break; }
            s_hiwar=1; spawn_flak(have?c:NULL); s_hiwar=0;
        }
        if (due(&timers.hiClose,dt,wave.hiRate>.2f?1:0,60,120)) {       /* the rare near pass; sometimes a second plane right behind it */
            spawn_flyby(0);
            if (rand()%100<30) spawn_flyby(0);
        }
    }
    if (due(&s_next.fly,dt,closeRate,14,32)) {
        int count=1+(closeRate>4?rand()%2:0)+(closeRate>8?rand()%2:0);
        while(count--) spawn_flyby(0);
    }
    if (due(&s_next.cruise,dt,local*(m<3?.30f:.6f),5,14) && ncr<cap && s_prof->sprites)
        spawn_cruisers(m>=3 && rand()%100<70);
    if (due(&timers.hz,dt,horizon*.6f,4,10) && nhz<(m<3?6:cap) && s_prof->sprites)
        spawn_horizon_planes();
    if (s_night) {
        int lights=0,farLights=0;
        for(i=0;i<BASE_LIGHTS;i++) if(s_sl[i].on) { if(s_sl[i].farsite) farLights++; else lights++; }
        int maxLights=m<3?1:m<7?3:4, maxFar=m<3?3:m<7?8:12;
        if (due(&timers.sl,dt,.5f*(.65f+horizon),12,28) && lights<maxLights)
            spawn_searchlights(0,maxLights-lights);
        if (due(&timers.slf,dt,.5f*(.8f+horizon),5,12) && farLights<maxFar)
            spawn_searchlights(1,maxFar-farLights);
        if (due(&timers.fire,dt,.5f*horizon,8,22)) {
            int nf=0;
            for(i=0;i<MAXPG;i++) if(s_pg[i].on && s_pg[i].kind==1) nf++;
            if(nf<(m<3?1:m<7?2:4)) spawn_fire_glow();
        }
        if (due(&timers.bat,dt,.4f*horizon,16,40)) spawn_far_battery();
        if (due(&timers.resc,dt,local,45,100)) spawn_rescue_flare();
    }
    if (s_prof==&k_prof[4] && due(&timers.sup,dt,wave.type==DISTANT?.25f:1,
            m<3?120:70,m<3?185:115)) spawn_supply_drop();
    step_extras(dt);
    if (s_prof->sprites && due(&timers.limp,dt,local,70,140)) spawn_limper();
    if (due(&timers.bf,dt,.6f*local,9,22)) spawn_bomber_fire();
    if (s_prof->sprites && due(&timers.intercept,dt,.6f*closeRate,35,80)) spawn_intercept();
    if (s_prof->sprites) {
        int ndf=0,ndn=0,limit=m<3?1:m<7?3:5;
        for(i=0;i<MAXP;i++) if(s_p[i].on && s_p[i].df==1) { if(s_p[i].dfn) ndn++; else ndf++; }
        if (m>=3 && due(&timers.over,dt,.5f*closeRate,22,45) && ndn<limit) { spawn_dogfight(2); ndn++; }
        if (due(&timers.df,dt,.5f*local,9,20) && ndf<limit) spawn_dogfight(0);
        if (m>=3 && due(&timers.nearFight,dt,.5f*closeRate,9,20) && ndn<limit) spawn_dogfight(1);
    }
    if (due(&s_next.aa,dt,local,22,55)) {
        int k=1+rand()%3;
        while(k--) spawn_tracers(m<3);
    }
    if (due(&timers.farTrail,dt,.45f+horizon-local,9,18)) spawn_tracers(1);
    if (due(&s_next.boom,dt,horizon,20,55)) spawn_horizon_boom();
    if (m>=3 && due(&s_next.gun,dt,.8f*closeRate,11,28)) spawn_gun(-1,0);
    if (due(&s_next.flak,dt,local,22,52)) {
        float c[3],have=0;
        for(i=0;i<MAXP;i++) if(s_p[i].on && s_p[i].kind==1 && !s_p[i].hz) {
            memcpy(c,s_p[i].p,sizeof c); c[2]-=140; have=1; break;
        }
        spawn_flak(have && rand()%100<70?c:NULL);
    }
    if (due(&s_next.fall,dt,local,150,280)) spawn_fall();
    (void)nfly;
}

/* ---- geometry ---- */
#define PAD_U (1.0f / 2048.0f)
static int s_tan_set;
static float s_th = 1.0f, s_tv = 1.0f;

static int proj(const float *d, float *x, float *y, float *z)
{
    float v[3];
    tov(d, v);
    if (v[2] < 2.0f) return 0;
    *x = v[0] / (v[2] * s_th);
    *y = v[1] / (v[2] * s_tv);
    *z = v[2];
    return 1;
}

static void quad(PlVert *o, int *n, const float *xs, const float *ys, const float *us, const float *vs, float r, float g, float b, float a, float e, float bl)
{
            static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    int k;
    for (k = 0; k < 6; k++) {
        PlVert *v = &o[(*n)++];
        v->x = xs[idx[k]]; v->y = ys[idx[k]]; v->z = 0.0f; v->u = us[idx[k]]; v->v = vs[idx[k]];
        v->r = r; v->g = g; v->b = b; v->a = a; v->e = e; v->bl = bl;
    }
}

static float s_card_e;                 /* emissive amount of the plane being emitted (searchlight on it) */
static int s_card_depth;               /* the strike plane: its cards carry their own depth, so nearer walls hide them and far ones do not */

/* one card: centre c (metres), two axes (metres, half extents already applied) a1 (picture x) and a2 (picture y, up in the picture) */
static void card(PlVert *o, int *n, int pic, const float *c, const float *ax, const float *ay, float alpha, float bl, float tr, float tg, float tb)
{
    const PlPic *pp = &k_pl_pic[pic];
    float xs[4], ys[4], us[4], vs[4], zs[4], z, zz;
    static const float sx[4] = { -1, 1, 1, -1 }, sy[4] = { 1, 1, -1, -1 };
    int k;
    for (k = 0; k < 4; k++) {
        float q[3] = { c[0] + ax[0] * sx[k] + ay[0] * sy[k], c[1] + ax[1] * sx[k] + ay[1] * sy[k], c[2] + ax[2] * sx[k] + ay[2] * sy[k] };
        if (!proj(q, &xs[k], &ys[k], &zz)) return;
        zs[k] = zz;
        us[k] = sx[k] < 0 ? pp->u0 + PAD_U : pp->u1 - PAD_U;
        vs[k] = sy[k] > 0 ? pp->v0 + PAD_U : pp->v1 - PAD_U;
    }
    (void)z;
    quad(o, n, xs, ys, us, vs, tr, tg, tb, alpha, s_card_e, bl);
    if (s_card_depth) {
        static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
        for (k = 0; k < 6; k++) {
            PlVert *v = &o[*n - 6 + k];
            v->z = g_pl_dp_a + g_pl_dp_b / zs[idx[k]];
            v->bl = 1.25f + 0.5f * bl;          /* the shader's sign for 'compare depth' (nv2a_gpu.c k_plg_hlsl) */
        }
    }
}

static void emit_plane(PlVert *o, int *n, const Plane *p, float W, float H)
{
    const PlType *t = &k_pl_type[p->type];
    float dist = v3len(p->p), vh[3] = { -p->p[0] / dist, -p->p[1] / dist, -p->p[2] / dist };   /* from the plane to the eye */
    float f[3] = { p->v[0], p->v[1], p->v[2] }, up[3] = { 0, 0, 1 }, r[3], u2[3], L = t->len * p->scale * 0.5f;
    float bank = p->bank * sinf(p->bank_t * 0.5f) * (p->kind == 2 ? 0.0f : 1.0f) + (p->kind == 2 ? (0.9f + 0.4f * sinf(p->bank_t * 2.1f)) : 0.0f);
    float al = p->alpha_in;
    float wt, ws, tot, tint = 1.0f;
    if (p->df) bank = clampf(p->turn * 1.7f, -1.1f, 1.1f);        /* a fighter in a fight banks into its turn */
    s_card_e = clampf(p->lit, 0.0f, 1.0f);                         /* held in a searchlight: it is not darkened by the night */
    float px, py, pz;
    (void)W; (void)H;
    if (dist < 20.0f || dist > (p->hz ? 28000.0f : 8800.0f) || !proj(p->p, &px, &py, &pz)) return;
    if (fabsf(px) > 1.6f || fabsf(py) > 1.6f) return;
    float flash=0;
    for(int gi=0;gi<MAXGL;gi++){
        const Glow *g=&s_gl[gi];
        if(!g->on || g->age<0 || g->age>g->life) continue;
        float x=p->p[0]-g->p[0],y=p->p[1]-g->p[1],z=p->p[2]-g->p[2];
        float d2=x*x+y*y+z*z,r2=g->rad*g->rad*3.2f;
        if(d2>=r2) continue;
        float k=g->age/g->life;
        float light=g->k*(1-d2/r2)*sstep(0,.055f,k)*(1-k)*(1-k);
        flash=fmaxf(flash,light);
    }
    flash=clampf(flash,0,1)*(s_night?1:.4f);
    s_card_e=fmaxf(s_card_e,flash);
    s_card_depth = p->strike;
    v3norm(f);
    v3cross(f, up, r);
    v3norm(r);
    /* bank: tilt the up vector toward the right wing */
    u2[0] = up[0] * cosf(bank) + r[0] * sinf(bank); u2[1] = up[1] * cosf(bank) + r[1] * sinf(bank); u2[2] = up[2] * cosf(bank) + r[2] * sinf(bank);
    v3norm(u2);
    v3cross(f, u2, r);
    v3norm(r);
    if (t->top >= 0 && t->side >= 0) {
        float at = fabsf(v3dot(vh, u2)), as = fabsf(v3dot(vh, r));
        wt = at; ws = as;
        tot = wt + ws;
        if (tot < 0.05f) { wt = 0.0f; ws = 1.0f; tot = 1.0f; }
        wt = sstep(0.18f, 0.82f, wt / tot); ws = 1.0f - wt;
        tint = clampf(tot * 2.5f, 0.45f, 1.0f);
    } else if (t->top >= 0) { wt = 1.0f; ws = 0.0f; }
    else { wt = 0.0f; ws = 1.0f; }
    {
        float bel = v3dot(vh, u2) < 0.0f ? 1.0f : 0.0f;       /* seen from below: the pale underside */
        float sky = (p->kind == 1 ? 0.88f : 0.95f) * (1.0f + 0.5f * s_card_e);
        if (t->top >= 0 && t->side >= 0) {
            if (wt > 0.01f) {   /* top card: x = wing (right), y = nose */
                float ax[3] = { r[0] * L * k_pl_pic[t->top].aspect, r[1] * L * k_pl_pic[t->top].aspect, r[2] * L * k_pl_pic[t->top].aspect };
                float ay[3] = { f[0] * L, f[1] * L, f[2] * L };
                card(o, n, t->top, p->p, ax, ay, al * clampf(wt * 1.6f, 0.0f, 1.0f) * tint, bel, sky*(1+.85f*flash), sky*(1-.10f*flash), sky*(1-.59f*flash));
            }
            if (ws > 0.01f) {   /* side card: picture x runs tail to nose reversed (nose at the left), y up */
                float ax[3] = { -f[0] * L, -f[1] * L, -f[2] * L };
                float hh = L / k_pl_pic[t->side].aspect;
                float ay[3] = { u2[0] * hh, u2[1] * hh, u2[2] * hh };
                card(o, n, t->side, p->p, ax, ay, al * clampf(ws * 1.6f, 0.0f, 1.0f) * tint, 0.0f, sky*(1+.85f*flash), sky*(1-.10f*flash), sky*(1-.59f*flash));
            }
        } else {
            /* a single picture: a card that faces the camera, its nose along the plane's screen direction */
            float fp[3], s[3], l, hh;
            float d = v3dot(f, vh);
            fp[0] = f[0] - vh[0] * d; fp[1] = f[1] - vh[1] * d; fp[2] = f[2] - vh[2] * d;
            l = v3len(fp);
            if (l < 0.25f * 1.0f) { /* heading at the camera: keep a stub of its direction */ }
            if (l < 1e-3f) return;
            fp[0] /= l; fp[1] /= l; fp[2] /= l;
            v3cross(vh, fp, s);
            if (t->top >= 0) {
                float ax[3] = { s[0] * L * k_pl_pic[t->top].aspect * 0.9f, s[1] * L * k_pl_pic[t->top].aspect * 0.9f, s[2] * L * k_pl_pic[t->top].aspect * 0.9f };
                float ay[3] = { fp[0] * L * (0.35f + 0.65f * l), fp[1] * L * (0.35f + 0.65f * l), fp[2] * L * (0.35f + 0.65f * l) };
                card(o, n, t->top, p->p, ax, ay, al * tint, bel, sky*(1+.85f*flash), sky*(1-.10f*flash), sky*(1-.59f*flash));
            } else {
                float ax[3] = { -fp[0] * L * (0.35f + 0.65f * l), -fp[1] * L * (0.35f + 0.65f * l), -fp[2] * L * (0.35f + 0.65f * l) };
                float upv[3], ud;
                hh = L / k_pl_pic[t->side].aspect;
                ud = v3dot(u2, vh);
                upv[0] = u2[0] - vh[0] * ud; upv[1] = u2[1] - vh[1] * ud; upv[2] = u2[2] - vh[2] * ud;
                if (v3len(upv) < 1e-3f) return;
                v3norm(upv);
                {
                    float ay[3] = { upv[0] * hh, upv[1] * hh, upv[2] * hh };
                    card(o, n, t->side, p->p, ax, ay, al * tint, 0.0f, sky*(1+.85f*flash), sky*(1-.10f*flash), sky*(1-.59f*flash));
                }
            }
        }
    }
}

/* a soft dark ellipse on the ground under a low plane: the sun's shadow. The ground is taken at the player's foot level (1.65 m under the eye); the pixel
 * shader drops the patch where the depth buffer says the ground is nearer (a wall, a roof) or there is only sky. Daytime, near passes only. */
/* Clip each soft lobe against the eye plane. A low pass can straddle the camera. */
static void shadow_lobe(PlVert *out,int *n,const float *center,float dx,float dy,
                        float offset,float length,float width,float opacity)
{
    float v[4][5], clipped[6][5];
    int count=0;
    if (*n+9>PL_CAP) return;
    for(int i=0;i<4;i++){
        float u=i==0||i==3?-1.f:1.f, w=i<2?-1.f:1.f;
        float q[3]={center[0]+dx*(offset+u*length)-dy*w*width,
                    center[1]+dy*(offset+u*length)+dx*w*width,-1.65f};
        tov(q,v[i]); v[i][3]=u; v[i][4]=w;
    }
    for(int i=0;i<4;i++){
        float *a=v[(i+3)%4], *b=v[i];
        if((a[2]>=.45f)!=(b[2]>=.45f)){
            float t=(.45f-a[2])/(b[2]-a[2]);
            for(int k=0;k<5;k++) clipped[count][k]=a[k]+t*(b[k]-a[k]);
            ++count;
        }
        if(b[2]>=.45f) memcpy(clipped[count++],b,sizeof v[i]);
    }
    for(int i=2;i<count;i++) for(int j=0;j<3;j++){
        float *q=clipped[j?i+j-2:0];
        PlVert *o=&out[(*n)++];
        o->x=q[0]/(s_th*q[2]); o->y=q[1]/(s_tv*q[2]);
        o->z=g_pl_dp_a+g_pl_dp_b/q[2]-.0000015f;
        o->u=q[3]; o->v=q[4]; o->r=o->g=o->b=0;
        o->a=opacity; o->e=1; o->bl=4;
    }
}

static void emit_shadow(PlVert *o,int *n,const Plane *p)
{
    if(s_night || p->hz || p->ghost || p->kind==2 || g_gpu_planes==1) return;
    float height=p->p[2], speed=hypotf(p->v[0],p->v[1]);
    if(height<18 || height>640 || speed<1 || p->alpha_in<.02f) return;
    float d=hypotf(p->p[0],p->p[1]);
    if(d>480) return;
    float dx=p->v[0]/speed, dy=p->v[1]/speed;
    float alpha=.42f*p->alpha_in*(1-sstep(100,640,height))*(1-sstep(220,480,d));
    float size=(p->kind==1?1.45f:1.f)*(1+height*.0016f);
    shadow_lobe(o,n,p->p,dx,dy,0,14*size,4*size,alpha);
    shadow_lobe(o,n,p->p,dx,dy,1*size,5*size,17*size,alpha);
    shadow_lobe(o,n,p->p,dx,dy,-8*size,3*size,7*size,alpha*.7f);


}

static void emit_fx(PlVert *o, int *n, const Fx *f)
{
    const FxClip *c = &k_fx[f->clip];
    float x, y, z, rad, fl, w1, w0, k, a;
    int i0, i1, pass;
    if (f->age < 0.0f) return;
    if (!proj(f->p, &x, &y, &z)) return;
    k = f->life > 0.01f ? f->age / f->life : 1.0f;
    rad = f->rad0 + (f->rad1 - f->rad0) * clampf(k, 0.0f, 1.0f);
    fl = f->start + f->age / c->spf * (f->rate > 0.0f ? f->rate : 0.0f);
    if (f->rate <= 0.0f) fl = (float)f->start + clampf(k, 0.0f, 1.0f) * 6.0f;    /* a smoke puff drifts through a few late frames */
    if (fl > (float)(c->frames - 1)) fl = (float)(c->frames - 1);
    i0 = (int)fl; i1 = i0 + 1 < c->frames ? i0 + 1 : i0;
    w1 = fl - (float)i0; w0 = 1.0f - w1;
    a = f->alpha * (f->kind == 1 ? (1.0f - sstep(0.55f, 1.0f, k)) * sstep(0.0f, 0.06f, k) : (1.0f - sstep(0.80f, 1.0f, k)));
    if (a < 0.004f) return;
    if (rad / (z * s_th) < 0.002f) return;                 /* under about 2 pixels */
    for (pass = 0; pass < 2; pass++) {
        int fr = pass ? i1 : i0;
        float w = pass ? w1 : w0, xs[4], ys[4], us[4], vs[4];
        int gx = (f->clip % 3) * 8 + fr % 8, gy = (f->clip / 3) * 8 + fr / 8, j;
        static const float sx[4] = { -1, 1, 1, -1 }, sy[4] = { 1, 1, -1, -1 };
        float hx = rad / (z * s_th), hy = rad / (z * s_tv);
        if (w < 0.01f) continue;
        for (j = 0; j < 4; j++) {
            xs[j] = x + sx[j] * hx; ys[j] = y + sy[j] * hy;
            us[j] = ((float)(gx * 128) + (sx[j] < 0 ? 0.5f : 127.5f)) / 3072.0f;
            vs[j] = ((float)(gy * 128) + (sy[j] > 0 ? 0.5f : 127.5f)) / 2048.0f;
        }
        quad(o, n, xs, ys, us, vs, 1.0f, 1.0f, 1.0f, w * a, f->kind == 1 ? 0.35f : 1.0f, 0.0f);
    }
}

static void emit_tracer(PlVert *o, int *n, const Trc *t, float W, float H)
{
    float head[3], tail[3], xh, yh, xt, yt, z, zt, dx, dy, l, a, fade;
    float u0 = 0.5f / 2048.0f, v0 = 0.5f / 2048.0f, wpx;
    int pass;
    if (t->age < 0.0f) return;
    head[0] = t->p[0]; head[1] = t->p[1]; head[2] = t->p[2];
    {
        float sp = v3len(t->v), d[3] = { t->v[0] / sp, t->v[1] / sp, t->v[2] / sp }, ln = t->len < t->age * sp ? t->len : t->age * sp;
        tail[0] = head[0] - d[0] * ln; tail[1] = head[1] - d[1] * ln; tail[2] = head[2] - d[2] * ln;
    }
    if (!proj(head, &xh, &yh, &z) || !proj(tail, &xt, &yt, &zt)) return;
    dx = (xh - xt) * W * 0.5f; dy = (yh - yt) * H * 0.5f;
    l = sqrtf(dx * dx + dy * dy);
    if (l < 0.5f) l = 0.5f;
    fade = 1.0f - sstep(0.7f, 1.0f, t->age / t->life);
    a = fade;
    {
        /* colours per kind: core rgb, glow rgb */
        static const float kc[4][6] = {
            { 1.0f, 0.95f, 0.80f,  1.00f, 0.55f, 0.18f },     /* 0 orange glow, hot core */
            { 0.85f, 1.00f, 0.85f, 0.25f, 1.00f, 0.35f },     /* 1 green */
            { 1.0f, 1.00f, 0.92f,  1.00f, 0.90f, 0.55f },     /* 2 white-yellow */
            { 1.0f, 0.80f, 0.75f,  1.00f, 0.22f, 0.12f }      /* 3 red */
        };
        const float *c = kc[t->kind & 3];
        float wf = t->wid > 0.0f ? t->wid : 1.0f;
        for (pass = 0; pass < 2; pass++) {
            float hw = (pass ? 0.9f : 2.6f) * wf * (H / 1080.0f > 0.5f ? H / 1080.0f : 0.5f);      /* half width in pixels: a hot core in a soft glow */
            float nx = -dy / l * hw * (2.0f / W), ny = dx / l * hw * (2.0f / H);
            float xs[4] = { xt - nx, xh - nx, xh + nx, xt + nx }, ys[4] = { yt - ny, yh - ny, yh + ny, yt + ny };
            float us[4] = { u0, u0, u0, u0 }, vs[4] = { v0, v0, v0, v0 };
            if (pass) quad(o, n, xs, ys, us, vs, c[0], c[1], c[2], 0.9f * a, 1.0f, 0.0f);
            else      quad(o, n, xs, ys, us, vs, c[3], c[4], c[5], 0.22f * a, 1.0f, 0.0f);
        }
    }
    (void)wpx;
}

/* Screen-space beam mesh, with a continuous radial fade and no end cap. */

typedef struct { float c[3], w, a; } SlE;
static float s_sl_rgb[3] = { 0.86f, 0.90f, 0.96f };      /* the lamp being emitted: white, or the blue radar-guided master beam */
static void sl_vert(PlVert *v, float x, float y, float a)
{
    v->x = x; v->y = y; v->z = 0.0f; v->u = 0.5f / 2048.0f; v->v = 0.5f / 2048.0f;
    v->r = s_sl_rgb[0]; v->g = s_sl_rgb[1]; v->b = s_sl_rgb[2]; v->a = a; v->e = 1.0f; v->bl = 0.0f;
}
static void pg_quad(PlVert *o, int *n, float x, float y, float hx, float hy, float r, float g, float b, float a);
static void emit_searchlight(PlVert *o, int *n, const Slt *s, float W, float H)
{
    enum { NSEG = 7 };
    /* One continuous cross-section, interpolated to transparent edges. */
    static const float section[7]={0,.38f,.84f,1,.84f,.38f,0};
    const float LB = s->len > 100.0f ? s->len : 8000.0f;
    float d[3] = { cosf(s->el) * cosf(s->az), cosf(s->el) * sinf(s->az), sinf(s->el) };
    float fade = sstep(0.0f, 3.0f, s->age) * (1.0f - sstep(s->life - 4.0f, s->life, s->age));
    SlE e[NSEG + 1];
    int i, ly;
    const int nseg=s->farsite?4:NSEG, lstep=s->farsite?2:1;
    const float acomp=s->power*(s->farsite?.115f:.16f)*(s->master?1.14f:1);
    if(fade<.01f || acomp<=0) return;
    if(s->master) {s_sl_rgb[0]=.66f; s_sl_rgb[1]=.80f; s_sl_rgb[2]=1;}
    else           { s_sl_rgb[0] = 0.90f; s_sl_rgb[1] = 0.92f; s_sl_rgb[2] = 0.94f; }
    for (i = 0; i <= nseg; i++) {
        float t = (float)i / (float)nseg, sd = LB * powf(t, 1.7f), q[3] = { s->g[0] + d[0] * sd, s->g[1] + d[1] * sd, s->g[2] + d[2] * sd };
        tov(q, e[i].c);
        e[i].w = 1.8f + (.52f*s->wk+.005f)*sd;
        e[i].a=fade*s->gain*(1-sstep(.23f,1,t))*(.94f-.31f*t)*sstep(0,65,sd);
    }
    for (i = 0; i < nseg; i++) {
        SlE p0 = e[i], p1 = e[i + 1];
        float x0, y0, x1, y1, dx, dy, l, nx, ny, hw0, hw1;
        if (p0.c[2] < 2.0f && p1.c[2] < 2.0f) continue;
        if (p0.c[2] < 2.0f) { float k = (2.0f - p0.c[2]) / (p1.c[2] - p0.c[2]); int j; for (j = 0; j < 3; j++) p0.c[j] += (p1.c[j] - p0.c[j]) * k; p0.w += (p1.w - p0.w) * k; p0.a += (p1.a - p0.a) * k; }
        else if (p1.c[2] < 2.0f) { float k = (2.0f - p1.c[2]) / (p0.c[2] - p1.c[2]); int j; for (j = 0; j < 3; j++) p1.c[j] += (p0.c[j] - p1.c[j]) * k; p1.w += (p0.w - p1.w) * k; p1.a += (p0.a - p1.a) * k; }
        x0 = p0.c[0] / (p0.c[2] * s_th); y0 = p0.c[1] / (p0.c[2] * s_tv);
        x1 = p1.c[0] / (p1.c[2] * s_th); y1 = p1.c[1] / (p1.c[2] * s_tv);
        if ((x0 > 3.0f && x1 > 3.0f) || (x0 < -3.0f && x1 < -3.0f) || (y0 > 3.0f && y1 > 3.0f) || (y0 < -3.0f && y1 < -3.0f)) continue;
        dx = (x1 - x0) * W * 0.5f; dy = (y1 - y0) * H * 0.5f;
        l = sqrtf(dx * dx + dy * dy);
        if (l < 0.5f) continue;
        nx = -dy / l; ny = dx / l;
        hw0 = p0.w / (p0.c[2] * s_tv) * H * 0.5f; hw1 = p1.w / (p1.c[2] * s_tv) * H * 0.5f;
        for(ly=0;ly<6;ly+=lstep) {
            float u=ly/3.f-1, v=(ly+lstep)/3.f-1;
            float a0=p0.a*acomp,a1=p1.a*acomp;
            PlVert q[4];
            int k;
            static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
            if (*n + 6 > PL_CAP) return;
            sl_vert(q,x0+nx*u*hw0*2/W,y0+ny*u*hw0*2/H,a0*section[ly]);
            sl_vert(q+1,x1+nx*u*hw1*2/W,y1+ny*u*hw1*2/H,a1*section[ly]);
            sl_vert(q+2,x1+nx*v*hw1*2/W,y1+ny*v*hw1*2/H,a1*section[ly+lstep]);
            sl_vert(q+3,x0+nx*v*hw0*2/W,y0+ny*v*hw0*2/H,a0*section[ly+lstep]);
            for (k = 0; k < 6; k++) o[(*n)++] = q[idx[k]];
        }
    }


}

/* the glow: a soft orange ellipse (wider than tall) round an explosion; the shader draws the gradient from the quad's -1..1 coordinates (belly flag 3) */
static void emit_glow(PlVert *o, int *n, const Glow *g)
{
    float x, y, z, k, a, hx, hy;
    static const float sx[4] = { -1, 1, 1, -1 }, sy[4] = { 1, 1, -1, -1 };
    float xs[4], ys[4], us[4], vs[4];
    int j;
    if (g->age < 0.0f || !proj(g->p, &x, &y, &z)) return;
    k = g->age / g->life;
    a = g->k * sstep(0.0f, 0.05f, k) * (1.0f - k) * (1.0f - k);
    if (a < 0.01f) return;
    hx = g->rad * 1.5f / (z * s_th); hy = g->rad * 0.95f / (z * s_tv);
    if (fabsf(x) - hx > 1.2f || fabsf(y) - hy > 1.2f) return;
    for (j = 0; j < 4; j++) { xs[j] = x + sx[j] * hx; ys[j] = y + sy[j] * hy; us[j] = sx[j]; vs[j] = sy[j]; }
    quad(o,n,xs,ys,us,vs,1,g->behind?.32f:.50f,g->behind?.045f:.14f,a,1,3);
}

/* a lasting light: a flare (a soft halo and a hot core, flickering) or the glow of a fire behind the horizon (a wide low orange ellipse, slow flicker);
 * soft gradients come from the shader with belly flag 3 and uv -1..1, like emit_glow */
static void pg_quad(PlVert *o, int *n, float x, float y, float hx, float hy, float r, float g, float b, float a)
{
    static const float sx[4] = { -1, 1, 1, -1 }, sy[4] = { 1, 1, -1, -1 };
    float xs[4], ys[4], us[4], vs[4];
    int j;
    if (a < 0.01f || fabsf(x) - hx > 1.2f || fabsf(y) - hy > 1.2f || *n + 6 > PL_CAP) return;
    for (j = 0; j < 4; j++) { xs[j] = x + sx[j] * hx; ys[j] = y + sy[j] * hy; us[j] = sx[j]; vs[j] = sy[j]; }
    quad(o, n, xs, ys, us, vs, r, g, b, a, 1.0f, 3.0f);
}
static void emit_pg(PlVert *o, int *n, const Pg *g)
{
    float x, y, z, fade, fl;
    if (g->age < 0.0f || !proj(g->p, &x, &y, &z)) return;
    if (g->kind == 2) {                                /* a parachute: his canopy photo with the soldier (or a crate) under it, swinging; never smaller than a few pixels */
        const PlPic *pp = g->doom ? &k_pl_pic[PL_BURNT0 + (g->var & 3)] : &k_pl_pic[PL_CHUTE0 + (g->var & 3)];
        float wm = 9.0f * (g->doom ? 0.7f : 1.0f), hm = wm / pp->aspect, hx = wm * 0.5f / (z * s_th), hy = hm * 0.5f / (z * s_tv), mn = 0.0030f;
        float sw = sinf(g->age * 0.9f + g->ph) * (g->doom ? 0.35f : 0.12f), cs = cosf(sw), sn = sinf(sw), xs[4], ys[4], us[4], vs[4], v1 = g->crate ? pp->v0 + (pp->v1 - pp->v0) * 0.80f : pp->v1;
        static const float sx[4] = { -1, 1, 1, -1 }, sy[4] = { 1, 1, -1, -1 };
        float k = hx < mn ? mn / hx : 1.0f, a, fl;
        int j;
        fade = sstep(0.0f, g->crate?.55f:1.5f, g->age) * (1.0f - sstep(g->life - 0.6f, g->life, g->age));     /* gone only in the last half second, at the ground */
        if (g->crate) hy *= 0.80f;
        for (j = 0; j < 4; j++) {                      /* the picture hangs from its top: it swings about the canopy, not about its middle */
            float lx = sx[j] * hx * k, ly = sy[j] * hy * k - hy * k;
            xs[j] = x + lx * cs - ly * sn * (s_tv / s_th); ys[j] = y + ly * cs + lx * sn * (s_th / s_tv) + hy * k;
            us[j] = sx[j] < 0 ? pp->u0 + PAD_U : pp->u1 - PAD_U;
            vs[j] = sy[j] > 0 ? pp->v0 + PAD_U : v1 - PAD_U;
        }
        a = fade * (g->doom ? 0.95f : 1.0f);
        quad(o, n, xs, ys, us, vs, g->tint[0], g->tint[1], g->tint[2], a, 0.0f, 0.0f);
        if (g->crate) {                                /* the load: a dark box on the lines' end */
            float bx = xs[2] * 0.5f + xs[3] * 0.5f, by = ys[2] * 0.5f + ys[3] * 0.5f - hy * k * 0.05f;
            pg_quad(o, n, bx, by, hx * k * 0.10f, hy * k * 0.045f, 0.20f, 0.17f, 0.12f, 0.95f * fade);
        }
        if (g->doom && g->age > 0.0f) {                /* burning: a flickering orange glow on the canopy and a smoke streak above it */
            fl = 0.75f + 0.25f * sinf(g->age * 19.0f + g->ph) * sinf(g->age * 7.0f);
            float top = y + hy * k * 0.74f;                    /* the canopy is the upper part of the picture: it burns from its top, a smoke trail streams above it */
            pg_quad(o, n, x, top, hx * k * 1.15f, hy * k * 0.30f, 1.0f, 0.42f, 0.10f, 0.60f * fade * fl);
            pg_quad(o, n, x, top + hy * k * 0.12f, hx * k * 0.55f, hy * k * 0.14f, 1.0f, 0.80f, 0.35f, 0.75f * fade * fl);
            pg_quad(o, n, x, top + hy * k * 0.55f, hx * k * 0.50f, hy * k * 0.45f, 0.22f, 0.20f, 0.19f, 0.50f * fade);
        }
        return;
    }
    if (g->kind == 0) {
        fade = sstep(0.0f, 1.0f, g->age) * (1.0f - sstep(g->life - 7.0f, g->life, g->age));
        fl = 0.80f + 0.20f * sinf(g->age * 17.0f + g->ph) * sinf(g->age * 5.3f + g->ph * 2.1f) + 0.06f * sinf(g->age * 43.0f);
        const float *tn = g->tint[0] + g->tint[1] + g->tint[2] > 0.1f ? g->tint : NULL;
        const float tr = tn ? tn[0] : 1.0f, tg = tn ? tn[1] : 1.0f, tb = tn ? tn[2] : 1.0f;
        pg_quad(o, n, x, y, g->rad / (z * s_th), g->rad / (z * s_tv), 1.0f * tr, 0.78f * tg, 0.45f * tb + (tn ? 0.3f * tb : 0.0f), 0.26f * fade * fl);   /* the halo: lights the clouds round it */
        pg_quad(o, n, x, y, g->rad * 0.28f / (z * s_th), g->rad * 0.28f / (z * s_tv), 1.0f * tr, 0.88f * tg, 0.60f * tb, 0.45f * fade * fl);
        pg_quad(o, n, x, y, 14.0f / (z * s_th), 14.0f / (z * s_tv), 1.0f * tr, 0.97f * tg, 0.85f * tb, 0.85f * fade * fl);                 /* the hot core */
    } else {
        fade = sstep(0.0f, 6.0f, g->age) * (1.0f - sstep(g->life - 8.0f, g->life, g->age));
        fl = 0.74f + 0.20f * sinf(g->age * 1.7f + g->ph) + 0.10f * sinf(g->age * 4.3f + g->ph * 1.3f) + 0.05f * sinf(g->age * 11.0f + g->ph * 0.7f);
        pg_quad(o, n, x, y, g->rad * 1.9f / (z * s_th), g->rad * 0.75f / (z * s_tv), 1.0f, 0.42f, 0.10f, g->k * fade * fl);
        pg_quad(o, n, x, y, g->rad * 0.9f / (z * s_th), g->rad * 0.35f / (z * s_tv), 1.0f, 0.55f, 0.16f, g->k * 0.8f * fade * fl);
    }
}

/* Called by the GPU stage once a frame, with the camera of the world view. Fills the two vertex lists (planes and tracers on the plane atlas,
 * explosions on the explosion atlas) and returns non-zero when there is anything to draw. */
/* a high bomber leaves a white vapour trail behind it (daylight only): a row of soft blobs along its path, fading and widening with age */
static void emit_contrail(PlVert *o, int *n, const Plane *p)
{
    float vl = v3len(p->v), sc = p->scale > 1.0f ? p->scale : 1.0f;
    int j;
    if (vl < 1.0f || p->p[2] < 900.0f) return;
    for (j = 1; j <= 9; j++) {
        float d = (float)j * 75.0f * sc, q[3] = { p->p[0] - p->v[0] / vl * d, p->p[1] - p->v[1] / vl * d, p->p[2] - p->v[2] / vl * d }, x, y, z, k = (float)j / 10.0f;
        if (!proj(q, &x, &y, &z)) continue;
        pg_quad(o, n, x, y, (35.0f + (float)j * 11.0f) * sc / (z * s_th), (9.0f + (float)j * 3.0f) * sc / (z * s_tv), 0.95f, 0.96f, 1.0f, 0.22f * (1.0f - k) * sstep(0.0f, 4.0f, p->age));
    }
}

/* Moored port silhouettes. Geometry uses the atlas's white sample (as for beams). */
static PlVert fabric(float x,float y,float value,float alpha)
{
    PlVert p={x,y,0,.5f/2048,.5f/2048,value*.92f,value*.96f,value,alpha,1,0};
    return p;
}
static void panel(PlVert *o,int *n,PlVert a,PlVert b,PlVert c,PlVert d)
{
    if(*n+6>PL_CAP) return;
    o[(*n)++]=a; o[(*n)++]=b; o[(*n)++]=c;
    o[(*n)++]=a; o[(*n)++]=c; o[(*n)++]=d;
}
static void emit_balloons(PlVert *o,int *n,float W,float H)
{
    int count=g_gpu_planes==1?2:g_gpu_planes==2?4:6;
    for(int j=0;j<count && *n<PL_CAP-1250;j++){
        float az=wave.balloonAz+(j%2?1:-1)*(.32f+j*.49f);
        float dist=1150+((j*787)%1600), phase=(float)s_t*.16f+j*2.3f;
        float p[3]={dist*cosf(az)+12*sinf(phase),dist*sinf(az)+8*cosf(phase),265+(j*127)%310+5*sinf(phase*.67f)};
        float x,y,z,bx,by,bz;
        if(!proj(p,&x,&y,&z) || fabsf(x)>1.1f || fabsf(y)>1.1f) continue;
        float w=20/(z*s_th),h=7.1f/(z*s_tv),tilt=.12f+.055f*sinf(phase);
        float shade=s_night?.17f:.61f;
        float anchor[3]={dist*cosf(az)-22,dist*sinf(az),0};
        if(proj(anchor,&bx,&by,&bz)){
            float hair=.60f/W;
            panel(o,n,fabric(x-hair,y,.06f,.44f),fabric(x+hair,y,.06f,.44f),
                  fabric(bx+hair,by,.06f,.08f),fabric(bx-hair,by,.06f,.08f));
        }
        for(int sign=-1;sign<=1;sign+=2){
            float yh=y-tilt*h;
            panel(o,n,fabric(x+.44f*w,yh,shade*.45f,1),fabric(x+.92f*w,yh+sign*h*1.07f,shade*.7f,1),
                fabric(x+1.12f*w,yh+sign*h*.94f,shade*.52f,1),fabric(x+.96f*w,yh,shade*.36f,1));
        }
        PlVert last[3];
        for(int k=0;k<=10;k++){
            float u=(k-5)*.2f, hh=h*sqrtf(fmaxf(0,1-u*u))*(1-.29f*u);
            float xx=x+u*w,yy=y-tilt*h*u;
            PlVert row[3]={fabric(xx,yy-hh,shade*.27f,1),fabric(xx,yy+hh*.38f,shade*(.89f-.24f*u*u),1),fabric(xx,yy+hh,shade*.65f,1)};
            if(k) for(int v=0;v<2;v++) panel(o,n,last[v],row[v],row[v+1],last[v+1]);
            memcpy(last,row,sizeof last);
        }
    }
    (void)H;
}

/* ---- the air strike's plane (airstrike.c): asked for by the game, made here. It flies over the mark, from behind the player, whether
 * Sky planes is on or off; g_strike_eta answers with the seconds until it is overhead (the flyby recording peaks then). ---- */
volatile int g_planes_strike;                    /* nv2a_gpu.c runs the plane pass for it even with Sky planes off */
volatile float g_strike_eta;
#define STRIKE_SPEED 230.0f                      /* m/s: a fighter-bomber snatching past (it was 60) */
static volatile int s_strike_req;
static float s_strike_rel[3], s_strike_yaw;
static double s_strike_end, s_strike_note;
static float s_strike_eye0[3];
extern void game_airstrike_eye(float *out);    /* airstrike.c: the eye now, to hold the plane to the world while he walks */

void game_planes_strike(const float *target_rel, float yaw)
{
    memcpy(s_strike_rel, target_rel, sizeof s_strike_rel);
    s_strike_yaw = yaw;
    g_planes_strike = 1;
    s_strike_req = 1;
}

static void strike_spawn(double now)
{
    Plane *p;
    int clip, k;
    float eta = 3.2f, dur = 12.0f, speed = STRIKE_SPEED, f[3], over[3], skip_s = 0.0f;
    SndClip *sc;
    if (g_gpu_planes <= 0) {                     /* nothing of the ambient sky: only our plane */
        xa2_pl_stop_all();
        memset(s_p, 0, sizeof s_p); memset(s_fx, 0, sizeof s_fx); memset(s_tr, 0, sizeof s_tr); memset(s_ev, 0, sizeof s_ev);
        memset(s_gl, 0, sizeof s_gl); memset(s_sl, 0, sizeof s_sl); memset(s_pg, 0, sizeof s_pg); memset(s_gun, 0, sizeof s_gun); memset(s_os, 0, sizeof s_os);
    }
    clip = pick_clip(SR_FLYBY);
    if (clip >= 0) {                              /* the plane snatches past: it is seen for about three seconds, the clip is started late so its peak lands overhead */
        float pk = s_snd[clip].pk;
        eta = pk > 3.2f ? 3.2f : pk < 2.0f ? 2.0f : pk;
        skip_s = pk > eta ? pk - eta : 0.0f;
        dur = s_snd[clip].dur - skip_s;
    }
    f[0] = cosf(s_strike_yaw); f[1] = sinf(s_strike_yaw); f[2] = 0.0f;
    over[0] = s_strike_rel[0]; over[1] = s_strike_rel[1]; over[2] = s_strike_rel[2] + 32.0f;
    if (over[2] < 26.0f) over[2] = 26.0f;
    game_airstrike_eye(s_strike_eye0);
    for (k = 0; k < 2; k++) {                    /* the bomber and its wingman, a little back and to the side */
        p = p_alloc();
        if (!p) break;
        p->on = 1; p->kind = 0; p->strike = 1;
        p->type = ally_fighter();
        p->scale = k ? 1.8f : 2.1f;
        p->v[0] = f[0] * speed; p->v[1] = f[1] * speed; p->v[2] = 0.0f;
        p->p[0] = over[0] - p->v[0] * eta - (k ? f[0] * 40.0f + f[1] * 28.0f : 0.0f);
        p->p[1] = over[1] - p->v[1] * eta - (k ? f[1] * 40.0f - f[0] * 28.0f : 0.0f);
        p->p[2] = over[2] + (k ? 6.0f : 0.0f);
        memcpy(p->wp, p->p, sizeof p->wp);
        p->life = dur > eta + 4.0f ? dur : eta + 4.0f;
        p->dist0 = v3len(p->p);
        sc = !k && clip >= 0 ? snd_get(clip) : NULL;
        if (sc) {
            float dir[3] = { p->p[0], p->p[1], p->p[2] };
            v3norm(dir);
            p->vol = 1.0f;
            int sk = (int)(skip_s * 32000.0f);
            if (sk > sc->frames - 8000) sk = 0;
            p->snd = xa2_pl_play(sc->pcm + sk, sc->frames - sk, p->vol * master(), pan_of(dir), 1.0f, 0);
            if (p->snd) voice_set(p->snd, p->vol * master(), dir, 1.0f);
            fprintf(stderr, "[AIRSTRIKE] plane sound: %s, skipped %.1f s, voice %s, master %.2f\n", s_snd[clip].name, (double)skip_s, p->snd ? "playing" : "NOT STARTED (no free plane voice / device)", (double)master());
        } else if (!k)
            fprintf(stderr, "[AIRSTRIKE] plane sound: %s\n", clip >= 0 ? "the clip file could not be read" : "no flyby clip in the catalogue");
    }
    s_strike_end = now + (double)(dur > eta + 4.0f ? dur : eta + 4.0f);
    g_strike_eta = eta;
    fprintf(stderr, "[AIRSTRIKE] plane: overhead in %.1f s, height %.0f m, heading %.0f deg\n", (double)eta, (double)over[2], (double)(s_strike_yaw * 57.29578f));
    s_strike_note = 0.0;
}

/* Sky planes off: move only what the strike made */
static void strike_step(float dt)
{
    int i;
    for (i = 0; i < MAXP; i++) {
        Plane *p = &s_p[i];
        if (!p->on) continue;
        p->p[0] += p->v[0] * dt; p->p[1] += p->v[1] * dt; p->p[2] += p->v[2] * dt;
        p->age += dt;
        if (p->age >= p->life) p->on = 0;
    }
}

int game_planes_build(const float R[3][3], const float eye[3], float tan_h, float tan_v, float W, float H, PlVert *spr, int *nspr, PlVert *fx, int *nfx)
{
    double now = real_now();
    float dt;
    int i, paused;
    (void)eye;
    *nspr = *nfx = 0;
    if ((g_gpu_planes <= 0 && !g_planes_strike) || s_mp) return 0;
    if (s_log < 0) {
        const char *e = getenv("RECOMP_PLANES_LOG"), *t = getenv("RECOMP_PLANES_TEST");
        s_log = (e && atoi(e)) ? 1 : 0;
        s_test = (t && atoi(t)) ? 1 : 0;
    }
    if (!s_snd_scanned) snd_scan();
    if (s_reset) {
        s_reset = 0;
        memset(s_p, 0, sizeof s_p); memset(s_fx, 0, sizeof s_fx); memset(s_tr, 0, sizeof s_tr); memset(s_ev, 0, sizeof s_ev);
        memset(s_gl, 0, sizeof s_gl); memset(s_sl, 0, sizeof s_sl); memset(s_pg, 0, sizeof s_pg); memset(s_gun, 0, sizeof s_gun); memset(s_os, 0, sizeof s_os);
        s_started = 0;
    }
    memcpy(s_R, R, sizeof s_R);
    s_th = tan_h > 0.05f ? tan_h : 1.0f; s_tv = tan_v > 0.05f ? tan_v : 1.0f;
    dt = s_last_build_real > 0.0 ? (float)(now - s_last_build_real) : 0.0f;
    if (dt < 0.0f || dt > 0.25f) dt = 0.0f;                         /* a gap (a menu, a loading screen): no jump */
    if (s_last_build_real > 0.0 && now - s_last_build_real > 0.6) {   /* the world was not drawn for a while: whatever was playing is stale */
        xa2_pl_stop_all();
        for (i = 0; i < MAXP; i++) s_p[i].snd = 0;
    }
    s_last_build_real = now;
    /* after the stale-voice check above: with Sky planes off the last build is old, and it would stop the pass we start here */
    if (s_strike_req) { s_strike_req = 0; strike_spawn(now); }
    else if (g_planes_strike && now > s_strike_end) g_planes_strike = 0;
    paused = game_clock_paused() || recomp_menu_up();
    if (paused != s_muted) { xa2_pl_mute(paused); s_muted = paused; }
    if (!paused) { if (g_gpu_planes > 0) step(dt); else strike_step(dt); }
    else if (g_planes_strike) s_strike_end += (double)dt;
    if (g_planes_strike) {
        float e[3];
        int k;
        game_airstrike_eye(e);
        for (i = 0; i < MAXP; i++) {
            Plane *p = &s_p[i];
            if (!p->on || !p->strike) continue;
            for (k = 0; k < 3; k++) {
                if (!paused) p->wp[k] += p->v[k] * dt;
                p->p[k] = p->wp[k] - (e[k] - s_strike_eye0[k]);
            }
        }
    }
    /* the voices follow their planes */
    for (i = 0; i < MAXP; i++) {
        Plane *p = &s_p[i];
        float d[3], dist, vol, fade;
        if (!p->on) continue;
        fade = sstep(0.0f, 4.0f, p->age) * (1.0f - sstep(0.0f, 5.0f, 0.0f)) ;
        if (p->kind == 1) {
            float lf = p->life - p->age;
            fade *= sstep(0.0f, 6.0f, lf);
            p->alpha_in = (!p->raid && (p->hz || v3len(p->p) > 3200.0f)) ? 1.0f : clampf(fade, 0.0f, 1.0f);   /* the horizon band and the far formations stay drawn: only the near sky fades */
        } else {
            p->alpha_in = clampf(sstep(0.0f, 1.6f, p->age) * sstep(0.0f, 1.6f, p->life - p->age), 0.0f, 1.0f);   /* it fades in and out over a second and a half: nothing pops in or out */
        }
        if (p->kind == 2 && p->age > p->crash_t - 0.3f) p->alpha_in *= clampf((p->crash_t - p->age) / 0.3f, 0.0f, 1.0f);
        dist = v3len(p->p);
        if (g_gpu_planes==1 && !p->hz && !p->strike) {
            float edge=sstep(950,1400,hypotf(p->p[0],p->p[1]));
            p->alpha_in*=edge;
            fade*=edge;
        }
        d[0] = p->p[0] / dist; d[1] = p->p[1] / dist; d[2] = p->p[2] / dist;
        if (p->snd && (p->kind == 1)) {
            vol = clampf(2200.0f / dist, 0.2f, 1.1f) * 0.34f * fade;
            if (xa2_pl_busy(p->snd)) voice_set(p->snd, vol * master() * wave.duck, d, 1.0f);
        } else if (p->snd) {
            if (p->strike) p->vol = clampf(520.0f / dist, 0.55f, 1.5f);       /* the air strike's plane: a roar that grows as it comes */
            if (p->df) p->vol = clampf((p->dfn ? 700.0f : 1800.0f) / dist, 0.15f, 0.9f) * (p->dfn ? 0.62f : 0.4f);       /* a dogfight's engine: by its distance */
            if (xa2_pl_busy(p->snd)) voice_set(p->snd, p->vol * master() * p->alpha_in, d, 1.0f);
            else p->snd = 0;
        }
    }
    if (s_ric_h) {                                /* the metal ricochet follows the pair: nearer = louder and clearer */
        float rd[3], rdist;
        if (s_ric_pl && s_p[s_ric_pl - 1].on) memcpy(s_ric_p, s_p[s_ric_pl - 1].p, sizeof s_ric_p);
        if (!xa2_pl_busy(s_ric_h)) { s_ric_h = 0; s_ric_pl = 0; }
        else {
            rdist = v3len(s_ric_p);
            if (rdist < 1.0f) rdist = 1.0f;
            rd[0] = s_ric_p[0] / rdist; rd[1] = s_ric_p[1] / rdist; rd[2] = s_ric_p[2] / rdist;
            voice_set(s_ric_h, clampf((250.0f - rdist) / 200.0f, 0.10f, 1.0f) * 0.9f * master(), rd, 1.0f);
        }
    }
    for (i = 0; i < 16; i++) {                    /* booms and guns already playing follow the player into and out of buildings */
        if (!s_os[i].h) continue;
        if (xa2_pl_busy(s_os[i].h)) voice_set(s_os[i].h, s_os[i].vol, s_os[i].dir, 1.0f);
        else s_os[i].h = 0;
    }
    for(i=0;i<MAXGL && *nspr+6<=PL_CAP;i++)
        if(s_gl[i].on && s_gl[i].behind) emit_glow(spr,nspr,&s_gl[i]);
    if (s_prof != &k_prof[1])
        for (i = 0; i < MAXP; i++)
            if (s_p[i].on && s_p[i].kind == 1 && !s_p[i].ghost && *nspr < PL_CAP - 80) { if (!s_night) emit_contrail(spr, nspr, &s_p[i]); emit_plane(spr, nspr, &s_p[i], W, H); }
    g_planes_nback = *nspr;
    for (i = 0; i < MAXGL; i++)
        if (s_gl[i].on && !s_gl[i].behind && *nspr < PL_CAP) emit_glow(spr, nspr, &s_gl[i]);
    for (i = 0; i < MAXPG; i++)
        if (s_pg[i].on && (s_night || s_pg[i].kind == 2) && *nspr < PL_CAP - 100) emit_pg(spr, nspr, &s_pg[i]);
    for (i = 0; i < MAXSL; i++)                       /* the beams under the planes, so a plane is a dark shape against its light */
        if (s_sl[i].on && s_night && *nspr < PL_CAP - 400) emit_searchlight(spr, nspr, &s_sl[i], W, H);
    if(s_raidcity) emit_balloons(spr,nspr,W,H);
    for (i = 0; i < MAXP; i++)
        if (s_p[i].on && !s_p[i].ghost && *nspr < PL_CAP - 80) {
            emit_shadow(spr, nspr, &s_p[i]);
            if (*nspr < PL_CAP && (s_prof == &k_prof[1] || s_p[i].kind != 1)) {
                int before = *nspr;
                emit_plane(spr, nspr, &s_p[i], W, H);
                s_card_depth = 0;
                if (s_p[i].strike && now - s_strike_note >= 1.0) {   /* where the strike plane is, once a second: was it on screen? */
                    float x = 0.0f, y = 0.0f, z = 0.0f;
                    int front = proj(s_p[i].p, &x, &y, &z);
                    s_strike_note = now;
                    fprintf(stderr, "[AIRSTRIKE] plane at %.0f m, %s, screen %.2f %.2f, %d vertices, alpha %.2f\n", (double)v3len(s_p[i].p),
                            !front ? "behind the camera" : fabsf(x) <= 1.0f && fabsf(y) <= 1.0f ? "on screen" : "out of view",
                            (double)x, (double)y, *nspr - before, (double)s_p[i].alpha_in);
                }
            }
        }
    for (i = 0; i < MAXTR; i++)
        if (s_tr[i].on && *nspr < PL_CAP) emit_tracer(spr, nspr, &s_tr[i], W, H);
    for (i = 0; i < MAXFX; i++)
        if (s_fx[i].on && *nfx < PL_CAP) emit_fx(fx, nfx, &s_fx[i]);
    return *nspr + *nfx > 0;
}

/* once a game frame (game_patches.c): when the world has not been drawn for a moment (menu, loading, cutscene), silence everything */
void game_planes_tick(void)
{
    double now;
    if (!s_last_build_real) return;
    now = real_now();
    if (now - s_last_build_real > 0.5) {
        int i;
        xa2_pl_stop_all();
        for (i = 0; i < MAXP; i++) { s_p[i].snd = 0; }
        s_last_build_real = 0.0;
    }
}
