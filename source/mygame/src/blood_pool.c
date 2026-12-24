/* BLOOD POOLS (2026-12-10, flow simulation 2026-12-16): the blood that runs out of a soldier who dies, then dries.
 *
 * A POOL has no drawn outline: blood is poured at the wound(s) and SIMULATED, so its shape comes from the floor it is on (slope, bumps, steps,
 * walls) and from the floor's own random roughness. No two come out alike.
 *
 * The floor: a 2.4 m x 2.4 m patch round the body, probed with world rays on an 8 cm grid (the game thread casts them, a few per frame:
 * blood_pool_probe_pick / _set), from the body outwards and only as far as the blood is getting. A grid point is floor when the ray finds one
 * within 10 cm of the fitted plane (something higher is re-tried from just above the floor, so a body or a table is not a wall). Between
 * neighbouring points two LEVEL rays (5 cm and 40 cm up) find thin walls: the blood cannot cross them.
 *
 * The flow (present thread, fixed 120 Hz, 2 cm cells): virtual pipes. Each pair of neighbouring cells carries a flux that is pushed by the
 * difference in surface height (floor + blood) plus the plane's slope, and keeps part of its speed (momentum). Blood enters a DRY cell only when
 * it stands higher behind it than that spot's threshold (surface tension; the threshold is noise, different for every pool), and a film of it
 * stays behind where it has passed. Volume is conserved. When nothing moves any more the pool is SETTLED and dries (shader: nv2a_gpu.c).
 *
 * Threads: blood_pool_new / probe_* / failed / clear = game thread; blood_pool_collect (projects the patches) = present thread, which also
 * asks once a frame for the simulation steps of that frame's time; those run on a thread of their own (2026-12-22: they were 12 - 13 % of the
 * render thread, the one that decides the frame rate). s_lk guards the pools, s_plk the finished state of each one (Pub), which is all the
 * present thread reads: a picture is at most a frame older than it was. RECOMP_POOL_THREAD=0 = the steps on the present thread, as before.
 * The picture is 160 x 160 RG8 over the patch: R = blood thickness / 6 mm, G = open floor. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PL_IMG   160                   /* the picture (nv2a_gpu.c's pool textures) */
#define PL_N     120                   /* simulation cells per side */
#define PL_CELL  0.02f                 /* m: the patch is 2.4 m */
#define PL_MAX   112                   /* 2026-12-23, was 48: 100 bodies stay, each may have one. nv2a_gpu.c PL_SLOTS is the same number */
#define PL_PR    31                    /* probe points per side */
#define PL_PSP   0.08f                 /* probe spacing, m (31 x 0.08 covers +-1.2 m) */
#define PL_PC    (PL_PR / 2)
#define PL_INNER 7                     /* rings probed before the flow starts (+-0.56 m) */
#define PL_H0    2.6f                  /* the thickness a flat pool ends at, mm */
#define PL_LIFT  0.012f                /* the quad floats this far above the floor plane */
#define PL_DT    (1.0f / 120.0f)
#define PL_VG    9                     /* the visibility grid: 9 x 9 points over the patch */
#define PL_VGC   ((float)PL_N / 8.0f)  /* cells between two of them */

enum { PT_NONE = 0, PT_FLOOR = 1, PT_BLOCK = 2, PT_OPEN = 3 };

/* the same layout as BloodPoolDraw in nv2a_gpu.c (two copies: change both together) */
typedef struct {
    float sx[5], sy[5], cz[5], u[5], v[5];     /* the patch polygon after the near-plane clip: picture x, y, view depth, patch uv */
    int nv;
    const uint8_t *img;                        /* PL_IMG * PL_IMG * 2 bytes: R thickness / 6 mm, G floor mask */
    int slot;
    unsigned rev;
    float age, seed, dry, wetfade;
    float lp[3], vp[3];                        /* the light and the eye in the patch frame (x = T, y = B, z = N) */
    float eh;                                  /* the eye's height above the patch plane, metres */
    float vis[PL_VG * PL_VG];                  /* the world rays' answer: 1 = the eye sees that point of the patch */
} BloodPoolDraw;

extern int blood_puff_cam_get(float rot[9], float t[3], float eye[3], float *tanh_, float *tanv);
extern int game_blood_pool_get(void);

typedef struct {
    int on, state;                             /* state: 0 probing, 1 spreading, 2 settled (drying) */
    unsigned serial;
    float O[3], N[3], T[3], B[3];
    float gdx, gdy, slope;                     /* downhill direction in the patch frame (unit) and the floor's slope (rise / run) */
    float vol0, vol_left, vol_cap, tau;        /* mm x cells */
    double t_start, t_settle, acc;
    int still;                                 /* steps in a row with (almost) no movement */
    int wsteps, wlast;                         /* the wet cells 2 s ago: a pool that no longer grows is done */
    double cost_us; int cost_n;                /* what its steps cost, for the log */
    float seed;
    int nsrc;                                  /* the wounds: up to 3 small spots the blood comes out of */
    float ssx[3], ssy[3], ssw[3];
    float nox, noy;                            /* this pool's own place in the roughness noise */
    /* probing */
    int cur, stage;                            /* the point being probed (index into the ring order) and its ray */
    uint8_t tst;                               /* its answer so far */
    float tz;
    uint8_t pst[PL_PR * PL_PR];                /* PT_* per point: nothing opens before the point is complete */
    uint8_t ew[PL_PR * PL_PR];                 /* 1: a wall between this point and its inward x neighbour, 2: inward y */
    float pz[PL_PR * PL_PR];                   /* floor height (world z) */
    int nblock, nwall, nsoldier, noedges, checked, edge_note;
    int bx0, by0, bx1, by1;                    /* the cells that hold blood */
    unsigned rev;
    int dirty;
    uint8_t vk[PL_VG * PL_VG];                 /* the last ray answer per grid point (1 seen, 0 hidden) */
    float vc[PL_VG * PL_VG];                   /* what is drawn: eases to vk */
    int vact, vnext;                           /* a visibility pass is running on this pool, the next grid point */
    uint8_t vr[PL_VG * PL_VG];                 /* this pass's ray answers: 1 seen, 0 hidden, 2 not tested */
    double vlast;                              /* when the last pass ended */
    uint8_t mask[PL_N * PL_N];                 /* open floor */
    uint8_t face[PL_N * PL_N];                 /* 1: closed towards +x, 2: closed towards +y */
    uint8_t pin[PL_N * PL_N];                  /* the cell's threshold, x PL_H0 / 128 */
    float terr[PL_N * PL_N];                   /* floor height over the plane, mm of head */
    float h[PL_N * PL_N];                      /* blood depth, mm */
    float qx[PL_N * PL_N], qy[PL_N * PL_N];    /* flux towards +x / +y, mm per step */
} Pool;

/* what the present thread draws of a pool. Its pictures: one it holds (the last one collected), one finished, one being written */
typedef struct {
    int on, state, bx0, by0, bx1, by1, cur, held;
    float O[3], N[3], T[3], B[3], seed;
    double t_start, t_settle;
    unsigned rev;
    float vc[PL_VG * PL_VG];
} Pub;

static Pool s_pl[PL_MAX];
static float s_out[PL_N * PL_N];
static short s_ord[PL_PR * PL_PR];
static int s_nord, s_ninner;
static SRWLOCK s_lk = SRWLOCK_INIT, s_plk = SRWLOCK_INIT;     /* taken in this order */
static Pub s_pub[PL_MAX];
static uint8_t s_img[PL_MAX][3][PL_IMG * PL_IMG * 2];
static unsigned s_img_of[PL_MAX][3];       /* the pool (serial) a picture belongs to: another one's is cleared before it is written */
static volatile LONG s_live;               /* some pool is on: the simulation thread has work */
static volatile LONG s_want;               /* game threads waiting for s_lk: the simulation lets them in between two steps */
static unsigned s_serial;
static float s_fail[4][3];
static int s_fail_n;
static unsigned s_rng = 0x51F15E1u;

static double pl_now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
static float pl_rand(void)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return (float)(s_rng >> 8) * (1.0f / 16777216.0f);
}
static float pl_rr(float lo, float hi) { return lo + (hi - lo) * pl_rand(); }

static float pl_hash(int x, int y, unsigned s)
{
    unsigned h = (unsigned)x * 374761393u + (unsigned)y * 668265263u + s * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFFFF) * (1.0f / 16777216.0f);
}
static float pl_vn(float x, float y, unsigned s)
{
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - (float)ix, fy = y - (float)iy;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    return (pl_hash(ix, iy, s) * (1.0f - fx) + pl_hash(ix + 1, iy, s) * fx) * (1.0f - fy) +
           (pl_hash(ix, iy + 1, s) * (1.0f - fx) + pl_hash(ix + 1, iy + 1, s) * fx) * fy;
}

static float pl_dry_secs(void)
{
    static float v = -1.0f;
    if (v < 0.0f) {
        const char *e = getenv("RECOMP_POOL_DRY");
        v = e && *e ? (float)atof(e) : 35.0f;
        if (v < 2.0f) v = 2.0f;
        if (v > 3000.0f) v = 3000.0f;
    }
    return v;
}
static int pl_env(const char *name)
{
    const char *e = getenv(name);
    return !(e && e[0] == '0');
}
static int pl_open(void)                        /* RECOMP_POOL_OPEN=0: a ray that finds nothing is a wall */
{
    static int v = -1;
    if (v < 0) v = pl_env("RECOMP_POOL_OPEN");
    return v;
}
static int pl_edges(void)                       /* RECOMP_POOL_EDGES=0: no level rays for thin walls */
{
    static int v = -1;
    if (v < 0) v = pl_env("RECOMP_POOL_EDGES");
    return v;
}
static float pl_vol(float R) { return 3.14159265f * R * R / (PL_CELL * PL_CELL) * PL_H0 * 0.92f; }

static void pl_order(void)                      /* the points from the middle outwards: every point's inward neighbours come before it */
{
    int r, m, i, j;
    if (s_nord)
        return;
    for (r = 0; r <= PL_PC; r++) {
        for (m = 0; m <= r; m++)
            for (j = 0; j < PL_PR; j++)
                for (i = 0; i < PL_PR; i++) {
                    int di = abs(i - PL_PC), dj = abs(j - PL_PC);
                    if ((di > dj ? di : dj) == r && (di < dj ? di : dj) == m)
                        s_ord[s_nord++] = (short)(j * PL_PR + i);
                }
        if (r == PL_INNER)
            s_ninner = s_nord;
    }
}

static void pl_lock(void)
{
    InterlockedIncrement(&s_want);
    AcquireSRWLockExclusive(&s_lk);
    InterlockedDecrement(&s_want);
}
/* the pool of a slot is gone (or another one): nothing of it is drawn from now on. s_lk held */
static void pl_unpublish(int i)
{
    AcquireSRWLockExclusive(&s_plk);
    s_pub[i].on = 0;
    ReleaseSRWLockExclusive(&s_plk);
}

void blood_pool_clear(void)
{
    pl_lock();
    memset(s_pl, 0, sizeof s_pl);
    for (int i = 0; i < PL_MAX; i++)
        pl_unpublish(i);
    s_fail_n = 0;
    ReleaseSRWLockExclusive(&s_lk);
}

/* a pool of target radius R at O (the floor under the body). Merges into a pool within 30 cm (same floor): the blood adds up. 1 = ok */
int blood_pool_new(const float O[3], float R)
{
    int i, slot = -1, k;
    double now = pl_now(), old = 1e300;
    Pool *p;
    if (!(R > 0.1f))
        return 0;
    if (R > 0.62f) R = 0.62f;
    pl_lock();
    pl_order();
    for (i = 0; i < PL_MAX; i++) {
        Pool *q = &s_pl[i];
        float dx, dy, dz;
        if (!q->on)
            continue;
        dx = O[0] - q->O[0]; dy = O[1] - q->O[1]; dz = O[2] - q->O[2];
        if (dx * dx + dy * dy < 0.30f * 0.30f && fabsf(dz) < 0.10f) {
            if (q->state >= 1) {
                float add = pl_vol(R) * 0.7f, x = (dx * q->T[0] + dy * q->T[1] + dz * q->T[2]) / PL_CELL + (float)PL_N * 0.5f,
                      y = (dx * q->B[0] + dy * q->B[1] + dz * q->B[2]) / PL_CELL + (float)PL_N * 0.5f;
                if (q->vol0 + add <= q->vol_cap) {
                    q->vol0 += add;
                    q->vol_left += add;
                    q->nsrc = 1; q->ssw[0] = 1.0f;                       /* the new blood comes out at one spot */
                    q->ssx[0] = x < 20.0f ? 20.0f : x > 100.0f ? 100.0f : x;
                    q->ssy[0] = y < 20.0f ? 20.0f : y > 100.0f ? 100.0f : y;
                    if (q->state == 2)
                        memset(q->qx, 0, sizeof q->qx), memset(q->qy, 0, sizeof q->qy);
                    q->state = 1;
                    q->t_start = now;
                    q->still = 0;
                    q->checked = 1;
                    q->dirty = 1;
                }
            } else {
                q->vol0 += pl_vol(R) * 0.7f;
                q->vol_left += pl_vol(R) * 0.7f;
            }
            ReleaseSRWLockExclusive(&s_lk);
            return 1;
        }
    }
    for (i = 0; i < PL_MAX; i++) {
        if (!s_pl[i].on) { slot = i; break; }
    }
    if (slot < 0) {                                                  /* full: the oldest settled pool goes, else the oldest */
        for (i = 0; i < PL_MAX; i++) {
            double t = s_pl[i].state == 2 ? s_pl[i].t_settle - 1e6 : s_pl[i].t_start;
            if (t < old) { old = t; slot = i; }
        }
    }
    p = &s_pl[slot];
    memset(p, 0, sizeof *p);
    pl_unpublish(slot);
    p->on = 1;
    InterlockedExchange(&s_live, 1);
    p->state = 0;
    for (i = 0; i < PL_VG * PL_VG; i++) { p->vk[i] = 1; p->vc[i] = 1.0f; }
    p->vlast = now;
    p->serial = ++s_serial;
    memcpy(p->O, O, sizeof p->O);
    p->N[2] = 1.0f;
    p->vol0 = p->vol_left = pl_vol(R);
    p->vol_cap = pl_vol(0.66f);
    p->tau = pl_rr(2.0f, 3.1f);
    p->t_start = now;
    p->seed = pl_rand() * 40.0f;
    p->nox = pl_rr(0.0f, 500.0f); p->noy = pl_rr(0.0f, 500.0f);
    p->bx0 = p->by0 = PL_N; p->bx1 = p->by1 = -1;
    /* the wounds: one under the middle, sometimes one or two more a hand's width or two away (a body is not a point) */
    p->nsrc = 1 + (pl_rand() < 0.55f ? 1 : 0) + (pl_rand() < 0.25f ? 1 : 0);
    for (k = 0; k < p->nsrc; k++) {
        float a = pl_rr(0.0f, 6.2832f), d = k ? pl_rr(4.0f, 11.0f) : pl_rr(0.0f, 3.0f);
        p->ssx[k] = (float)PL_N * 0.5f + cosf(a) * d;
        p->ssy[k] = (float)PL_N * 0.5f + sinf(a) * d;
        p->ssw[k] = k ? pl_rr(0.25f, 0.6f) : 1.0f;
    }
    k = PL_PC * PL_PR + PL_PC;                                       /* the middle point is the point itself */
    p->pst[k] = PT_FLOOR;
    p->pz[k] = O[2];
    p->cur = 1;                                                      /* (s_ord[0] is the middle) */
    ReleaseSRWLockExclusive(&s_lk);
    return 1;
}

/* the fitted plane's height over world (x, y) */
static float pl_planez(const Pool *p, float x, float y)
{
    return p->O[2] + (-p->N[0] * (x - p->O[0]) - p->N[1] * (y - p->O[1])) / p->N[2];
}
static void pl_point_xy(const Pool *p, int k, float *x, float *y)
{
    *x = p->O[0] + (float)(k % PL_PR - PL_PC) * PL_PSP;
    *y = p->O[1] + (float)(k / PL_PR - PL_PC) * PL_PSP;
}
/* 1: the blood can be at this probe point; *res = its height over the plane */
static int pl_point_open(const Pool *p, int k, float *res)
{
    float x, y;
    *res = 0.0f;
    if (p->pst[k] == PT_OPEN)
        return 1;
    if (p->pst[k] != PT_FLOOR)
        return 0;
    pl_point_xy(p, k, &x, &y);
    *res = p->pz[k] - pl_planez(p, x, y);
    return fabsf(*res) < 0.10f;
}

/* is there a wall between two neighbouring probe points (ix, iy) and (jx, jy)? (only one coordinate differs) */
static int pl_walled(const Pool *p, int ix, int iy, int jx, int jy)
{
    if (p->noedges)
        return 0;
    if (ix != jx) {
        int far_ = abs(ix - PL_PC) > abs(jx - PL_PC) ? ix : jx;
        return p->ew[iy * PL_PR + far_] & 1;
    }
    if (iy != jy) {
        int far_ = abs(iy - PL_PC) > abs(jy - PL_PC) ? iy : jy;
        return p->ew[far_ * PL_PR + ix] & 2;
    }
    return 0;
}

static void pl_cell_probe(const Pool *p, int x, int y, float *fx, float *fy)
{
    float px = ((float)x + 0.5f - (float)PL_N * 0.5f) * PL_CELL, py = ((float)y + 0.5f - (float)PL_N * 0.5f) * PL_CELL;
    *fx = (p->T[0] * px + p->B[0] * py) / PL_PSP + (float)PL_PC;
    *fy = (p->T[1] * px + p->B[1] * py) / PL_PSP + (float)PL_PC;
}

/* (re)derive a block of cells from the probe points: open, height, closed faces */
static void pl_cells(Pool *p, int x0, int y0, int x1, int y1)
{
    int x, y;
    if (x0 < 1) x0 = 1;
    if (y0 < 1) y0 = 1;
    if (x1 > PL_N - 2) x1 = PL_N - 2;
    if (y1 > PL_N - 2) y1 = PL_N - 2;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            int i = y * PL_N + x, ix, iy, c, a, b, d;
            float fx, fy, ax, ay, o = 0.0f, t = 0.0f, tw = 0.0f;
            uint8_t fc = 0;
            pl_cell_probe(p, x, y, &fx, &fy);
            if (!(fx >= 0.0f && fy >= 0.0f && fx < (float)(PL_PR - 1) && fy < (float)(PL_PR - 1))) {
                p->mask[i] = 0;
                continue;
            }
            ix = (int)fx; iy = (int)fy; ax = fx - (float)ix; ay = fy - (float)iy;
            for (c = 0; c < 4; c++) {
                float w = ((c & 1) ? ax : 1.0f - ax) * ((c & 2) ? ay : 1.0f - ay), res;
                if (pl_point_open(p, (iy + (c >> 1)) * PL_PR + ix + (c & 1), &res)) { o += w; t += res * w; tw += w; }
            }
            p->mask[i] = o > 0.45f;
            if (tw > 1e-4f) t /= tw;
            /* the collision mesh's own noise (+-1.5 cm) is not terrain: it must not split a puddle into dips */
            t = t > 0.015f ? t - 0.015f : t < -0.015f ? t + 0.015f : 0.0f;
            p->terr[i] = t * 500.0f;                                 /* metres -> mm, at half weight */
            a = (int)(fx + 0.5f); b = (int)(fy + 0.5f);
            pl_cell_probe(p, x + 1, y, &fx, &fy);
            d = (int)(fx + 0.5f); c = (int)(fy + 0.5f);
            if (d >= 0 && c >= 0 && d < PL_PR && c < PL_PR && ((d != a && pl_walled(p, a, b, d, b)) || (c != b && pl_walled(p, d, b, d, c)))) fc |= 1;
            pl_cell_probe(p, x, y + 1, &fx, &fy);
            d = (int)(fx + 0.5f); c = (int)(fy + 0.5f);
            if (d >= 0 && c >= 0 && d < PL_PR && c < PL_PR && ((c != b && pl_walled(p, a, b, a, c)) || (d != a && pl_walled(p, a, c, d, c)))) fc |= 2;
            p->face[i] = fc;
        }
    p->dirty = 1;
}

/* the cells round one probe point changed */
static void pl_point_cells(Pool *p, int k)
{
    float wx = (float)(k % PL_PR - PL_PC) * PL_PSP, wy = (float)(k / PL_PR - PL_PC) * PL_PSP;
    int cx = (int)((wx * p->T[0] + wy * p->T[1]) / PL_CELL + (float)PL_N * 0.5f), cy = (int)((wx * p->B[0] + wy * p->B[1]) / PL_CELL + (float)PL_N * 0.5f);
    pl_cells(p, cx - 6, cy - 6, cx + 6, cy + 6);
}

static void pl_fail(Pool *p, const char *why)
{
    fprintf(stderr, "[POOL] pool at %.2f %.2f %.2f dropped: %s\n", (double)p->O[0], (double)p->O[1], (double)p->O[2], why);
    if (s_fail_n < 4) {
        memcpy(s_fail[s_fail_n], p->O, sizeof p->O);
        s_fail_n++;
    }
    p->on = 0;
}

/* the inner probes are in: fit the floor plane, build the frame and the roughness, start the flow (the outer points keep arriving) */
static void pl_finish(Pool *p)
{
    int i, it, n = 0, x, y, nm = 0;
    double a = 0.0, b = 0.0, c = 0.0, res_lim = 1e9;
    float len, D[3], nz;
    for (i = 0; i < s_ninner; i++)
        nm += p->pst[s_ord[i]] == PT_OPEN;
    for (it = 0; it < 3; it++) {
        double S[3][4], Sx = 0, Sy = 0, Sz = 0, Sxx = 0, Sxy = 0, Syy = 0, Sxz = 0, Syz = 0;
        n = 0;
        for (i = 0; i < s_ninner; i++) {
            int k = s_ord[i];
            double dx, dy, dz, r;
            float x1, y1;
            if (p->pst[k] != PT_FLOOR)
                continue;
            pl_point_xy(p, k, &x1, &y1);
            dx = x1 - p->O[0]; dy = y1 - p->O[1]; dz = p->pz[k] - p->O[2];
            if (fabs(dz) > 0.35)
                continue;
            if (it > 0) {
                r = dz - (a + b * dx + c * dy);
                if (fabs(r) > res_lim)
                    continue;
            }
            n++; Sx += dx; Sy += dy; Sz += dz; Sxx += dx * dx; Sxy += dx * dy; Syy += dy * dy; Sxz += dx * dz; Syz += dy * dz;
        }
        if (n < 8) {
            if (pl_open() && nm >= 40 && n >= 3) {                    /* the rays found little floor but mostly nothing: holes in the collision, not walls: a flat floor at the pool's height */
                a = b = c = 0.0;
                fprintf(stderr, "[POOL] pool at %.2f %.2f %.2f: only %d floor probes, %d found nothing: flat open floor\n", (double)p->O[0], (double)p->O[1], (double)p->O[2], n, nm);
                break;
            }
            pl_fail(p, "too few floor probes");
            return;
        }
        S[0][0] = n;  S[0][1] = Sx;  S[0][2] = Sy;  S[0][3] = Sz;
        S[1][0] = Sx; S[1][1] = Sxx; S[1][2] = Sxy; S[1][3] = Sxz;
        S[2][0] = Sy; S[2][1] = Sxy; S[2][2] = Syy; S[2][3] = Syz;
        {                                                            /* Gauss, 3 x 3 */
            int r, cc, k;
            for (r = 0; r < 3; r++) {
                int piv = r;
                double v;
                for (cc = r + 1; cc < 3; cc++)
                    if (fabs(S[cc][r]) > fabs(S[piv][r])) piv = cc;
                if (fabs(S[piv][r]) < 1e-9) { pl_fail(p, "degenerate plane fit"); return; }
                if (piv != r)
                    for (k = 0; k < 4; k++) { double t = S[r][k]; S[r][k] = S[piv][k]; S[piv][k] = t; }
                for (cc = r + 1; cc < 3; cc++) {
                    v = S[cc][r] / S[r][r];
                    for (k = r; k < 4; k++) S[cc][k] -= v * S[r][k];
                }
            }
            c = S[2][3] / S[2][2];
            b = (S[1][3] - S[1][2] * c) / S[1][1];
            a = (S[0][3] - S[0][1] * b - S[0][2] * c) / S[0][0];
        }
        res_lim = it == 0 ? 0.06 : 0.03;
    }
    len = sqrtf((float)(b * b + c * c) + 1.0f);
    p->N[0] = (float)(-b) / len; p->N[1] = (float)(-c) / len; p->N[2] = 1.0f / len;
    if (p->N[2] < 0.80f) {
        pl_fail(p, "the floor is too steep");
        return;
    }
    p->O[2] += (float)a;
    {   /* the frame: T = world X on the plane, B = N x T */
        float tl;
        p->T[0] = 1.0f - p->N[0] * p->N[0]; p->T[1] = -p->N[0] * p->N[1]; p->T[2] = -p->N[0] * p->N[2];
        tl = sqrtf(p->T[0] * p->T[0] + p->T[1] * p->T[1] + p->T[2] * p->T[2]);
        p->T[0] /= tl; p->T[1] /= tl; p->T[2] /= tl;
        p->B[0] = p->N[1] * p->T[2] - p->N[2] * p->T[1];
        p->B[1] = p->N[2] * p->T[0] - p->N[0] * p->T[2];
        p->B[2] = p->N[0] * p->T[1] - p->N[1] * p->T[0];
    }
    nz = p->N[2];
    D[0] = p->N[0] * nz; D[1] = p->N[1] * nz; D[2] = nz * nz - 1.0f;
    len = sqrtf(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
    p->slope = len / nz;
    if (p->slope < 0.012f)
        p->slope = 0.0f;                                             /* the fit's own noise is not a slope */
    if (len > 1e-5f) {
        p->gdx = (D[0] * p->T[0] + D[1] * p->T[1] + D[2] * p->T[2]) / len;
        p->gdy = (D[0] * p->B[0] + D[1] * p->B[1] + D[2] * p->B[2]) / len;
    }
    /* THE FLOOR'S ROUGHNESS: how deep the blood must stand before it wets a spot. Noise at three sizes (22, 8 and 3 cm), this pool's own */
    for (y = 0; y < PL_N; y++)
        for (x = 0; x < PL_N; x++) {
            float fx = (float)x + p->nox, fy = (float)y + p->noy, nn, pv;
            nn = 0.62f * pl_vn(fx * 0.09f, fy * 0.09f, 7) + 0.29f * pl_vn(fx * 0.23f, fy * 0.23f, 11) + 0.09f * pl_vn(fx * 0.66f, fy * 0.66f, 13);
            pv = 128.0f * (1.0f + 2.6f * (nn - 0.5f));
            pv = pv < 40.0f ? 40.0f : pv > 250.0f ? 250.0f : pv;
            {   /* THE PATCH'S MARGIN: the last 24 cm take ever more blood to wet, so a long run ends in a rounded tip, never on a straight cut */
                int e = x < y ? x : y, f = PL_N - 1 - (x > y ? x : y);
                if (f < e) e = f;
                e += (int)((pl_vn(fx * 0.13f, fy * 0.13f, 17) - 0.5f) * 14.0f);       /* uneven, or the margin itself draws a line */
                if (e < 14) {
                    float m = (float)(14 - e) / 14.0f;
                    pv *= 1.0f + 5.0f * m;
                }
            }
            p->pin[y * PL_N + x] = (uint8_t)(pv > 255.0f ? 255.0f : pv);
        }
    pl_cells(p, 0, 0, PL_N - 1, PL_N - 1);
    p->bx0 = p->bx1 = p->by0 = p->by1 = PL_N / 2;
    for (i = 0; i < p->nsrc; i++) {
        if ((int)p->ssx[i] - 5 < p->bx0) p->bx0 = (int)p->ssx[i] - 5;
        if ((int)p->ssx[i] + 5 > p->bx1) p->bx1 = (int)p->ssx[i] + 5;
        if ((int)p->ssy[i] - 5 < p->by0) p->by0 = (int)p->ssy[i] - 5;
        if ((int)p->ssy[i] + 5 > p->by1) p->by1 = (int)p->ssy[i] + 5;
    }
    p->state = 1;
    p->t_start = pl_now();
    p->still = 0;
    fprintf(stderr, "[POOL] pool at %.2f %.2f %.2f flows: plane from %d floor points (%d found nothing), %d blocked, %d walls between points, %d rays met a soldier, wounds %d, slope %.3f, volume %.0f\n",
            (double)p->O[0], (double)p->O[1], (double)p->O[2], n, nm, p->nblock, p->nwall, p->nsoldier, p->nsrc, (double)p->slope, (double)p->vol0);
}

/* how far from the middle (in probe rings) the probes are wanted: the inner block first, then just ahead of the blood */
static int pl_ring_wanted(const Pool *p)
{
    int r, m;
    if (p->state == 0)
        return PL_INNER;
    m = abs(p->bx0 - PL_N / 2);
    if (abs(p->bx1 - PL_N / 2) > m) m = abs(p->bx1 - PL_N / 2);
    if (abs(p->by0 - PL_N / 2) > m) m = abs(p->by0 - PL_N / 2);
    if (abs(p->by1 - PL_N / 2) > m) m = abs(p->by1 - PL_N / 2);
    r = (int)(((float)m * PL_CELL + 0.32f) / PL_PSP) + 1;
    return r > PL_PC ? PL_PC : r < PL_INNER ? PL_INNER : r;
}

/* the current point is complete: publish it */
static void pl_commit(Pool *p, int k)
{
    p->pst[k] = p->tst;
    p->pz[k] = p->tz;
    if (p->tst == PT_BLOCK)
        p->nblock++;
    p->cur++;
    p->stage = 0;
    p->tst = PT_NONE;
    if (p->state == 0) {
        if (p->cur >= s_ninner)
            pl_finish(p);
    } else
        pl_point_cells(p, k);
}

/* the inward neighbour of point k along x (ax 0) or y (ax 1); -1 = it has none */
static int pl_inward(int k, int ax)
{
    int i = k % PL_PR, j = k / PL_PR;
    if (!ax)
        return i == PL_PC ? -1 : k + (i < PL_PC ? 1 : -1);
    return j == PL_PC ? -1 : k + (j < PL_PC ? PL_PR : -PL_PR);
}

/* PROBES, game thread, a few per frame: the next ray of the first pool that wants one (a = start, b = end). The answer: blood_pool_probe_set */
int blood_pool_probe_pick(float a[3], float b[3], int *idx, unsigned *serial, int *kk)
{
    int i, found = 0, pass;
    pl_lock();
    for (pass = 0; pass < 2 && !found; pass++)                        /* pools still waiting to start first */
        for (i = 0; i < PL_MAX && !found; i++) {
            Pool *p = &s_pl[i];
            while (!found && p->on && p->state == pass && p->cur < s_nord) {
                int k = s_ord[p->cur], di = abs(k % PL_PR - PL_PC), dj = abs(k / PL_PR - PL_PC);
                float x, y, ref, z0;
                if ((di > dj ? di : dj) > pl_ring_wanted(p))
                    break;
                pl_point_xy(p, k, &x, &y);
                ref = p->state ? pl_planez(p, x, y) : p->O[2];
                if (p->stage <= 1) {                                  /* 0: down from above; 1: again from just above the floor */
                    a[0] = b[0] = x; a[1] = b[1] = y;
                    a[2] = p->stage ? ref + 0.09f : p->O[2] + 0.45f;
                    b[2] = (p->stage ? ref : p->O[2]) - 0.60f;
                } else {                                              /* 2, 3: level rays from the inward neighbour (x), 4, 5: (y) */
                    int ax = (p->stage - 2) >> 1, hi = (p->stage - 2) & 1, nb = pl_inward(k, ax);
                    float nbx, nby;
                    if (!pl_edges() || p->tst == PT_BLOCK || nb < 0 || (p->pst[nb] != PT_FLOOR && p->pst[nb] != PT_OPEN)
                        || fabsf(p->pz[nb] - p->tz) > 0.15f || (di <= 2 && dj <= 2)
                        || (hi && !(p->ew[k] & (1 << ax)))) {        /* the high ray only confirms a hit of the low one */
                        if (++p->stage >= 6)
                            pl_commit(p, k);
                        continue;
                    }
                    pl_point_xy(p, nb, &nbx, &nby);
                    z0 = hi ? 0.40f : 0.05f;
                    a[0] = nbx; a[1] = nby; a[2] = p->pz[nb] + z0;
                    b[0] = x; b[1] = y; b[2] = p->tz + z0;
                }
                *idx = i;
                *serial = p->serial;
                *kk = k * 8 + p->stage;
                found = 1;
            }
        }
    ReleaseSRWLockExclusive(&s_lk);
    return found;
}

/* hit: 0 nothing, 1 a floor (q), 2 something else in the way, 3 a soldier (q) */
void blood_pool_probe_set(int idx, unsigned serial, int kk, int hit, const float q[3])
{
    pl_lock();
    if (idx >= 0 && idx < PL_MAX && s_pl[idx].on && s_pl[idx].serial == serial && s_pl[idx].cur < s_nord) {
        Pool *p = &s_pl[idx];
        int k = kk / 8, stage = kk % 8;
        if (k == s_ord[p->cur] && stage == p->stage) {
            float x, y, ref;
            int di = abs(k % PL_PR - PL_PC), dj = abs(k / PL_PR - PL_PC), under = (di * di + dj * dj) * PL_PSP * PL_PSP < 0.45f * 0.45f;
            pl_point_xy(p, k, &x, &y);
            ref = p->state ? pl_planez(p, x, y) : p->O[2];
            if (hit == 3)
                p->nsoldier++;
            if (stage <= 1) {
                int floor_ok = hit == 1 && q[2] - ref < 0.11f;
                if (floor_ok) {
                    p->tst = PT_FLOOR; p->tz = q[2];
                    p->stage = 2;
                } else if (hit == 3 || (hit == 0 && pl_open())) {     /* a soldier, or nothing there at all: open floor at the plane's height */
                    p->tst = PT_OPEN; p->tz = ref;
                    p->stage = 2;
                } else if (stage == 0) {
                    p->stage = 1;                                     /* something above the floor (a body, a table, a crate): look under it */
                } else if (under) {                                   /* right under the body there is floor */
                    p->tst = PT_OPEN; p->tz = ref;
                    p->stage = 2;
                } else {
                    p->tst = PT_BLOCK; p->tz = ref;
                    pl_commit(p, k);
                }
            } else {
                int ax = (stage - 2) >> 1, hi = (stage - 2) & 1, wall = hit == 1 || hit == 2;
                if (!hi) {
                    if (wall) p->ew[k] |= (uint8_t)(1 << ax);         /* provisional: the high ray decides */
                } else if (!wall)
                    p->ew[k] &= (uint8_t)~(1 << ax);                  /* low and flat (a body, a kerb): not a wall */
                else
                    p->nwall++;
                if (++p->stage >= 6)
                    pl_commit(p, k);
            }
        }
    }
    ReleaseSRWLockExclusive(&s_lk);
}

/* a pool that could not be made (a steep or broken floor): the place for the old decal pool instead. 1 = o filled */
int blood_pool_failed(float o[3])
{
    int r = 0;
    pl_lock();
    if (s_fail_n > 0) {
        s_fail_n--;
        memcpy(o, s_fail[s_fail_n], 3 * sizeof(float));
        r = 1;
    }
    ReleaseSRWLockExclusive(&s_lk);
    return r;
}

/* VISIBILITY RAYS, game thread, a few a frame. The shader's per-pixel depth test cannot see everything the game draws (thin walls and props that
 * are not in the world's depth), so the game also asks the world: a ray from the eye to a point of the patch (a 9 x 9 grid, only where the pool
 * is wet). Points that are hidden fade the pool out there. One pool is walked through at a time, the one that waited longest.
 * pick: 1 = ray from eye to pos (the caller answers with blood_pool_vis_set), 0 = nothing to test. */
int blood_pool_vis_pick(float eye[3], float pos[3], int *idx, unsigned *serial, int *k)
{
    float rot[9], tr[3], th, tv;
    int i, best = -1, found = 0, guard;
    double now = pl_now();
    static int rays = -1;
    /* OFF by default (2026-12-18, his 2 screenshots: a pool vanished now and then while the camera moved). The rays were added while the
     * shaders decoded the world's depth at twice its distance, so pools showed through far walls; the depth test is exact now (wd_ab in
     * nv2a_gpu.c), and the rays hid whole pools in plain view (log: "0 of 44 rays reach it" at 16 - 40 m: the world's collision has more
     * in it than what is drawn). RECOMP_POOL_RAYS=1 brings them back. */
    if (rays < 0) {
        const char *e = getenv("RECOMP_POOL_RAYS");
        rays = e && e[0] == '1';
    }
    if (!rays)
        return 0;
    if (!blood_puff_cam_get(rot, tr, eye, &th, &tv))
        return 0;
    pl_lock();
    for (i = 0; i < PL_MAX; i++)
        if (s_pl[i].on && s_pl[i].state >= 1 && s_pl[i].vact) { best = i; break; }
    if (best < 0) {
        double oldest = 1e300;
        for (i = 0; i < PL_MAX; i++) {
            Pool *p = &s_pl[i];
            float dx, dy, dz;
            if (!p->on || p->state < 1 || p->bx1 < p->bx0)
                continue;
            dx = eye[0] - p->O[0]; dy = eye[1] - p->O[1]; dz = eye[2] - p->O[2];
            if (dx * dx + dy * dy + dz * dz > 60.0f * 60.0f)
                continue;
            if (p->vlast < oldest) { oldest = p->vlast; best = i; }
        }
        if (best >= 0) { s_pl[best].vact = 1; s_pl[best].vnext = 0; memset(s_pl[best].vr, 2, sizeof s_pl[best].vr); }
    }
    if (best >= 0) {
        Pool *p = &s_pl[best];
        for (guard = 0; guard < PL_VG * PL_VG && p->vnext < PL_VG * PL_VG && !found; guard++) {
            int g = p->vnext++, gx = g % PL_VG, gy = g / PL_VG, ax;
            float cx = (float)gx * PL_VGC, cy = (float)gy * PL_VGC, px = (cx - (float)PL_N * 0.5f) * PL_CELL, py = (cy - (float)PL_N * 0.5f) * PL_CELL;
            float m = PL_VGC * 1.25f;
            if (cx < (float)p->bx0 - m || cx > (float)p->bx1 + m || cy < (float)p->by0 - m || cy > (float)p->by1 + m || px * px + py * py < 0.40f * 0.40f) {
                continue;                                            /* no blood there (yet), or the body's own place: not tested */
            }
            for (ax = 0; ax < 3; ax++)
                pos[ax] = p->O[ax] + p->T[ax] * px + p->B[ax] * py + p->N[ax] * 0.22f;   /* well above the floor: a bump of the floor itself must not hide the pool */
            *idx = best; *serial = p->serial; *k = g;
            found = 1;
        }
        if (p->vnext >= PL_VG * PL_VG && !found) {          /* (one call after the last pick: its answer is in) */
            static double lastlog;
            int tested = 0, seen = 0, g2;
            p->vact = 0;
            p->vlast = now;
            for (g2 = 0; g2 < PL_VG * PL_VG; g2++)
                if (p->vr[g2] != 2) {
                    tested++;
                    seen += p->vr[g2];
                }
            /* ALL OR NOTHING: what is in front of a part of the pool is the depth test's job (the pools are drawn before the soldiers, against
             * the world's depth). Hiding single grid points cut straight edges into pools, as if an invisible barrier stopped the blood. */
            for (g2 = 0; g2 < PL_VG * PL_VG; g2++)
                p->vk[g2] = (!tested || seen) ? 1 : 0;
            if (tested && !seen && now - lastlog > 3.0) {
                float dx = eye[0] - p->O[0], dy = eye[1] - p->O[1], dz = eye[2] - p->O[2];
                lastlog = now;
                fprintf(stderr, "[POOL] visibility: pool %d hidden (0 of %d rays reach it) at %.2f %.2f %.2f, the eye %.1f m away and %.1f m above it\n", best, tested,
                        (double)p->O[0], (double)p->O[1], (double)p->O[2], (double)sqrtf(dx * dx + dy * dy + dz * dz), (double)dz);
            }
        }
    }
    ReleaseSRWLockExclusive(&s_lk);
    return found;
}

void blood_pool_vis_set(int idx, unsigned serial, int k, int visible)
{
    pl_lock();
    if (idx >= 0 && idx < PL_MAX && s_pl[idx].on && s_pl[idx].serial == serial && k >= 0 && k < PL_VG * PL_VG)
        s_pl[idx].vr[k] = visible ? 1 : 0;
    ReleaseSRWLockExclusive(&s_lk);
}

/* ---- the flow ---- */

/* SURFACE TENSION'S ROUNDING: how much of the 7 cm round a dry cell is already wet says whether it is the tip of a finger (hard to enter),
 * a straight edge (as the noise says) or a notch (easy). A round window, so the front bulges in lobes instead of thin spikes or flat facets. */
static float pl_curve(const float *h, int d)
{
    int x = d % PL_N, y = d / PL_N, dx, dy, wet = 0, all = 0;
    float f;
    if (x < 4 || y < 4 || x > PL_N - 5 || y > PL_N - 5)
        return 1.0f;
    for (dy = -3; dy <= 3; dy++)
        for (dx = -3; dx <= 3; dx++)
            if (dx * dx + dy * dy <= 11) {
                all++;
                wet += h[d + dy * PL_N + dx] >= 0.15f;
            }
    f = 1.0f + (0.40f - (float)wet / (float)all) * 2.2f;
    return f < 0.35f ? 0.35f : f > 2.5f ? 2.5f : f;
}

/* one step; returns the blood that moved (mm x cells). t = seconds since the pool started (the heartbeat) */
static float pl_step(Pool *p, float t)
{
    float *h = p->h, *qx = p->qx, *qy = p->qy, moved = 0.0f, gx, gy;
    int x, y, x0, x1, y0, y1, j;
    if (p->vol_left > 0.5f) {                                         /* the wounds feed it: fast at first, pulsing with the heart */
        float pulse = 1.0f + 0.35f * sinf(6.2832f * 1.25f * t), dep = p->vol_left * (1.0f - expf(-PL_DT / p->tau)) * pulse, ws[3], vsum = 0.0f;
        if (t > 12.0f || dep > p->vol_left)
            dep = p->vol_left;
        for (j = 0; j < p->nsrc; j++) {
            int sx = (int)p->ssx[j], sy = (int)p->ssy[j];
            ws[j] = 0.0f;
            for (y = sy - 3; y <= sy + 3; y++)
                for (x = sx - 3; x <= sx + 3; x++) {
                    float dx = (float)x + 0.5f - p->ssx[j], dy = (float)y + 0.5f - p->ssy[j];
                    if (p->mask[y * PL_N + x])
                        ws[j] += expf(-(dx * dx + dy * dy) / (2.0f * 1.4f * 1.4f));
                }
            if (ws[j] > 1e-4f)
                vsum += p->ssw[j];
        }
        if (vsum > 1e-4f) {
            for (j = 0; j < p->nsrc; j++) {
                int sx = (int)p->ssx[j], sy = (int)p->ssy[j];
                float share = dep * p->ssw[j] / vsum;
                if (ws[j] <= 1e-4f)
                    continue;
                for (y = sy - 3; y <= sy + 3; y++)
                    for (x = sx - 3; x <= sx + 3; x++) {
                        float dx = (float)x + 0.5f - p->ssx[j], dy = (float)y + 0.5f - p->ssy[j];
                        if (p->mask[y * PL_N + x])
                            h[y * PL_N + x] += share * expf(-(dx * dx + dy * dy) / (2.0f * 1.4f * 1.4f)) / ws[j];
                    }
            }
            p->vol_left -= dep;
        } else
            p->vol_left = 0.0f;                                       /* the wounds' cells are closed: nothing flows */
    }
    x0 = p->bx0 - 1; x1 = p->bx1 + 1; y0 = p->by0 - 1; y1 = p->by1 + 1;
    if (x0 < 1) x0 = 1;
    if (y0 < 1) y0 = 1;
    if (x1 > PL_N - 2) x1 = PL_N - 2;
    if (y1 > PL_N - 2) y1 = PL_N - 2;
    {   /* the plane's own fall across one cell, mm, at half weight like the bumps. No more than 2.2 %: a steeper run would leave the patch and end on its edge */
        float sl = p->slope > 0.022f ? 0.022f : p->slope;
        gx = sl * p->gdx * PL_CELL * 500.0f;
        gy = sl * p->gdy * PL_CELL * 500.0f;
    }
    for (y = y0 - 1; y <= y1 + 1; y++)
        memset(s_out + y * PL_N + x0 - 1, 0, sizeof(float) * (size_t)(x1 - x0 + 3));
    /* 1. the flux of every pipe (to +x and to +y) from the head difference, and what each cell is asked to give */
    for (y = y0 - 1; y <= y1; y++)
        for (x = x0 - 1; x <= x1; x++) {
            int i = y * PL_N + x, a;
            for (a = 0; a < 2; a++) {
                float *q = a ? &qy[i] : &qx[i], dh, v, hu;
                int n = i + (a ? PL_N : 1), u, d;
                if (!p->mask[i] || !p->mask[n] || (p->face[i] & (a ? 2 : 1)) || (h[i] <= 0.0f && h[n] <= 0.0f)) {
                    *q = 0.0f;
                    continue;
                }
                dh = h[i] - h[n] + p->terr[i] - p->terr[n] + (a ? gy : gx);
                hu = (dh >= 0.0f ? h[i] : h[n]) * (1.0f / PL_H0);      /* a thin film creeps, a deep edge runs */
                v = *q * 0.86f + 0.030f * (hu > 1.0f ? 1.0f : hu) * dh;
                u = v >= 0.0f ? i : n; d = v >= 0.0f ? n : i;
                if (h[d] < 0.15f && h[u] < PL_H0 * (float)p->pin[d] * (1.0f / 128.0f) * pl_curve(h, d))
                    v = 0.0f;                                         /* surface tension holds the front */
                *q = v;
                s_out[u] += fabsf(v);
            }
        }
    /* 2. no cell gives more than it holds above the film it leaves behind; 3. move the blood */
    for (y = y0 - 1; y <= y1 + 1; y++)
        for (x = x0 - 1; x <= x1 + 1; x++) {
            int i = y * PL_N + x;
            if (s_out[i] > 0.0f) {
                float avail = h[i] - 0.70f * PL_H0 * (float)p->pin[i] * (1.0f / 128.0f);   /* the film it leaves: a run on a slope uses itself up */
                avail = avail > 0.0f ? avail * 0.9f : 0.0f;
                s_out[i] = s_out[i] > avail ? avail / s_out[i] : 1.0f;
            }
        }
    for (y = y0 - 1; y <= y1; y++)
        for (x = x0 - 1; x <= x1; x++) {
            int i = y * PL_N + x, a;
            for (a = 0; a < 2; a++) {
                float *q = a ? &qy[i] : &qx[i], f;
                int n = i + (a ? PL_N : 1);
                if (*q == 0.0f)
                    continue;
                f = *q * s_out[*q > 0.0f ? i : n];
                *q = f;
                h[i] -= f;
                h[n] += f;
                moved += fabsf(f);
            }
        }
    {   /* the wet box grows when blood has reached its border */
        int ex = 0;
        for (x = p->bx0; x <= p->bx1 && !ex; x++)
            if ((p->by0 > 1 && h[p->by0 * PL_N + x] > 0.05f) || (p->by1 < PL_N - 2 && h[p->by1 * PL_N + x] > 0.05f)) ex = 1;
        for (y = p->by0; y <= p->by1 && !ex; y++)
            if ((p->bx0 > 1 && h[y * PL_N + p->bx0] > 0.05f) || (p->bx1 < PL_N - 2 && h[y * PL_N + p->bx1] > 0.05f)) ex = 1;
        if (ex) {
            if (p->bx0 > 2) p->bx0--;
            if (p->by0 > 2) p->by0--;
            if (p->bx1 < PL_N - 3) p->bx1++;
            if (p->by1 < PL_N - 3) p->by1++;
            if (!p->edge_note && (p->bx0 <= 2 || p->by0 <= 2 || p->bx1 >= PL_N - 3 || p->by1 >= PL_N - 3)) {
                p->edge_note = 1;
                fprintf(stderr, "[POOL] a pool reached the edge of its 2.4 m patch\n");
            }
        }
    }
    return moved;
}

/* the picture from the cells (bilinear): only the texels round the wet box */
static void pl_image(Pool *p, uint8_t *img)
{
    const float k = (float)PL_N / (float)PL_IMG;
    int X, Y, X0 = (int)((float)(p->bx0 - 4) / k), X1 = (int)((float)(p->bx1 + 5) / k), Y0 = (int)((float)(p->by0 - 4) / k), Y1 = (int)((float)(p->by1 + 5) / k);
    if (X0 < 0) X0 = 0;
    if (Y0 < 0) Y0 = 0;
    if (X1 > PL_IMG - 1) X1 = PL_IMG - 1;
    if (Y1 > PL_IMG - 1) Y1 = PL_IMG - 1;
    for (Y = Y0; Y <= Y1; Y++) {
        float fy = ((float)Y + 0.5f) * k - 0.5f, ay;
        int y = (int)floorf(fy);
        y = y < 0 ? 0 : y > PL_N - 2 ? PL_N - 2 : y;
        ay = fy - (float)y;
        ay = ay < 0.0f ? 0.0f : ay > 1.0f ? 1.0f : ay;
        for (X = X0; X <= X1; X++) {
            float fx = ((float)X + 0.5f) * k - 0.5f, ax, v, m, w0, w1, w2, w3;
            int x = (int)floorf(fx), i;
            x = x < 0 ? 0 : x > PL_N - 2 ? PL_N - 2 : x;
            ax = fx - (float)x;
            ax = ax < 0.0f ? 0.0f : ax > 1.0f ? 1.0f : ax;
            i = y * PL_N + x;
            w0 = (1.0f - ax) * (1.0f - ay); w1 = ax * (1.0f - ay); w2 = (1.0f - ax) * ay; w3 = ax * ay;
            v = (p->h[i] * w0 + p->h[i + 1] * w1 + p->h[i + PL_N] * w2 + p->h[i + PL_N + 1] * w3) * (255.0f / 6.0f);
            m = (p->mask[i] * w0 + p->mask[i + 1] * w1 + p->mask[i + PL_N] * w2 + p->mask[i + PL_N + 1] * w3) * 255.0f;
            img[(Y * PL_IMG + X) * 2] = (uint8_t)(v >= 255.0f ? 255 : v <= 0.0f ? 0 : v);
            img[(Y * PL_IMG + X) * 2 + 1] = (uint8_t)(m >= 255.0f ? 255 : m);
        }
    }
    p->rev++;
}

int blood_pool_any(void)
{
    const volatile Pool *p = s_pl;                  /* no lock (the simulation may hold it for a while): two ints of a slot, a frame late at worst */
    int i;
    for (i = 0; i < PL_MAX; i++)
        if (p[i].on && p[i].state >= 1)
            return 1;
    return 0;
}

/* the picture of pool i that nobody reads, made ready for this pool (the wet box only grows, so what is outside it is empty in all of them) */
static int pl_back(int i, unsigned serial)
{
    int k;
    AcquireSRWLockShared(&s_plk);
    for (k = 0; k < 2 && (k == s_pub[i].cur || k == s_pub[i].held); k++)
        ;
    ReleaseSRWLockShared(&s_plk);
    if (s_img_of[i][k] != serial) {
        memset(s_img[i][k], 0, sizeof s_img[i][k]);
        s_img_of[i][k] = serial;
    }
    return k;
}

static void pl_publish(int i, int pic)          /* pic: a new picture, -1 = the same one. s_lk held */
{
    const Pool *p = &s_pl[i];
    Pub *u = &s_pub[i];
    AcquireSRWLockExclusive(&s_plk);
    if (pic >= 0)
        u->cur = pic;
    u->on = p->on && p->state >= 1 && s_img_of[i][u->cur] == p->serial;
    u->state = p->state;
    u->bx0 = p->bx0; u->by0 = p->by0; u->bx1 = p->bx1; u->by1 = p->by1;
    memcpy(u->O, p->O, sizeof u->O); memcpy(u->N, p->N, sizeof u->N); memcpy(u->T, p->T, sizeof u->T); memcpy(u->B, p->B, sizeof u->B);
    u->seed = p->seed;
    u->t_start = p->t_start; u->t_settle = p->t_settle;
    u->rev = p->rev;
    memcpy(u->vc, p->vc, sizeof u->vc);
    ReleaseSRWLockExclusive(&s_plk);
}

/* between two steps: let a waiting game thread in. 1 = the pool is still the same one */
static int pl_breathe(const Pool *p, unsigned serial)
{
    if (s_want > 0) {
        ReleaseSRWLockExclusive(&s_lk);
        while (s_want > 0)
            SwitchToThread();
        AcquireSRWLockExclusive(&s_lk);
    }
    return p->on && p->serial == serial;
}

/* one frame's time for all pools: the steps of those that spread, their pictures, the visibility easing */
static void pl_run(double now, float dt)
{
    int i, live = 0, budget = 24;                                    /* steps a frame over all pools: a hitch never turns into a longer one */
    AcquireSRWLockExclusive(&s_lk);
    for (i = 0; i < PL_MAX; i++) {
        Pool *p = &s_pl[i];
        unsigned serial = p->serial;
        int k, pic = -1;
        if (!pl_breathe(p, serial))
            continue;
        if (p->state == 0 && now - p->t_start > 8.0) {
            pl_fail(p, "the floor probes were never answered");      /* the game thread stopped ticking (a menu, a cut scene) */
            continue;
        }
        live = 1;
        if (p->state < 1)
            continue;
        if (p->state == 1) {
            int steps = 0;
            p->acc += dt;
            while (p->state == 1 && p->acc >= PL_DT && steps < 4 && budget > 0) {
                double c0 = pl_now();
                float mv = pl_step(p, (float)(now - p->t_start)), rel2 = mv / (p->vol0 + 1.0f);
                p->cost_us += (pl_now() - c0) * 1e6; p->cost_n++;
                p->acc -= PL_DT;
                steps++;
                budget--;
                p->dirty = 1;
                if (p->vol_left <= 0.5f && rel2 < 3e-4f) p->still++; else p->still = 0;
                if (++p->wsteps >= 240) {                        /* every 2 s: has the wet area still grown by 0.5 %? */
                    int x, y, wet = 0;
                    p->wsteps = 0;
                    for (y = p->by0; y <= p->by1; y++)
                        for (x = p->bx0; x <= p->bx1; x++)
                            wet += p->h[y * PL_N + x] > 0.15f;
                    if (p->vol_left <= 0.5f && p->wlast > 0 && wet - p->wlast <= p->wlast / 200)
                        p->still = 240;
                    p->wlast = wet;
                }
                if (p->still >= 240 || (now - p->t_start > 30.0)) {
                    p->state = 2;
                    p->t_settle = now;
                    fprintf(stderr, "[POOL] pool %d settled after %.1f s (box %d x %d cm, %.0f us a step)\n", i, now - p->t_start, (p->bx1 - p->bx0) * 2, (p->by1 - p->by0) * 2,
                            p->cost_us / (p->cost_n ? p->cost_n : 1));
                    break;
                }
                if (!pl_breathe(p, serial))
                    break;
            }
            if (!p->on || p->serial != serial)
                continue;
            if (p->acc > 0.2f)
                p->acc = 0.0f;
            /* THE SAFETY NET: a pool that could hardly spread at all was walled in by the level rays (the body's own collision, not a wall) */
            if (!p->checked && now - p->t_start > 3.5) {
                int x, y, wet = 0;
                p->checked = 1;
                for (y = p->by0; y <= p->by1; y++)
                    for (x = p->bx0; x <= p->bx1; x++)
                        wet += p->h[y * PL_N + x] > 0.15f;
                if (p->nwall > 8 && (float)wet < 0.18f * p->vol0 / (PL_H0 * 1.6f)) {
                    fprintf(stderr, "[POOL] pool %d could not spread (%d cells wet, %d walls between points): walls between points ignored\n", i, wet, p->nwall);
                    p->noedges = 1;
                    pl_cells(p, 0, 0, PL_N - 1, PL_N - 1);
                    p->still = 0;
                }
            }
        }
        if (p->dirty) {
            double c1 = pl_now();
            pic = pl_back(i, serial);
            pl_image(p, s_img[i][pic]);
            if (p->state == 1)
                p->cost_us += (pl_now() - c1) * 1e6;               /* the picture is part of what a spreading pool costs */
            p->dirty = 0;
        }
        {   /* the ray answers ease in over ~80 ms (the pool does not blink when a point flips) */
            float kk = 1.0f - expf(-dt * 14.0f);
            for (k = 0; k < PL_VG * PL_VG; k++)
                p->vc[k] += ((float)p->vk[k] - p->vc[k]) * kk;
        }
        pl_publish(i, pic);
    }
    if (!live)
        InterlockedExchange(&s_live, 0);
    ReleaseSRWLockExclusive(&s_lk);
}

/* THE SIMULATION THREAD: the present thread leaves the time of each frame here; frames that come while a job runs are added up for the next */
static SRWLOCK s_job_lk = SRWLOCK_INIT;
static HANDLE s_job_ev;
static double s_job_now;
static float s_job_dt;
static int s_job_set, s_thread = -1;

static DWORD WINAPI pl_thread(LPVOID arg)
{
    (void)arg;
    for (;;) {
        double now;
        float dt;
        int have;
        WaitForSingleObject(s_job_ev, INFINITE);
        AcquireSRWLockExclusive(&s_job_lk);
        have = s_job_set;
        now = s_job_now;
        dt = s_job_dt;
        s_job_set = 0;
        s_job_dt = 0.0f;
        ReleaseSRWLockExclusive(&s_job_lk);
        if (have)
            pl_run(now, dt > 0.1f ? 0.1f : dt);
    }
}

static void pl_advance(double now, float dt)
{
    if (s_thread < 0) {
        HANDLE h = NULL;
        s_thread = 0;
        if (pl_env("RECOMP_POOL_THREAD") && (s_job_ev = CreateEventA(NULL, FALSE, FALSE, NULL)) != NULL
            && (h = CreateThread(NULL, 0, pl_thread, NULL, 0, NULL)) != NULL) {
            s_thread = 1;
            CloseHandle(h);
        }
        fprintf(stderr, "[POOL] the flow runs on %s\n", s_thread ? "its own thread" : "the present thread");
    }
    if (!s_live)
        return;
    if (!s_thread) {
        pl_run(now, dt);
        return;
    }
    AcquireSRWLockExclusive(&s_job_lk);
    s_job_now = now;
    s_job_dt += dt;
    s_job_set = 1;
    ReleaseSRWLockExclusive(&s_job_lk);
    SetEvent(s_job_ev);
}

/* the present thread, once per frame: asks for the steps of this frame's time and gives back the patches to draw */
int blood_pool_collect(BloodPoolDraw *out, int max)
{
    float rot[9], tr[3], eye[3], th, tv;
    int n = 0, i;
    double now = pl_now();
    static double last;
    float dt = (float)(now - last);
    last = now;
    if (dt > 0.1f || dt < 0.0f)
        dt = 0.1f;
    if (!game_blood_pool_get() || !blood_puff_cam_get(rot, tr, eye, &th, &tv))
        return 0;
    pl_advance(now, dt);
    AcquireSRWLockExclusive(&s_plk);
    for (i = 0; i < PL_MAX; i++) {
        Pub *p = &s_pub[i];
        float c[5][3], cu[5], cv[5], dry = 0.0f, rel[3], el, lw[3] = { 0.25f, 0.15f, 0.90f }, lt[3], ll;
        float u0, u1, v0, v1;
        int k, ax, nin = 0, nv2 = 0, inside[4];
        float w4[4][3], q4[4][3], uu[4], vv[4], po[5][3], pu[5], pv[5];
        if (!p->on || p->state < 1)
            continue;
        if (p->state == 2) {
            dry = (float)((now - p->t_settle) / (double)pl_dry_secs());
            dry = dry < 0.0f ? 0.0f : dry > 1.0f ? 1.0f : dry;
        }
        rel[0] = eye[0] - p->O[0]; rel[1] = eye[1] - p->O[1]; rel[2] = eye[2] - p->O[2];
        el = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
        if (!(el > 1e-4f) || el > 180.0f || rel[0] * p->N[0] + rel[1] * p->N[1] + rel[2] * p->N[2] <= 0.0f)
            continue;
        if (p->bx1 < p->bx0 || p->by1 < p->by0 || n >= max)
            continue;
        u0 = (float)(p->bx0 - 3); u1 = (float)(p->bx1 + 4); v0 = (float)(p->by0 - 3); v1 = (float)(p->by1 + 4);
        if (u0 < 0.0f) u0 = 0.0f;
        if (v0 < 0.0f) v0 = 0.0f;
        if (u1 > (float)PL_N) u1 = (float)PL_N;
        if (v1 > (float)PL_N) v1 = (float)PL_N;
        uu[0] = u0; vv[0] = v0; uu[1] = u1; vv[1] = v0; uu[2] = u1; vv[2] = v1; uu[3] = u0; vv[3] = v1;
        for (k = 0; k < 4; k++) {
            float gx = (uu[k] - (float)PL_N * 0.5f) * PL_CELL, gy = (vv[k] - (float)PL_N * 0.5f) * PL_CELL;
            for (ax = 0; ax < 3; ax++)
                w4[k][ax] = p->O[ax] + p->T[ax] * gx + p->B[ax] * gy + p->N[ax] * PL_LIFT;
            for (ax = 0; ax < 3; ax++)
                q4[k][ax] = w4[k][0] * rot[ax] + w4[k][1] * rot[3 + ax] + w4[k][2] * rot[6 + ax] + tr[ax];
            inside[k] = q4[k][2] >= 0.15f;
            nin += inside[k];
            uu[k] /= (float)PL_N; vv[k] /= (float)PL_N;
        }
        if (nin == 0)
            continue;
        for (k = 0; k < 4; k++) {                                  /* Sutherland-Hodgman against the near plane */
            int k2 = (k + 1) & 3;
            if (inside[k]) {
                po[nv2][0] = q4[k][0]; po[nv2][1] = q4[k][1]; po[nv2][2] = q4[k][2]; pu[nv2] = uu[k]; pv[nv2] = vv[k]; nv2++;
            }
            if (inside[k] != inside[k2]) {
                float t = (0.15f - q4[k][2]) / (q4[k2][2] - q4[k][2]);
                po[nv2][0] = q4[k][0] + (q4[k2][0] - q4[k][0]) * t;
                po[nv2][1] = q4[k][1] + (q4[k2][1] - q4[k][1]) * t;
                po[nv2][2] = 0.15f;
                pu[nv2] = uu[k] + (uu[k2] - uu[k]) * t;
                pv[nv2] = vv[k] + (vv[k2] - vv[k]) * t;
                nv2++;
            }
        }
        if (nv2 < 3)
            continue;
        {   /* a quick screen reject: every vertex outside the same side */
            int ol = 0, orr = 0, ot = 0, ob = 0;
            for (k = 0; k < nv2; k++) {
                float sx = 0.5f + 0.5f * po[k][0] / (po[k][2] * th), sy = 0.5f - 0.5f * po[k][1] / (po[k][2] * tv);
                c[k][0] = sx; c[k][1] = sy; c[k][2] = po[k][2];
                cu[k] = pu[k]; cv[k] = pv[k];
                ol += sx < -0.3f; orr += sx > 1.3f; ot += sy < -0.3f; ob += sy > 1.3f;
            }
            if (ol == nv2 || orr == nv2 || ot == nv2 || ob == nv2)
                continue;
        }
        out[n].nv = nv2;
        for (k = 0; k < 5; k++) {
            int kk = k < nv2 ? k : nv2 - 1;
            out[n].sx[k] = c[kk][0]; out[n].sy[k] = c[kk][1]; out[n].cz[k] = c[kk][2]; out[n].u[k] = cu[kk]; out[n].v[k] = cv[kk];
        }
        p->held = p->cur;                                         /* the simulation does not write into it until the next collect */
        out[n].img = s_img[i][p->held];
        out[n].slot = i;
        out[n].rev = p->rev;
        out[n].age = (float)(now - p->t_start);
        out[n].seed = p->seed;
        out[n].dry = dry;
        out[n].wetfade = 1.0f;
        memcpy(out[n].vis, p->vc, sizeof out[n].vis);
        lt[0] = lw[0] * p->T[0] + lw[1] * p->T[1] + lw[2] * p->T[2];
        lt[1] = lw[0] * p->B[0] + lw[1] * p->B[1] + lw[2] * p->B[2];
        lt[2] = lw[0] * p->N[0] + lw[1] * p->N[1] + lw[2] * p->N[2];
        ll = sqrtf(lt[0] * lt[0] + lt[1] * lt[1] + lt[2] * lt[2]);
        out[n].lp[0] = lt[0] / ll; out[n].lp[1] = lt[1] / ll; out[n].lp[2] = lt[2] / ll;
        out[n].vp[0] = (rel[0] * p->T[0] + rel[1] * p->T[1] + rel[2] * p->T[2]) / el;
        out[n].vp[1] = (rel[0] * p->B[0] + rel[1] * p->B[1] + rel[2] * p->B[2]) / el;
        out[n].vp[2] = (rel[0] * p->N[0] + rel[1] * p->N[1] + rel[2] * p->N[2]) / el;
        out[n].eh = rel[0] * p->N[0] + rel[1] * p->N[1] + rel[2] * p->N[2];
        n++;
    }
    ReleaseSRWLockExclusive(&s_plk);
    return n;
}
