/* BLOOD PUFFS (2026-11-26): Blood style "3D". When a soldier is hit, a set of blood particles is born at the wound. They live in
 * WORLD space (velocity, drag, gravity, a slow rise), so they stay where the blood was while the player turns or walks, and they
 * are drawn by the present thread (nv2a_gpu.c puff_draw) as billboards whose shape is made by a pixel shader: animated noise that
 * is eroded as the particle ages, so the picture keeps changing and the blood thins out and dries away.
 *
 * Every hit picks one of several PATTERNS so it never looks the same: a burst (a cloud of thick blobs), a jet (streaks that fly
 * along the bullet's line), a fan of fine droplets, or a mix. Kinds of particle: 0 thick blob, 1 thin mist, 2 streak (a billboard
 * stretched along its velocity), 3 droplet.
 *
 * Threads: blood_puff_hit / blood_puff_camera / the wall test run on the game thread, blood_puff_collect on the present thread (one lock).
 * The camera is the game's own transform (params + 0xD0: rows of 4 floats whose COLUMNS are right / up / forward, translation
 * row at +0x100 = -eye * R; see gun_sway_view in recomp_manual.c). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float x, y;               /* centre, fractions of the picture (0..1, top-left origin) */
    float r;                  /* half WIDTH as a fraction of the picture height */
    float age;                /* 0 (born) .. 1 (gone) */
    float seed;               /* shape seed */
    float alpha;              /* overall opacity 0..1 */
    float kind;               /* 0 thick blob, 1 thin mist, 2 streak, 3 droplet */
    float dx, dy;             /* streaks: the direction of travel on the picture (unit, in pixels) */
    float stretch;            /* length / width (1 = round) */
    float rm;                 /* radius in metres (the depth fade's thickness) */
    float depth;              /* view depth of the centre, metres */
} BloodPuffDraw;

extern int game_blood_style_get(void);
#define BP_MAX 240
#define BP_ROW 12             /* floats per sorted row: the 10 draw floats, 1 spare, the depth last */
typedef struct {
    int on;
    float p[3], v[3];
    float r0, r1;
    float life;               /* seconds */
    float drag, rise, grav;
    float seed, kind, stretch;
    double t0;                /* seconds */
    float vis, vis_to;        /* wall test: how visible it is now (smoothed) and what the last ray test said (0 / 1) */
    double last_test;         /* when the game thread last cast a ray to it (0 = never: a new puff is tested first) */
    unsigned serial;          /* tells a puff from the one that used its slot before */
    float tstop;              /* collision: the age (s) at which it hits a wall or a solid and stays there (< 0 = it does not) */
    int cst;                  /* collision test state: 0 nothing tested, 1 first half of the flight tested, 2 done */
    int mir;                  /* blood mist (kind >= 4): 1 = the footage is mirrored (then turned by ang) */
    float ang;                /* blood mist: the footage is turned by this many radians on the screen (the burst's direction) */
    double tkill;             /* blood mist: when it was told to go (> 0: it fades out over MIST_FADEOUT s instead of popping) */
} Puff;

static Puff s_pf[BP_MAX];
static unsigned s_serial;
static SRWLOCK s_lock = SRWLOCK_INIT;
static struct { float rot[9], t[3], eye[3], tan_h, tan_v; double at; int ok; } s_cam;
static int s_bp_log = -1;                 /* hits logged so far (the first 10 always, RECOMP_PUFF_LOG=1: 120) */

static double bp_now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

static unsigned s_rng = 0x1234567u;
static float bp_rand(void)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return (float)(s_rng >> 8) * (1.0f / 16777216.0f);
}
static float bp_rr(float lo, float hi) { return lo + (hi - lo) * bp_rand(); }

/* the main camera, once per frame (gun_sway_view): m = 3 rows of 4 floats, t = translation row, tanh / tanv = tan of the
 * horizontal / vertical half angle as the game's own projection holds them (camera params +0xB8 / +0xBC, set by
 * sub_0018B480 after the FOV / ultrawide widening, so they already carry the picture's shape) */
void blood_puff_camera(const float *m12, const float *t3, float tanh_, float tanv)
{
    int r, c;
    if (!(tanh_ > 0.2f && tanh_ < 6.0f && tanv > 0.15f && tanv < 5.0f))
        return;
    AcquireSRWLockExclusive(&s_lock);
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++)
            s_cam.rot[r * 3 + c] = m12[r * 4 + c];
    s_cam.t[0] = t3[0]; s_cam.t[1] = t3[1]; s_cam.t[2] = t3[2];
    for (r = 0; r < 3; r++)                /* the eye = -M * t (rows of M against the translation row) */
        s_cam.eye[r] = -(s_cam.rot[r * 3] * t3[0] + s_cam.rot[r * 3 + 1] * t3[1] + s_cam.rot[r * 3 + 2] * t3[2]);
    s_cam.tan_h = tanh_;
    s_cam.tan_v = tanv;
    s_cam.at = bp_now();
    s_cam.ok = 1;
    ReleaseSRWLockExclusive(&s_lock);
}

/* the near plane and far value (params +0xB0 / +0xB4) of that same camera, read at the same moment: the game builds its projection from them
 * (sub_0018B6C0 -> sub_00265F30: m[11] = 1 / near, OpenGL-style z, the stored depth is (z + 1) / 2). The chunks (gibs) need the live near. */
static float s_cam_near, s_cam_far;
static double s_cam_near_at;
void blood_puff_camera_near(float near_, float far_)
{
    if (!(near_ > 1e-4f && near_ < 10.0f))
        return;
    AcquireSRWLockExclusive(&s_lock);
    s_cam_near = near_;
    s_cam_far = far_;
    s_cam_near_at = bp_now();
    ReleaseSRWLockExclusive(&s_lock);
}
int blood_puff_cam_near_get(float *near_, float *far_)
{
    int ok;
    AcquireSRWLockExclusive(&s_lock);
    ok = s_cam_near > 0.0f && bp_now() - s_cam_near_at <= 1.0;
    *near_ = s_cam_near;
    *far_ = s_cam_far;
    ReleaseSRWLockExclusive(&s_lock);
    return ok;
}

/* The camera for other world-space drawing (armor pickups, armor.c): rot = the 3x3 (rows), t = translation row, eye, tan of the half
 * angles. 0 = no camera yet, or none for a second (a menu, a cut scene, a loading screen). */
int blood_puff_cam_get(float rot[9], float t[3], float eye[3], float *tanh_, float *tanv)
{
    int ok;
    if (!s_cam.ok)
        return 0;
    AcquireSRWLockExclusive(&s_lock);
    ok = bp_now() - s_cam.at <= 1.0;
    if (ok) {
        memcpy(rot, s_cam.rot, sizeof s_cam.rot);
        memcpy(t, s_cam.t, sizeof s_cam.t);
        memcpy(eye, s_cam.eye, sizeof s_cam.eye);
        *tanh_ = s_cam.tan_h;
        *tanv = s_cam.tan_v;
    }
    ReleaseSRWLockExclusive(&s_lock);
    return ok;
}

static int bp_add(const float p[3], const float v[3], float r0, float r1, float life, float drag, float rise, float grav,
                  float kind, float stretch, double now)
{
    int i, slot = 0;
    double oldest = 1e300;
    for (i = 0; i < BP_MAX; i++) {
        if (!s_pf[i].on) { slot = i; oldest = -1e300; break; }
        if (s_pf[i].t0 < oldest) { oldest = s_pf[i].t0; slot = i; }
    }
    s_pf[slot].on = 1;
    memcpy(s_pf[slot].p, p, sizeof s_pf[slot].p);
    memcpy(s_pf[slot].v, v, sizeof s_pf[slot].v);
    s_pf[slot].r0 = r0; s_pf[slot].r1 = r1; s_pf[slot].life = life;
    s_pf[slot].drag = drag; s_pf[slot].rise = rise; s_pf[slot].grav = grav;
    s_pf[slot].seed = bp_rand() * 100.0f; s_pf[slot].kind = kind; s_pf[slot].stretch = stretch;
    s_pf[slot].t0 = now;
    s_pf[slot].vis = 1.0f; s_pf[slot].vis_to = 1.0f;
    s_pf[slot].last_test = 0.0;
    s_pf[slot].serial = ++s_serial;
    s_pf[slot].tstop = -1.0f; s_pf[slot].cst = 0; s_pf[slot].mir = 0;
    s_pf[slot].ang = 0.0f; s_pf[slot].tkill = 0.0;
    return slot;
}

/* where a puff is t seconds after its birth (world), and which way it is moving. A puff that hit a solid stays where it hit. */
static void bp_pos(const Puff *f, float t, float pos[3])
{
    float e;
    if (f->tstop >= 0.0f && t > f->tstop)
        t = f->tstop;
    e = (1.0f - expf(-f->drag * t)) / f->drag;      /* distance factor of a velocity that decays by drag */
    pos[0] = f->p[0] + f->v[0] * e;
    pos[1] = f->p[1] + f->v[1] * e;
    pos[2] = f->p[2] + f->v[2] * e + f->rise * t - 0.5f * f->grav * t * t;
}

static void bp_vel(const Puff *f, float t, float vel[3])
{
    float k;
    if (f->tstop >= 0.0f && t > f->tstop) {
        vel[0] = vel[1] = vel[2] = 0.0f;
        return;
    }
    k = expf(-f->drag * t);
    vel[0] = f->v[0] * k;
    vel[1] = f->v[1] * k;
    vel[2] = f->v[2] * k + f->rise - f->grav * t;
}

/* WALL TEST, game thread, a few times per frame: the puff that has waited longest for a ray test. eye = the camera's eye,
 * pos = the puff now. The caller casts the game's world ray from eye to a little before pos and answers with blood_puff_vis.
 * 0 = nothing to test. */
int blood_puff_test_pick(float eye[3], float pos[3], int *idx, unsigned *serial)
{
    int i, best = -1;
    double now = bp_now();
    if (!s_cam.ok)
        return 0;
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < BP_MAX; i++) {
        const Puff *f = &s_pf[i];
        if (!f->on || now - f->t0 >= f->life)
            continue;
        if (best < 0 || f->last_test < s_pf[best].last_test)
            best = i;
    }
    if (best >= 0) {
        bp_pos(&s_pf[best], (float)(now - s_pf[best].t0), pos);
        memcpy(eye, s_cam.eye, sizeof s_cam.eye);
        s_pf[best].last_test = now;
        *idx = best;
        *serial = s_pf[best].serial;
    }
    ReleaseSRWLockExclusive(&s_lock);
    return best >= 0;
}

void blood_puff_vis(int idx, unsigned serial, int visible)
{
    AcquireSRWLockExclusive(&s_lock);
    if (idx >= 0 && idx < BP_MAX && s_pf[idx].on && s_pf[idx].serial == serial)
        s_pf[idx].vis_to = visible ? 1.0f : 0.0f;
    ReleaseSRWLockExclusive(&s_lock);
}

/* COLLISION TEST, game thread (game_puff_occlusion): a puff's flight is cut in two halves; the game's world ray is cast along each (a to b), and a hit
 * freezes the puff where it struck (tstop). Oldest puff first. 0 = nothing to test. Flights shorter than 10 cm are never tested. */
int blood_puff_coll_pick(float a[3], float b[3], int *idx, unsigned *serial, int *seg, float *ta, float *tb)
{
    int i, found = 0, guard;
    double now = bp_now();
    AcquireSRWLockExclusive(&s_lock);
    for (guard = 0; guard < BP_MAX && !found; guard++) {
        int best = -1;
        Puff *f;
        float p0[3], pm[3], pl[3], tm, d0, d1;
        for (i = 0; i < BP_MAX; i++) {
            if (!s_pf[i].on || s_pf[i].cst >= 2 || now - s_pf[i].t0 >= s_pf[i].life)
                continue;
            if (best < 0 || s_pf[i].t0 < s_pf[best].t0)
                best = i;
        }
        if (best < 0)
            break;
        f = &s_pf[best];
        tm = f->life * 0.5f;
        bp_pos(f, 0.0f, p0);
        bp_pos(f, tm, pm);
        bp_pos(f, f->life, pl);
        d0 = sqrtf((pm[0] - p0[0]) * (pm[0] - p0[0]) + (pm[1] - p0[1]) * (pm[1] - p0[1]) + (pm[2] - p0[2]) * (pm[2] - p0[2]));
        d1 = sqrtf((pl[0] - pm[0]) * (pl[0] - pm[0]) + (pl[1] - pm[1]) * (pl[1] - pm[1]) + (pl[2] - pm[2]) * (pl[2] - pm[2]));
        if (f->cst == 0 && d0 >= 0.10f) {
            memcpy(a, p0, sizeof p0); memcpy(b, pm, sizeof pm);
            *seg = 0; *ta = 0.0f; *tb = tm; found = 1;
        } else if (d1 >= 0.10f) {
            memcpy(a, pm, sizeof pm); memcpy(b, pl, sizeof pl);
            *seg = 1; *ta = tm; *tb = f->life; found = 1;
        } else {
            f->cst = 2;                                   /* too short a flight to matter */
            continue;
        }
        *idx = best;
        *serial = f->serial;
    }
    ReleaseSRWLockExclusive(&s_lock);
    return found;
}

/* the answer: hit = 1 with frac = how far along the segment the ray struck */
void blood_puff_coll_set(int idx, unsigned serial, int seg, float ta, float tb, int hit, float frac)
{
    AcquireSRWLockExclusive(&s_lock);
    if (idx >= 0 && idx < BP_MAX && s_pf[idx].on && s_pf[idx].serial == serial) {
        Puff *f = &s_pf[idx];
        if (hit) {
            f->tstop = ta + (tb - ta) * (frac < 0.0f ? 0.0f : frac > 1.0f ? 1.0f : frac) * 0.88f;
            f->cst = 2;
        } else
            f->cst = seg == 0 ? 1 : 2;
    }
    ReleaseSRWLockExclusive(&s_lock);
}

static void bp_rand_dir(float d[3])
{
    float l;
    do {
        d[0] = bp_rr(-1.0f, 1.0f); d[1] = bp_rr(-1.0f, 1.0f); d[2] = bp_rr(-1.0f, 1.0f);
        l = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    } while (l > 1.0f || l < 0.05f);
    l = sqrtf(l);
    d[0] /= l; d[1] /= l; d[2] /= l;
}

/* a velocity of speed sp along dir with a random cone of the given spread (0 = exactly along) */
static void bp_cone(const float dir[3], float sp, float spread, float v[3])
{
    float d[3];
    bp_rand_dir(d);
    v[0] = (dir[0] + d[0] * spread) * sp;
    v[1] = (dir[1] + d[1] * spread) * sp;
    v[2] = (dir[2] + d[2] * spread) * sp;
}

/* thick blobs: they follow the shot and slow down fast */
static void bp_cores(const float p[3], const float dir[3], int n, float s, double now)
{
    int k;
    for (k = 0; k < n; k++) {
        float d[3], v[3], q[3];
        bp_rand_dir(d);
        v[0] = d[0] * 0.5f + dir[0] * bp_rr(0.6f, 1.8f); v[1] = d[1] * 0.5f + dir[1] * bp_rr(0.6f, 1.8f);
        v[2] = d[2] * 0.5f + dir[2] * bp_rr(0.6f, 1.8f);
        q[0] = p[0] + d[0] * 0.04f; q[1] = p[1] + d[1] * 0.04f; q[2] = p[2] + d[2] * 0.04f;
        bp_add(q, v, 0.09f * s, bp_rr(0.26f, 0.40f) * s, bp_rr(0.9f, 1.3f), 3.2f, 0.06f, 0.5f, 0.0f, 1.0f, now);
    }
}

/* thin mist: big, faint, drifts and rises a little */
static void bp_mist(const float p[3], const float dir[3], int n, float s, double now)
{
    int k;
    for (k = 0; k < n; k++) {
        float d[3], v[3];
        bp_rand_dir(d);
        v[0] = d[0] * 0.5f + dir[0] * 0.5f; v[1] = d[1] * 0.5f + dir[1] * 0.5f; v[2] = d[2] * 0.5f + dir[2] * 0.5f;
        bp_add(p, v, 0.14f * s, bp_rr(0.50f, 0.85f) * s, bp_rr(1.1f, 1.7f), 1.8f, 0.18f, 0.0f, 1.0f, 1.0f, now);
    }
}

/* streaks: thin and long, shot along the bullet's line (or back out of the wound with back = 1) */
static void bp_streaks(const float p[3], const float dir[3], int n, float s, int back, double now)
{
    int k;
    float dd[3] = { back ? -dir[0] : dir[0], back ? -dir[1] : dir[1], back ? -dir[2] : dir[2] };
    for (k = 0; k < n; k++) {
        float v[3];
        bp_cone(dd, back ? bp_rr(2.0f, 4.0f) : bp_rr(4.0f, 7.5f), back ? 0.35f : 0.22f, v);
        bp_add(p, v, bp_rr(0.030f, 0.050f) * s, bp_rr(0.020f, 0.034f) * s, bp_rr(0.28f, 0.5f), 2.2f, 0.0f, 1.6f, 2.0f,
               bp_rr(3.5f, 6.5f), now);
    }
}

/* droplets: small round drops that fly out, then fall */
static void bp_drops(const float p[3], const float dir[3], int n, float s, float spread, double now)
{
    int k;
    for (k = 0; k < n; k++) {
        float v[3], r = bp_rr(0.016f, 0.040f) * s;
        bp_cone(dir, bp_rr(1.2f, 4.8f), spread, v);
        bp_add(p, v, r, r * 0.9f, bp_rr(0.35f, 0.85f), 1.4f, 0.0f, 5.5f, 3.0f, 1.0f, now);
    }
}

/* BLOOD MIST (2026-12-10): Blood style "Blood mist". The nine ActionVFX BloodMist clips are baked by tools_dbg\bake_mist_atlas.py into
 * mods\recomp\blood\mist.bin (3 x 3 clips, each 4 x 4 cells of 256 px; R density, G light from above, B / A flow to the next cell) and
 * a table of the clips (mist_table.h). A hit gives one cloud (more with Blood puff amount) = one puff of kind 4 + clip, a billboard
 * the shader (psmist in nv2a_gpu.c) plays from the sheet. The burst is mirrored so it goes the way the bullet goes on the screen
 * (decided once, at birth, with the camera of that moment), and the picture is placed so the footage's origin sits on the wound. */
typedef struct { float life, ou, ov, scale; int dirx; } MistClip;       /* seconds, origin in the cell (0..1), size relative to clip 8, the way its burst goes (+1 right, -1 left) */
#include "mist_table.h"
#define MIST_LIFE_SCALE 0.5f
extern int nv2a_gpu_mist_ready(void);
#include "mist_cen.h"
#define MIST_LIVE_MAX 28       /* clouds alive at once (2 per hit = 14 hits): when more are wanted the oldest FADE out (fill rate of big billboards) */
#define MIST_FADEOUT 0.45      /* seconds the oldest takes to fade out when it has to make room */
#define MIST_SIDE 1.30f        /* the jet's size (the first version had 1.5; 0.9 was too small) */
#define MIST_BODY 0.80f        /* the body that covers the wound, vs the jet's size */
static float bp_frac(float x) { return x - floorf(x); }

/* the atlas file, read once by the present thread (nv2a_gpu.c mist_init); the caller frees it */
unsigned char *blood_mist_load(void)
{
    FILE *f = fopen("mods\\recomp\\blood\\mist.bin", "rb");
    size_t n = (size_t)3072 * 3072 * 4, got;
    unsigned char *px;
    if (!f)
        return NULL;
    px = (unsigned char *)malloc(n);
    got = px ? fread(px, 1, n, f) : 0;
    fclose(f);
    if (got != n) {
        free(px);
        fprintf(stderr, "[MIST] mods\\recomp\\blood\\mist.bin is not 3072x3072 RGBA (%u bytes read): no blood mist\n", (unsigned)got);
        return NULL;
    }
    return px;
}

static int s_mist_last = -1;
/* one cloud at p. dir = the bullet's direction (unit), s = size factor (~1.1), only_wide: pick from the wide sprays (the exit side) */
static void bp_mistclip(const float p[3], const float dir[3], float s, double now, int only_wide)
{
    static const int k_wide[3] = { 1, 3, 8 };            /* clips 2, 4 and 9 (0-based 1, 3, 8): long thin sprays */
    int i, live, oldest, clip, clip2, pass, slot, mir;
    double ot;
    float side, v[3], th = 0.0f, dxp = 0.0f, dyp = 0.0f, ro;
    for (pass = 0; pass < 2; pass++) {                    /* a hit adds two clouds: make room for both. The oldest are told to go: they FADE out (no popping mid-animation) */
        live = 0; oldest = -1; ot = 1e300;
        for (i = 0; i < BP_MAX; i++)
            if (s_pf[i].on && s_pf[i].kind > 3.9f && s_pf[i].tkill <= 0.0) {
                live++;
                if (s_pf[i].t0 < ot) { ot = s_pf[i].t0; oldest = i; }
            }
        if (live > MIST_LIVE_MAX - 2 && oldest >= 0)
            s_pf[oldest].tkill = now;
    }
    do {
        clip = only_wide ? k_wide[(int)(bp_rand() * 2.999f)] : (int)(bp_rand() * 8.999f);
    } while (clip == s_mist_last);
    s_mist_last = clip;
    side = MIST_SIDE * (k_mist[clip].scale > 1.5f ? 1.5f : k_mist[clip].scale) * s * bp_rr(0.85f, 1.2f);
    if (side > 2.2f) side = 2.2f;
    v[0] = dir[0]; v[1] = dir[1]; v[2] = dir[2];
    ro = 1.0f;                                            /* 1 = the bullet's direction on the screen is known */
    if (s_cam.ok) {                                       /* which way does the bullet go on the screen right now? (x right, y DOWN, square units) */
        float c1[3], c2[3];
        int a;
        for (a = 0; a < 3; a++) {
            c1[a] = p[0] * s_cam.rot[a] + p[1] * s_cam.rot[3 + a] + p[2] * s_cam.rot[6 + a] + s_cam.t[a];
            c2[a] = (p[0] + dir[0] * 0.5f) * s_cam.rot[a] + (p[1] + dir[1] * 0.5f) * s_cam.rot[3 + a] + (p[2] + dir[2] * 0.5f) * s_cam.rot[6 + a] + s_cam.t[a];
        }
        if (c1[2] > 0.1f && c2[2] > 0.1f) {
            dxp = c2[0] / c2[2] - c1[0] / c1[2];
            dyp = -(c2[1] / c2[2] - c1[1] / c1[2]);
        }
    }
    if (dxp * dxp + dyp * dyp < 0.0004f)
        ro = 0.0f;                                        /* shot along the line of sight: no direction on the screen */
    {
        float roll = bp_rand();                           /* variety: with the bullet, against it (back-spray), or anywhere */
        if (ro > 0.5f && roll < (only_wide ? 0.70f : 0.40f))
            th = atan2f(dyp, dxp) + bp_rr(-0.85f, 0.85f);
        else if (ro > 0.5f && roll < (only_wide ? 0.70f : 0.60f))
            th = atan2f(dyp, dxp) + 3.1415927f + bp_rr(-0.85f, 0.85f);
        else
            th = bp_rr(0.0f, 6.2831853f);
    }
    mir = bp_rand() < 0.5f;
    slot = bp_add(p, v, side * 0.5f, side * 0.5f, k_mist[clip].life * MIST_LIFE_SCALE, 8.0f, 0.0f, 0.0f, 4.0f + (float)clip, 1.0f, now);          /* the jet (kind 4 + clip): the footage, any angle */
    s_pf[slot].mir = mir;
    s_pf[slot].ang = mir ? th + 3.1415927f : -th;         /* the footage's burst goes +x: this turns it to screen angle th (see the shader's order: mirror, then turn) */
    do {
        clip2 = (int)(bp_rand() * 8.999f);
    } while (clip2 == clip);
    slot = bp_add(p, v, side * 0.5f * MIST_BODY, side * 0.5f * MIST_BODY, k_mist[clip2].life * MIST_LIFE_SCALE, 8.0f, 0.0f, 0.0f, 13.0f + (float)clip2, 1.0f, now);   /* the body on the wound (kind 13 + clip): another clip, its centre of mass pinned on the wound */
    s_pf[slot].mir = bp_rand() < 0.5f;
    s_pf[slot].ang = bp_rr(0.0f, 6.2831853f);
}

/* player options (Recomp Settings > Effects, ini blood_puff_*): amount, size, pattern, exit jet. Indexes into the tables */
static int s_opt[4] = { -1, -1, -1, -1 };
static const float k_amt[6] = { 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f };      /* option 0: particles per hit */
static const float k_siz[5] = { 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };            /* option 1: puff size */
static const int k_optmax[4] = { 5, 4, 3, 3 };                                /* option 2: 0 mixed, 1 burst, 2 jet, 3 fan; option 3: 0 off, 1 short, 2 normal, 3 long */
static void bp_opt_init(void)
{
    static const char *const k_env[4] = { "RECOMP_PUFF_AMOUNT", "RECOMP_PUFF_SIZE_OPT", "RECOMP_PUFF_PATTERN", "RECOMP_PUFF_JET" };
    static const int k_def[4] = { 2, 2, 0, 2 };
    int i;
    if (s_opt[0] >= 0)
        return;
    for (i = 0; i < 4; i++) {
        const char *e = getenv(k_env[i]);
        int v = e && *e ? atoi(e) : k_def[i];
        s_opt[i] = v < 0 ? 0 : v > k_optmax[i] ? k_optmax[i] : v;
    }
}
int blood_puff_opt_get(int w) { bp_opt_init(); return s_opt[w & 3]; }
int blood_puff_opt_max(int w) { return k_optmax[w & 3]; }
void blood_puff_opt_set(int w, int v)
{
    bp_opt_init();
    s_opt[w & 3] = v < 0 ? 0 : v > k_optmax[w & 3] ? k_optmax[w & 3] : v;
}
static int bp_n(int n) { int r = (int)((float)n * k_amt[s_opt[0]] + 0.5f); return r < 1 ? 1 : r; }

/* a mission restarted / a level loaded: no puff of the life before stays */
void blood_puff_clear(void)
{
    int i;
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < BP_MAX; i++)
        s_pf[i].on = 0;
    ReleaseSRWLockExclusive(&s_lock);
}

#define PAT_BURST 0.42f         /* the share of hits that are a burst; jet up to 0.62, fan up to 0.78, the rest mix */
#define PAT_JET   0.62f
#define PAT_FAN   0.78f

/* a soldier was hit at p (world, Z up); dir = unit vector from the shooter through the body; scale 0.5..3 */
void blood_puff_hit(const float p[3], const float dir[3], float scale)
{
    int live = 0, i, heavy;
    double now = bp_now();
    float s, pat;
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < BP_MAX; i++)
        live += s_pf[i].on && now - s_pf[i].t0 < s_pf[i].life;
    heavy = live > 150;                   /* many hits at once (a burst of fire): fewer particles per hit */
    bp_opt_init();
    {
        static float size = -1.0f;        /* RECOMP_PUFF_SIZE: every puff's size at once (default 1) */
        if (size < 0.0f) {
            const char *e = getenv("RECOMP_PUFF_SIZE");
            size = e && *e ? (float)atof(e) : 1.0f;
            if (size < 0.2f) size = 0.2f;
            if (size > 4.0f) size = 4.0f;
        }
        s = scale * size * k_siz[s_opt[1]] * bp_rr(0.8f, 1.35f);
    }
    pat = bp_rand();
    if (s_opt[2] == 1) pat = 0.1f;        /* the player fixed the pattern: burst / jet / fan */
    else if (s_opt[2] == 2) pat = 0.5f;
    else if (s_opt[2] == 3) pat = 0.7f;
    if (game_blood_style_get() == 3 && nv2a_gpu_mist_ready()) {     /* "Blood mist": the footage clouds, a few fine drops with them */
        int k, nm = bp_n(1);
        for (k = 0; k < nm; k++)
            bp_mistclip(p, dir, s, now, 0);
        bp_drops(p, dir, bp_n(heavy ? 1 : 3), s * 1.2f, 1.0f, now);
        bp_streaks(p, dir, bp_n(heavy ? 1 : 2), s * 0.55f, 0, now);          /* small blood jets, the "3D" style's streaks at half size (2026-12-11, on trial) */
        if (!heavy)
            bp_streaks(p, dir, 1, s * 0.45f, 1, now);
        pat = 0.0f;
    } else
    if (game_blood_style_get() == 3) {    /* no mist.bin: the old smoke look, round soft clouds (the shader draws them as smoke) */
        bp_cores(p, dir, bp_n(heavy ? 1 : 2), s, now);
        bp_mist(p, dir, bp_n(heavy ? 2 : 4), s, now);
        bp_drops(p, dir, bp_n(heavy ? 1 : 3), s * 1.2f, 1.0f, now);
        pat = 0.0f;
    } else
    /* every pattern keeps the big soft cloud of the reference video; the patterns differ in what comes with it */
    if (pat < PAT_BURST) {                /* BURST: a big cloud of thick blobs and mist, some drops */
        bp_cores(p, dir, bp_n(heavy ? 2 : 3), s, now);
        bp_mist(p, dir, bp_n(heavy ? 2 : 3), s, now);
        bp_drops(p, dir, bp_n(heavy ? 2 : 5), s, 1.4f, now);
    } else if (pat < PAT_JET) {           /* JET: streaks along the bullet's line, a short one back, a cloud at the wound */
        bp_streaks(p, dir, bp_n(heavy ? 2 : 4), s, 0, now);
        bp_streaks(p, dir, 1, s, 1, now);
        bp_cores(p, dir, bp_n(2), s * 0.9f, now);
        bp_mist(p, dir, bp_n(1), s, now);
        bp_drops(p, dir, bp_n(heavy ? 1 : 3), s, 0.4f, now);
    } else if (pat < PAT_FAN) {           /* FAN: lots of fine droplets in a cone, with a cloud behind them */
        bp_drops(p, dir, bp_n(heavy ? 6 : 12), s, 0.7f, now);
        bp_streaks(p, dir, 1, s * 0.8f, 0, now);
        bp_cores(p, dir, bp_n(1), s * 0.9f, now);
        bp_mist(p, dir, bp_n(2), s, now);
    } else {                              /* MIX: a burst and a jet together */
        bp_cores(p, dir, bp_n(2), s, now);
        bp_mist(p, dir, bp_n(2), s, now);
        bp_streaks(p, dir, bp_n(heavy ? 1 : 3), s, 0, now);
        bp_drops(p, dir, bp_n(heavy ? 2 : 5), s, 1.0f, now);
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (s_bp_log < 0) {
        const char *e = getenv("RECOMP_PUFF_LOG");
        s_bp_log = e && *e == '1' ? -120 : -10;        /* counts up to 0: the first 10 hits are always logged */
    }
    if (s_bp_log < 0) {
        s_bp_log++;
        if (s_cam.ok) {                      /* the hit under the crosshair lands near the middle; the layout is right if it does */
            float c[3];
            int a;
            for (a = 0; a < 3; a++)
                c[a] = p[0] * s_cam.rot[a] + p[1] * s_cam.rot[3 + a] + p[2] * s_cam.rot[6 + a] + s_cam.t[a];
            fprintf(stderr, "[PUFF] hit pattern %s world %.2f %.2f %.2f -> screen x %.3f y %.3f (live %d)\n",
                    pat < PAT_BURST ? "burst" : pat < PAT_JET ? "jet" : pat < PAT_FAN ? "fan" : "mix",
                    (double)p[0], (double)p[1], (double)p[2],
                    c[2] > 0.01f ? (double)(0.5f + 0.5f * c[0] / (c[2] * s_cam.tan_h)) : -1.0,
                    c[2] > 0.01f ? (double)(0.5f - 0.5f * c[1] / (c[2] * s_cam.tan_v)) : -1.0, live);
        } else {
            fprintf(stderr, "[PUFF] hit but no camera yet\n");
        }
    }
}

/* a severed neck: thin jets of blood, no cloud. n streaks in a narrow cone along dir (mostly up), flung fast so they arc and fall,
 * and a few drops after them. scale 0.5..3 */
void blood_puff_jet(const float p[3], const float dir[3], float scale, int n)
{
    double now = bp_now();
    float s;
    int k;
    bp_opt_init();
    s = scale * k_siz[s_opt[1]] * bp_rr(0.85f, 1.2f);
    AcquireSRWLockExclusive(&s_lock);
    for (k = 0; k < n; k++) {
        float v[3];
        bp_cone(dir, bp_rr(2.0f, 3.2f), 0.16f, v);
        bp_add(p, v, bp_rr(0.026f, 0.042f) * s, bp_rr(0.016f, 0.026f) * s, bp_rr(0.30f, 0.50f), 0.6f, 0.0f, 7.5f, 2.0f,
               bp_rr(3.0f, 4.5f), now);
        if (k < 3) {                                   /* the streak is gone after half a second: the game thread follows its arc to the floor and marks it */
            extern void game_jet_mark_push(const float p[3], const float v[3], float drag, float grav);
            game_jet_mark_push(p, v, 0.6f, 7.5f);
        }
    }
    for (k = 0; k < (n + 1) / 2; k++) {
        float v[3], r = bp_rr(0.014f, 0.030f) * s;
        bp_cone(dir, bp_rr(1.0f, 2.4f), 0.30f, v);
        bp_add(p, v, r, r * 0.9f, bp_rr(0.30f, 0.55f), 0.8f, 0.0f, 7.0f, 3.0f, 1.0f, now);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

/* a hose: one thin stream out of a cut (called ~35 times a second while it flows). pressure 0..1 sets the speed and the thickness' reach; the
 * streaks leave in a very narrow cone so they line up into one continuous jet that arcs and falls */
void blood_puff_stream(const float p[3], const float dir[3], float pressure, float scale)
{
    double now;
    float s;
    int k, n;
    if (!(pressure > 0.02f))
        return;
    bp_opt_init();
    s = scale * k_siz[s_opt[1]];
    now = bp_now();
    n = pressure > 0.55f ? 3 : 2;
    AcquireSRWLockExclusive(&s_lock);
    for (k = 0; k < n; k++) {
        float v[3];
        bp_cone(dir, (1.3f + 3.4f * pressure) * bp_rr(0.94f, 1.06f), 0.04f, v);
        bp_add(p, v, bp_rr(0.020f, 0.030f) * s, bp_rr(0.014f, 0.020f) * s, bp_rr(0.45f, 0.70f), 0.35f, 0.0f, 7.5f, 2.0f, bp_rr(4.5f, 6.5f), now);
        if (k == 0) {                                  /* the stream wets what it lands on: a mark every few calls (its own drag and gravity, so the mark lands where the streak does) */
            extern void game_jet_mark_push(const float p[3], const float v[3], float drag, float grav);
            static unsigned mn;
            if ((++mn % 4) == 0)
                game_jet_mark_push(p, v, 0.35f, 7.5f);
        }
    }
    ReleaseSRWLockExclusive(&s_lock);
}

/* LIMB BLEED (2026-12-18): drops off the cut face of a severed limb (blood_stain.c limb_bleed_tick). v0 = the drop's start velocity (the piece's
 * own speed plus a little out of the cut), k 0..1 the bleeding's strength now. One drop, sometimes two while it is strong; the first one's arc is
 * followed to the floor by the game thread and marked there (the same marks as the jets). */
void blood_puff_drip(const float p[3], const float v0[3], float k)
{
    double now;
    float s;
    int n, j;
    if (!(k > 0.02f))
        return;
    bp_opt_init();
    s = k_siz[s_opt[1]] * (0.65f + 0.35f * k);
    now = bp_now();
    n = (k > 0.55f && bp_rr(0.0f, 1.0f) < 0.45f) ? 2 : 1;
    AcquireSRWLockExclusive(&s_lock);
    for (j = 0; j < n; j++) {
        float v[3], r = bp_rr(0.012f, 0.022f) * s;
        v[0] = v0[0] + bp_rr(-0.18f, 0.18f);
        v[1] = v0[1] + bp_rr(-0.18f, 0.18f);
        v[2] = v0[2] + bp_rr(-0.10f, 0.10f);
        bp_add(p, v, r, r * 0.9f, bp_rr(0.45f, 0.75f), 0.6f, 0.0f, 7.5f, 3.0f, 1.0f, now);
        if (j == 0) {
            extern void game_jet_mark_push(const float p[3], const float v[3], float drag, float grav);
            game_jet_mark_push(p, v, 0.6f, 7.5f);
        }
    }
    ReleaseSRWLockExclusive(&s_lock);
}

/* the bullet went through: blood leaves the far side of the body (p = the wound, dir = the bullet's direction) in a thin straight
 * jet along the bullet's line, with fine drops thrown after it */
void blood_puff_exit(const float p[3], const float dir[3], float scale)
{
    static const float k_len[4] = { 0.0f, 0.6f, 1.0f, 1.7f };     /* the player's Blood jet: Off / Short / Normal / Long (speed and reach) */
    float q[3], s, m;
    double now = bp_now();
    int i, k;
    bp_opt_init();
    m = k_len[s_opt[3]];
    if (m <= 0.0f)
        return;
    s = scale * k_siz[s_opt[1]] * bp_rr(0.8f, 1.2f);
    for (i = 0; i < 3; i++)
        q[i] = p[i] + dir[i] * 0.3f;
    AcquireSRWLockExclusive(&s_lock);
    if (game_blood_style_get() == 3 && nv2a_gpu_mist_ready()) {     /* a wide spray on the far side */
        bp_mistclip(q, dir, s * (0.55f + 0.25f * m), now, 1);
        if (m > 1.2f)
            bp_mistclip(q, dir, s * 0.7f, now, 1);
    } else if (game_blood_style_get() == 3) {
        bp_mist(q, dir, bp_n(3), s, now);
    } else {
        for (k = 0; k < bp_n(6); k++) {                    /* streaks along the bullet's line: the longer the jet, the faster and more stretched */
            float v[3];
            bp_cone(dir, bp_rr(4.0f, 7.5f) * m, 0.22f, v);
            bp_add(q, v, bp_rr(0.033f, 0.055f) * s, bp_rr(0.022f, 0.037f) * s, bp_rr(0.28f, 0.5f) * (m > 1.0f ? 1.5f : 1.0f), 2.2f, 0.0f, 1.6f,
                   2.0f, bp_rr(3.5f, 6.5f) * m, now);
        }
        bp_drops(q, dir, bp_n(6), s, 0.3f, now);
        bp_mist(q, dir, 1, s * 0.8f, now);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

/* BULLET IN CLOTH (2026-12-15): a bullet hits a soldier's body (alive or dead): a short puff of dust and fibres leaves the cloth, back
 * towards the shooter. Kind 3.7 = the dust look of the puff shader (nv2a_gpu.c pspuff), no blood colour. p = the hit (world), dir = unit
 * vector from the body towards the shooter (the puff goes that way), scale ~1. Setting: game_cloth_fx_get (RECOMP_CLOTHFX, default 1). */
void blood_puff_cloth(const float p[3], const float dir[3], float scale)
{
    double now = bp_now();
    int k, live = 0, i;
    float s = scale * bp_rr(0.85f, 1.2f);
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < BP_MAX; i++)
        live += s_pf[i].on && now - s_pf[i].t0 < s_pf[i].life;
    if (live > 190) {                                    /* a long burst of fire: the pool is for the blood first */
        ReleaseSRWLockExclusive(&s_lock);
        return;
    }
    for (k = 0; k < (live > 120 ? 2 : 3); k++) {         /* the dust: soft, grows, thins out fast */
        float v[3], d[3];
        bp_rand_dir(d);
        v[0] = dir[0] * bp_rr(0.25f, 0.9f) + d[0] * 0.30f;
        v[1] = dir[1] * bp_rr(0.25f, 0.9f) + d[1] * 0.30f;
        v[2] = dir[2] * bp_rr(0.25f, 0.9f) + d[2] * 0.30f + 0.15f;
        bp_add(p, v, 0.020f * s, bp_rr(0.075f, 0.13f) * s, bp_rr(0.40f, 0.70f), 3.2f, 0.10f, 0.0f, 3.7f, 1.0f, now);
    }
    for (k = 0; k < (live > 120 ? 1 : 3); k++) {        /* fibres / threads: small fast flecks along the way out */
        float v[3];
        bp_cone(dir, bp_rr(1.4f, 3.2f), 0.55f, v);
        bp_add(p, v, bp_rr(0.008f, 0.014f) * s, bp_rr(0.006f, 0.010f) * s, bp_rr(0.22f, 0.40f), 2.6f, 0.0f, 3.5f, 3.7f, bp_rr(2.0f, 3.6f), now);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

static int bp_cmp(const void *a, const void *b)
{
    float da = ((const float *)a)[BP_ROW - 1], db = ((const float *)b)[BP_ROW - 1];
    return da < db ? 1 : da > db ? -1 : 0;                              /* far first */
}

/* Called by the present thread every frame: the puffs alive now, projected, far to near. aspect = the picture's width / height.
 * Returns the count (0 when there is nothing or no camera). */
int blood_puff_collect(BloodPuffDraw *out, int max, float aspect)
{
    float tmp[BP_MAX][BP_ROW];
    int n = 0, i;
    double now;
    float th, tv, vk;

    if (!s_cam.ok)
        return 0;
    now = bp_now();
    AcquireSRWLockExclusive(&s_lock);
    if (now - s_cam.at > 1.0) {              /* the camera has not been updated for a second: a menu, a cut scene, a loading screen */
        for (i = 0; i < BP_MAX; i++)
            s_pf[i].on = 0;
        ReleaseSRWLockExclusive(&s_lock);
        return 0;
    }
    th = s_cam.tan_h;
    tv = s_cam.tan_v;
    {
        static double last;
        double dt = now - last;
        last = now;
        vk = 1.0f - expf(-(float)(dt < 0.0 ? 0.0 : dt > 0.1 ? 0.1 : dt) * 14.0f);   /* the wall test's answer eases in over ~80 ms */
    }
    for (i = 0; i < BP_MAX && n < max; i++) {
        Puff *f = &s_pf[i];
        float t, age, pos[3], c[3], r, fade, a, dx = 1.0f, dy = 0.0f, pst = f->stretch;
        int ax;
        if (!f->on)
            continue;
        t = (float)(now - f->t0);
        if (t >= f->life) {
            f->on = 0;
            continue;
        }
        age = t / f->life;
        f->vis += (f->vis_to - f->vis) * vk;
        if (f->vis < 0.02f)
            continue;                                       /* behind a wall */
        bp_pos(f, t, pos);
        for (ax = 0; ax < 3; ax++)
            c[ax] = pos[0] * s_cam.rot[ax] + pos[1] * s_cam.rot[3 + ax] + pos[2] * s_cam.rot[6 + ax] + s_cam.t[ax];
        if (c[2] < 0.12f)
            continue;                                       /* behind or inside the camera */
        r = f->r0 + (f->r1 - f->r0) * (1.0f - expf(-3.0f * age)) / (1.0f - expf(-3.0f));
        {
            float sx = 0.5f + 0.5f * c[0] / (c[2] * th);
            float sy = 0.5f - 0.5f * c[1] / (c[2] * tv);
            float rr = 0.5f * r / (c[2] * tv);               /* half width as a fraction of the picture height */
            if (f->stretch > 1.01f) {                        /* a streak: along where it is going, as the picture sees it */
                float vel[3], p2[3], c2[3], ddx, ddy, l;
                bp_vel(f, t, vel);
                p2[0] = pos[0] + vel[0] * 0.04f; p2[1] = pos[1] + vel[1] * 0.04f; p2[2] = pos[2] + vel[2] * 0.04f;
                for (ax = 0; ax < 3; ax++)
                    c2[ax] = p2[0] * s_cam.rot[ax] + p2[1] * s_cam.rot[3 + ax] + p2[2] * s_cam.rot[6 + ax] + s_cam.t[ax];
                if (c2[2] > 0.05f) {
                    ddx = (0.5f + 0.5f * c2[0] / (c2[2] * th) - sx) * aspect;
                    ddy = 0.5f - 0.5f * c2[1] / (c2[2] * tv) - sy;
                    l = sqrtf(ddx * ddx + ddy * ddy);
                    if (l > 1e-5f) { dx = ddx / l; dy = ddy / l; }
                }
            }
            if (rr * f->stretch > 0.55f) rr = 0.55f / f->stretch;
            if (sx < -0.5f || sx > 1.5f || sy < -0.5f || sy > 1.5f)
                continue;
            if (f->kind > 3.9f) {                            /* blood mist: ONE shader. The footage's anchor point (a jet: the cone's apex; a body: the cloud's centre of mass
                                                              * this frame) goes ON the wound, whatever the mirror (pd.x sign) and the turn (pd.y) decided at birth. */
                int body = f->kind > 12.5f;
                int cl = (int)(f->kind - (body ? 13.0f : 4.0f) + 0.5f), k0, k1;
                float cu, cv, vx, vy, ca, sa, wx, wy, fr, fm, sink, ux, uy;
                if (cl < 0 || cl > 8) cl = 0;
                fr = 15.0f * powf(age > 0.0f ? age : 0.0f, 0.5882353f);
                if (fr > 14.99f) fr = 14.99f;
                k0 = (int)fr; k1 = k0 < 15 ? k0 + 1 : 15; fm = fr - (float)k0;
                cu = k_mist_cen[cl][k0][0] + (k_mist_cen[cl][k1][0] - k_mist_cen[cl][k0][0]) * fm;
                cv = k_mist_cen[cl][k0][1] + (k_mist_cen[cl][k1][1] - k_mist_cen[cl][k0][1]) * fm;
                sink = (cv - k_mist_cen[cl][0][1]) * 2.0f;           /* how far the footage's cloud has sunk by now (quad units, content "down") */
                if (sink < 0.0f) sink = 0.0f;
                if (body) {                                          /* the body's centre of mass is pinned: its sinking is put back on the SCREEN's down below */
                    vx = (cu - 0.5f) * 2.0f; vy = (cv - 0.5f) * 2.0f;
                } else {                                             /* a jet: the apex is pinned */
                    vx = (k_mist[cl].ou - 0.5f) * 2.0f; vy = (k_mist[cl].ov - 0.5f) * 2.0f;
                }
                ca = cosf(f->ang); sa = sinf(f->ang);
                wx = ca * vx + sa * vy; wy = -sa * vx + ca * vy;     /* where the anchor lands in the quad: mirror . turn(-ang) . anchor */
                if (f->mir) wx = -wx;
                sx -= wx * rr / aspect;
                sy -= wy * rr;
                /* The footage sinks (its "down" is the cell's down), but the turn would send that sinking up or sideways. Take the turned sinking out and put
                 * the same sinking back along the screen's down: every cloud comes out, sinks and evaporates, whichever way its jet went. */
                ux = (f->mir ? -sa : sa) * sink; uy = ca * sink;
                if (body) { ux = 0.0f; uy = 0.0f; }
                sx -= ux * rr / aspect;
                sy += (sink * (body ? 0.9f : 1.0f) - uy) * rr + 0.35f * age * age * rr;
                dx = f->mir ? -1.0f : 1.0f;
                dy = f->ang;
            }
            fade = c[2] < 0.5f ? (c[2] - 0.12f) / 0.38f : 1.0f;      /* very near the eye: thin out */
            a = fade * f->vis * (age < 0.06f && f->kind < 3.9f ? age / 0.06f : 1.0f);  /* a quick fade-in, the shader does the fade-out (the mist starts at once: its first frames are the burst) */
            if (f->tkill > 0.0) {                            /* told to make room: fade out over MIST_FADEOUT s, then go */
                float fk = 1.0f - (float)((now - f->tkill) / MIST_FADEOUT);
                if (fk <= 0.0f) { f->on = 0; continue; }
                a *= fk;
            }
            tmp[n][0] = sx; tmp[n][1] = sy; tmp[n][2] = rr; tmp[n][3] = age; tmp[n][4] = f->seed;
            tmp[n][5] = a; tmp[n][6] = f->kind; tmp[n][7] = dx; tmp[n][8] = dy; tmp[n][9] = pst;
            tmp[n][10] = r * (f->stretch > 1.01f ? f->stretch : 1.0f) * 0.5f + 0.06f; tmp[n][BP_ROW - 1] = c[2];
            n++;
        }
    }
    ReleaseSRWLockExclusive(&s_lock);
    qsort(tmp, (size_t)n, sizeof tmp[0], bp_cmp);
    for (i = 0; i < n; i++)
        memcpy(&out[i], tmp[i], sizeof(BloodPuffDraw));
    return n;
}

int blood_puff_active(void)
{
    int i, n = 0;
    for (i = 0; i < BP_MAX; i++)
        n += s_pf[i].on;
    return n;
}
