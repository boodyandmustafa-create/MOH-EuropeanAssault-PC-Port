/*
 * Water on the lens: the simulation behind the "Water lens" screen rain / screen blood.
 *
 * A background thread (60 Hz, only while something is on the glass) keeps big drops that slide, stutter, leave trails of small drops and
 * swallow the small ones they meet, plus a layer of tiny droplets that fades and is wiped clean along a sliding drop's path. Every tick the
 * result is drawn into a small RGBA map (half the screen height, at most 540 lines):
 *     R, G = the drop surface's slope (0.5 = flat), B = thickness, A = coverage (soft edge; the shader thresholds it, so neighbours merge)
 * The render thread (nv2a_gpu.c lens_run) uploads the newest finished map and one pixel shader bends the finished picture through it.
 * The game thread never waits for the simulation: it only takes the map pointer under a lock for the length of one upload.
 *
 * The same numbers drive the interactive preview that was made for this effect (drop radii in "768 line" units, scaled by map height / 768).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifdef _WIN32
#include <windows.h>

#define LW_MAXD 640
#define LW_DRY_TICKS (60 * 17)                 /* the tiny droplets need about this long to fade once the rain has stopped */

typedef struct {
    float x, y, r, mom, momx, spx, spy, last, next, shrink, wob, asp;
    uint8_t blood;
    int age;
    float pvx, pvy;                  /* velocity from the player's motion (sliding along the glass, px per tick) */
    float dvx, dvy;                  /* the drop's smoothed actual movement per tick: sets its stretch and the way its tail points */
    int id, par;
    uint8_t dead;
} LwDrop;

static int (*s_pause_cb)(void);                 /* the game is paused / a menu is up (registered by screen_fx.c) */

static LwDrop s_d[LW_MAXD];
static int s_n, s_nextid = 1;
static int s_mw, s_mh;                          /* the simulation's map size (thread only) */
static uint8_t *s_dl, *s_work;                  /* the tiny droplets, and the map being drawn (thread only) */
static uint8_t *s_ready;                        /* the newest finished map (s_cs) */
static uint8_t *s_dl_b, *s_work_b, *s_ready_b;  /* the blood plane, one byte a pixel (0 = clear water, 255 = blood), beside the three maps above */
static uint8_t *s_stp;                          /* lw_stamp also writes this plane (NULL = not) with the value s_stt */
static int s_stt;
static volatile LONG s_blood_add, s_blood_lvl;  /* blood on the lens asked for by the game side (x1000), and the Screen blood level */
static int s_rw, s_rh;                          /* its size (s_cs) */
static int s_cap_w, s_cap_h;                    /* what the three buffers were allocated for */
static CRITICAL_SECTION s_cs;
static HANDLE s_ev, s_th;
static volatile LONG s_started, s_seq;
static volatile LONG s_level;                   /* 0 off .. 3 high */
static volatile LONG s_str1000;
static volatile LONG s_rain_until;              /* GetTickCount() until which it rains (rain calls come ~every 100 ms) */
static volatile LONG s_want_w = 1920, s_want_h = 1080;
static volatile LONG s_clear;
static volatile LONG s_prev_until;              /* the F1 menu's live preview is open until this tick: it rains whatever the game does, and is not paused */
static volatile LONG s_content;                 /* something is on the glass (or it rains): the render pass is needed */
static volatile LONG s_blood_until, s_blood_k1000;   /* reserved for the blood lens */
static int s_tick, s_dry;
#ifndef LW_WEAPON
static volatile LONG s_fog;
float lens_water_fog(void) { return (float)s_fog / 360.0f; }
#endif
static uint32_t s_rng = 2463534242u;

/* the player's controls (0..10 steps): drop size, how many, how fast they run, how strongly they bend the picture, the clear circle in the centre,
 * the fine mist of tiny droplets, the highlight on the drops, the dark rim round them, the shadow under them (the last three only change the drawing) */
#define LW_NP 12  /* 9..11: screen condensation density, extent and drop blur */
#ifdef LW_WEAPON   /* the copy that runs on the first-person gun (weapon_water.c): its map is one square tile of the gun's own surface (LW_TILE), so there is no screen, no clear circle and no player-motion push */
#define LW_TILE 512
#endif
static volatile LONG s_p[LW_NP] = { 5, 5, 5, 5, 0, 5, 5, 5, 5, 5, 5, 5 };
static int s_pinit;

static int lw_clamp_param(int i, int v)
{
    int limit = i == 4 ? 20 : 10;
    return v < 0 ? 0 : v > limit ? limit : v;
}

static void lw_pinit(void)
{
    const char *e;
    if (s_pinit)
        return;
    s_pinit = 1;
    e = getenv("RECOMP_LENS_P");
    if (e && *e) {
        int v[LW_NP], i, n = sscanf(e, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]);
        for (i = 0; i < n && i < LW_NP; i++)
            s_p[i] = lw_clamp_param(i, v[i]);
    }
}
static float lw_sizek(void)
{
#ifdef LW_WEAPON
    return (0.6f + 0.08f * (float)s_p[0]) * 0.8f;           /* a gun's drops are smaller than the ones on the lens */
#else
    return 0.6f + 0.08f * (float)s_p[0];
#endif
}
static float lw_densk(void) { return 0.3f + 0.14f * (float)s_p[1]; }
static float lw_speedk(void)
{
#ifdef LW_WEAPON
    return (0.5f + 0.1f * (float)s_p[2]) * 0.65f;           /* and they run slower: the gun's surface is small */
#else
    return 0.5f + 0.1f * (float)s_p[2];
#endif
}
static float lw_mistk(void) { return 0.2f * (float)s_p[5]; }   /* 5 = the amount of tiny droplets the effect was made with */

/* what the player is doing (fed every frame by the game side): speed along / across the view (m/s, + = forward / right), how fast the view turns right
 * and looks up (rad/s). Drops are stuck to the glass: standing still they only run down; walking, the air pushes the big ones outwards and sideways;
 * a quick turn or look flings the running ones the other way (the water lags behind the glass). */
static volatile float s_mv_fwd, s_mv_str, s_mv_turn, s_mv_look;

static uint32_t lw_rand(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }
static float rf(void) { return (float)(lw_rand() >> 8) * (1.0f / 16777216.0f); }
#define LW_RX rf()
#define LW_RY rf()
#ifdef LW_WEAPON   /* the tile wraps: x and y are taken modulo its size (a power of two) wherever the map is written */
#define LW_WRAP(v) ((v) & (LW_TILE - 1))
#endif

static void lw_clr(uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i += 4) {
        b[i] = 128; b[i + 1] = 128; b[i + 2] = 0; b[i + 3] = 0;
    }
}

/* tp = teardrop: 0 = an ellipse, up to ~0.4 = the top of the drop narrower than the round belly (a drop that runs down) */
static void lw_stamp(uint8_t *b, float cx, float cy, float rx, float ry, float th, float k, float tp, float ax, float ay)
{
    /* (ax, ay) = the unit direction the drop travels (the long axis, ry along it, the tail behind it); (0, 1) = running straight down */
    float R = rx > ry ? rx : ry;
    int x0 = (int)floorf(cx - R), x1 = (int)ceilf(cx + R), y0 = (int)floorf(cy - R), y1 = (int)ceilf(cy + R), x, y;
    float irx, iry, B = th * 255.0f;
    if (rx < 0.3f || ry < 0.3f)
        return;
#ifndef LW_WEAPON
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s_mw - 1) x1 = s_mw - 1;
    if (y1 > s_mh - 1) y1 = s_mh - 1;
#endif
    irx = 1.0f / rx;
    iry = 1.0f / ry;
    for (y = y0; y <= y1; y++) {
        float dy = (float)y + 0.5f - cy;
#ifdef LW_WEAPON
        int wy = LW_WRAP(y);
        uint8_t *prow = b + (size_t)wy * s_mw * 4;
#else
        uint8_t *p = b + ((size_t)y * s_mw + x0) * 4;
#endif
        for (x = x0; x <= x1; x++
#ifndef LW_WEAPON
             , p += 4
#endif
             ) {
            float dx = (float)x + 0.5f - cx;
#ifdef LW_WEAPON
            uint8_t *p = prow + (size_t)LW_WRAP(x) * 4;
#endif
            float ny = (dx * ax + dy * ay) * iry, nx = (dx * ay - dy * ax) * irx, q, A, da, na, w, sh, sx, sy;
            nx /= 1.0f - tp * 0.5f * (1.0f - ny);
            q = nx * nx + ny * ny;
            if (q >= 1.0f)
                continue;
            A = (1.0f - q) * k;
            if (A < 0.004f)
                continue;
            da = (float)p[3] * (1.0f / 255.0f);
            na = da + A * (1.0f - da);
            w = A / na;
            sh = 0.6f + 0.4f * sqrtf(q);
            sx = nx * ay + ny * ax;                                  /* the slope back in screen axes */
            sy = -nx * ax + ny * ay;
            p[0] = (uint8_t)((float)p[0] + (128.0f + 127.0f * sx * sh - (float)p[0]) * w);
            p[1] = (uint8_t)((float)p[1] + (128.0f + 127.0f * sy * sh - (float)p[1]) * w);
            p[2] = (uint8_t)((float)p[2] + (B * sqrtf(1.0f - q * 0.5f) - (float)p[2]) * w);
            p[3] = (uint8_t)(na * 255.0f);
            if (s_stp) {
#ifdef LW_WEAPON
                uint8_t *q = s_stp + (size_t)LW_WRAP(y) * s_mw + LW_WRAP(x);
#else
                uint8_t *q = s_stp + (size_t)y * s_mw + x;
#endif
                *q = (uint8_t)((float)*q + ((float)s_stt - (float)*q) * w);
            }
        }
    }
}

static void lw_erase(uint8_t *b, float cx, float cy, float rad)
{
    int x0 = (int)floorf(cx - rad), x1 = (int)ceilf(cx + rad), y0 = (int)floorf(cy - rad), y1 = (int)ceilf(cy + rad), x, y;
    if (rad < 0.5f)
        return;
#ifndef LW_WEAPON
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s_mw - 1) x1 = s_mw - 1;
    if (y1 > s_mh - 1) y1 = s_mh - 1;
#endif
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, f = sqrtf(dx * dx + dy * dy) / rad;
            if (f < 1.0f) {
#ifdef LW_WEAPON
                uint8_t *a = b + ((size_t)LW_WRAP(y) * s_mw + LW_WRAP(x)) * 4 + 3;
#else
                uint8_t *a = b + ((size_t)y * s_mw + x) * 4 + 3;
#endif
                *a = (uint8_t)((float)*a * f * f);
            }
        }
}

static LwDrop *lw_new(float x, float y, float r, float mom, int par)
{
    LwDrop *d;
    if (s_n >= LW_MAXD)
        return NULL;
    d = &s_d[s_n++];
    memset(d, 0, sizeof *d);
#ifdef LW_WEAPON
    x -= (float)LW_TILE * floorf(x / (float)LW_TILE);
    y -= (float)LW_TILE * floorf(y / (float)LW_TILE);
#endif
    d->x = x; d->y = y; d->r = r; d->mom = mom; d->par = par;
    d->id = s_nextid++;
    return d;
}

/* one 1/60 s step; dens = how much falls (0 = nothing new), sizes are in "768 line" units */
static void lw_step(float dens, int raining)
{
    const float S = (float)s_mh / 768.0f * lw_sizek(), minR = 8.0f, maxR = 25.0f, dR = maxR - minR, spk = lw_speedk();
    int a, b, w;
    s_tick++;
    {   /* blood from the game side: a few thick drops where the hit landed on the glass, and a spray of tiny ones round them */
        LONG got = InterlockedExchange(&s_blood_add, 0);
        if (got > 0) {
            int lv = (int)s_blood_lvl, nb, i, ns;
            float amt = (float)got * 0.001f, lk = lv <= 1 ? 0.6f : lv == 2 ? 1.0f : 1.5f;
            nb = 1 + (int)(amt * 3.0f * lk + rf());
            if (nb > 6) nb = 6;
            for (i = 0; i < nb; i++) {
                float r = 8.0f + rf() * rf() * 14.0f, x = (0.08f + 0.84f * rf()) * (float)s_mw, y = (0.04f + 0.6f * rf()) * (float)s_mh;
                LwDrop *d = lw_new(x, y, r, 0.0f, 0);
                if (!d)
                    break;
                d->blood = 1;
                d->spx = d->spy = 1.2f;                      /* it splats: the surface jiggles for a moment */
                d->asp = 0.85f + rf() * 0.3f;
                d->next = minR + rf() * dR;
                ns = 3 + (int)(rf() * 5.0f);
                while (ns-- > 0) {
                    float ang = rf() * 6.2831853f, dist = r * S * (1.3f + rf() * 2.2f), sr = (1.2f + rf() * rf() * 3.0f) * S;
                    s_stp = s_dl_b;
                    s_stt = 255;
                    lw_stamp(s_dl, x + cosf(ang) * dist, y + sinf(ang) * dist, sr, sr, 0.4f + rf() * 0.2f, 0.95f, 0.0f, 0.0f, 1.0f);
                    s_stp = NULL;
                }
            }
        }
    }
    if (raining && dens > 0.0f) {
#ifdef LW_WEAPON
        int c = 0, lim = (int)(260.0f * dens), nm;     /* the tile is about half the area of the screen's map */
        float mf = 40.0f * 0.11f * dens * lw_mistk();
#else
        int c = 0, lim = (int)(480.0f * dens), nm;
        float mf = 40.0f * 0.22f * dens * lw_mistk();
#endif
        if (lim > LW_MAXD) lim = LW_MAXD;
        while (c < 3 && rf() < 0.2f * dens && s_n < lim) {
            float t = rf(), r = minR + dR * t * t * t;
            LwDrop *d = lw_new(rf() * (float)s_mw, (-0.1f + rf() * 1.05f) * (float)s_mh, r, 1.0f + (r - minR) * 0.1f + rf() * 2.0f, 0);
            if (!d)
                break;
            d->spx = d->spy = 1.5f;
            d->asp = 0.88f + rf() * 0.24f;
            d->next = minR + rf() * dR;
            c++;
        }
        nm = (int)mf + (rf() < mf - floorf(mf) ? 1 : 0);
        while (nm-- > 0) {
            float r = (2.0f + rf() * rf() * 3.2f) * S;
            s_stp = s_dl_b;
            s_stt = 0;
            lw_stamp(s_dl, LW_RX * (float)s_mw, LW_RY * (float)s_mh, r, r, 0.14f + rf() * 0.12f, 0.9f, 0.0f, 0.0f, 1.0f);
            s_stp = NULL;
        }
    }
    {
        int n0 = s_n;
        for (a = 0; a < n0; a++) {
            LwDrop *d = &s_d[a];
            float t, ox = d->x, oy = d->y;
            if (d->dead)
                continue;
            if (d->blood && ++d->age > 60 * 30 && d->shrink <= 0.0f)
                d->shrink = 0.004f;                              /* blood dries and shrinks away after half a minute */
#ifdef LW_WEAPON
            if (!raining && d->shrink < 0.004f)
                d->shrink = 0.004f;                              /* the rain has stopped: every drop on the gun slowly dries away (nothing leaves a tile that wraps) */
#endif
            if (d->r <= minR && rf() < 0.05f)
                d->shrink += 0.012f;
            if (d->shrink > 0.0f) {
                d->r -= d->shrink * 3.0f;
                if (d->r < 2.2f) {
                    d->dead = 1;
                    continue;
                }
            }
            if (d->r > minR * 1.15f) {                           /* the player's motion (the small drops are held by the glass) */
                float rr = d->r / maxR, big = 0.4f + rr, tn = s_mv_turn;
                float fw = s_mv_fwd * (1.0f / 5.0f), sw = s_mv_str * (1.0f / 4.0f), w = fabsf(fw) > fabsf(sw) ? fabsf(fw) : fabsf(sw);
                if (fw > 1.0f) fw = 1.0f;
                if (fw < -1.0f) fw = -1.0f;
                if (sw > 1.0f) sw = 1.0f;
                if (sw < -1.0f) sw = -1.0f;
                /* the push is a velocity (it builds up and fades by friction), so the drop SLIDES along the glass: it stretches along its way,
                 * the tail stays behind and the wet trail follows, instead of the whole round drop being moved */
                if (fabsf(tn) > 0.25f) {                         /* turning: the water lags behind the glass, so it slides the other way */
                    d->pvx += -tn * 0.55f * big;
                    if (d->mom <= 0.0f && fabsf(tn) > 1.2f - 0.6f * rr)
                        d->mom = 1.0f;                           /* a hard turn tears it loose */
                }
                if (fabsf(s_mv_look) > 0.25f) {                  /* looking up / down quickly: the water slides down / up the glass */
                    d->pvy -= s_mv_look * 0.35f * big;               /* (look > 0 = looking up: the water slides DOWN the glass) */
                    if (d->mom <= 0.0f && s_mv_look > 1.5f)
                        d->mom = 0.8f;                               /* looking up quickly lets it run */
                }
                if (w > 0.1f) {                                  /* airflow: forward = outwards from the centre, sideways = against the strafe */
                    /* running forward: the air streams UP and a little outwards, slanted by where the drop is (left ones go up-left, right ones up-right,
                     * the middle ones straight up), not out sideways in parallel */
                    float hx = (d->x - (float)s_mw * 0.5f) / ((float)s_mw * 0.5f), ex, ey, el;
                    if (hx > 1.0f) hx = 1.0f;
                    if (hx < -1.0f) hx = -1.0f;
                    ex = hx * 0.75f;
                    ey = -1.0f;
                    el = sqrtf(ex * ex + ey * ey);
                    {
                        float push = fw * 1.5f * big * (fw < 0.0f ? 0.4f : 1.0f);
                        d->pvx += ex / el * push - sw * 1.2f * big;
                        d->pvy += ey / el * push;
                    }
                    if (d->mom <= 0.0f && rf() < w * 0.08f * (0.3f + rr))
                        d->mom = 0.8f;
                    d->wob += (rf() - 0.5f) * w * 0.3f;             /* it shakes while the player runs */
                }
            }
            if (d->mom <= 0.0f && d->r > minR * 1.1f) {          /* standing still it turns a little, so the next run goes another way */
                d->wob += (rf() - 0.5f) * 0.5f;
                if (d->wob > 1.25f) d->wob = 1.25f;
                if (d->wob < -1.25f) d->wob = -1.25f;
            }
            d->spx *= 0.4f;
            d->spy *= 0.7f;
            if (d->r > minR && rf() < (d->r - minR) * (0.1f / dR) * (d->blood ? 0.5f : 1.0f))
                d->mom += rf() * (d->r / maxR) * (d->blood ? 2.8f : 4.0f);                 /* blood is thick: it starts less often and runs slower */
            t = 5.0f - d->mom;
            d->mom -= (t > 1.0f ? t : 1.0f) * 0.1f;
            if (d->mom < 0.0f)
                d->mom = 0.0f;
            {
                float pm = sqrtf(d->pvx * d->pvx + d->pvy * d->pvy);
                if (pm > 0.05f) {                                /* sliding from the player's motion */
                    d->x += d->pvx * S * spk;
                    d->y += d->pvy * S * spk;
                    d->pvx *= 0.86f;
                    d->pvy *= 0.86f;
                } else {
                    d->pvx = d->pvy = 0.0f;
                    pm = 0.0f;
                }
                if (d->mom <= 0.0f && pm > 0.5f && d->r > minR * 1.1f)
                    d->mom = 0.35f;                              /* a pushed drop keeps a little running */
            }
            if (d->mom > 0.0f) {
                float ux, uy, ul;
                /* the path wanders: a slowly turning sideways drift (the glass is never clean, a running drop is pulled left and right) */
                /* wob = the heading angle off straight down (rad): it drifts as a random walk, and a drop that stopped picks a new one */
                d->wob += (rf() - 0.5f) * 0.3f - d->wob * 0.025f;
                if (d->wob > 1.25f) d->wob = 1.25f;
                if (d->wob < -1.25f) d->wob = -1.25f;
                d->y += d->mom * S * spk * cosf(d->wob) * (d->blood ? 0.7f : 1.0f);
                d->x += (d->momx + sinf(d->wob) * d->mom * 1.1f * (d->blood ? 0.7f : 1.0f)) * S * spk;
                d->momx *= 0.7f;
                d->last += d->mom + sqrtf(d->pvx * d->pvx + d->pvy * d->pvy);
                ux = d->dvx; uy = d->dvy; ul = sqrtf(ux * ux + uy * uy);
                if (ul < 0.05f) { ux = 0.0f; uy = 1.0f; } else { ux /= ul; uy /= ul; }     /* the way it goes: its tail (and the trail) is behind that */
                if (d->last > d->next && d->par == 0) {
                    LwDrop *tr = lw_new(d->x - ux * d->r * 0.55f * S + (rf() * 2.0f - 1.0f) * d->r * 0.1f * S, d->y - uy * d->r * 0.55f * S, d->r * (0.2f + rf() * 0.3f), 0.0f, d->id);
                    if (tr) {
                        tr->blood = d->blood;
                        tr->spy = d->mom * 0.1f;
                        tr->shrink = 0.02f;
                    }
                    d = &s_d[a];                       /* (the array does not move, but keep the pointer fresh) */
                    d->r *= 0.97f;
                    d->last = 0.0f;
                    d->next = minR + rf() * dR - d->mom * 2.0f + (maxR - d->r);
                }
                lw_erase(s_dl, d->x, d->y, d->r * S * 0.6f);
            }
            {   /* its movement this tick (smoothed): the drawing stretches the drop along it */
                float mx = d->x - ox, my = d->y - oy;
                d->dvx += (mx / S - d->dvx) * 0.35f;
                d->dvy += (my / S - d->dvy) * 0.35f;
            }
#ifdef LW_WEAPON
            d->x -= (float)LW_TILE * floorf(d->x / (float)LW_TILE);     /* the tile is the gun's surface seen again and again: a drop that leaves one edge comes in at the other */
            d->y -= (float)LW_TILE * floorf(d->y / (float)LW_TILE);
#else
            if (d->y - d->r * S * 1.6f > (float)s_mh || d->x < -d->r * S * 1.6f || d->x > (float)s_mw + d->r * S * 1.6f || d->y < -(float)s_mh * 0.3f)
                d->dead = 1;
#endif
        }
    }
    /* two drops that touch run into one (moving or not): the smaller one is pulled into the bigger and its water flows over, area kept; the
     * merged drop is heavier, so it often starts to run. Trails never merge back into the drop that made them. */
    for (a = 0; a < s_n; a++) {
        LwDrop *d = &s_d[a];
        if (d->dead)
            continue;
        for (b = 0; b < s_n; b++) {
            LwDrop *e = &s_d[b];
            float dx, dy, lim, dd;
            if (e == d || e->dead || e->par == d->id || d->par == e->id)
                continue;
            if (e->r > d->r || (e->r == d->r && e->id > d->id))
                continue;                                   /* d is the bigger one */
            dx = e->x - d->x;
            dy = e->y - d->y;
#ifdef LW_WEAPON
            dx -= (float)LW_TILE * floorf(dx / (float)LW_TILE + 0.5f);      /* the nearest copy of the other drop on the wrapping tile */
            dy -= (float)LW_TILE * floorf(dy / (float)LW_TILE + 0.5f);
#endif
            lim = (d->r + e->r) * S * 0.82f;
            dd = dx * dx + dy * dy;
            if (dd < lim * lim) {
                float er = e->r * 0.8f, give = e->r * e->r - er * er;     /* a fifth of its radius flows over each tick */
                if (e->r < 3.0f || dd < (d->r * S * 0.5f) * (d->r * S * 0.5f)) {
                    give = e->r * e->r;                      /* swallowed whole */
                    e->dead = 1;
                } else {
                    e->r = er;
                    e->x -= dx * 0.18f;                      /* it is drawn into the big one */
                    e->y -= dy * 0.18f;
                    e->mom = 0.0f;
                }
                d->r = sqrtf(d->r * d->r + give);
                if (e->blood) d->blood = 1;                  /* blood and water run together: red */
                if (d->r > maxR * 1.25f) d->r = maxR * 1.25f;
                d->momx += dx / S * 0.04f;
                d->spx = d->spy = 0.6f;                      /* the surface jiggles */
                if (d->r > minR * 1.25f && d->mom < 3.0f)
                    d->mom += 0.6f + rf() * 0.8f;
            }
        }
    }
    for (a = 0, w = 0; a < s_n; a++)
        if (!s_d[a].dead)
            s_d[w++] = s_d[a];
    s_n = w;
    {   /* the tiny droplets dry up: every pixel loses one alpha step per four ticks (a band of rows per tick) */
        int y, x, band = s_tick & 3;
        for (y = band; y < s_mh; y += 4) {
            uint8_t *p = s_dl + (size_t)y * s_mw * 4 + 3;
            for (x = 0; x < s_mw; x++, p += 4)
                if (*p)
                    *p -= 1;
        }
    }
}

static void lw_draw(void)
{
    int i, j;
    const float S = (float)s_mh / 768.0f * lw_sizek();
    LwDrop *ord[LW_MAXD];
    memcpy(s_work, s_dl, (size_t)s_mw * s_mh * 4);
    memcpy(s_work_b, s_dl_b, (size_t)s_mw * s_mh);
    for (i = 0; i < s_n; i++) {                        /* sorted by y (nearly sorted already: insertion sort) */
        LwDrop *d = &s_d[i];
        for (j = i; j > 0 && ord[j - 1]->y > d->y; j--)
            ord[j] = ord[j - 1];
        ord[j] = d;
    }
    for (i = 0; i < s_n; i++) {
        LwDrop *d = ord[i];
        float sp = sqrtf(d->dvx * d->dvx + d->dvy * d->dvy), ax = 0.0f, ay = 1.0f;
        float m = (d->mom > sp * 1.2f ? d->mom : sp * 1.2f) / 4.0f, asp = d->asp > 0.0f ? d->asp : 1.0f, mm = m > 1.0f ? 1.0f : m;
        float rx = d->r * S * (1.0f + d->spx) * asp * (1.0f - 0.1f * mm), ry = d->r * S * (1.0f + d->spy) * (1.0f + 0.35f * mm) / asp;
        float th = 0.25f + 0.75f * (d->r / 25.0f);
        float tp = d->r > 6.0f ? 0.12f + 0.3f * mm : 0.0f;                 /* a running drop is a teardrop: narrow behind, round belly in front */
        if (sp > 0.25f) {                                                  /* it travels along (ax, ay): the long axis turns with it */
            ax = d->dvx / sp;
            ay = d->dvy / sp;
        }
        if (d->blood && th < 0.55f) th = 0.55f;                           /* blood is thicker than water */
        s_stp = s_work_b;
        s_stt = d->blood ? 255 : 0;
        lw_stamp(s_work, d->x, d->y, rx, ry, th > 1.0f ? 1.0f : th, 1.0f, tp, ax, ay);
        s_stp = NULL;
    }
}

static void lw_publish(void)
{
    uint8_t *t;
    EnterCriticalSection(&s_cs);
    t = s_ready;
    s_ready = s_work;
    s_work = t;
    t = s_ready_b;
    s_ready_b = s_work_b;
    s_work_b = t;
    s_rw = s_mw;
    s_rh = s_mh;
    s_seq++;
    LeaveCriticalSection(&s_cs);
}

static void lw_resize(int w, int h)
{
#ifdef LW_WEAPON
    int mh = LW_TILE, mw = LW_TILE;                    /* one square tile, whatever the screen is */
    (void)w; (void)h;
#else
    int mh = h / 2, mw;
    if (mh < 270) mh = 270;
    if (mh > 540) mh = 540;
    mw = (int)((float)mh * (float)w / (float)h + 0.5f);
    if (mw < 64) mw = 64;
#endif
    if (mw == s_cap_w && mh == s_cap_h)
        return;
    EnterCriticalSection(&s_cs);
    free(s_dl); free(s_work); free(s_ready);
    free(s_dl_b); free(s_work_b); free(s_ready_b);
    s_dl_b = (uint8_t *)calloc((size_t)mw * mh, 1);
    s_work_b = (uint8_t *)calloc((size_t)mw * mh, 1);
    s_ready_b = (uint8_t *)calloc((size_t)mw * mh, 1);
    s_dl = (uint8_t *)malloc((size_t)mw * mh * 4);
    s_work = (uint8_t *)malloc((size_t)mw * mh * 4);
    s_ready = (uint8_t *)malloc((size_t)mw * mh * 4);
    s_cap_w = mw; s_cap_h = mh;
    s_mw = mw; s_mh = mh;
    if (s_dl && s_work && s_ready && s_dl_b && s_work_b && s_ready_b) {
        lw_clr(s_dl, (size_t)mw * mh * 4);
        lw_clr(s_work, (size_t)mw * mh * 4);
        lw_clr(s_ready, (size_t)mw * mh * 4);
    } else {
        s_cap_w = s_cap_h = s_mw = s_mh = 0;
    }
    s_rw = s_mw;
    s_rh = s_mh;
    s_n = 0;
    s_dry = 0;
    LeaveCriticalSection(&s_cs);
}

static DWORD WINAPI lw_thread(LPVOID unused)
{
    LARGE_INTEGER fq, t0;
    double acc = 0.0;
    int was_active = 0;
    (void)unused;
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&t0);
    for (;;) {
        LARGE_INTEGER t1;
        double dt;
        int raining, lvl = (int)s_level, ticks = 0, wait, prev;
        static int was_prev;
        float str, dens;
        static const float k_lvl[4] = { 0.0f, 0.55f, 1.0f, 1.7f };
        lw_resize((int)s_want_w, (int)s_want_h);
        if (s_clear) {
            s_clear = 0;
#ifndef LW_WEAPON
            s_fog = 0;
#endif
            s_n = 0;
            s_dry = 0;
            if (s_dl) {
                lw_clr(s_dl, (size_t)s_mw * s_mh * 4);
                lw_clr(s_work, (size_t)s_mw * s_mh * 4);
                memset(s_dl_b, 0, (size_t)s_mw * s_mh); memset(s_work_b, 0, (size_t)s_mw * s_mh);
                lw_publish();
            }
            was_active = 0;
        }
        prev = (int)((LONG)GetTickCount() - s_prev_until) < 0;
        if (prev && lvl <= 0)
            lvl = 2;
        if (!prev && was_prev && !((int)((LONG)GetTickCount() - s_rain_until) < 0))
            s_clear = 1;                               /* the preview closed and it is not really raining: leave a clean glass */
        was_prev = prev;
        raining = prev || (lvl > 0 && (int)((LONG)GetTickCount() - s_rain_until) < 0);
        if (raining)
            s_dry = LW_DRY_TICKS;
        if (s_blood_add && s_dry < 60 * 8)
            s_dry = 60 * 8;                            /* blood was asked for: wake up and run the step that makes it */
        if (!s_dl || (!raining && s_n == 0 && s_dry <= 0)) {
            if (was_active && s_dl) {                  /* dry now: one empty map, then sleep until it rains again */
                lw_clr(s_dl, (size_t)s_mw * s_mh * 4);
                lw_clr(s_work, (size_t)s_mw * s_mh * 4);
                memset(s_dl_b, 0, (size_t)s_mw * s_mh); memset(s_work_b, 0, (size_t)s_mw * s_mh);
                lw_publish();
                was_active = 0;
            }
            s_content = 0;
            WaitForSingleObject(s_ev, INFINITE);
            QueryPerformanceCounter(&t0);
            acc = 0.0;
            continue;
        }
        s_content = 1;
        was_active = 1;
        QueryPerformanceCounter(&t1);
        dt = (double)(t1.QuadPart - t0.QuadPart) / (double)fq.QuadPart;
        t0 = t1;
        if (dt > 0.1) dt = 0.1;
        acc += dt;
        str = prev ? 1.0f : (float)s_str1000 * 0.001f;
        dens = k_lvl[lvl < 0 ? 0 : lvl > 3 ? 3 : lvl] * (0.45f + 0.55f * str) * lw_densk();
        if (!prev && s_pause_cb && s_pause_cb())
            acc = 0.0;                                 /* the game is paused: the glass stays as it is */
        while (acc >= 1.0 / 60.0 && ticks < 3) {
            lw_step(dens, raining);
#ifndef LW_WEAPON
            /* At 60 Hz, build up in two seconds and evaporate in six. */
            if (raining && s_fog < 360) s_fog = s_fog > 357 ? 360 : s_fog + 3;
            if (!raining && s_fog > 0) s_fog--;
#endif
            if (!raining && s_dry > 0)
                s_dry--;
            acc -= 1.0 / 60.0;
            ticks++;
        }
        if (ticks) {
            lw_draw();
            lw_publish();
        }
        wait = 4;
        Sleep((DWORD)wait);
    }
    return 0;
}

static void lw_start(void)
{
    if (InterlockedCompareExchange(&s_started, 1, 0))
        return;
    lw_pinit();
    InitializeCriticalSection(&s_cs);
    s_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    s_th = CreateThread(NULL, 0, lw_thread, NULL, 0, NULL);
    if (s_th)
        SetThreadPriority(s_th, THREAD_PRIORITY_BELOW_NORMAL);
}

/* ---- the API (any thread) ---- */

void lens_water_set_pause_cb(int (*cb)(void))
{
    s_pause_cb = cb;
}

/* the controls: i = 0 size, 1 amount, 2 run speed, 3 bending, 4 clear circle (0 = none); v = 0..10 */
int lens_water_param_get(int i)
{
    lw_pinit();
    return i >= 0 && i < LW_NP ? (int)s_p[i] : 0;
}

void lens_water_param_set(int i, int v)
{
    lw_pinit();
    if (i >= 0 && i < LW_NP)
        s_p[i] = lw_clamp_param(i, v);
}

/* the F1 menu's preview page calls this every paint: the drops fall for the next 0.5 s even though the game is paused and it is not raining */
void lens_water_preview(void)
{
    int was = (int)((LONG)GetTickCount() - s_prev_until) < 0;
    lw_start();
    s_prev_until = (LONG)(GetTickCount() + 500);
    if (!was)
        SetEvent(s_ev);
}

float lens_water_bend_scale(void) { lw_pinit(); return 0.4f + 0.12f * (float)s_p[3]; }
float lens_water_circle(void) { lw_pinit(); return s_p[4] > 0 ? 0.06f + 0.04f * (float)s_p[4] : 0.0f; }   /* radius in screen heights: 10 = 0.46, 20 = 0.86 */
/* how the drops are drawn: i = 0 the highlight on them, 1 the dark rim round them, 2 the shadow under them; each is a multiplier of the shipped look (5 steps = 1, 0 = none) */
float lens_water_look(int i) { lw_pinit(); return i >= 0 && i < 3 ? 0.2f * (float)s_p[6 + i] : 1.0f; }

void lens_water_motion(float fwd, float strafe, float turn_right, float look_up)
{
#ifdef LW_WEAPON
    (void)fwd; (void)strafe; (void)turn_right; (void)look_up;
#else
    s_mv_fwd = fwd;
    s_mv_str = strafe;
    s_mv_turn = turn_right;
    s_mv_look = look_up;
#endif
}

/* The game says it is raining on the player: strength 0..1 (0 = stop), level 1..3 = the Screen rain row. Call about every 100 ms. */
void lens_water_rain(float strength, int level)
{
    lw_start();
    if (strength <= 0.0f || level <= 0) {
        s_rain_until = (LONG)GetTickCount() - 1;
        return;
    }
    s_level = level > 3 ? 3 : level;
    s_str1000 = (LONG)((strength > 1.0f ? 1.0f : strength) * 1000.0f);
    s_rain_until = (LONG)(GetTickCount() + 1500);
    s_content = 1;
    SetEvent(s_ev);
}

/* A hit on the player: amount 0..1 (the share of health lost), level 1..3 = the Screen blood row. The thread makes the drops. */
void lens_water_blood(float amount, int level)
{
    lw_start();
    s_blood_lvl = level;
    InterlockedExchangeAdd(&s_blood_add, (LONG)((amount < 0.05f ? 0.05f : amount > 1.5f ? 1.5f : amount) * 1000.0f));
    s_content = 1;
    SetEvent(s_ev);
}

/* the blood plane of the map lens_water_acquire() returned (valid until lens_water_release()) */
const uint8_t *lens_water_blood_plane(void) { return s_ready_b; }

void lens_water_clear(void)
{
    if (!s_started)
        return;
    s_clear = 1;
    s_rain_until = (LONG)GetTickCount() - 1;
    SetEvent(s_ev);
}

/* The render thread: the picture's size in pixels (each frame it draws). */
void lens_water_set_view(int w, int h)
{
    if (w > 0 && h > 0 && (w != (int)s_want_w || h != (int)s_want_h)) {
        s_want_w = w;
        s_want_h = h;
        if (s_started)
            SetEvent(s_ev);
    }
}

/* Is there anything on the glass (or is it raining)? Cheap; the render side asks every draw. */
int lens_water_active(void)
{
    return s_started && s_content;
}

/* The newest finished map; the lock stays held until lens_water_release(). NULL when none. */
const uint8_t *lens_water_acquire(int *w, int *h, uint32_t *seq)
{
    if (!s_started)
        return NULL;
    EnterCriticalSection(&s_cs);
    if (!s_ready || s_rw <= 0 || s_rh <= 0) {
        LeaveCriticalSection(&s_cs);
        return NULL;
    }
    *w = s_rw;
    *h = s_rh;
    *seq = (uint32_t)s_seq;
    return s_ready;
}

void lens_water_release(void)
{
    LeaveCriticalSection(&s_cs);
}

#else   /* not Windows: no lens water */

void lens_water_set_pause_cb(int (*cb)(void)) { (void)cb; }
void lens_water_preview(void) {}
void lens_water_blood(float amount, int level) { (void)amount; (void)level; }
const uint8_t *lens_water_blood_plane(void) { return NULL; }
int lens_water_param_get(int i) { (void)i; return 0; }
void lens_water_param_set(int i, int v) { (void)i; (void)v; }
float lens_water_bend_scale(void) { return 1.0f; }
float lens_water_circle(void) { return 0.0f; }
float lens_water_look(int i) { (void)i; return 1.0f; }
void lens_water_motion(float fwd, float strafe, float turn_right, float look_up) { (void)fwd; (void)strafe; (void)turn_right; (void)look_up; }
void lens_water_rain(float strength, int level) { (void)strength; (void)level; }
void lens_water_clear(void) {}
void lens_water_set_view(int w, int h) { (void)w; (void)h; }
int lens_water_active(void) { return 0; }
#ifndef LW_WEAPON
float lens_water_fog(void) { return 0.0f; }
#endif
const uint8_t *lens_water_acquire(int *w, int *h, uint32_t *seq) { (void)w; (void)h; (void)seq; return NULL; }
void lens_water_release(void) {}

#endif
