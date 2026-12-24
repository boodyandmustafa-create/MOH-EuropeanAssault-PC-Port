/*
 * smoke.c -- SMOKE GRENADES (2026-11-29). Included at the end of game_patches.c after armor.c (same helpers: dm_rd / st_ray / rl_ms ...).
 *
 * What it is: a smoke grenade the player carries (a count, at most SMK_CARRY, one at the start of a life) and throws with its own key
 * (Controls row "Smoke grenade", default X; the input side counts presses in g_mkb_smoke_press). More canisters come from dead enemies: a chance
 * per kill like the armor shield (Setting "Smoke grenades": Off / Few / Normal / Many) as a grey canister with an orange band and a rising wisp
 * lying in the world (own 3D marker, drawn by the present thread: nv2a_gpu.c armor_world_draw, pixel shader pssmk), taken by walking into it.
 *
 * The thrown grenade is OUR OWN object, not one of the game's projectiles (no spawner, no slot, no damage definition to leak): a small
 * ballistic simulation on the game thread (gravity 10 m/s^2, the game's world ray st_ray for the bounces), drawn with the same canister icon.
 * When it comes to rest (or after SMK_FUSE seconds) a cloud is born: SMC_PUFFS big soft grey puffs (pixel shader psgas in nv2a_gpu.c, a cheap
 * cousin of the blood puffs) that grow, drift and thin out over SMC_LIFE seconds. Wall hiding is the blood puffs' trick: a few world rays per
 * frame from the eye to the puffs.
 *
 * Gameplay: enemy bullets (hook in grenade_cd_spawn, team 3 soldiers aiming at the player) get a random error when the line from the shooter
 * to the player passes through a cloud, a bigger one when the player stands inside it. Enemies keep seeing him: only their aim suffers.
 *
 * Threads: the item list is touched by the game thread (spawn, tick, wall test) and the present thread (smoke_collect_*), under one lock.
 * The camera comes from blood_puff.c (blood_puff_cam_get; gun_sway_view feeds it every frame while Smoke grenades is on).
 * ini: smoke=0..3, env RECOMP_SMOKE (default 0 = Off). Log lines start with [SMOKE].
 */

#include "smoke_model.h"   /* the user's grenade model (mods\recomp\smoke\grenade.bin) drawn by a software rasteriser, see smoke_icon_pixels below */

extern volatile unsigned g_mkb_smoke_press;
extern void recomp_screenfx_smoke(int n, int ms);
extern void game_hud_wake(void);                      /* game_patches.c: HUD Auto shows the HUD for 3 s */

#define SM_ITEMS    2100
#define SMK_CARRY   3                                /* canisters the player can hold */
#define SMK_FUSE    9.0f                              /* seconds from the throw to the cloud at the latest */
#define SMK_PICK_LIFE 30.0f                           /* gameplay seconds, dropped canisters only */
#define SMC_MAX     2                                 /* clouds alive at once */
#define SMC_PUFFS   1000                              /* puffs per cloud: many small ones (one batched draw), so the cloud reads as billows, not as a few big pictures */
#define SM_RS       0.62f                             /* puff size scale against the 72-puff version */
#define SMK_EMIT    10.0f                              /* seconds the canister keeps puffing smoke, then its model is removed */
#define SMC_LIFE    40.0f                             /* seconds a cloud lasts */
#define SMC_RADIUS  7.0f                              /* metres: what the aim error treats as inside the cloud */
#define SMK_PICKS   8                                 /* dropped canisters at once */

enum { SMI_FREE = 0, SMI_PICK = 1, SMI_PROJ = 2, SMI_PUFF = 3 };

typedef struct {
    int kind;
    float p[3];                                       /* world position now (updated by the game thread) */
    float v[3];                                       /* projectile: velocity, m/s */
    float off[3];                                     /* puff: where it ends up, relative to its cloud's centre */
    float cc[3];                                      /* puff: its cloud's centre (a copy: a cloud pushed out keeps its own while it fades) */
    float wind[2];                                    /* puff: drift, m/s */
    float rad[2];                                     /* puff: where the slow turbulent spreading ends up, metres from the cloud centre (x, y) */
    float tau;                                        /* puff: seconds the spreading takes to get 63% of the way */
    int cloud;                                        /* puff: its cloud */
    float r0, r1;                                     /* puff: half size at birth and at full growth */
    float life;                                       /* puff: seconds */
    float gt0;                                        /* birth, on the game clock s_gt */
    float die_gt;                                     /* puff: >= 0 = the cloud was pushed out at this time, it fades over 2 s */
    int bounces;
    float vis, vis_to;                                /* the wall test: how visible it is now (smoothed) and the last answer 0 / 1 */
    PickupFloor floor;
    double last_test;
    unsigned serial;
    float seed;
} SmItem;

typedef struct { int on; float c[3]; float gt0, life; float die_gt; int used; float ang, fl; } SmCloud;   /* used: ever started; ang: the canister's heading; fl: the floor's height */

typedef struct { float x, y, r, age, seed, alpha, kind, dx, dy, stretch, rm, depth; } SmokeDraw;   /* the same layout as BloodPuffDraw in nv2a_gpu.c */

static int s_sm_mode = -1;                            /* 0 Off, 1 On (the old Few drop rate: 12 %, sure drop after 12 dry kills); -1 = not read yet */
static int s_sm_have;                                 /* canisters carried */
static int s_sm_granted;                              /* the one a life starts with was given */
static uint32_t s_sm_obj;                             /* the player object the count belongs to */
static SmItem s_sm[SM_ITEMS];
static SmCloud s_smc[SMC_MAX];
static unsigned s_sm_serial;
static SRWLOCK s_sm_lock = SRWLOCK_INIT;
static unsigned s_sm_rng = 0x5DEECE66u;
static unsigned s_sm_seen_press;
static float s_sm_last_throw = -100.0f;
static float s_sm_last_gt;

int game_smoke_get(void)
{
    if (s_sm_mode < 0) {
        const char *e = getenv("RECOMP_SMOKE");
        s_sm_mode = e && *e && atoi(e) != 0 ? 1 : 0;   /* Off / On: an old Few / Normal / Many value in the ini or env counts as On */
    }
    return s_sm_mode;
}
void game_smoke_set(int m)
{
    game_smoke_get();
    s_sm_mode = m != 0 ? 1 : 0;
}
/* Smoke grenades wanted (the camera is then fed every frame by gun_sway_view) */
int game_smoke_active(void) { return game_smoke_get() > 0; }

static float sm_rand(void)
{
    s_sm_rng = s_sm_rng * 1664525u + 1013904223u;
    return (float)(s_sm_rng >> 8) * (1.0f / 16777216.0f);
}
static float sm_rr(float lo, float hi) { return lo + (hi - lo) * sm_rand(); }

static SmItem *sm_new(int kind)                       /* caller holds the lock; a free slot, else the oldest puff, else the oldest pickup */
{
    int i, slot = -1, pass;
    for (pass = 0; pass < 3 && slot < 0; pass++) {
        float oldest = 1e30f;
        for (i = 0; i < SM_ITEMS; i++) {
            if (pass == 0 && s_sm[i].kind == SMI_FREE) { slot = i; break; }
            if (pass == 1 && s_sm[i].kind == SMI_PUFF && s_sm[i].gt0 < oldest) { oldest = s_sm[i].gt0; slot = i; }
            if (pass == 2 && s_sm[i].kind == SMI_PICK && s_sm[i].gt0 < oldest) { oldest = s_sm[i].gt0; slot = i; }
        }
    }
    if (slot < 0)
        slot = 0;
    memset(&s_sm[slot], 0, sizeof s_sm[slot]);
    s_sm[slot].kind = kind;
    s_sm[slot].vis = 1.0f;
    s_sm[slot].vis_to = 1.0f;
    s_sm[slot].die_gt = -1.0f;
    s_sm[slot].serial = ++s_sm_serial;
    s_sm[slot].seed = sm_rand() * 6.2831853f;
    s_sm[slot].gt0 = s_gt;
    return &s_sm[slot];
}

/* a new level, a restart, a new player object: nothing carried, nothing lying around, no cloud */
void game_smoke_reset(const char *why)
{
    AcquireSRWLockExclusive(&s_sm_lock);
    memset(s_sm, 0, sizeof s_sm);
    memset(s_smc, 0, sizeof s_smc);
    ReleaseSRWLockExclusive(&s_sm_lock);
    if (s_sm_have || s_sm_granted)
        fprintf(stderr, "[SMOKE] reset (%s), carried %d\n", why, s_sm_have);
    s_sm_have = 0;
    s_sm_granted = 0;
}

/* an enemy soldier took a lethal hit (ai_tuning.c game_meter_add): maybe he drops a smoke grenade */
void game_smoke_enemy_died(uint32_t sol)
{
    static const float k_ch[4] = { 0.0f, 0.12f, 0.22f, 0.35f };
    static const int k_pity[4] = { 0, 12, 7, 4 };      /* this many kills in a row without a drop: the next one drops for sure */
    static int dry, logged, seen;
    uint32_t team = 0;
    float p[3], chance, roll;
    SmItem *it;
    int mode = game_smoke_get(), i, n = 0;
    if (mode <= 0 || game_freecam_active())
        return;
    if (!dm_rd(sol + 0xD8u, &team) || team != 3u)      /* enemies only */
        return;
    if (!dm_rdf(sol + 0x60u, &p[0]) || !dm_rdf(sol + 0x64u, &p[1]) || !dm_rdf(sol + 0x68u, &p[2]))
        return;
    if (!(fabsf(p[0]) < 100000.0f) || !(fabsf(p[1]) < 100000.0f) || !(fabsf(p[2]) < 100000.0f))
        return;
    chance = k_ch[mode];
    roll = sm_rand();
    if (seen < 10) {
        seen++;
        fprintf(stderr, "[SMOKE] enemy %08X died: roll %.2f vs chance %.2f, %d dry -> %s\n", sol, (double)roll, (double)chance, dry,
                (roll < chance || dry + 1 >= k_pity[mode]) ? "drop" : "no drop");
    }
    if (roll >= chance && ++dry < k_pity[mode])
        return;
    dry = 0;
    AcquireSRWLockExclusive(&s_sm_lock);
    for (i = 0; i < SM_ITEMS; i++)
        n += s_sm[i].kind == SMI_PICK;
    if (n >= SMK_PICKS) {                              /* full: the oldest canister goes */
        int old = -1;
        for (i = 0; i < SM_ITEMS; i++)
            if (s_sm[i].kind == SMI_PICK && (old < 0 || s_sm[i].gt0 < s_sm[old].gt0))
                old = i;
        if (old >= 0)
            s_sm[old].kind = SMI_FREE;
    }
    it = sm_new(SMI_PICK);
    it->p[0] = p[0] + (sm_rand() - 0.5f) * 0.9f;       /* beside the armor shield, not on it */
    it->p[1] = p[1] + (sm_rand() - 0.5f) * 0.9f;
    it->p[2] = p[2] + 0.55f;                           /* line-of-sight anchor */
    it->floor=(PickupFloor){-.55f,{0,0,1},0};
    ReleaseSRWLockExclusive(&s_sm_lock);
    if (logged < 20) {
        logged++;
        fprintf(stderr, "[SMOKE] enemy %08X died: smoke grenade dropped at %.1f %.1f %.1f (chance %.0f%%)\n", sol, (double)p[0], (double)p[1],
                (double)p[2], (double)(chance * 100.0f));
    }
}

/* how far the smoke may go: 24 world rays round the canister at chest height (and one up), cast once when the cloud is born (game thread, no lock) */
#define SM_NR 24
static float sm_free_at(const float *dist, float ang)
{
    float u = ang * (SM_NR / 6.2831853f);
    int i0;
    float f;
    u -= floorf(u / SM_NR) * SM_NR;
    i0 = (int)u;
    f = u - (float)i0;
    if (i0 >= SM_NR) i0 = 0;
    return dist[i0] + (dist[(i0 + 1) % SM_NR] - dist[i0]) * f;
}

/* the cloud: SMC_PUFFS puffs born over 1.4 s around c (world, Z up) */
static void sm_cloud(const float c0[3], float aseed)
{
    int ci = -1, i, k, pulled = 0;
    float c[3] = { c0[0] + cosf(aseed) * 0.11f, c0[1] + sinf(aseed) * 0.11f, c0[2] };    /* the smoke leaves from the head of the canister (its axis points along aseed) */
    float oldest = 1e30f;
    float freed[SM_NR], ceil_h = 6.0f;
    {   float o[3], e[3], hp[3], hn[3];
        int nok, hit;
        static const float hts[3] = { 0.35f, 1.1f, 2.0f };
        int hits = 0, hh;
        float mn = 99.0f, mx = 0.0f;
        o[0] = c0[0]; o[1] = c0[1];
        for (i = 0; i < SM_NR; i++) {
            float a = (float)i * (6.2831853f / SM_NR);
            freed[i] = 14.0f;
            for (hh = 0; hh < 3; hh++) {
                float dd;
                o[2] = c0[2] + hts[hh];
                e[0] = o[0] + cosf(a) * 14.0f; e[1] = o[1] + sinf(a) * 14.0f; e[2] = o[2];
                hit = st_ray(o, e, hp, hn, &nok);
                if (!hit)
                    continue;
                hits++;
                dd = st_len(hp[0] - o[0], hp[1] - o[1], hp[2] - o[2]);
                if (dd == dd && dd < freed[i])
                    freed[i] = dd;
            }
            if (freed[i] < 1.0f)
                freed[i] = 1.0f;
            if (freed[i] < mn) mn = freed[i];
            if (freed[i] > mx) mx = freed[i];
        }
        o[2] = c0[2] + 0.9f;
        fprintf(stderr, "[SMOKE] walls: %d of %d probe rays hit, free distance %.1f to %.1f m\n", hits, SM_NR * 3, (double)mn, (double)mx);
        e[0] = o[0]; e[1] = o[1]; e[2] = o[2] + 8.0f;
        hit = st_ray(o, e, hp, hn, &nok);
        if (hit) {
            ceil_h = (hp[2] - c0[2]);
            if (!(ceil_h == ceil_h) || ceil_h < 1.2f) ceil_h = 1.2f;
        }
    }
    AcquireSRWLockExclusive(&s_sm_lock);
    for (i = 0; i < SMC_MAX; i++)
        if (!s_smc[i].on) { ci = i; break; }
    if (ci < 0) {                                      /* three clouds already: the oldest fades out over 2 s */
        int old = 0;
        for (i = 0; i < SMC_MAX; i++)
            if (s_smc[i].gt0 < oldest) { oldest = s_smc[i].gt0; old = i; }
        for (k = 0; k < SM_ITEMS; k++)
            if (s_sm[k].kind == SMI_PUFF && s_sm[k].cloud == old && s_sm[k].die_gt < 0.0f)
                s_sm[k].die_gt = s_gt;
        s_smc[old].die_gt = s_gt;
        s_smc[old].on = 0;                              /* no more aim error from it; its puffs finish their fade */
        ci = old;
    }
    s_smc[ci].on = 1;
    s_smc[ci].used = 1;
    s_smc[ci].ang = aseed;
    s_smc[ci].fl = c0[2] - 0.06f;
    s_smc[ci].c[0] = c[0]; s_smc[ci].c[1] = c[1]; s_smc[ci].c[2] = c[2];
    s_smc[ci].gt0 = s_gt;
    s_smc[ci].life = SMC_LIFE;
    s_smc[ci].die_gt = -1.0f;
    s_smc[ci].life = SMC_LIFE + 2.0f;
    {
        float wx = sm_rr(-0.03f, 0.03f), wy = sm_rr(-0.03f, 0.03f);       /* a barely moving air: the cloud fills the place, it does not travel */
        for (k = 0; k < SMC_PUFFS; k++) {
            SmItem *it = sm_new(SMI_PUFF);
            float tb = SMK_EMIT * powf(sm_rand(), 0.7f);       /* born over the emission time, more and more of them later: a weak start that thickens */
            float prog = tb / SMK_EMIT;
            float sp = sm_rr(1.8f, 2.8f), spr = 0.06f + 0.55f * prog;
            float ang = aseed + (sm_rand() + sm_rand() - 1.0f) * spr, el = 0.785f + (sm_rand() + sm_rand() - 1.0f) * spr * 0.6f;   /* a thin line leaving the vent at 45 degrees, wider later */
            float ra = sm_rand() * 6.2831853f;
            it->cloud = ci;
            it->cc[0] = c[0]; it->cc[1] = c[1]; it->cc[2] = c[2] + 0.02f;     /* it starts AT the head of the canister */
            it->gt0 = s_gt + tb;
            float jf = 0.85f * sm_free_at(freed, ang) / 3.2f;   /* a wall close ahead: the jet is shorter, it does not go through it */
            if (jf > 1.0f) jf = 1.0f;
            it->v[0] = cosf(el) * cosf(ang) * sp * jf;         /* the jet: a thin wavy line at 45 degrees */
            it->v[1] = cosf(el) * sinf(ang) * sp * jf;
            it->v[2] = sinf(el) * sp;
            it->off[0] = sm_rr(0.7f, 1.0f);                    /* drag: the jet slows and the smoke goes on by spreading */
            it->off[1] = sm_rand() < 0.35f ? 0.3f * sm_rand() : 4.5f * powf(sm_rand(), 1.9f);   /* how high it billows: a third hugs the ground, most are low, a few go high */
            if (it->off[1] > ceil_h - 0.6f)
                it->off[1] = ceil_h - 0.6f;                    /* under a ceiling it stays below it */
            it->off[2] = c0[2] - 0.06f;                        /* the floor under the canister: a puff does not sink below it */
            float r1v = (sm_rr(0.40f, 0.70f) + 1.0f * prog) * SM_RS;     /* later puffs are bigger: the cloud swells as it thickens */
            {   float R = 12.0f * powf(sm_rand(), 0.55f) * (0.5f + 0.5f * prog), wl = sm_free_at(freed, ra) - 1.7f * r1v - 0.2f;     /* a puff may grow to ~2 r1: keep that far off the wall */       /* the turbulent spreading, to EVERY side and as random high up as low down: later puffs go further, the middle stays dense */
                if (wl < 0.3f) wl = 0.3f;
                if (R > wl) R = wl * (0.75f + 0.25f * sm_rand());     /* walls stop it: the smoke fills the room instead of going through */
                it->rad[0] = cosf(ra) * R;
                it->rad[1] = sinf(ra) * R;
                it->tau = sm_rr(3.0f, 6.0f);
                it->wind[0] = 0.0f;                              /* no drift: it only carried puffs into walls */
                it->wind[1] = 0.0f;
            }
            it->r0 = 0.03f;                                    /* tiny at the vent, then it grows */
            it->r1 = r1v;
            it->life = SMC_LIFE * sm_rr(0.65f, 1.10f);         /* wide spread: the cloud thins out puff by puff, everywhere */
            {   /* where it will REST is the jet's reach plus the spread (plus the meander): that sum, not each part, must stay inside the free distance in its direction */
                float Dx = it->v[0] / it->off[0] + it->rad[0], Dy = it->v[1] / it->off[0] + it->rad[1];
                float L = sqrtf(Dx * Dx + Dy * Dy), lim;
                if (L > 0.01f) {
                    lim = sm_free_at(freed, atan2f(Dy, Dx)) - 2.3f * r1v - 0.6f;
                    if (lim < 0.3f) lim = 0.3f;
                    if (L > lim) {
                        float q = lim / L;
                        it->v[0] *= q; it->v[1] *= q; it->rad[0] *= q; it->rad[1] *= q;
                        pulled++;
                    }
                }
            }
            it->p[0] = c[0]; it->p[1] = c[1]; it->p[2] = c[2] + 0.02f;
        }
    }
    ReleaseSRWLockExclusive(&s_sm_lock);
    fprintf(stderr, "[SMOKE] wall clamp: %d of %d puffs pulled back from a wall\n", pulled, SMC_PUFFS);
}

/* where a puff is now (the same maths on the game thread for the wall test, and on the present thread) */
static void sm_puff_pos(const SmItem *f, float t, float pos[3])
{
    float d = f->off[0], e = (1.0f - expf(-d * t)) / d;      /* the jet slows down by drag */
    float ez = (1.0f - expf(-3.0f * d * t)) / (3.0f * d);    /* its upward part stops 3x sooner */
    float sp = 1.0f - expf(-t / f->tau);                      /* the turbulent spreading: fast at first, then slower and slower */
    float ease = t < 2.0f ? t * 0.5f : 1.0f;                 /* the snaking of the plume grows in over 2 s */
    float vl = sqrtf(f->v[0] * f->v[0] + f->v[1] * f->v[1]) + 1e-4f, g = fmodf(f->gt0 * 4.5f, 6.2831853f);
    float lat = 0.30f * ease * sinf(1.2f * t + g) * expf(-0.12f * t);    /* puffs born close in time share the phase: the plume meanders as one, then it dissolves into the spread */
    pos[0] = f->cc[0] + f->v[0] * e + f->wind[0] * t + f->rad[0] * sp - f->v[1] / vl * lat;
    pos[1] = f->cc[1] + f->v[1] * e + f->wind[1] * t + f->rad[1] * sp + f->v[0] / vl * lat;
    pos[2] = f->cc[2] + f->v[2] * ez + f->off[1] * (1.0f - expf(-t / 3.0f)) + 0.05f * ease * sinf(0.9f * t + 0.7f * g);
    if (pos[2] < f->off[2] + 0.06f)
        pos[2] = f->off[2] + 0.06f;
}

/* the throw: from the camera, along where the player looks */
static void sm_throw(void)
{
    float rot[9], t[3], eye[3], th, tv, f[3], r[3], u[3], st[3], hp[3], hn[3];
    int nok, i;
    SmItem *it;
    if (!blood_puff_cam_get(rot, t, eye, &th, &tv))
        return;
    f[0] = rot[2]; f[1] = rot[5]; f[2] = rot[8];       /* the camera's forward, right and up in the world (the columns of the view matrix) */
    r[0] = rot[0]; r[1] = rot[3]; r[2] = rot[6];
    u[0] = rot[1]; u[1] = rot[4]; u[2] = rot[7];
    for (i = 0; i < 3; i++)
        st[i] = eye[i] + f[i] * 0.45f + r[i] * 0.12f - u[i] * 0.08f;
    AcquireSRWLockExclusive(&s_sm_lock);
    it = sm_new(SMI_PROJ);
    for (i = 0; i < 3; i++) {
        it->p[i] = st[i];
        it->v[i] = f[i] * 11.0f;
    }
    it->v[2] += 2.4f;                                  /* a little lob */
    it->off[2] = st[2];
    it->off[1] = eye[2] - 1.8f;                        /* a floor net: about where his feet are, for when the world ray misses */                                /* where it started: the floor is not far below (a safety if the world ray ever misses) */
    ReleaseSRWLockExclusive(&s_sm_lock);
    s_sm_last_throw = s_gt;
    s_sm_have--;
    game_hud_wake(), recomp_screenfx_smoke(s_sm_have, 2200);
    fprintf(stderr, "[SMOKE] thrown from %.1f %.1f %.1f, %d left\n", (double)st[0], (double)st[1], (double)st[2], s_sm_have);
}

/* one step of every flying canister (game thread, once per frame). Runs WITHOUT the lock: only this thread creates, moves or removes
 * flying canisters (the present thread only reads them), and the world ray is a call into the game's code that must not run under our lock. */
static void sm_step(float dt)
{
    int i;
    for (i = 0; i < SM_ITEMS; i++) {
        SmItem *f = &s_sm[i];
        float p1[3], hp[3], hn[3], sp;
        int nok, hit, deploy = 0, k;
        if (f->kind != SMI_PROJ)
            continue;
        if (f->die_gt >= 0.0f) {                       /* lying on the ground and puffing: the model goes when the smoke has come out */
            if (s_gt - f->die_gt >= SMK_EMIT)
                f->kind = SMI_FREE;
            continue;
        }
        f->v[2] -= 10.0f * dt;
        for (k = 0; k < 3; k++)
            p1[k] = f->p[k] + f->v[k] * dt;
        {   /* the game's world ray misses very short segments (his log: 0.13 m rays never hit, the canister fell through the floor):
             * look ahead at least 1.5 m along the flight, and count it a hit only when the point is within this step */
            float sl = st_len(p1[0] - f->p[0], p1[1] - f->p[1], p1[2] - f->p[2]), la[3], ahead = 1.5f, hd;
            if (sl < 0.0001f) sl = 0.0001f;
            for (k = 0; k < 3; k++)
                la[k] = f->p[k] + (p1[k] - f->p[k]) / sl * ahead;
            hit = st_ray(f->p, la, hp, hn, &nok);
            if (hit) {
                hd = st_len(hp[0] - f->p[0], hp[1] - f->p[1], hp[2] - f->p[2]);
                if (hd > sl + 0.02f)
                    hit = 0;
            }
        }
        if (hit) {
            float vn;
            if (!nok) {                                /* no sane normal from the game: bounce straight back */
                float l = st_len(f->v[0], f->v[1], f->v[2]);
                if (l < 0.01f) l = 1.0f;
                hn[0] = -f->v[0] / l; hn[1] = -f->v[1] / l; hn[2] = -f->v[2] / l;
            }
            vn = f->v[0] * hn[0] + f->v[1] * hn[1] + f->v[2] * hn[2];
            if (vn < 0.0f) {
                for (k = 0; k < 3; k++)
                    f->v[k] -= 1.35f * vn * hn[k];     /* bounce (restitution 0.35) */
                f->v[0] *= 0.7f; f->v[1] *= 0.7f;      /* and scrub speed along the surface */
            }
            for (k = 0; k < 3; k++)
                f->p[k] = hp[k] + hn[k] * 0.08f;
            f->bounces++;
            sp = st_len(f->v[0], f->v[1], f->v[2]);
            if ((f->bounces >= 1 && sp < 1.6f) || f->bounces >= 5)
                deploy = 1;
        } else if (p1[2] < f->off[1] && f->v[2] < 0.0f) {   /* the world ray saw no floor: the net under his feet catches it */
            float u2 = (f->p[2] - f->off[1]) / (f->p[2] - p1[2]);
            u2 = u2 < 0.0f ? 0.0f : u2 > 1.0f ? 1.0f : u2;
            for (k = 0; k < 3; k++)
                hp[k] = f->p[k] + (p1[k] - f->p[k]) * u2;
            hn[0] = 0.0f; hn[1] = 0.0f; hn[2] = 1.0f;
            f->v[2] *= -0.35f; f->v[0] *= 0.7f; f->v[1] *= 0.7f;
            for (k = 0; k < 3; k++)
                f->p[k] = hp[k];
            f->p[2] += 0.08f;
            f->bounces++;
            sp = st_len(f->v[0], f->v[1], f->v[2]);
            if ((f->bounces >= 1 && sp < 1.6f) || f->bounces >= 5)
                deploy = 1;
        } else {
            for (k = 0; k < 3; k++)
                f->p[k] = p1[k];
        }
        if (s_gt - f->gt0 >= SMK_FUSE)
            deploy = 1;
        if (f->p[2] < -500.0f || !(f->p[2] == f->p[2]))        /* fell out of the world: drop it */
            f->kind = SMI_FREE;
        else if (deploy) {
            float c[3];
            c[0] = f->p[0]; c[1] = f->p[1]; c[2] = f->p[2];
            if (c[2] < f->off[1] - 1.5f)
                c[2] = f->off[1];                  /* it fell through: the cloud stands about where the thrower's feet were */
            f->p[0] = c[0]; f->p[1] = c[1]; f->p[2] = c[2];
            f->v[0] = f->v[1] = f->v[2] = 0.0f;
            f->die_gt = s_gt;                          /* now it lies there */
            fprintf(stderr, "[SMOKE] cloud at %.1f %.1f %.1f after %.2f s, %d bounces\n", (double)c[0], (double)c[1], (double)c[2],
                    (double)(s_gt - f->gt0), f->bounces);
            sm_cloud(c, f->seed);
        }
    }
}

/* once per frame from game_pc_note (the player's look-update) */
static void smoke_tick(uint32_t pc)
{
    float dt, hp, rot[9], t[3], eye[3], th, tv;
    uint32_t sol = MEM32(0x3E8D08);
    int mode = game_smoke_get(), i;
    (void)pc;
    dt = s_gt - s_sm_last_gt;
    s_sm_last_gt = s_gt;
    if (dt < 0.0f || dt > 0.1f)
        dt = dt < 0.0f ? 0.0f : 0.1f;
    if (!(sol >= 0x80000000u && sol < 0x84000000u))
        return;
    if (sol != s_sm_obj) {
        s_sm_obj = sol;
        game_smoke_reset("new player object");
        s_sm_seen_press = g_mkb_smoke_press;
    }
    {   /* a restart may keep the player object: a jump of the player's position (a respawn) or a dead frame starts a new life */
        float pp[3];
        static float lastp[3];
        static int havep;
        if (eg_player_pos(pp)) {
            if (havep && st_len(pp[0] - lastp[0], pp[1] - lastp[1], pp[2] - lastp[2]) > 15.0f) {
                fprintf(stderr, "[SMOKE] the player jumped %.0f m: a new life\n", (double)st_len(pp[0] - lastp[0], pp[1] - lastp[1], pp[2] - lastp[2]));
                game_smoke_reset("respawn");
                s_sm_seen_press = g_mkb_smoke_press;
            }
            lastp[0] = pp[0]; lastp[1] = pp[1]; lastp[2] = pp[2];
            havep = 1;
        }
    }
    hp = MEMF(sol + 0x3B0);
    if (mode <= 0) {
        s_sm_seen_press = g_mkb_smoke_press;
        return;
    }
    if (!(hp > 0.0f) || !(hp < 100000.0f)) {           /* dead (or not set up yet): what he carried goes with him */
        s_sm_have = 0;
        s_sm_granted = 0;
        s_sm_seen_press = g_mkb_smoke_press;
        return;
    }
    if (!s_sm_granted) {                               /* a life starts with one, so the first throw does not wait for luck */
        s_sm_granted = 1;
        if (s_sm_have < 1)
            s_sm_have = 1;
        fprintf(stderr, "[SMOKE] a life starts with %d smoke grenade\n", s_sm_have);
    }
    /* the key / button: a throw */
    if (g_mkb_smoke_press != s_sm_seen_press) {
        s_sm_seen_press = g_mkb_smoke_press;
        if (!game_freecam_active() && !recomp_menu_up() && !game_split_mode() && s_gt - s_sm_last_throw > 0.7f) {
            if (s_sm_have > 0)
                sm_throw();
            else
                game_hud_wake(), recomp_screenfx_smoke(0, 1800);
        }
    }
    if (dt <= 0.0f)
        return;
    sm_step(dt);
    AcquireSRWLockExclusive(&s_sm_lock);
    /* pickups: expire, and take one when the player walks into it; puffs: expire; clouds: expire */
    if (blood_puff_cam_get(rot, t, eye, &th, &tv) && !game_freecam_active() && !recomp_menu_up()) {
        for (i = 0; i < SM_ITEMS; i++) {
            SmItem *f = &s_sm[i];
            float dx, dy, dz;
            if (f->kind == SMI_PICK) {
                if (s_gt - f->gt0 >= SMK_PICK_LIFE) {
                    f->kind = SMI_FREE;
                    continue;
                }
                dx = f->p[0] - eye[0];
                dy = f->p[1] - eye[1];
                dz = f->p[2] - eye[2];
                if (dx * dx + dy * dy < 1.35f * 1.35f && fabsf(dz) < 2.4f && f->vis_to > 0.5f && s_sm_have < SMK_CARRY) {
                    s_sm_have++;
                    f->kind = SMI_FREE;
                    pickup_sound(1);
                    game_hud_wake(), recomp_screenfx_smoke(s_sm_have, 2600);
                    fprintf(stderr, "[SMOKE] picked up a smoke grenade: now %d\n", s_sm_have);
                }
            } else if (f->kind == SMI_PUFF) {
                float age = s_gt - f->gt0;
                if (age > f->life || (f->die_gt >= 0.0f && s_gt - f->die_gt > 2.0f))
                    f->kind = SMI_FREE;
            }
        }
    }
    for (i = 0; i < SMC_MAX; i++)
        if (s_smc[i].on && s_gt - s_smc[i].gt0 > s_smc[i].life)
            s_smc[i].on = 0;
    for (i = 0; i < SM_ITEMS; i++) {                   /* keep the puffs' world position current for the wall test */
        SmItem *f = &s_sm[i];
        if (f->kind == SMI_PUFF && s_gt >= f->gt0)
            sm_puff_pos(f, s_gt - f->gt0, f->p);
    }
    ReleaseSRWLockExclusive(&s_sm_lock);
}

/* the wall test for the PUFFS: each frame the 48 puffs on screen that waited longest get one world ray from the eye to them (a puff behind a wall is hidden). */
static void sm_cell_occlusion(const float eye[3], const float rot[9], const float t[3], float th, float tv, double now)
{
    enum { PER = 48 };
    int pick[PER];
    unsigned serial[PER];
    float reps[PER][3];
    int np = 0, i, k, j;
    static double acc_us;
    static int acc_n;
    AcquireSRWLockExclusive(&s_sm_lock);
    for (k = 0; k < PER; k++) {
        int best = -1;
        for (i = 0; i < SM_ITEMS; i++) {
            const SmItem *f = &s_sm[i];
            float c[3];
            int ax, dup = 0;
            if (f->kind != SMI_PUFF || s_gt < f->gt0)
                continue;
            for (j = 0; j < np; j++)
                if (pick[j] == i) dup = 1;
            if (dup)
                continue;
            for (ax = 0; ax < 3; ax++)
                c[ax] = f->p[0] * rot[ax] + f->p[1] * rot[3 + ax] + f->p[2] * rot[6 + ax] + t[ax];
            {   /* off screen: not tested; one that has not been tested for a second is hidden, so that turning round does not show it through a wall before its ray is back */
                if (c[2] < 0.2f || fabsf(c[0]) > c[2] * th * 1.6f + 3.0f || fabsf(c[1]) > c[2] * tv * 1.6f + 3.0f) {
                    if (now - f->last_test > 1000.0)
                        s_sm[i].vis_to = 0.0f;
                    continue;
                }
            }
            if (best >= 0 && f->last_test >= s_sm[best].last_test)
                continue;
            best = i;
        }
        if (best < 0)
            break;
        pick[np] = best;
        serial[np] = s_sm[best].serial;
        memcpy(reps[np], s_sm[best].p, sizeof reps[np]);
        s_sm[best].last_test = now;
        np++;
    }
    ReleaseSRWLockExclusive(&s_sm_lock);
    {   double t0 = rl_ms();
        int res[PER];
        for (k = 0; k < np; k++) {
            float d[3], l, end[3], hp[3], hn[3];
            int nok, hit = 0;
            reps[k][2] += 0.3f;                                  /* a puff lying on the floor: aim a little above it, a grazing ray would hit the floor */
            d[0] = reps[k][0] - eye[0]; d[1] = reps[k][1] - eye[1]; d[2] = reps[k][2] - eye[2];
            l = st_len(d[0], d[1], d[2]);
            if (l == l && l >= 1.0f && l < 2000.0f) {
                end[0] = reps[k][0] - d[0] / l * 0.05f; end[1] = reps[k][1] - d[1] / l * 0.05f; end[2] = reps[k][2] - d[2] / l * 0.05f;
                hit = st_ray(eye, end, hp, hn, &nok);
            }
            res[k] = hit;
        }
        acc_us += (rl_ms() - t0) * 1000.0; acc_n += np;
        if (acc_n >= 6000) {
            fprintf(stderr, "[SMOKE] wall rays: %.1f us each\n", acc_us / acc_n);
            acc_us = 0.0; acc_n = 0;
        }
        AcquireSRWLockExclusive(&s_sm_lock);
        for (k = 0; k < np; k++)
            if (s_sm[pick[k]].kind == SMI_PUFF && s_sm[pick[k]].serial == serial[k])
                s_sm[pick[k]].vis_to = res[k] ? 0.0f : 1.0f;
        ReleaseSRWLockExclusive(&s_sm_lock);
    }
}

/* the wall test, game thread, once per frame (main view; called next to game_armor_occlusion): the two items that waited longest get the
 * game's world ray from the eye to a little before them. A hit = something solid is in front, so it is hidden. */
void game_smoke_occlusion(void)
{
    float rot[9], t[3], eye[3], th, tv;
    int pass;
    double now = rl_ms();
    if (game_smoke_get() <= 0 || !blood_puff_cam_get(rot, t, eye, &th, &tv))
        return;
    sm_cell_occlusion(eye, rot, t, th, tv, now);
    for (pass = 0; pass < 2; pass++) {
        float pos[3], d[3], end[3], hp[3], hn[3], l;
        PickupFloor floor={0};
        int dropped=0;
        int i, best = -1, nok, hit;
        unsigned serial = 0;
        AcquireSRWLockExclusive(&s_sm_lock);
        for (i = 0; i < SM_ITEMS; i++) {
            const SmItem *f = &s_sm[i];
            if (f->kind == SMI_FREE || f->kind == SMI_PUFF)       /* the puffs are hidden per pixel by the depth test in the draw (nv2a_gpu.c zdep); a ray per puff took 15 s to come round, so smoke stayed hidden after the player moved */
                continue;
            if (best < 0 || f->last_test < s_sm[best].last_test)
                best = i;
        }
        if (best >= 0) {
            memcpy(pos, s_sm[best].p, sizeof pos);
            dropped=s_sm[best].kind==SMI_PICK;
            floor=s_sm[best].floor;
            s_sm[best].last_test = now + (double)pass;
            serial = s_sm[best].serial;
        }
        ReleaseSRWLockExclusive(&s_sm_lock);
        if (best < 0)
            return;
        if (dropped && !floor.ready) floor=pickup_floor(pos,.55f);
        d[0] = pos[0] - eye[0]; d[1] = pos[1] - eye[1]; d[2] = pos[2] - eye[2];
        l = st_len(d[0], d[1], d[2]);
        if (!(l == l) || l < 0.6f || l > 2000.0f)
            hit = 0;
        else {
            end[0] = pos[0] - d[0] / l * 0.25f; end[1] = pos[1] - d[1] / l * 0.25f; end[2] = pos[2] - d[2] / l * 0.25f;
            hit = st_ray(eye, end, hp, hn, &nok);
        }
        AcquireSRWLockExclusive(&s_sm_lock);
        if (s_sm[best].kind != SMI_FREE && s_sm[best].serial == serial) {
            if (dropped) s_sm[best].floor=floor;
            s_sm[best].vis_to = hit ? 0.0f : 1.0f;
        }
        ReleaseSRWLockExclusive(&s_sm_lock);
    }
}

/* ENEMY AIM: hook in grenade_cd_spawn (sp = the guest stack at the spawner's entry). A bullet of an enemy soldier that is aimed at the player gets a
 * random error when the line to him goes through a cloud, a bigger one when he stands inside it. The projectile's direction is three floats at
 * argument 4; the bullets are near-hitscan, so a few degrees are a miss. */
static void smoke_bullet_filter(uint32_t sp)
{
    uint32_t owner, pos, dir;
    float pp[3], a[3], b[3], d[3], ab[3], ab2, u, dist, dn, dot, spread = 0.0f, factor, rv[3], l;
    int i, hit = 0, inside = 0;
    static unsigned logged;
    if (game_smoke_get() <= 0)
        return;
    if (MEM32(sp + 4 + 24) == 9u)                      /* a thrown grenade, not a bullet */
        return;
    owner = MEM32(sp + 4 + 32);
    pos = MEM32(sp + 4 + 12);
    dir = MEM32(sp + 4 + 16);
    if (!eg_guest_ok(owner) || !eg_guest_ok(pos) || !eg_guest_ok(dir))
        return;
    if (MEM32(owner) != 0x317008u || MEM32(owner + 0xD8) != 3u || !eg_player_pos(pp))
        return;
    a[0] = eg_f(pos); a[1] = eg_f(pos + 4); a[2] = eg_f(pos + 8);
    d[0] = eg_f(dir); d[1] = eg_f(dir + 4); d[2] = eg_f(dir + 8);
    b[0] = pp[0]; b[1] = pp[1]; b[2] = pp[2] + 0.4f;
    ab[0] = b[0] - a[0]; ab[1] = b[1] - a[1]; ab[2] = b[2] - a[2];
    ab2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    dn = st_len(d[0], d[1], d[2]);
    if (ab2 < 4.0f || ab2 > 90000.0f || dn < 0.01f || !(dn == dn))
        return;
    dist = sqrtf(ab2);
    dot = (ab[0] * d[0] + ab[1] * d[1] + ab[2] * d[2]) / (dist * dn);
    if (dot < 0.90f)                                   /* not aimed at the player */
        return;
    factor = 0.0f;
    AcquireSRWLockExclusive(&s_sm_lock);
    for (i = 0; i < SMC_MAX; i++) {
        const SmCloud *c = &s_smc[i];
        float age, cc[3], q[3], f, dd, in;
        if (!c->on)
            continue;
        age = s_gt - c->gt0;
        if (age < 0.8f)
            continue;
        f = age < 2.8f ? (age - 0.8f) * 0.5f : 1.0f;                     /* the cloud thickens */
        if (age > c->life - 4.0f)
            f *= (c->life - age) * 0.25f;                                /* and thins out at the end */
        if (f <= 0.0f)
            continue;
        cc[0] = c->c[0]; cc[1] = c->c[1]; cc[2] = c->c[2] + 1.2f;
        u = ((cc[0] - a[0]) * ab[0] + (cc[1] - a[1]) * ab[1] + (cc[2] - a[2]) * ab[2]) / ab2;
        u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
        q[0] = a[0] + ab[0] * u - cc[0]; q[1] = a[1] + ab[1] * u - cc[1]; q[2] = a[2] + ab[2] * u - cc[2];
        dd = st_len(q[0], q[1], q[2]);
        in = st_len(b[0] - cc[0], b[1] - cc[1], b[2] - cc[2]);
        if (in < SMC_RADIUS) {
            inside = 1;
            if (f > factor) factor = f;
        } else if (dd < SMC_RADIUS * 0.85f) {
            hit = 1;
            if (f * 0.6f > factor) factor = f * 0.6f;
        }
    }
    ReleaseSRWLockExclusive(&s_sm_lock);
    if (!(inside || hit) || factor <= 0.0f)
        return;
    spread = (inside ? 0.20f : 0.13f) * factor;
    do {
        rv[0] = sm_rr(-1.0f, 1.0f); rv[1] = sm_rr(-1.0f, 1.0f); rv[2] = sm_rr(-1.0f, 1.0f);
        l = rv[0] * rv[0] + rv[1] * rv[1] + rv[2] * rv[2];
    } while (l > 1.0f || l < 0.04f);
    d[0] = d[0] / dn + rv[0] * spread;
    d[1] = d[1] / dn + rv[1] * spread;
    d[2] = d[2] / dn + rv[2] * spread;
    l = st_len(d[0], d[1], d[2]);
    if (!(l > 0.01f))
        return;
    MEMF(dir) = d[0] / l;
    MEMF(dir + 4) = d[1] / l;
    MEMF(dir + 8) = d[2] / l;
    if (logged < 16) {
        logged++;
        fprintf(stderr, "[SMOKE] enemy bullet (%s the cloud, distance %.0f m) spread %.3f\n", inside ? "player inside" : "line through", (double)dist, (double)spread);
    }
}

/* ---- the present thread ---- */

/* the present thread asks for the canister picture: the model turned so its long axis points along axis (camera frame), rolled by roll radians.
 * out = SMM_N x SMM_N RGBA bytes. 0 = no model file (the caller draws the plain shader cylinder instead). */
int smoke_pickup_mesh(const PickupVertex **v, const unsigned short **ix, const unsigned char **rgb,
                      int *nv, int *nt, int *w, int *h)
{
    if (!smm_load("mods\\recomp\\smoke\\grenade.bin")) return 0;
    *v=s_smm_v; *ix=s_smm_i; *rgb=s_smm_tex;
    *nv=s_smm_nv; *nt=s_smm_nt; *w=s_smm_tw; *h=s_smm_th;
    return 1;
}

int smoke_icon_pixels(const float *axis, float roll, unsigned char *out)
{
    static int said;
    LARGE_INTEGER t0, t1, fq;
    if (!smm_load("mods\\recomp\\smoke\\grenade.bin")) {
        if (!said) {
            said = 1;
            fprintf(stderr, "[SMOKE] model file mods\\recomp\\smoke\\grenade.bin not found: drawing the plain cylinder\n");
        }
        return 0;
    }
    QueryPerformanceCounter(&t0);
    smm_render(out, axis, roll);
    QueryPerformanceCounter(&t1);
    if (said < 4) {
        QueryPerformanceFrequency(&fq);
        said++;
        fprintf(stderr, "[SMOKE] model render %.2f ms (%d triangles)\n", (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart, s_smm_nt);
    }
    return 1;
}

/* the game clock stands still in the pause menu (and in the F1 menu): nothing of the smoke is drawn over it */
static int sm_paused(double now)
{
    static float gt_seen;
    static double gt_moved;
    if (s_gt != gt_seen) {
        gt_seen = s_gt;
        gt_moved = now;
    }
    return now - gt_moved > 150.0 || recomp_menu_up();
}

int game_clock_paused(void)                        /* armor.c uses it too: the pickups are not drawn over the pause menu */
{
    return sm_paused(rl_ms());
}

/* the canisters (dropped and flying), projected, far first: the ArmorDraw layout, mode 1 dropped (with its glow), 2 in the air or lying after the throw */
int smoke_collect_icons(ArmorDraw *out, int max, float aspect)
{
    float rot[9], t[3], eye[3], th, tv, depth[SM_ITEMS];
    int n = 0, i, j;
    double now;
    static double last;
    float vk;
    (void)aspect;
    if (game_smoke_get() <= 0 || !blood_puff_cam_get(rot, t, eye, &th, &tv))
        return 0;
    now = rl_ms();
    if (sm_paused(now))
        return 0;
    {
        double dt = now - last;
        last = now;
        vk = 1.0f - expf(-(float)(dt < 0.0 ? 0.0 : dt > 100.0 ? 100.0 : dt) * 0.001f * 14.0f);
    }
    AcquireSRWLockExclusive(&s_sm_lock);
    for (i = 0; i < SM_ITEMS && n < max; i++) {
        SmItem *f = &s_sm[i];
        float age, p[3], c[3], dx, dy, dz, dist, fade, a, sz;
        int ax;
        if (f->kind != SMI_PICK && f->kind != SMI_PROJ)
            continue;
        age = s_gt - f->gt0;
        if (f->kind == SMI_PICK && age >= SMK_PICK_LIFE)
            continue;
        if (age < 0.0f)
            age = 0.0f;
        f->vis += (f->vis_to - f->vis) * vk;
        if (f->vis < 0.02f)
            continue;                                  /* behind a wall */
        p[0] = f->p[0];
        p[1] = f->p[1];
        p[2] = f->p[2] + (f->kind == SMI_PICK ? f->floor.dz : 0.0f);
        for (ax = 0; ax < 3; ax++)
            c[ax] = p[0] * rot[ax] + p[1] * rot[3 + ax] + p[2] * rot[6 + ax] + t[ax];
        if (c[2] < 0.2f)
            continue;                                  /* behind or inside the camera */
        dx = p[0] - eye[0]; dy = p[1] - eye[1]; dz = p[2] - eye[2];
        dist = sqrtf(dx * dx + dy * dy + dz * dz);
        fade = dist < 38.0f ? 1.0f : (dist > 60.0f ? 0.0f : (60.0f - dist) / 22.0f);
        if (fade <= 0.0f)
            continue;
        {
            float sx = 0.5f + 0.5f * c[0] / (c[2] * th);
            float sy = 0.5f - 0.5f * c[1] / (c[2] * tv);
            if (sx < -0.3f || sx > 1.3f || sy < -0.3f || sy > 1.3f)
                continue;
            a = fade * f->vis * (age < 0.3f ? age / 0.3f : 1.0f);
            if (f->kind == SMI_PICK)
                a *= fminf(1.0f, SMK_PICK_LIFE - age);
            if (c[2] < 0.7f)
                a *= (c[2] - 0.2f) / 0.5f;             /* right in front of the eye: thin out */
            {   static int said;
                if (said < 6 && f->kind == SMI_PICK) {
                    said++;
                    fprintf(stderr, "[SMOKE] icon on screen at %.2f %.2f, distance %.1f, alpha %.2f\n", (double)sx, (double)sy, (double)dist, (double)a);
                }
            }
            sz = f->kind == SMI_PICK ? 0.30f : 0.23f;   /* a box this many metres to each side, as a fraction of the picture's height below */
            out[n].x = sx;
            out[n].y = sy;
            out[n].r = 0.5f * sz / (c[2] * tv);
            out[n].alpha = a > 1.0f ? 1.0f : a;
            out[n].spin = f->kind == SMI_PICK ? 0.0f : (f->die_gt >= 0.0f ? f->seed * 2.0f : age * 7.0f + f->seed);
            out[n].phase = age + f->seed;
            {   /* the canister's axis in the world, then in the camera's frame (the shader draws a real cylinder along it) */
                float aw[3];
                if (f->kind == SMI_PICK) {
                    pickup_transform(&out[n],c,rot,th,tv,&f->floor,f->seed);
                    aw[0] = cosf(f->seed); aw[1] = sinf(f->seed); aw[2] = 0;
                } else if (f->die_gt >= 0.0f) {            /* lying on the ground */
                    aw[0] = cosf(f->seed); aw[1] = sinf(f->seed); aw[2] = 0.0f;
                    if (SMK_EMIT - (s_gt - f->die_gt) < 0.5f)
                        out[n].alpha *= (SMK_EMIT - (s_gt - f->die_gt)) * 2.0f;
                } else {                                   /* tumbling through the air, faster the faster it flies */
                    float a1 = age * 6.5f + f->seed, a2 = age * 8.3f + f->seed * 2.0f;
                    aw[0] = sinf(a1) * cosf(a2); aw[1] = sinf(a1) * sinf(a2); aw[2] = cosf(a1);
                }
                out[n].ax = aw[0] * rot[0] + aw[1] * rot[3] + aw[2] * rot[6];
                out[n].ay = aw[0] * rot[1] + aw[1] * rot[4] + aw[2] * rot[7];
                out[n].az = aw[0] * rot[2] + aw[1] * rot[5] + aw[2] * rot[8];
            }
            out[n].mode = f->kind == SMI_PICK ? 1.0f : 2.0f;
            out[n].dep = c[2];
            depth[n] = c[2];
            n++;
        }
    }
    ReleaseSRWLockExclusive(&s_sm_lock);
    for (i = 1; i < n; i++) {                          /* far first */
        ArmorDraw k = out[i];
        float kd = depth[i];
        for (j = i - 1; j >= 0 && depth[j] < kd; j--) {
            out[j + 1] = out[j];
            depth[j + 1] = depth[j];
        }
        out[j + 1] = k;
        depth[j + 1] = kd;
    }
    return n;
}

/* the flipbook sheet (mods/recomp/smoke/flip.bin, 1024x1024 RGBA, 4x4 frames cut from real smoke footage by tools_dbg\make_smoke_flip.py), read once for nv2a_gpu.c */
const unsigned char *smoke_flip_pixels(void)
{
    static unsigned char *px;
    static int tried;
    if (!tried) {
        FILE *f = fopen("mods\\recomp\\smoke\\flip.bin", "rb");
        tried = 1;
        if (f) {
            px = (unsigned char *)malloc(1024 * 1024 * 4);
            if (px && fread(px, 1, 1024 * 1024 * 4, f) != 1024 * 1024 * 4) {
                free(px);
                px = NULL;
            }
            fclose(f);
        }
        fprintf(stderr, "[SMOKE] flipbook %s\n", px ? "loaded" : "mods/recomp/smoke/flip.bin missing: noise puffs");
    }
    return px;
}

/* the smoke puffs alive now, projected, far first */
#include "snow.inc"
int smoke_collect_puffs(SmokeDraw *out, int max, float aspect)
{
    float rot[9], t[3], eye[3], th, tv, depth[SM_ITEMS];
    int n = 0, i, j;
    double now;
    static double last;
    float vk;
    (void)aspect;
    if (game_smoke_get() <= 0 || !blood_puff_cam_get(rot, t, eye, &th, &tv))
        return 0;
    now = rl_ms();
    if (sm_paused(now))
        return 0;
    {
        double dt = now - last;
        last = now;
        vk = 1.0f - expf(-(float)(dt < 0.0 ? 0.0 : dt > 100.0 ? 100.0 : dt) * 0.001f * 6.0f);     /* the wall test's answer eases in over ~170 ms */
    }
    AcquireSRWLockExclusive(&s_sm_lock);
    for (i = 0; i < SM_ITEMS && n < max; i++) {
        SmItem *f = &s_sm[i];
        float age, pos[3], c[3], r, a, rr, sx, sy, fade, dist, life, ab;
        int ax;
        if (f->kind != SMI_PUFF)
            continue;
        age = s_gt - f->gt0;
        if (age < 0.0f)
            continue;                                  /* not born yet */
        life = f->life;
        f->vis += (f->vis_to - f->vis) * vk;
        if (f->vis < 0.02f)
            continue;                                  /* behind a wall */
        sm_puff_pos(f, age, pos);
        for (ax = 0; ax < 3; ax++)
            c[ax] = pos[0] * rot[ax] + pos[1] * rot[3 + ax] + pos[2] * rot[6 + ax] + t[ax];
        if (c[2] < 0.12f)
            continue;                                  /* behind or inside the camera */
        {
            float dx = pos[0] - eye[0], dy = pos[1] - eye[1], dz = pos[2] - eye[2];
            dist = sqrtf(dx * dx + dy * dy + dz * dz);
        }
        if (dist > 90.0f)
            continue;
        r = f->r0 + (f->r1 - f->r0) * (1.0f - expf(-0.45f * age)) * (1.0f + 1.0f * age / life);   /* tiny at the vent, thicker as it ages and spreads */
        {   float hx = pos[0] - f->cc[0], hy = pos[1] - f->cc[1], hz = pos[2] - f->off[2];
            ab = age / life + 0.32f * fminf(sqrtf(hx * hx + hy * hy) * (1.0f / 11.0f), 1.0f) + 0.08f * fminf(hz * (1.0f / 5.0f), 1.0f);   /* the rim and the top go first, the heart last: it thins from every side */
            if (ab > 0.6f)
                r *= 1.0f - 0.3f * fminf((ab - 0.6f) * 2.5f, 1.0f);       /* and shrinks a little as it goes */
        }
        sx = 0.5f + 0.5f * c[0] / (c[2] * th);
        sy = 0.5f - 0.5f * c[1] / (c[2] * tv);
        rr = 0.5f * r / (c[2] * tv);
        if (rr > 1.2f)
            rr = 1.2f;
        if (sx < -0.5f - rr * 0.6f || sx > 1.5f + rr * 0.6f || sy < -0.5f - rr || sy > 1.5f + rr)
            continue;
        fade = c[2] < 0.7f ? (c[2] - 0.12f) / 0.58f : 1.0f;      /* very near the eye: thin out */
        a = fade * f->vis * (age < 0.5f ? age / 0.5f : 1.0f);
        {   float sg = 0.35f + (f->r1 / SM_RS - 0.35f) * 0.9f;   /* the first puffs are faint (a weak thin line), the later ones dense */
            a *= (sg < 0.35f ? 0.35f : sg > 1.0f ? 1.0f : sg) * 0.33f;  /* 0.33: seven times more puffs than the first version, on top of each other */
        }
        {   float hx = pos[0] - f->cc[0], hy = pos[1] - f->cc[1], dh = sqrtf(hx * hx + hy * hy) * (1.0f / 11.0f);   /* the middle is dense and stays white, the rim is thin */
            dh = dh < 0.25f ? 0.0f : dh > 1.0f ? 1.0f : (dh - 0.25f) / 0.75f;
            a *= 1.0f - 0.65f * dh * dh * (3.0f - 2.0f * dh);
        }
        if (f->die_gt >= 0.0f)
            a *= 1.0f - (s_gt - f->die_gt) * 0.5f;
        if (a < 0.02f)
            continue;
        out[n].x = sx; out[n].y = sy; out[n].r = rr; out[n].age = ab; out[n].seed = f->seed; out[n].alpha = a > 1.0f ? 1.0f : a;
        out[n].kind = 0.0f; out[n].dx = age * 0.6f; out[n].dy = 0.0f; out[n].stretch = 1.0f;
        out[n].rm = r * 0.7f; out[n].depth = c[2];
        depth[n] = c[2];
        n++;
    }
    ReleaseSRWLockExclusive(&s_sm_lock);
    {   /* frames: a puff whose half width is over 0.45 of the picture height covers most of the picture, and every puff is a layer over each pixel it covers.
         * Standing in a cloud keeps only the 40 nearest of those. */
        float bd[SM_ITEMS], thr;
        int nb = 0, m;
        for (i = 0; i < n; i++)
            if (out[i].r >= 0.45f)
                bd[nb++] = depth[i];
        if (nb > 40) {
            for (i = 1; i < nb; i++) {
                float v = bd[i];
                for (j = i - 1; j >= 0 && bd[j] > v; j--)
                    bd[j + 1] = bd[j];
                bd[j + 1] = v;
            }
            thr = bd[39];
            for (i = 0, m = 0; i < n; i++) {
                if (out[i].r >= 0.45f && depth[i] > thr)
                    continue;
                out[m] = out[i];
                depth[m] = depth[i];
                m++;
            }
            n = m;
        }
    }
    for (i = 1; i < n; i++) {                          /* far first */
        SmokeDraw k = out[i];
        float kd = depth[i];
        for (j = i - 1; j >= 0 && depth[j] < kd; j--) {
            out[j + 1] = out[j];
            depth[j + 1] = depth[j];
        }
        out[j + 1] = k;
        depth[j + 1] = kd;
    }
    return n;
}
