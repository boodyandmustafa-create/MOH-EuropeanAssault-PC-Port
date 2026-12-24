/* BLOOD FLOW (2026-12-02, version 2): blood on a wall that lands as a splat and then runs in drips, simulated.
 *
 * A PATCH is a 1.0 m x 1.0 m piece of a flat wall, stored as a 512 x 512 image (2 mm cells): R = blood thickness / 4, G = wall mask.
 * 1. A hit draws its IMPACT once, full size (what the reference footage shows on frame one): an irregular body with a wobbling
 *    outline, tapered spikes along the shot's direction on the wall, small drops scattered the same way. It does not grow or move.
 * 2. For the first ~2.5 s the thick lower edge of the body starts DRIP HEADS (the film is held by the edge until it is too thick;
 *    then gravity pulls a finger out). A head is one particle: its volume V decides its speed (fast at first, slower as V falls), it
 *    wanders sideways in a noise field, leaves a fixed-width rounded trail (which uses up V), is pulled toward nearby wet trails,
 *    merges with a head it touches, and stops when V falls under a stop level that rises as the blood dries. Its round bead is drawn
 *    by the shader while it moves and stamped into the image when it stops.
 * Threads: blood_flow_deposit / blood_flow_new / blood_flow_clear = game thread; blood_flow_collect (steps the heads) = present thread. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <emmintrin.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blood_flow_dims.h"                  /* BF_W, BF_H, BF_CELL, BF_CX, BF_CY: the patch is 1.0 m x 1.0 m, the hit 38 cm from its top */
#define BF_MAX 96                             /* 2026-12-23, was 10: a wall that got many hits lost its older stains (every new patch took the place of the oldest).
                                               * nv2a_gpu.c has the same number of textures (FL_SLOTS). A patch that has dried costs no processor time beyond its corners. */
#define BF_HEADS 8
#define BF_WN ((BF_W / 2) * (BF_H / 2))       /* the wet-time map: half resolution */

typedef struct {
    float sx[4], sy[4], cz[4];            /* the four corners on the picture (fractions) and their view depth; 0 TL, 1 TR, 2 BL, 3 BR (x right, y downhill) */
    const uint8_t *img;                   /* BF_W * BF_H * 2 bytes: R thickness / 4, G wall mask */
    int slot;
    unsigned rev;                         /* the image changed when this does */
    float age, seed, alpha, depth;        /* seconds since the first hit, shape seed, opacity, view depth of the centre */
    float lp[3], vp[3];                   /* the light and the eye in the patch's own frame (x right, y downhill, z out of the wall) */
    float heads[BF_HEADS][4];             /* moving beads: picture-space u, v (0..1 over the patch), radius in metres, thickness (0 = none) */
    float ur[4];                          /* the part of the patch that is drawn: u0, u1, v0, v1 (0..1); a small quad round the blood, so a near wall's far corners do not go behind the camera */
    const uint8_t *wet;                   /* BF_WN bytes (128 x 256): when each cell got blood, in quarter seconds after the patch's wet base */
    float wage, dry;                      /* seconds since that base; seconds a thin film takes to dry */
    float k;                              /* the patch is this many times its normal size (Wall blood size Huge and up); 1 = normal */
    unsigned serial;                      /* another patch in this slot: the whole image is new */
    int box[4];                           /* the cells that hold blood, x0 y0 x1 y1 (inclusive): nothing outside them ever changes after the patch's first upload */
} BloodFlowDraw;

extern int blood_puff_cam_get(float rot[9], float t[3], float eye[3], float *tanh_, float *tanv);
extern int game_blood_flow_get(void);

typedef struct { float x, y, V, w, ph, vx; int on; } Head;
typedef struct { float x, y, r; } Hit;
typedef struct { float x, y, V, w; double t; int on; } Runner;       /* a drip waiting to start: where, volume, trail width, when */
#define BF_RQ 28
typedef struct { int on, clip, mir, ast; double t0; float sc, gx, gy; float dseed, dt; } Play;     /* one reference clip playing into a patch: where its impact centre sits on the grid; ast = a whole clip's last stamped time step */
#define BF_PLAYS 8                            /* dseed = its drips' own luck, dt = the second its drips were last drawn at */

typedef struct {
    int on;
    float O[3], T[3], D[3], N[3];         /* the first hit; right, downhill, out of the wall (all unit) */
    float k;                              /* size factor: one cell is BF_CELL * k metres */
    int set;                              /* the "Wall blood size" it was opened with: a hit made with another setting opens its own patch */
    uint8_t img[BF_W * BF_H * 2];
    uint8_t wet[BF_WN];                   /* the second each cell last got blood (quarter seconds after wbase, 2 x 2 cells share one): the film dries from there */
    double wbase;
    uint8_t wst;                          /* the stamp bf_put writes now */
    unsigned rev;
    double t0, t_active, win_end, next_try;
    int asleep, started, nhit;
    Hit hit[4];
    Play play[BF_PLAYS];
    Head head[BF_HEADS];
    Runner rq[BF_RQ];                     /* drips the new impact families have planned (they start in time order, 8 at a time) */
    int kind;                             /* the family of the last impact */
    float vscale;                         /* how much blood the old edge drips of this impact carry (1 = the clips' and the old splat's) */
    double last_imp;                      /* time and place of the last pattern impact: one burst (pellets) is one impact */
    float last_x, last_y;
    float seed;
    unsigned serial;                      /* tells a patch from the one that used its slot before */
    float vis, vis_to;                    /* wall test: how visible it is now (smoothed) and what the last rays said (0 / 1) */
    uint8_t vk[3];                        /* the last answer for each of the three tested points */
    int bx0, by0, bx1, by1;               /* the cells that hold blood (bounding box) */
    int tk;
    double last_test;
    double seen;                          /* the last time it was on the screen: a full list gives up one that is not */
} Patch;

static Patch s_pt[BF_MAX];
static SRWLOCK s_lk = SRWLOCK_INIT;
static unsigned s_rng = 0x2468ACEu;
static unsigned s_serial;

double g_bf_clock = -1.0;                                   /* tools: a fixed clock (seconds); < 0 = the real one */
int g_bf_kind_force = -1;                                   /* tools: a fixed impact family */
static double bf_now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (g_bf_clock >= 0.0)
        return g_bf_clock;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
static float bf_rand(void)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return (float)(s_rng >> 8) * (1.0f / 16777216.0f);
}
static float bf_rr(float lo, float hi) { return lo + (hi - lo) * bf_rand(); }

static float bf_hash(int x, float seed)
{
    unsigned h = (unsigned)x * 374761393u + (unsigned)(seed * 977.0f) * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFFFF) * (1.0f / 16777216.0f);
}
static float bf_noise1(float x, float seed)                      /* smooth 1D value noise 0..1 */
{
    int ix = (int)floorf(x);
    float f = x - (float)ix;
    f = f * f * (3.0f - 2.0f * f);
    return bf_hash(ix, seed) * (1.0f - f) + bf_hash(ix + 1, seed) * f;
}

void blood_flow_clear(void)
{
    int i;
    AcquireSRWLockExclusive(&s_lk);
    for (i = 0; i < BF_MAX; i++)
        if (s_pt[i].on || s_pt[i].serial)
            memset(&s_pt[i], 0, sizeof s_pt[i]);
    ReleaseSRWLockExclusive(&s_lk);
}

static int bf_mask(const Patch *p, int x, int y)
{
    return x >= 0 && y >= 0 && x < BF_W && y < BF_H && p->img[(y * BF_W + x) * 2 + 1] >= 128;
}
static float bf_get(const Patch *p, int x, int y)
{
    return (x >= 0 && y >= 0 && x < BF_W && y < BF_H) ? (float)p->img[(y * BF_W + x) * 2] * (4.0f / 255.0f) : 0.0f;
}
static void bf_put(Patch *p, int x, int y, float v)               /* max blend */
{
    uint8_t *r, nv;
    if (!bf_mask(p, x, y))
        return;
    r = &p->img[(y * BF_W + x) * 2];
    nv = (uint8_t)(v >= 4.0f ? 255.0f : v * (255.0f / 4.0f));
    if (nv > *r) {
        *r = nv;
        p->wet[(y >> 1) * (BF_W / 2) + (x >> 1)] = p->wst;
        if (x < p->bx0) p->bx0 = x;
        if (x > p->bx1) p->bx1 = x;
        if (y < p->by0) p->by0 = y;
        if (y > p->by1) p->by1 = y;
    }
}
/* the wet-time stamp for what is painted from now on; after ~55 s the base moves up (cells older than the new base read as long dry) */
static void bf_wclock(Patch *p, double now)
{
    double a = now - p->wbase;
    if (a > 55.0) {
        int k, d = (int)((a - 30.0) * 4.0);
        for (k = 0; k < BF_WN; k++)
            p->wet[k] = (int)p->wet[k] > d ? (uint8_t)(p->wet[k] - d) : 0;
        p->wbase += (double)d * 0.25;
        a = now - p->wbase;
        p->rev++;
    }
    p->wst = a * 4.0 >= 255.0 ? 255 : a > 0.0 ? (uint8_t)(a * 4.0) : 0;
}

/* seconds a thin film of blood on a wall takes to dry (env RECOMP_FLOW_DRY) */
float blood_flow_dry_secs(void)
{
    static float v = -1.0f;
    if (v < 0.0f) {
        const char *e = getenv("RECOMP_FLOW_DRY");
        v = e && *e ? (float)atof(e) : 22.0f;
        if (v < 2.0f) v = 2.0f;
        if (v > 600.0f) v = 600.0f;
    }
    return v;
}

/* a round, rounded-profile disc */
static void bf_disc(Patch *p, float cx, float cy, float r, float hpk)
{
    int x, y, x0 = (int)floorf(cx - r - 1.0f), x1 = (int)ceilf(cx + r + 1.0f), y0 = (int)floorf(cy - r - 1.0f), y1 = (int)ceilf(cy + r + 1.0f);
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, q = (dx * dx + dy * dy) / (r * r);
            if (q < 1.0f)
                bf_put(p, x, y, hpk * sqrtf(1.0f - q));
        }
}

/* the impact, once: body + spikes + drops. size = the game's splat size (m), a0 = the shot's direction on the wall (grid angle),
 * lat = how much of the shot runs along the wall (0 head-on .. 1 grazing) */
static void bf_impact_sim(Patch *p, float cx, float cy, float size, float a0, float lat)
{
    float R0 = 0.45f * size / BF_CELL, ph1 = bf_rr(0, 6.28f), ph2 = bf_rr(0, 6.28f), ph3 = bf_rr(0, 6.28f), spread = 3.14f + (1.05f - 3.14f) * lat;
    int x, y, k, ns, nd, r;
    if (R0 < 12.0f) R0 = 12.0f;
    r = (int)(R0 * 1.5f) + 2;
    for (y = (int)cy - r; y <= (int)cy + r; y++)
        for (x = (int)cx - r; x <= (int)cx + r; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy), th = atan2f(dy, dx);
            float rt = R0 * (1.0f + 0.16f * sinf(3.0f * th + ph1) + 0.11f * sinf(5.0f * th + ph2) + 0.07f * sinf(9.0f * th + ph3) + 0.22f * lat * cosf(2.0f * (th - a0)));
            float q = d / rt;
            if (q < 1.0f)
                bf_put(p, x, y, 2.7f * sqrtf(1.0f - q * q * q));
        }
    ns = 2 + (int)(bf_rand() * 4.0f);
    for (k = 0; k < ns; k++) {                                     /* tapered spikes along the shot */
        float ang = a0 + (bf_rand() + bf_rand() - 1.0f) * spread, len = R0 * bf_rr(0.45f, 1.1f) * (0.7f + 0.5f * lat), wb = R0 * bf_rr(0.14f, 0.24f), s, s0 = R0 * 0.55f;
        float s1 = R0 + len;
        for (s = s0; s < s1; s += 0.7f) {
            float t = (s - s0) / (s1 - s0), hw = wb * powf(1.0f - t, 0.8f) + 1.6f;
            bf_disc(p, cx + cosf(ang) * s, cy + sinf(ang) * s, hw, 1.0f - 0.35f * t);
        }
        if (bf_rand() < 0.6f) {                                    /* a drop thrown off the tip */
            float e = s1 + bf_rr(2.0f, 8.0f);
            bf_disc(p, cx + cosf(ang) * e, cy + sinf(ang) * e, bf_rr(1.4f, 3.4f), 1.1f);
        }
    }
    nd = 10 + (int)(bf_rand() * 14.0f);
    for (k = 0; k < nd; k++) {                                     /* small drops */
        float ang = a0 + (bf_rand() + bf_rand() - 1.0f) * spread * 1.2f, dist = R0 * (1.3f + 3.2f * powf(bf_rand(), 1.4f));
        bf_disc(p, cx + cosf(ang) * dist, cy + sinf(ang) * dist, bf_rr(1.0f, 3.2f) * (1.0f - 0.12f * dist / R0), 1.0f);
    }
    if (p->nhit < 4) { p->hit[p->nhit].x = cx; p->hit[p->nhit].y = cy; p->hit[p->nhit].r = R0; p->nhit++; }
    else { int j = (int)(bf_rand() * 3.99f); p->hit[j].x = cx; p->hit[j].y = cy; p->hit[j].r = R0; }
    p->asleep = 0;
    p->started = 0;
    p->win_end = bf_now() + 3.5;
    p->t_active = bf_now();
    p->rev++;
}


/* ---- the impact families (2026-12-10): small, big, spray, spurt. Each one is stamped once into the patch image; the ones that spray or spurt
 * also PLAN their drips (a drop that is big enough to run starts later, from its lower edge, and runs by the same head rules as before) ---- */
#define BF_TMAX 2.3f

/* how far a pattern may reach: what the wall check made room for (size), and what is left of the patch round the hit */
#define BF_GROW 1.7f                          /* the stains are this much bigger than the game's splat size alone gives (the running drips are not) */
extern int game_blood_flow_size_get(void);                          /* F1 row "Wall blood size": 0..3 */
static float bf_user_scale(void)
{
    static const float k[5] = { 1.0f, 1.4f, 1.8f, 2.3f, 2.3f };    /* Huge and Extremely huge are the same picture on a bigger patch (bf_patch_k) */
    int v = game_blood_flow_size_get();
    return k[v < 0 ? 0 : v > 4 ? 4 : v];
}
/* 2026-12-18: at Huge the stain already filled its 1 m patch, so more size needs a bigger patch: Huge 1.7 m wide, Extremely huge three times that */
float blood_flow_patch_k(int set) { return set >= 4 ? 5.1f : set == 3 ? 1.7f : 1.0f; }
static float bf_rmax(float size, float cx, float cy)
{
    float r = 520.0f * size * BF_GROW * bf_user_scale(), e = cx - 6.0f;
    if (r > 250.0f) r = 250.0f;                                    /* 50 cm: the patch is 1 m wide now (it was 25 cm) */
    if (r < 36.0f) r = 36.0f;
    if ((float)BF_W - 6.0f - cx < e) e = (float)BF_W - 6.0f - cx;
    if (cy - 6.0f < e) e = cy - 6.0f;
    return r < e ? r : (e > 24.0f ? e : 24.0f);
}

/* a rounded blob: semi-axes rx (along ang) and ry, a wobbling outline (wob), peak thickness hpk */
static void bf_blob(Patch *p, float cx, float cy, float rx, float ry, float ang, float hpk, float wob, float ph)
{
    float ca = cosf(ang), sa = sinf(ang), rm = (rx > ry ? rx : ry) * (1.0f + wob * 1.2f) + 2.0f;
    int x, y;
    for (y = (int)floorf(cy - rm); y <= (int)ceilf(cy + rm); y++)
        for (x = (int)floorf(cx - rm); x <= (int)ceilf(cx + rm); x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, u = (dx * ca + dy * sa) / rx, v = (-dx * sa + dy * ca) / ry, th, rt, q;
            th = atan2f(v, u);
            rt = 1.0f + wob * (0.55f * sinf(3.0f * th + ph) + 0.35f * sinf(5.0f * th + ph * 1.7f) + 0.25f * sinf(8.0f * th + ph * 2.3f));
            q = sqrtf(u * u + v * v) / rt;
            if (q < 1.0f)
                bf_put(p, x, y, (hpk > BF_TMAX ? BF_TMAX : hpk) * sqrtf(1.0f - q * q * q));
        }
}

/* a spike / streak from (cx,cy) along ang, from s0 to s1, tapering from half width wb */
static void bf_spike(Patch *p, float cx, float cy, float ang, float s0, float s1, float wb, float hpk)
{
    float s;
    for (s = s0; s < s1; s += 0.7f) {
        float t = (s - s0) / (s1 - s0 + 1e-3f), hw = wb * powf(1.0f - t, 0.55f) + 1.9f;      /* blunt: the end is as wide as a drop, not a needle */
        bf_disc(p, cx + cosf(ang) * s, cy + sinf(ang) * s, hw, hpk * (1.0f - 0.35f * t));
    }
}

/* a drop that hit the wall at a slant: longer along ang (ratio = length / width), a thin tail back toward ang + pi when it is very oblique */
static void bf_drop(Patch *p, float x, float y, float r, float ang, float ratio, float hpk)
{
    if (r < 1.5f) r = 1.5f;
    if (ratio < 1.25f) { bf_disc(p, x, y, r, hpk); return; }
    bf_blob(p, x, y, r * sqrtf(ratio), r / sqrtf(ratio), ang, hpk, 0.10f, x * 0.37f + y);
    if (ratio > 1.9f) {
        float len = r * ratio * 1.1f, s;
        for (s = r * sqrtf(ratio); s < r * sqrtf(ratio) + len; s += 0.8f) {
            float t = (s - r * sqrtf(ratio)) / len, hw = r * 0.55f * (1.0f - t) + 1.0f;
            bf_disc(p, x - cosf(ang) * s, y - sinf(ang) * s, hw, hpk * (0.7f - 0.3f * t));
        }
    }
}

/* a drip that waits to start: bottom point of a drop (x, y), its volume and trail width, the delay in seconds */
static void bf_plan(Patch *p, float x, float y, float V, float w, double delay)
{
    int i;
    double t = bf_now() + delay;
    for (i = 0; i < BF_RQ; i++)
        if (!p->rq[i].on) {
            p->rq[i].on = 1; p->rq[i].x = x; p->rq[i].y = y; p->rq[i].V = V; p->rq[i].w = w; p->rq[i].t = t;
            if (t + 0.5 > p->win_end) p->win_end = t + 0.5;
            return;
        }
}

static void bf_hit_rec(Patch *p, float cx, float cy, float r)
{
    if (p->nhit < 4) { p->hit[p->nhit].x = cx; p->hit[p->nhit].y = cy; p->hit[p->nhit].r = r; p->nhit++; }
    else { int j = (int)(bf_rand() * 3.99f); p->hit[j].x = cx; p->hit[j].y = cy; p->hit[j].r = r; }
}

static float bf_spread(float lat) { return 3.14f * (1.0f - lat) + 0.75f * lat; }

/* 1. SMALL: a light hit. A palm-sized star, a few short spikes, a handful of drops, one short drip */
static void bf_pat_small(Patch *p, float cx, float cy, float size, float a0, float lat)
{
    float sc = bf_rr(0.8f, 1.3f), R = 17.0f * BF_GROW * sc, ph = bf_rr(0.0f, 6.28f), sp = bf_spread(lat), Rm = bf_rmax(size, cx, cy);
    int k, ns = 5 + (int)(bf_rand() * 5.0f), nd = 8 + (int)(bf_rand() * 10.0f);
    if (R > 0.4f * Rm) R = 0.4f * Rm;
    bf_blob(p, cx, cy, R * (1.0f + 0.35f * lat), R * (1.0f - 0.12f * lat), a0, 2.1f, 0.22f, ph);
    for (k = 0; k < ns; k++) {
        float ang = a0 + (bf_rand() + bf_rand() - 1.0f) * sp, len = R * bf_rr(0.5f, 1.2f), wb = R * bf_rr(0.16f, 0.26f), s1 = R + len;
        bf_spike(p, cx, cy, ang, R * 0.5f, s1, wb, 1.0f);
        if (bf_rand() < 0.55f) {
            float e = s1 + bf_rr(2.0f, 7.0f);
            bf_disc(p, cx + cosf(ang) * e, cy + sinf(ang) * e, bf_rr(1.5f, 3.2f), 1.1f);
        }
    }
    for (k = 0; k < nd; k++) {
        float ang = a0 + (bf_rand() + bf_rand() - 1.0f) * sp * 1.2f, dist = R * (1.3f + 2.2f * powf(bf_rand(), 1.3f));
        if (dist > Rm) dist = Rm;
        bf_disc(p, cx + cosf(ang) * dist, cy + sinf(ang) * dist, bf_rr(1.5f, 3.0f) * (1.0f - 0.1f * dist / R), 1.0f);
    }
    bf_hit_rec(p, cx, cy, R);
    p->vscale = 0.5f;                                              /* the old edge drips, but with less blood: a short run */
    p->started = 4;                                                /* at most two */
}

/* 2. BIG: a heavy hit (the whole room the wall check allowed): a thick body with lobes, a crown of long spikes, big thrown drops */
static void bf_pat_big(Patch *p, float cx, float cy, float size, float a0, float lat)
{
    float Rm = bf_rmax(size, cx, cy), R = 0.44f * Rm, ph = bf_rr(0.0f, 6.28f), sp = bf_spread(lat);
    int heavy = bf_rand() < 0.4f;                                  /* a heavy puddle-like body with few fingers, or the many-fingered splash */
    int k, ns = heavy ? 3 + (int)(bf_rand() * 4.0f) : 9 + (int)(bf_rand() * 6.0f), nb = 4 + (int)(bf_rand() * 4.0f), nf = 24 + (int)(bf_rand() * 16.0f);
    bf_blob(p, cx, cy, R * (heavy ? 1.15f : 1.0f) * (1.0f + 0.4f * lat), R * (1.0f - 0.12f * lat), a0, 2.3f, 0.42f, ph);
    for (k = 0; k < (heavy ? 5 : 3); k++) {                        /* lobes: the splash is never one disc */
        float ang = bf_rr(0.0f, 6.28f), d = R * bf_rr(0.6f, 1.0f), r = R * bf_rr(0.3f, heavy ? 0.65f : 0.5f);
        bf_blob(p, cx + cosf(ang) * d, cy + sinf(ang) * d, r, r * bf_rr(0.7f, 1.0f), bf_rr(0.0f, 6.28f), 1.9f, 0.3f, ph + (float)k);
    }
    for (k = 0; k < ns; k++) {                                     /* the crown: fingers of every length, wide at the root, a bead at some tips */
        float ang = a0 + (bf_rand() + bf_rand() - 1.0f) * sp, room = Rm - R * 0.8f, len = room * (bf_rand() < 0.3f ? bf_rr(0.6f, 1.0f) : bf_rr(0.18f, 0.5f));
        float wb = R * bf_rr(0.22f, 0.40f) * (len > room * 0.55f ? 0.65f : 1.0f), s1 = R * 0.8f + len, bend = bf_rr(-0.22f, 0.22f), s;
        for (s = R * 0.5f; s < s1; s += 0.7f) {                    /* a finger that bends a little as it goes */
            float t = (s - R * 0.5f) / (s1 - R * 0.5f), a = ang + bend * t, hw = wb * powf(1.0f - t, 0.6f) + 2.3f;
            bf_disc(p, cx + cosf(a) * s, cy + sinf(a) * s, hw, 1.7f * (1.0f - 0.4f * t));
        }
        if (bf_rand() < 0.65f) {
            float e = s1 + bf_rr(1.0f, 6.0f), a = ang + bend;
            if (e > Rm) e = Rm;
            bf_disc(p, cx + cosf(a) * e, cy + sinf(a) * e, bf_rr(2.5f, 6.0f), 1.4f);
        }
    }
    for (k = 0; k < nb; k++) {                                     /* big thrown drops */
        float ang = a0 + (bf_rand() + bf_rand() - 1.0f) * sp * 1.1f, dist = R * bf_rr(1.3f, 2.1f);
        if (dist > Rm) dist = Rm;
        bf_drop(p, cx + cosf(ang) * dist, cy + sinf(ang) * dist, bf_rr(4.0f, 8.0f), ang, bf_rr(1.0f, 1.8f), 1.6f);
    }
    for (k = 0; k < nf; k++) {                                     /* fine drops further out */
        float ang = a0 + (bf_rand() + bf_rand() - 1.0f) * sp * 1.2f, dist = R * (1.4f + 2.2f * powf(bf_rand(), 1.2f));
        if (dist > Rm) dist = Rm;
        bf_disc(p, cx + cosf(ang) * dist, cy + sinf(ang) * dist, bf_rr(1.5f, 3.4f), 1.1f);
    }
    bf_hit_rec(p, cx, cy, R);
    p->vscale = 1.5f;                                              /* heavy blood on the old edge drips */
    p->started = 0;
}

/* 3. SPRAY: a mist thrown out round the hit: hundreds of drops, many tiny and a few large, thicker and bigger near the middle, longer and slanted
 * farther out (the long axis points back at the hit). The large ones run later. */
static void bf_pat_spray(Patch *p, float cx, float cy, float size, float a0, float lat)
{
    float Rm = bf_rmax(size, cx, cy), R0 = Rm * bf_rr(0.16f, 0.26f), ph = bf_rr(0.0f, 6.28f), sp = 3.14f * (1.0f - 0.65f * lat) + 0.5f;
    int k, n = 150 + (int)(260.0f * (Rm / 99.0f) * bf_rr(0.75f, 1.2f));
    bf_blob(p, cx, cy, R0 * (1.0f + 0.5f * lat), R0, a0, 1.9f, 0.35f, ph);
    for (k = 0; k < n; k++) {
        float d = R0 * 0.8f + (Rm - R0 * 0.8f) * powf(bf_rand(), 1.15f), f = d / Rm;
        float ang = bf_rand() < 0.25f ? bf_rr(0.0f, 6.28f) : a0 + (bf_rand() + bf_rand() - 1.0f) * sp;
        float r = 1.5f * powf(1.0f / (1.0f - 0.93f * bf_rand()), 0.8f) * (1.0f - 0.5f * f), ratio = 1.0f + 1.7f * f * bf_rand(), x = cx + cosf(ang) * d, y = cy + sinf(ang) * d;
        if (r > 6.5f) r = 6.5f;
        if (r < 1.5f) r = 1.5f;
        bf_drop(p, x, y, r * 1.5f, ang, ratio, 0.85f + 0.12f * r);
        if (r >= 3.6f && bf_rand() < 0.7f)
            bf_plan(p, x, y + r * 0.8f, 55.0f + 2.6f * r * r * sqrtf(ratio), 2.6f + 0.22f * r, bf_rr(0.6f, 7.0f));
    }
    bf_hit_rec(p, cx, cy, R0);
    p->vscale = 0.8f;
    p->started = 99;                                               /* only the planned ones run */
}

/* 4. SPURT: an artery or a thrown jet: a run of 4-6 heavy gushes along a falling arc across the wall, each a long blob with a tail back toward the
 * source and drops thrown ahead; a faint thread links them. The thick ones run. */
static void bf_pat_spurt(Patch *p, float cx, float cy, float size, float a0, float lat)
{
    float Rm = bf_rmax(size, cx, cy), R0 = 0.2f * Rm, ph = bf_rr(0.0f, 6.28f), ang0, fall = bf_rr(0.25f, 0.65f), dx, dy, px = cx, py = cy;
    int k, npu = 5 + (int)(bf_rand() * 3.0f);
    if (lat > 0.35f) ang0 = a0;
    else ang0 = (bf_rand() < 0.5f ? 0.0f : 3.14159f) + bf_rr(-0.45f, 0.45f);
    dx = cosf(ang0); dy = sinf(ang0);
    R0 = 0.3f * Rm;
    bf_blob(p, cx, cy, R0, R0 * 0.9f, ang0, 2.2f, 0.38f, ph);
    for (k = 0; k < 6; k++) {                                      /* the first splash throws a few fingers too */
        float a = bf_rr(0.0f, 6.28f);
        bf_spike(p, cx, cy, a, R0 * 0.5f, R0 * bf_rr(1.2f, 1.8f), R0 * 0.2f, 1.4f);
    }
    bf_hit_rec(p, cx, cy, R0);
    for (k = 1; k <= npu; k++) {
        float f = (float)k / (float)npu, s = Rm * (0.34f + 0.64f * f), x = cx + dx * s, y = cy + dy * s + fall * Rm * f * f;
        float tg = atan2f(dy * s + 2.0f * fall * Rm * f * f, dx * s), pulse = 0.5f + 0.5f * cosf(2.4f * (float)k + ph);
        float L = Rm * bf_rr(0.15f, 0.23f) * (0.7f + 0.6f * pulse), W = L * bf_rr(0.34f, 0.5f);
        int j, ns = 3 + (int)(bf_rand() * 4.0f);
        bf_spike(p, px, py, atan2f(y - py, x - px), 0.0f, sqrtf((x - px) * (x - px) + (y - py) * (y - py)), 0.0f, 0.5f);      /* the thread */
        bf_blob(p, x, y, L, W, tg, 2.2f, 0.28f, ph + (float)k);
        {   /* the tail back toward the source */
            float s2;
            for (s2 = L * 0.8f; s2 < L * 1.7f; s2 += 0.8f) {
                float t = (s2 - L * 0.8f) / (L * 0.9f), hw = W * 0.8f * (1.0f - t) + 1.2f;
                bf_disc(p, x - cosf(tg) * s2, y - sinf(tg) * s2, hw, 1.5f * (1.0f - 0.55f * t));
            }
        }
        for (j = 0; j < ns; j++) {                                 /* drops thrown ahead */
            float e = L * bf_rr(1.1f, 2.4f), a = tg + bf_rr(-0.35f, 0.35f);
            bf_disc(p, x + cosf(a) * e, y + sinf(a) * e, bf_rr(2.0f, 4.8f), 1.2f);
        }
        if (W > 5.0f && bf_rand() < 0.75f)
            bf_plan(p, x, y + W * 0.9f, 260.0f + 12.0f * L * pulse, 3.4f + 0.12f * W, bf_rr(0.3f, 3.5f));
        px = x; py = y;
    }
    bf_plan(p, cx, cy + R0 * 0.9f, 500.0f, 4.6f, bf_rr(0.3f, 1.0f));
    p->vscale = 1.0f;
    p->started = 99;
}

/* ---- the reference clips (mods\recomp\bloodclips\clipN.bin, baked by tools\bloodclips.py): thickness flipbooks played into the patch ---- */
/* WHOLE CLIPS (2026-12-18, his 9 recordings, tools\bloodclips2.py): clip6..clip14 are 'BFC2' = the final thickness + the time each pixel first got
 * blood. They play from the first frame to the last as recorded (the impact in ~0.15 s, then the long thin drips over 3-6 s), with no simulated drips.
 * Pixels are stamped in time order (ord / bst: the pixel indices bucketed by their time step), so a frame costs only the pixels that arrive in it. */
typedef struct { int ok, w, h, n, fps; float cx, cy; uint8_t *fr; int whole, maxst; float impw, tunit; uint8_t *ar; uint32_t *ord; int bst[256]; float res, dend; int nd; struct ClipDrip *dr; } Clip;
/* THE RECORDINGS' DRIPS (2026-12-18): not in the pictures any more, each one is a traced line (clip pixels, seconds) that the game draws itself.
 * His pick in the preview page (tools_dbg/wall_blood_preview): the mixed kind, width 70 %, length 176 %, number 89 %, speed 30 %. */
typedef struct ClipDrip { float y0, y1, w, t0, t1, x[24]; } ClipDrip;
#define BD_WIDTH 0.70f
#define BD_LEN   1.76f
#define BD_COUNT 0.89f
#define BD_SPEED 0.30f
#define BF_CLIPS 26                           /* 1..5 the old flipbooks, 6..14 his recordings, 15..26 the 12 impacts of his picture (no drips) */
#define BF_IMPACT1 14                         /* index of the first of those */
#define BF_CLIP_SECS 0.8f
static Clip s_clip[BF_CLIPS];
static int s_clip_tried;

static void bf_clips_load(void)
{
    int i;
    s_clip_tried = 1;
    for (i = 0; i < BF_CLIPS; i++) {
        char path[64], hd[20];
        FILE *f;
        Clip *c = &s_clip[i];
        unsigned short v[4];
        float cc[2];
        size_t sz;
        sprintf(path, "mods/recomp/bloodclips/clip%d.bin", i + 1);
        f = fopen(path, "rb");
        if (!f)
            continue;
        if (fread(hd, 1, 4, f) == 4 && !memcmp(hd, "BFC2", 4)) {
            float hf[4];
            unsigned short wh[2];
            size_t np, k;
            int s, cnt[256];
            if (fread(wh, 2, 2, f) != 2 || fread(hf, 4, 4, f) != 4 || wh[0] < 8 || wh[1] < 8 || wh[0] > 2048 || wh[1] > 2048 || !(hf[3] > 0.0f)) { fclose(f); continue; }
            c->w = wh[0]; c->h = wh[1]; c->cx = hf[0]; c->cy = hf[1]; c->impw = hf[2]; c->tunit = hf[3];
            np = (size_t)c->w * c->h;
            c->fr = (uint8_t *)malloc(np);
            c->ar = (uint8_t *)malloc(np);
            if (!c->fr || !c->ar || fread(c->fr, 1, np, f) != np || fread(c->ar, 1, np, f) != np) {
                free(c->fr); free(c->ar); c->fr = c->ar = NULL; fclose(f); continue;
            }
            c->res = i >= BF_IMPACT1 ? 1.7f : 1.0f;               /* the impacts are stored finer */
            {
                unsigned short nd[2];
                if (fread(hd, 1, 4, f) == 4 && !memcmp(hd, "DRPS", 4) && fread(nd, 2, 2, f) == 2 && nd[0] > 0 && nd[0] < 1000) {
                    c->dr = (ClipDrip *)malloc(sizeof(ClipDrip) * nd[0]);
                    if (c->dr && fread(c->dr, sizeof(ClipDrip), nd[0], f) == nd[0]) {
                        c->nd = nd[0];
                        for (k = 0; k < nd[0]; k++)
                            if (c->dr[k].t1 > c->dend) c->dend = c->dr[k].t1;
                        c->dend /= BD_SPEED;
                    } else { free(c->dr); c->dr = NULL; }
                }
            }
            fclose(f);
            memset(cnt, 0, sizeof cnt);
            for (k = 0; k < np; k++)
                if (c->ar[k] != 255 && c->fr[k]) cnt[c->ar[k]]++;
            c->bst[0] = 0;
            for (s = 0; s < 255; s++) c->bst[s + 1] = c->bst[s] + cnt[s];
            c->ord = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(c->bst[255] + 1));
            if (!c->ord) { free(c->fr); free(c->ar); c->fr = c->ar = NULL; continue; }
            memset(cnt, 0, sizeof cnt);
            c->maxst = 0;
            for (k = 0; k < np; k++)
                if (c->ar[k] != 255 && c->fr[k]) {
                    s = c->ar[k];
                    c->ord[c->bst[s] + cnt[s]++] = (uint32_t)k;
                    if (s > c->maxst) c->maxst = s;
                }
            c->n = 2; c->fps = 1;
            c->whole = 1;
            c->ok = c->bst[255] > 50;
            continue;
        }
        if (memcmp(hd, "BFC1", 4) || fread(v, 2, 4, f) != 4 || fread(cc, 4, 2, f) != 2) { fclose(f); continue; }
        c->w = v[0]; c->h = v[1]; c->n = v[2]; c->fps = v[3]; c->cx = cc[0]; c->cy = cc[1];
        sz = (size_t)c->w * c->h * c->n;
        if (c->w < 8 || c->h < 8 || c->n < 2 || c->fps < 1 || sz > 64u * 1024u * 1024u) { fclose(f); continue; }
        c->fr = (uint8_t *)malloc(sz);
        if (c->fr && fread(c->fr, 1, sz, f) == sz)
            c->ok = 1;
        else { free(c->fr); c->fr = NULL; }
        fclose(f);
    }
    {
        int n = 0;
        for (i = 0; i < BF_CLIPS; i++) n += s_clip[i].ok;
        fprintf(stderr, "[FLOW] reference clips loaded: %d of %d\n", n, BF_CLIPS);
    }
}

/* WHICH SHAPE (2026-12-18): a shuffled deck, so every shape comes once before any comes twice (with plain luck some did not show for a long
 * time). Gone at the user's wish: the old clips 4 and 5 and the simulated small, big and spurt splats; the spray stays (card BF_CLIPS). */
static int s_deck[BF_CLIPS + 1], s_deck_n;
static int bf_card_ok(int c) { return c == BF_CLIPS || (c != 3 && c != 4 && s_clip[c].ok); }
static void bf_deck_fill(void)
{
    int i, j, t;
    s_deck_n = 0;
    for (i = 0; i <= BF_CLIPS; i++)
        if (bf_card_ok(i)) s_deck[s_deck_n++] = i;
    for (i = s_deck_n - 1; i > 0; i--) {
        j = (int)(bf_rand() * (float)(i + 1) * 0.9999f);
        t = s_deck[i]; s_deck[i] = s_deck[j]; s_deck[j] = t;
    }
}
static void bf_deck_take(int at) { for (s_deck_n--; at < s_deck_n; at++) s_deck[at] = s_deck[at + 1]; }

/* the impact: one of the clips starts at (cx, cy); size = the game's splat size */
static void bf_impact(Patch *p, float cx, float cy, float size, float a0, float lat)
{
    int i, pick = -1, ok[BF_CLIPS], nok = 0, slot = -1;
    double now = bf_now(), oldest = 1e300;
    Play *pl;
    bf_wclock(p, now);
    if (!s_clip_tried)
        bf_clips_load();
    for (i = 0; i < BF_CLIPS; i++)
        if (s_clip[i].ok) ok[nok++] = i;
    if (s_deck_n <= 0)
        bf_deck_fill();
    {
        int kind = 0;
        if (g_bf_kind_force >= 0) kind = g_bf_kind_force;
        else if (s_deck_n > 0 && s_deck[0] == BF_CLIPS) kind = 3;
        if (kind == 0 && !nok) kind = 3;
        p->kind = kind;
        if (kind > 0) {
            if (now - p->last_imp < 0.12 && fabsf(p->last_x - cx) < 30.0f && fabsf(p->last_y - cy) < 30.0f)
                return;                                            /* the same burst */
            p->last_imp = now; p->last_x = cx; p->last_y = cy;
            if (s_deck_n > 0 && s_deck[0] == BF_CLIPS) bf_deck_take(0);
            if (kind == 1) bf_pat_small(p, cx, cy, size, a0, lat);
            else if (kind == 2) bf_pat_big(p, cx, cy, size, a0, lat);
            else if (kind == 3) bf_pat_spray(p, cx, cy, size, a0, lat);
            else bf_pat_spurt(p, cx, cy, size, a0, lat);
            p->asleep = 0;
            p->next_try = now + 0.8;
            if (now + 4.3 > p->win_end) p->win_end = now + 4.3;
            p->t_active = now;
            p->rev++;
            return;
        }
        p->vscale = 1.0f;
    }
    for (i = 0; i < BF_PLAYS; i++) {
        if (p->play[i].on && now - p->play[i].t0 < 0.25 && fabsf(p->play[i].gx - cx) < 30.0f && fabsf(p->play[i].gy - cy) < 30.0f)
            return;                                                /* the same burst (a shotgun's pellets): one is enough */
        if (!p->play[i].on) { if (slot < 0) slot = i; }
        else if (slot < 0 && p->play[i].t0 < oldest) { oldest = p->play[i].t0; }
    }
    if (slot < 0) {
        double o = 1e300;
        for (i = 0; i < BF_PLAYS; i++)
            if (p->play[i].t0 < o) { o = p->play[i].t0; slot = i; }
    }
    {
        float want = 1.0f, fit = 0.0f, ex;
        const Clip *cc = NULL;
        int tries, mir = 0, forced = g_bf_kind_force == 0;
        for (tries = 0; tries < (forced ? 1 : s_deck_n); tries++) {    /* the first card that fits here; the others stay for the next hits */
            pick = forced ? ok[0] : s_deck[tries];
            if (pick >= BF_CLIPS || !s_clip[pick].ok)
                continue;
            cc = &s_clip[pick];
            mir = bf_rand() < 0.5f ? 1 : 0;
            if (cc->whole)                                         /* the recordings: ~1 px = 1.2 cells, the stain ~40-60 cm as before, the drips as long as recorded */
                want = 1.15f * sqrtf(fmaxf(size, 0.05f) / 0.18f) * bf_rr(0.9f, 1.1f) * bf_user_scale() / cc->res;
            else
                want = (size / 0.18f) * bf_rr(0.85f, 1.15f) * BF_GROW * bf_user_scale();
            if (want < 0.6f && !(cc->whole && cc->res > 1.0f)) want = 0.6f;
            /* the clip must fit inside the patch: its picture is cut by the patch edge otherwise (a straight edge in the stain) */
            ex = fmaxf(cc->cx, (float)cc->w - cc->cx);
            fit = fminf(fminf((cx - 4.0f) / ex, ((float)BF_W - 4.0f - cx) / ex),
                        fminf((cy - 4.0f) / fmaxf(cc->cy, 1.0f), ((float)BF_H - 4.0f - cy) / fmaxf((float)cc->h - cc->cy, 1.0f)));
            if (!cc->whole)
                break;
            /* a recording's two sides are not alike: turn it the way that has the room. What counts is the size it gets (the old test, a share of
             * the wanted size, threw out clips 9, 11 and 14 for good at the largest "Wall blood size") */
            {
                int j;
                float fy = fminf((cy - 4.0f) / fmaxf(cc->cy, 1.0f), ((float)BF_H - 4.0f - cy) / fmaxf((float)cc->h - cc->cy, 1.0f)), fx[2];
                for (j = 0; j < 2; j++) {
                    float lf = j ? (float)cc->w - cc->cx : cc->cx, rt = (float)cc->w - lf;
                    fx[j] = fminf(fminf((cx - 4.0f) / fmaxf(lf, 1.0f), ((float)BF_W - 4.0f - cx) / fmaxf(rt, 1.0f)), fy);
                }
                if (fx[mir] < 0.9f && fx[1 - mir] > fx[mir]) mir = 1 - mir;
                fit = fx[mir];
            }
            if (fit * cc->res >= 0.55f)
                break;                                             /* else it would come out tiny here (a hit near the patch edge): another clip */
            cc = NULL;
        }
        if (cc && !forced)
            bf_deck_take(tries);
        if (!cc) {                                                /* none fits: the simulated spray instead */
            p->kind = 3;
            bf_pat_spray(p, cx, cy, size, a0, lat);
            p->asleep = 0;
            p->next_try = now + 0.8;
            if (now + 4.3 > p->win_end) p->win_end = now + 4.3;
            p->t_active = now;
            p->rev++;
            return;
        }
        pl = &p->play[slot];
        pl->on = 1; pl->clip = pick; pl->mir = mir; pl->t0 = now; pl->ast = -1; pl->dseed = bf_rand() * 500.0f; pl->dt = 0.0f;
        pl->sc = want > fit ? fit : want;
    }
    if (pl->sc > 4.6f) pl->sc = 4.6f;                            /* was 2.0: the patch is twice as wide now */
    pl->gx = cx; pl->gy = cy;
    if (s_clip[pick].whole) {                                     /* the recording has its own drips: no simulated ones; the patch stays awake while it plays */
        double end = now + (double)fmaxf((float)s_clip[pick].maxst * s_clip[pick].tunit, s_clip[pick].dend) + 0.5;
        static unsigned nlog;
        if (nlog++ < 150)
            fprintf(stderr, "[FLOW] whole clip %d (patch x%.1f) at cell %.0f %.0f: scale %.2f (size %.2f), plays %.1f s, %d px, %d drips\n", pick + 1, (double)p->k, (double)cx, (double)cy,
                    (double)pl->sc, (double)size, end - now - 0.5, s_clip[pick].bst[255], s_clip[pick].nd);
        if (p->nhit < 4) { p->hit[p->nhit].x = cx; p->hit[p->nhit].y = cy; p->hit[p->nhit].r = 50.0f * pl->sc; p->nhit++; }
        p->asleep = 0;
        p->started = 99;
        p->next_try = now + 0.8;
        if (end > p->win_end) p->win_end = end;
        p->t_active = now;
        p->rev++;
        return;
    }
    if (p->nhit < 4) { p->hit[p->nhit].x = cx; p->hit[p->nhit].y = cy; p->hit[p->nhit].r = 50.0f * pl->sc; p->nhit++; }
    else { int j = (int)(bf_rand() * 3.99f); p->hit[j].x = cx; p->hit[j].y = cy; p->hit[j].r = 50.0f * pl->sc; }
    p->asleep = 0;
    p->started = 0;                                                /* the clip gives the splat, the drips are the simulated ones */
    p->next_try = now + 0.8;
    p->win_end = now + 4.3;
    p->t_active = now;
    p->rev++;
}

/* the clip's frame at time t, max-blended into the patch image */
static void bf_play_stamp(Patch *p, const Play *pl, float f)
{
    const Clip *c = &s_clip[pl->clip];
    int f0 = (int)f, f1, x, y, gx0, gx1, gy0, gy1;
    float fr = f - (float)f0, inv = 1.0f / pl->sc;
    const uint8_t *a, *b;
    int cu[BF_W], mrow = -1, u0 = 0, u1 = -1, x0 = 0, x1 = 0;
    float cf[BF_W];
    uint8_t mx[4096];
    if (c->w > (int)sizeof mx)
        return;
    if (f0 >= c->n - 1) { f0 = c->n - 1; f1 = f0; fr = 0.0f; } else f1 = f0 + 1;
    a = c->fr + (size_t)f0 * c->w * c->h;
    b = c->fr + (size_t)f1 * c->w * c->h;
    gx0 = (int)floorf(pl->gx - (pl->mir ? (float)c->w - c->cx : c->cx) * pl->sc) - 1;
    gx1 = (int)ceilf(pl->gx + (pl->mir ? c->cx : (float)c->w - c->cx) * pl->sc) + 1;
    gy0 = (int)floorf(pl->gy - c->cy * pl->sc) - 1;
    gy1 = (int)ceilf(pl->gy + ((float)c->h - c->cy) * pl->sc) + 1;
    if (gx0 < 0) gx0 = 0;
    if (gy0 < 0) gy0 = 0;
    if (gx1 > BF_W) gx1 = BF_W;
    if (gy1 > BF_H) gy1 = BF_H;
    /* 2026-12-23: the columns' places are worked out once, and a cell is left alone when nothing in the two frames can raise it: none of its
     * texels is above what the cell already holds (a blend of texels is never above the highest of them). The rest is the same arithmetic
     * as before, so the same bits: most of a splat's cells do not change from one picture to the next, and this ran at 1.6 ms a picture. */
    for (x = gx0; x < gx1; x++) {
        float u = (float)x + 0.5f - pl->gx;
        int u0;
        u = c->cx + (pl->mir ? -u : u) * inv - 0.5f;
        u0 = (int)floorf(u);
        cu[x] = u0 < 0 || u0 >= c->w - 1 ? -1 : u0;
        cf[x] = u - (float)u0;
    }
    for (y = gy0; y < gy1; y++) {
        float v = c->cy + ((float)y + 0.5f - pl->gy) * inv - 0.5f;
        int v0 = (int)floorf(v);
        float vf = v - (float)v0;
        const uint8_t *a0, *a1, *b0, *b1, *im = p->img + (size_t)y * BF_W * 2;
        if (v0 < 0 || v0 >= c->h - 1)
            continue;
        a0 = a + (size_t)v0 * c->w; a1 = a0 + c->w;
        b0 = b + (size_t)v0 * c->w; b1 = b0 + c->w;
        if (v0 != mrow) {                                          /* the highest of the four rows' texels in each column, and where blood begins and ends */
            int u = 0;
            mrow = v0;
            for (; u + 16 <= c->w; u += 16)
                _mm_storeu_si128((__m128i *)(mx + u), _mm_max_epu8(_mm_max_epu8(_mm_loadu_si128((const __m128i *)(a0 + u)), _mm_loadu_si128((const __m128i *)(a1 + u))),
                                                                   _mm_max_epu8(_mm_loadu_si128((const __m128i *)(b0 + u)), _mm_loadu_si128((const __m128i *)(b1 + u)))));
            for (; u < c->w; u++) {
                uint8_t h = a0[u] > a1[u] ? a0[u] : a1[u], g = b0[u] > b1[u] ? b0[u] : b1[u];
                mx[u] = h > g ? h : g;
            }
            for (u0 = 0; u0 < c->w && mx[u0] < 2; u0++) ;
            for (u1 = c->w - 1; u1 > u0 && mx[u1] < 2; u1--) ;
            x0 = gx1; x1 = gx0;                                    /* the cells whose texel pair touches u0 .. u1 */
            for (x = gx0; x < gx1; x++)
                if (cu[x] >= 0 && cu[x] + 1 >= u0 && cu[x] <= u1) { if (x < x0) x0 = x; x1 = x + 1; }
        }
        for (x = x0; x < x1; x++) {
            int o = cu[x], top = im[x * 2] ? im[x * 2] : 1;        /* (a texel of 1 is under the 0.02 below) */
            float uf, tv, s0, s1;
            if (o < 0 || (mx[o] <= top && mx[o + 1] <= top))
                continue;
            uf = cf[x];
            s0 = ((float)a0[o] * (1 - uf) + (float)a0[o + 1] * uf) * (1 - vf) + ((float)a1[o] * (1 - uf) + (float)a1[o + 1] * uf) * vf;
            s1 = ((float)b0[o] * (1 - uf) + (float)b0[o + 1] * uf) * (1 - vf) + ((float)b1[o] * (1 - uf) + (float)b1[o + 1] * uf) * vf;
            tv = (s0 + (s1 - s0) * fr) * (4.0f / 255.0f);
            if (tv > 0.02f)
                bf_put(p, x, y, tv);
        }
    }
}

/* a whole recording: the pixels whose time steps are s0..s1 now come in. Each one changes the bilinear picture of the cells round it (those whose
 * sample point falls within one pixel of it), so those cells are sampled again from the pixels that have arrived so far (max blend: never less) */
static void bf_whole_stamp(Patch *p, const Play *pl, int s0, int s1)
{
    const Clip *c = &s_clip[pl->clip];
    float sc = pl->sc, inv = 1.0f / pl->sc;
    int s, k;
    static uint16_t seen[BF_W * BF_H], call;                       /* cells already done in this call: every arrival up to s1 only ever raises a cell, so one look, at s1, is the highest */
    if (s0 < 0) s0 = 0;
    if (s1 > 254) s1 = 254;
    if (!++call) {                                                 /* (wrapped: forget every mark) */
        memset(seen, 0, sizeof seen);
        call = 1;
    }
    for (s = s0; s <= s1; s++)
        for (k = c->bst[s]; k < c->bst[s + 1]; k++) {
            int idx = (int)c->ord[k], u = idx % c->w, v = idx / c->w, x, y, xa, xb, ya, yb;
            float lo, hi;
            /* the cells whose sample u' = cx +- (x + 0.5 - gx) / sc - 0.5 lies in [u - 1, u + 1) */
            if (!pl->mir) { lo = pl->gx + ((float)u - 0.5f - c->cx) * sc; hi = pl->gx + ((float)u + 1.5f - c->cx) * sc; }
            else { lo = pl->gx - ((float)u + 1.5f - c->cx) * sc; hi = pl->gx - ((float)u - 0.5f - c->cx) * sc; }
            xa = (int)ceilf(lo - 0.5f); xb = (int)floorf(hi - 0.5f);
            ya = (int)ceilf(pl->gy + ((float)v - 0.5f - c->cy) * sc - 0.5f);
            yb = (int)floorf(pl->gy + ((float)v + 1.5f - c->cy) * sc - 0.5f);
            if (xa < 0) xa = 0;
            if (ya < 0) ya = 0;
            if (xb > BF_W - 1) xb = BF_W - 1;
            if (yb > BF_H - 1) yb = BF_H - 1;
            for (y = ya; y <= yb; y++) {
                float vv = c->cy + ((float)y + 0.5f - pl->gy) * inv - 0.5f, vf;
                int v0 = (int)floorf(vv);
                if (v0 < 0 || v0 >= c->h - 1)
                    continue;
                vf = vv - (float)v0;
                for (x = xa; x <= xb; x++) {
                    float uu = (float)x + 0.5f - pl->gx, uf, t;
                    int u0;
                    size_t o0, o1;
                    uu = c->cx + (pl->mir ? -uu : uu) * inv - 0.5f;
                    u0 = (int)floorf(uu);
                    if (u0 < 0 || u0 >= c->w - 1)
                        continue;
                    if (seen[y * BF_W + x] == call)
                        continue;
                    seen[y * BF_W + x] = call;
                    uf = uu - (float)u0;
                    o0 = (size_t)v0 * c->w + u0; o1 = o0 + c->w;
#define BF_TAP(o) (c->ar[o] <= s1 ? (float)c->fr[o] : 0.0f)
                    t = (BF_TAP(o0) * (1 - uf) + BF_TAP(o0 + 1) * uf) * (1 - vf) + (BF_TAP(o1) * (1 - uf) + BF_TAP(o1 + 1) * uf) * vf;
#undef BF_TAP
                    t *= 4.0f / 255.0f;
                    if (t > 0.02f)
                        bf_put(p, x, y, t);
                }
            }
        }
}

/* one of a play's drips: its line on the grid. Returns its kind (0 thin, 2 a bead at the end, 3 wide at the top, 5 knots), -1 = this one is left out */
typedef struct { float y0, len, w, f0, f1, L; int kind; } DripNow;
static float bd_luck(const Play *pl, int i, int k) { return bf_hash(i * 8 + k, pl->dseed); }
static int bf_drip_at(const Play *pl, int i, float t0, float t1, DripNow *o)
{
    static const int mix[5] = { 0, 2, 3, 5, 0 };
    const Clip *c = &s_clip[pl->clip];
    const ClipDrip *d = &c->dr[i];
    float a, b, room;
    if (bd_luck(pl, i, 3) > BD_COUNT)
        return 0;
    a = (t0 * BD_SPEED - d->t0) / (d->t1 - d->t0); b = (t1 * BD_SPEED - d->t0) / (d->t1 - d->t0);
    if (b <= 0.0f || a >= 1.0f)
        return 0;
    if (a < 0.0f) a = 0.0f;
    if (b > 1.0f) b = 1.0f;
    o->f0 = 1.0f - powf(1.0f - a, 1.8f); o->f1 = 1.0f - powf(1.0f - b, 1.8f);      /* fast at first, then slower */
    o->kind = mix[(int)(bd_luck(pl, i, 1) * 4.999f)];
    o->L = BD_LEN * (0.6f + 0.9f * bd_luck(pl, i, 2));
    o->y0 = pl->gy + (d->y0 - c->cy) * pl->sc;
    o->len = (d->y1 - d->y0) * pl->sc * o->L;
    room = (float)BF_H - 8.0f - 130.0f * bd_luck(pl, i, 4) - o->y0;                 /* the patch's bottom: each ends at a height of its own */
    if (room < 4.0f)
        return 0;
    if (o->len > room) { o->L *= room / o->len; o->len = room; }
    o->w = fmaxf(1.3f, d->w) * BD_WIDTH * pl->sc * 0.5f * (o->kind == 3 ? 1.2f : 1.0f);   /* half its width, cells */
    return 1;
}
static float bf_drip_x(const Play *pl, int i, const DripNow *o, float f)
{
    const Clip *c = &s_clip[pl->clip];
    const ClipDrip *d = &c->dr[i];
    float u = fminf(1.0f, f * o->L) * 23.0f, x;                    /* past the recorded end it goes straight on */
    int k = (int)u;
    if (k > 22) k = 22;
    x = (d->x[k] + (d->x[k + 1] - d->x[k]) * (u - (float)k) - c->cx) * pl->sc;
    return pl->gx + (pl->mir ? -x : x);
}
/* a smooth-edged dab: full in the middle, fading over one cell at the rim (the shader cuts it at a constant level: a clean edge) */
static void bf_dab(Patch *p, float cx, float cy, float rx, float ry)
{
    int x, y;
    for (y = (int)floorf(cy - ry - 1.0f); y <= (int)ceilf(cy + ry + 1.0f); y++)
        for (x = (int)floorf(cx - rx - 1.0f); x <= (int)ceilf(cx + rx + 1.0f); x++) {
            float dx = (float)x + 0.5f - cx, dy = ((float)y + 0.5f - cy) * rx / ry, v = rx + 0.25f - sqrtf(dx * dx + dy * dy);
            if (v > 0.0f)
                bf_put(p, x, y, 1.4f * (v > 1.0f ? 1.0f : v));
        }
}
/* the drips of a recording between two moments. 1 = something was drawn */
static int bf_drips_draw(Patch *p, const Play *pl, float t0, float t1)
{
    int i, any = 0;
    for (i = 0; i < s_clip[pl->clip].nd; i++) {
        DripNow o;
        float y, ya, yb;
        if (!bf_drip_at(pl, i, t0, t1, &o))
            continue;
        any = 1;
        ya = o.f0 * o.len; yb = o.f1 * o.len;
        for (y = ya; ; y += 0.5f) {
            float v, r = o.w;
            if (y > yb) y = yb;
            v = y / o.len;
            if (o.kind == 3) r *= 1.9f - 1.45f * v;
            else if (y < 10.0f) r *= 1.0f + 0.035f * (10.0f - y);      /* a little wider where it leaves the blood */
            if (o.kind == 5) r *= 1.0f + 0.95f * powf(fmaxf(0.0f, sinf(y * 0.14f + (float)i * 1.7f)), 6.0f);
            if (r < 0.7f) r = 0.7f;
            bf_dab(p, bf_drip_x(pl, i, &o, v), o.y0 + y, r, r);
            if (y >= yb) break;
        }
        if (o.f1 >= 1.0f && o.kind == 2)                           /* the bead it ends in (while it runs the shader draws it) */
            bf_dab(p, bf_drip_x(pl, i, &o, 1.0f), o.y0 + o.len, o.w * 1.9f, o.w * 2.5f);
    }
    return any;
}

static float bf_angle(const Patch *p, const float d[3], float *lat)
{
    float dt = d[0] * p->T[0] + d[1] * p->T[1] + d[2] * p->T[2], dd = d[0] * p->D[0] + d[1] * p->D[1] + d[2] * p->D[2];
    float f = sqrtf(dt * dt + dd * dd);
    *lat = f > 1.0f ? 1.0f : f;
    return f > 0.05f ? atan2f(dd, dt) : bf_rr(0, 6.28f);
}

/* a hit at p (unit wall normal n, shot direction d, size): into the patch that already covers it. 1 = done. */
int blood_flow_deposit(const float p[3], const float n[3], const float d[3], float size)
{
    int i, ok = 0;
    AcquireSRWLockExclusive(&s_lk);
    for (i = 0; i < BF_MAX; i++) {
        Patch *q = &s_pt[i];
        float rel[3], lx, ly, dist, lat, a0;
        if (!q->on || q->set != game_blood_flow_size_get())
            continue;
        if (q->N[0] * n[0] + q->N[1] * n[1] + q->N[2] * n[2] < 0.97f)
            continue;
        rel[0] = p[0] - q->O[0]; rel[1] = p[1] - q->O[1]; rel[2] = p[2] - q->O[2];
        dist = rel[0] * q->N[0] + rel[1] * q->N[1] + rel[2] * q->N[2];
        if (fabsf(dist) > 0.02f)
            continue;
        lx = (rel[0] * q->T[0] + rel[1] * q->T[1] + rel[2] * q->T[2]) / (BF_CELL * q->k) + BF_CX;
        ly = (rel[0] * q->D[0] + rel[1] * q->D[1] + rel[2] * q->D[2]) / (BF_CELL * q->k) + BF_CY;
        if (q->k > 1.0f && (fabsf(lx - BF_CX) > 60.0f || fabsf(ly - BF_CY) > 60.0f))
            continue;                                              /* a huge stain needs its whole patch: off the middle it would be shrunk to fit */
        if (lx < 110.0f || lx > (float)BF_W - 110.0f || ly < 70.0f || ly > (float)BF_H - 182.0f)
            continue;                                              /* the hit must be inside the part of the patch that has room all round it */
        a0 = bf_angle(q, d, &lat);
        bf_impact(q, lx, ly, size, a0, lat);
        ok = 1;
        break;
    }
    ReleaseSRWLockExclusive(&s_lk);
    return ok;
}

/* a new patch round p. mask = the probed wall (6 across x 11 down over the patch, row 0 = the top; 1 = the wall is there) */
void blood_flow_new(const float p[3], const float n[3], const float d[3], const uint8_t mask[BF_PROBES_X * BF_PROBES_Y], float size, float k)
{
    int i, slot = -1, x, y;
    double now = bf_now(), oldest = 1e300;
    float D[3], T[3], l, lat, a0;
    Patch *q;
    D[0] = n[2] * n[0]; D[1] = n[2] * n[1]; D[2] = -1.0f + n[2] * n[2];
    l = sqrtf(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
    if (!(l > 0.5f))
        return;
    D[0] /= l; D[1] /= l; D[2] /= l;
    T[0] = D[1] * n[2] - D[2] * n[1]; T[1] = D[2] * n[0] - D[0] * n[2]; T[2] = D[0] * n[1] - D[1] * n[0];
    l = sqrtf(T[0] * T[0] + T[1] * T[1] + T[2] * T[2]);
    T[0] /= l; T[1] /= l; T[2] /= l;
    AcquireSRWLockExclusive(&s_lk);
    for (i = 0; i < BF_MAX; i++) {
        double a;
        if (!s_pt[i].on) { slot = i; break; }
        a = s_pt[i].t_active + (now - s_pt[i].seen < 1.0 ? 1e9 : 0.0);         /* all taken: the oldest one that is not on the screen, only then the oldest */
        if (a < oldest) { oldest = a; slot = i; }
    }
    q = &s_pt[slot];
    memset(q, 0, sizeof *q);
    q->bx0 = BF_W; q->by0 = BF_H; q->bx1 = q->by1 = -1;
    q->on = 1;
    q->k = k;
    q->set = game_blood_flow_size_get();
    memcpy(q->O, p, sizeof q->O); memcpy(q->N, n, sizeof q->N);
    memcpy(q->T, T, sizeof q->T); memcpy(q->D, D, sizeof q->D);
    q->t0 = q->t_active = q->seen = now;
    q->wbase = now;
    q->seed = bf_rand() * 50.0f;
    q->serial = ++s_serial;
    q->vis = q->vis_to = 1.0f; q->vk[0] = q->vk[1] = q->vk[2] = 1;
    {                                                              /* a probe that missed between wall probes is a dent or a rough spot, not an edge: fill it (a lone miss cut a hard straight notch in the stain) */
        static uint8_t mk[BF_PROBES_X * BF_PROBES_Y];
        int pass, px, py;
        memcpy(mk, mask, sizeof mk);
        for (pass = 0; pass < 2; pass++) {
            uint8_t nx[BF_PROBES_X * BF_PROBES_Y];
            memcpy(nx, mk, sizeof nx);
            for (py = 0; py < BF_PROBES_Y; py++)
                for (px = 0; px < BF_PROBES_X; px++) {
                    int c4 = 0;
                    if (mk[py * BF_PROBES_X + px])
                        continue;
                    if (px > 0 && mk[py * BF_PROBES_X + px - 1]) c4++;
                    if (px < BF_PROBES_X - 1 && mk[py * BF_PROBES_X + px + 1]) c4++;
                    if (py > 0 && mk[(py - 1) * BF_PROBES_X + px]) c4++;
                    if (py < BF_PROBES_Y - 1 && mk[(py + 1) * BF_PROBES_X + px]) c4++;
                    if (c4 >= 3)
                        nx[py * BF_PROBES_X + px] = 1;
                }
            memcpy(mk, nx, sizeof mk);
        }
        mask = mk;
    }
    for (y = 0; y < BF_H; y++)
        for (x = 0; x < BF_W; x++) {
            float fx = ((float)x + 0.5f) / (float)BF_W * (float)(BF_PROBES_X - 1), fy = ((float)y + 0.5f) / (float)BF_H * (float)(BF_PROBES_Y - 1), m;
            int ix = (int)fx, iy = (int)fy, ix1 = ix < BF_PROBES_X - 1 ? ix + 1 : BF_PROBES_X - 1, iy1 = iy < BF_PROBES_Y - 1 ? iy + 1 : BF_PROBES_Y - 1;
            float ax = fx - (float)ix, ay = fy - (float)iy;
            {                                                      /* four equal probes round it: one answer for the whole square up to the next probe */
                int v = mask[iy * BF_PROBES_X + ix], x2;
                if (mask[iy * BF_PROBES_X + ix1] == v && mask[iy1 * BF_PROBES_X + ix] == v && mask[iy1 * BF_PROBES_X + ix1] == v && v <= 1) {
                    for (x2 = x; x2 < BF_W && (int)(((float)x2 + 0.5f) / (float)BF_W * (float)(BF_PROBES_X - 1)) == ix; x2++)
                        q->img[(y * BF_W + x2) * 2 + 1] = v ? 255 : 0;
                    x = x2 - 1;
                    continue;
                }
            }
            m = (mask[iy * BF_PROBES_X + ix] * (1 - ax) + mask[iy * BF_PROBES_X + ix1] * ax) * (1 - ay) + (mask[iy1 * BF_PROBES_X + ix] * (1 - ax) + mask[iy1 * BF_PROBES_X + ix1] * ax) * ay;
            q->img[(y * BF_W + x) * 2 + 1] = m > 0.55f ? (m > 0.8f ? 255 : (uint8_t)(255.0f * (m - 0.55f) / 0.25f)) : 0;
        }
    a0 = bf_angle(q, d, &lat);
    bf_impact(q, BF_CX, BF_CY, size, a0, lat);
    ReleaseSRWLockExclusive(&s_lk);
}

/* a drip head from the thick lower edge of one of the impacts */
static void bf_try_start(Patch *p)
{
    int k, i, slot = -1;
    Hit *h;
    float x, y, ymax;
    for (i = 0; i < BF_HEADS; i++)
        if (!p->head[i].on) { slot = i; break; }
    if (slot < 0 || p->nhit <= 0)
        return;
    h = &p->hit[(int)(bf_rand() * (float)p->nhit * 0.999f)];
    x = h->x + (bf_rand() - 0.5f) * 1.5f * h->r;
    ymax = h->y + h->r * 1.9f;
    for (y = ymax; y > h->y; y -= 1.0f)                            /* from below, up to the first cell that is thick enough */
        if (bf_get(p, (int)x, (int)y) >= 0.9f)
            break;
    if (y <= h->y)
        return;
    for (k = 0; k < BF_HEADS; k++)
        if (p->head[k].on && fabsf(p->head[k].x - x) < 16.0f && fabsf(p->head[k].y - y) < 30.0f)
            return;                                                /* too close to a running drip */
    p->head[slot].on = 1;
    p->head[slot].x = x; p->head[slot].y = y;
    p->head[slot].V = bf_rr(260.0f, 900.0f) * (p->vscale > 0.0f ? p->vscale : 1.0f);
    p->head[slot].w = bf_rr(3.2f, 5.6f);                           /* trail width in cells (6 - 11 mm) */
    p->head[slot].ph = bf_rr(0.0f, 100.0f);
    p->started++;
}

static void bf_head_step(Patch *p, Head *hd, float dt, float age, int idx)
{
    float Vstop = 40.0f * (1.0f + age / 60.0f), speed, y0 = hd->y, x0 = hd->x, y;
    int j, i;
    speed = 24.0f * hd->V / (hd->V + 150.0f);
    hd->vx = (bf_noise1(hd->y * 0.045f + hd->ph, 3.0f) - 0.5f) * 10.0f;
    for (j = 0; j < BF_HEADS; j++) {                               /* pulled toward a wet trail beside it, merges with a head it touches */
        Head *o = &p->head[j];
        float dx, dy;
        if (j == idx || !o->on)
            continue;
        dx = o->x - hd->x; dy = o->y - hd->y;
        if (dx * dx + dy * dy < (hd->w * 0.9f) * (hd->w * 0.9f)) {
            if (o->V < hd->V) { hd->V += o->V; o->on = 0; if (hd->w < 6.5f) hd->w += 0.4f; }
        } else if (fabsf(dy) < 40.0f && fabsf(dx) < 24.0f)
            hd->vx += dx > 0.0f ? 3.0f : -3.0f;
    }
    hd->x += hd->vx * dt;
    hd->y += speed * dt;
    for (y = y0; y < hd->y; y += 0.5f) {                            /* the trail: a rounded line, fixed width */
        float t = (y - y0) / (hd->y - y0 + 1e-4f), xc = x0 + (hd->x - x0) * t;
        int xi;
        for (xi = (int)(xc - hd->w * 0.5f - 1.0f); xi <= (int)(xc + hd->w * 0.5f + 1.0f); xi++) {
            float s = ((float)xi + 0.5f - xc) / (hd->w * 0.5f);
            if (s > -1.0f && s < 1.0f)
                bf_put(p, xi, (int)y, 1.05f * sqrtf(1.0f - s * s));
        }
    }
    i = (int)hd->x;
    hd->V -= (hd->y - y0) * hd->w * 0.9f;
    if (hd->y > (float)(BF_H - 110))                               /* near the patch's bottom the drip runs dry (each at its own height), not all cut on one straight line */
        hd->V -= (hd->y - y0) * hd->w * 0.9f * 5.0f * (hd->y - (float)(BF_H - 110)) / 110.0f;
    if (hd->V <= Vstop || hd->y >= (float)(BF_H - 6) || !bf_mask(p, i, (int)hd->y + 3)) {
        bf_disc(p, hd->x, hd->y, hd->w * 0.8f, 1.9f);               /* it stops: the bead stays */
        hd->on = 0;
    }
}

/* WALL TEST, game thread, a few times per frame: the patch that waited longest gets a world ray from the eye to one of three points
 * on it (the hit, 30 cm below it, beside it). The caller answers with blood_flow_vis; the patch is shown while any of its three points
 * was seen (the per-pixel depth test in the shader hides the rest). 0 = nothing to test. */
int blood_flow_test_pick(float eye[3], float pos[3], int *idx, unsigned *serial, int *pt)
{
    float rot[9], tr[3], th, tv;
    double bt = 0.0;
    int i, best = -1, k;
    static int rays = -1;
    /* OFF by default since 2026-12-23 (his report: blood spots vanish at some camera angles), for the reason the pools' rays went on 2026-12-18:
     * they stood in for a depth test that was wrong then and is exact now, and they hide the WHOLE stain when three points of it are behind
     * something of the collision world, which has more in it than what is drawn. The shader hides what is really covered, pixel by pixel.
     * RECOMP_FLOW_RAYS=1 brings them back. */
    if (rays < 0) {
        const char *e = getenv("RECOMP_FLOW_RAYS");
        rays = e && e[0] == '1';
    }
    if (!rays)
        return 0;
    if (!blood_puff_cam_get(rot, tr, eye, &th, &tv))
        return 0;
    AcquireSRWLockExclusive(&s_lk);
    for (i = 0; i < BF_MAX; i++) {                                 /* the one that waited longest; one in front of the eye counts as waiting a second more */
        const Patch *p = &s_pt[i];
        double t;
        if (!p->on)
            continue;
        t = p->last_test;
        {
            float z = p->O[0] * rot[2] + p->O[1] * rot[5] + p->O[2] * rot[8] + tr[2];
            float x = p->O[0] * rot[0] + p->O[1] * rot[3] + p->O[2] * rot[6] + tr[0], r = 1.3f * p->k;
            if (z > -r && fabsf(x) < fabsf(z) * th * 1.3f + 1.5f * r)
                t -= 1.0;
        }
        if (best < 0 || t < bt) { bt = t; best = i; }
    }
    if (best >= 0) {
        Patch *p = &s_pt[best];
        int ax;
        k = p->tk++ % 3;
        for (ax = 0; ax < 3; ax++) {
            float v = p->O[ax], s = fminf(p->k, 2.5f);
            if (k == 1) v += p->D[ax] * 0.30f * s;
            if (k == 2) v += (p->T[ax] * 0.15f - p->D[ax] * 0.08f) * s;
            pos[ax] = v + p->N[ax] * 0.04f;
        }
        p->last_test = bf_now();
        *idx = best;
        *serial = p->serial;
        *pt = k;
    }
    ReleaseSRWLockExclusive(&s_lk);
    return best >= 0;
}

void blood_flow_vis(int idx, unsigned serial, int pt, int visible)
{
    AcquireSRWLockExclusive(&s_lk);
    if (idx >= 0 && idx < BF_MAX && s_pt[idx].on && s_pt[idx].serial == serial && pt >= 0 && pt < 3) {
        Patch *p = &s_pt[idx];
        p->vk[pt] = visible ? 1 : 0;
        p->vis_to = (p->vk[0] | p->vk[1] | p->vk[2]) ? 1.0f : 0.0f;
    }
    ReleaseSRWLockExclusive(&s_lk);
}

/* the present thread, once per frame: steps the drip heads and gives back the patches to draw */
int blood_flow_collect(BloodFlowDraw *out, int max, float aspect)
{
    float rot[9], tr[3], eye[3], th, tv;
    int n = 0, i;
    double now = bf_now();
    static double last;
    float dt = (float)(now - last), vkk;
    (void)aspect;
    last = now;
    if (dt > 0.1f || dt < 0.0f)
        dt = 0.1f;
    vkk = 1.0f - expf(-dt * 14.0f);                                  /* the wall test answer eases in over ~80 ms */
    if (!game_blood_flow_get() || !blood_puff_cam_get(rot, tr, eye, &th, &tv))
        return 0;
    AcquireSRWLockExclusive(&s_lk);
    for (i = 0; i < BF_MAX && n < max; i++) {
        Patch *p = &s_pt[i];
        float age, c[4][3], lt[3], ll, ev[3], el;
        int k, ax, ok = 1, anyhead = 0;
        if (!p->on)
            continue;
        age = (float)(now - p->t0);
        bf_wclock(p, now);
        p->vis += (p->vis_to - p->vis) * vkk;
        for (k = 0; k < BF_PLAYS; k++) {
            Play *pl = &p->play[k];
            float f;
            if (!pl->on)
                continue;
            if (s_clip[pl->clip].whole) {
                const Clip *c = &s_clip[pl->clip];
                float el = (float)(now - pl->t0);
                int st = (int)(el / c->tunit);
                if (st > c->maxst) st = c->maxst;
                if (st > pl->ast) {
                    bf_whole_stamp(p, pl, pl->ast + 1, st);
                    pl->ast = st;
                    p->rev++;
                }
                if (c->nd && (el - pl->dt >= 1.0f / 40.0f || el < pl->dt)) {   /* 40 times a second is smooth for a drip (the picture goes to the card each time) */
                    if (bf_drips_draw(p, pl, pl->dt, el))
                        p->rev++;
                    pl->dt = el;
                }
                p->t_active = now;
                p->asleep = 0;
                if (pl->ast >= c->maxst && pl->dt >= c->dend)
                    pl->on = 0;
                continue;
            }
            f = (float)(now - pl->t0) * (float)s_clip[pl->clip].fps;
            if (f > BF_CLIP_SECS * (float)s_clip[pl->clip].fps)
                f = BF_CLIP_SECS * (float)s_clip[pl->clip].fps;       /* only the splat itself: the running drips are the simulated ones */
            bf_play_stamp(p, pl, f);
            p->rev++;
            p->t_active = now;
            p->asleep = 0;
            if (f >= (float)(s_clip[pl->clip].n - 1) || f >= BF_CLIP_SECS * (float)s_clip[pl->clip].fps)
                pl->on = 0;                                   /* the last frame is in the image for good */
        }
        if (!p->asleep) {
            if (now < p->win_end && p->started < 6 && now >= p->next_try) {
                bf_try_start(p);
                p->next_try = now + bf_rr(0.12f, 0.45f);
            }
            for (k = 0; k < BF_RQ; k++) {                          /* the planned drips, in time order, when a head is free */
                Runner *rq = &p->rq[k];
                int hs, j;
                float y;
                if (!rq->on || now < rq->t)
                    continue;
                for (hs = 0; hs < BF_HEADS && p->head[hs].on; hs++) ;
                if (hs >= BF_HEADS)
                    break;
                rq->on = 0;
                for (y = rq->y + 6.0f; y > rq->y - 10.0f; y -= 1.0f)   /* the lowest wet cell of the drop */
                    if (bf_get(p, (int)rq->x, (int)y) >= 0.7f)
                        break;
                if (y <= rq->y - 10.0f)
                    continue;
                for (j = 0; j < BF_HEADS; j++)
                    if (p->head[j].on && fabsf(p->head[j].x - rq->x) < 10.0f && fabsf(p->head[j].y - y) < 24.0f)
                        break;
                if (j < BF_HEADS)
                    continue;
                p->head[hs].on = 1; p->head[hs].x = rq->x; p->head[hs].y = y; p->head[hs].V = rq->V; p->head[hs].w = rq->w;
                p->head[hs].ph = bf_rr(0.0f, 100.0f);
            }
            for (k = 0; k < BF_HEADS; k++)
                if (p->head[k].on) {
                    bf_head_step(p, &p->head[k], dt, age, k);
                    anyhead = 1;
                    p->t_active = now;
                    p->rev++;
                }
            for (k = 0; k < BF_RQ; k++)
                if (p->rq[k].on)
                    anyhead = 1;
            if (!anyhead && now >= p->win_end) {
                int pa = 0;
                for (k = 0; k < BF_PLAYS; k++) pa |= p->play[k].on;
                if (!pa)
                    p->asleep = 1;
            }
        }
        if (p->vis < 0.02f)
            continue;                                             /* behind a wall: its drips go on running, it is just not drawn */
        {
            float x0 = (float)p->bx0, x1 = (float)p->bx1 + 1.0f, y0 = (float)p->by0, y1 = (float)p->by1 + 1.0f;
            int hk;
            for (hk = 0; hk < BF_HEADS; hk++)
                if (p->head[hk].on) {
                    float hw = p->head[hk].w * 2.0f + 4.0f;
                    if (p->head[hk].x - hw < x0) x0 = p->head[hk].x - hw;
                    if (p->head[hk].x + hw > x1) x1 = p->head[hk].x + hw;
                    if (p->head[hk].y - hw < y0) y0 = p->head[hk].y - hw;
                    if (p->head[hk].y + hw > y1) y1 = p->head[hk].y + hw;
                }
            if (!(x1 > x0) || !(y1 > y0))
                continue;                                             /* nothing painted yet */
            x0 -= 10.0f; x1 += 10.0f; y0 -= 10.0f; y1 += 10.0f;
            if (x0 < 0.0f) x0 = 0.0f;
            if (y0 < 0.0f) y0 = 0.0f;
            if (x1 > (float)BF_W) x1 = (float)BF_W;
            if (y1 > (float)BF_H) y1 = (float)BF_H;
            out[n].ur[0] = x0 / (float)BF_W; out[n].ur[1] = x1 / (float)BF_W;
            out[n].ur[2] = y0 / (float)BF_H; out[n].ur[3] = y1 / (float)BF_H;
        }
        for (k = 0; k < 4; k++) {
            float gx = (k & 1) ? out[n].ur[1] * (float)BF_W : out[n].ur[0] * (float)BF_W, gy = (k & 2) ? out[n].ur[3] * (float)BF_H : out[n].ur[2] * (float)BF_H;
            float w[3];
            for (ax = 0; ax < 3; ax++)
                w[ax] = p->O[ax] + (p->T[ax] * (gx - BF_CX) + p->D[ax] * (gy - BF_CY)) * BF_CELL * p->k;
            for (ax = 0; ax < 3; ax++)
                c[k][ax] = w[0] * rot[ax] + w[1] * rot[3 + ax] + w[2] * rot[6 + ax] + tr[ax];
            /* A corner behind the eye is fine (2026-12-18, his report: wall blood vanished at the screen's edge): the shader sends
             * ((sx * 2 - 1) * z, (1 - 2 sy) * z, 0, z), which is x / th, -y / tv, w = z for any sign of z, so the GPU clips the patch
             * at the eye's plane itself. Only a patch wholly behind the eye is left out; z is kept off 0 so the divide stays finite. */
            {
                float z = c[k][2];
                if (z < 0.12f) ok++;
                if (fabsf(z) < 0.01f) z = z < 0.0f ? -0.01f : 0.01f;
                out[n].sx[k] = 0.5f + 0.5f * c[k][0] / (z * th);
                out[n].sy[k] = 0.5f - 0.5f * c[k][1] / (z * tv);
                out[n].cz[k] = z;
            }
        }
        if (ok > 4)
            continue;                                             /* all four corners behind the eye (ok starts at 1) */
        if (ok == 1) {                                            /* wholly beside, above or under the picture: nothing of it would be drawn */
            const float *sx = out[n].sx, *sy = out[n].sy;
            if ((sx[0] < 0.0f && sx[1] < 0.0f && sx[2] < 0.0f && sx[3] < 0.0f) || (sx[0] > 1.0f && sx[1] > 1.0f && sx[2] > 1.0f && sx[3] > 1.0f)
                || (sy[0] < 0.0f && sy[1] < 0.0f && sy[2] < 0.0f && sy[3] < 0.0f) || (sy[0] > 1.0f && sy[1] > 1.0f && sy[2] > 1.0f && sy[3] > 1.0f))
                continue;
        }
        {
            float rel[3];                                         /* seen from the wall's front only */
            rel[0] = eye[0] - p->O[0]; rel[1] = eye[1] - p->O[1]; rel[2] = eye[2] - p->O[2];
            if (rel[0] * p->N[0] + rel[1] * p->N[1] + rel[2] * p->N[2] <= 0.0f)
                continue;
            el = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
            if (!(el > 1e-4f))
                continue;
            ev[0] = (rel[0] * p->T[0] + rel[1] * p->T[1] + rel[2] * p->T[2]) / el;
            ev[1] = (rel[0] * p->D[0] + rel[1] * p->D[1] + rel[2] * p->D[2]) / el;
            ev[2] = (rel[0] * p->N[0] + rel[1] * p->N[1] + rel[2] * p->N[2]) / el;
        }
        {
            float lw[3] = { 0.25f, 0.15f, 0.90f };
            lt[0] = lw[0] * p->T[0] + lw[1] * p->T[1] + lw[2] * p->T[2];
            lt[1] = lw[0] * p->D[0] + lw[1] * p->D[1] + lw[2] * p->D[2];
            lt[2] = lw[0] * p->N[0] + lw[1] * p->N[1] + lw[2] * p->N[2];
            ll = sqrtf(lt[0] * lt[0] + lt[1] * lt[1] + lt[2] * lt[2]);
            lt[0] /= ll; lt[1] /= ll; lt[2] /= ll;
        }
        out[n].img = p->img;
        out[n].slot = i;
        out[n].rev = p->rev;
        out[n].serial = p->serial;
        out[n].box[0] = p->bx0; out[n].box[1] = p->by0; out[n].box[2] = p->bx1; out[n].box[3] = p->by1;
        p->seen = now;
        out[n].age = age;
        out[n].wet = p->wet;
        out[n].wage = (float)(now - p->wbase);
        out[n].dry = blood_flow_dry_secs();
        out[n].k = p->k;
        out[n].seed = p->seed;
        out[n].alpha = p->vis;
        out[n].depth = (c[0][2] + c[1][2] + c[2][2] + c[3][2]) * 0.25f;
        memcpy(out[n].lp, lt, sizeof lt);
        memcpy(out[n].vp, ev, sizeof ev);
        for (k = 0; k < BF_HEADS; k++) {
            const Head *hd = &p->head[k];
            out[n].heads[k][0] = hd->x / (float)BF_W;
            out[n].heads[k][1] = hd->y / (float)BF_H;
            out[n].heads[k][2] = hd->w * 0.8f * BF_CELL;
            out[n].heads[k][3] = hd->on ? 1.9f : 0.0f;
        }
        {                                                         /* the running beads of the recordings' drips take the free places */
            int q, j;
            for (k = 0, q = 0; q < BF_PLAYS; q++) {
                const Play *pl = &p->play[q];
                if (!pl->on || !s_clip[pl->clip].nd)
                    continue;
                for (j = 0; j < s_clip[pl->clip].nd; j++) {
                    DripNow o;
                    while (k < BF_HEADS && out[n].heads[k][3] > 0.0f) k++;
                    if (k >= BF_HEADS)
                        break;
                    if (!bf_drip_at(pl, j, pl->dt, pl->dt + 1e-4f, &o) || o.kind != 2)
                        continue;
                    out[n].heads[k][0] = bf_drip_x(pl, j, &o, o.f1) / (float)BF_W;
                    out[n].heads[k][1] = (o.y0 + o.f1 * o.len) / (float)BF_H;
                    out[n].heads[k][2] = o.w * 2.0f * BF_CELL;
                    out[n].heads[k][3] = bf_mask(p, (int)(out[n].heads[k][0] * BF_W), (int)(out[n].heads[k][1] * BF_H)) ? 1.5f : 0.0f;
                }
            }
        }
        n++;
    }
    ReleaseSRWLockExclusive(&s_lk);
    return n;
}

/* any patch alive (the renderer copies the depth planes only then) */
int blood_flow_any(void)
{
    int i, r = 0;
    AcquireSRWLockExclusive(&s_lk);
    for (i = 0; i < BF_MAX; i++)
        if (s_pt[i].on) { r = 1; break; }
    ReleaseSRWLockExclusive(&s_lk);
    return r;
}
