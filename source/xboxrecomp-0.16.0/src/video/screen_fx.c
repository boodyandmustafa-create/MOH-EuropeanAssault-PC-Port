/* Screen effects on the player's view: blood splatters (a soldier killed or hit very close) and dirt / dust (an explosion
 * nearby). Pictures: mods/recomp/screenfx/blood_NN.png and dirt_NN.png (RGBA, straight alpha; tools/screenfx/gen_screenfx.py makes
 * the shipped ones, replace them with your own).
 *
 * How it is drawn: a click-through topmost layered window with per-pixel alpha laid over the game window, owned by its own
 * thread (so the present thread never waits for it). A splatter is scaled once when it appears, then composited at ~30 Hz
 * only while something is on screen: it pops in, holds, fades out and (blood) slides down a little. Nothing runs when idle.
 *
 * recomp_screenfx_trigger(kind, strength) may be called from any thread (cheap: it only queues a request). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern volatile int g_recomp_hud_hidden;      /* nv2a_gpu.c: 1 = the added HUD pieces are not drawn (HUD Auto / Hide) */
/* the first-person weapon gets the same blood / dust / rain events (nv2a_gpu.c, weapon lighting) */
extern int game_screenblood_tint(int rgb[3]);             /* mygame recomp_manual.c: 1 = the blood colour setting's main colour in rgb */
extern void nv2a_gpu_weapon_trigger(int kind, float strength);
extern void nv2a_gpu_weapon_rain(float strength);
extern void lens_water_set_pause_cb(int (*cb)(void));
extern void wpn_water_set_pause_cb(int (*cb)(void));
extern void lens_water_rain(float strength, int level);
extern void lens_water_clear(void);
extern void lens_water_blood(float amount, int level);
static void fx_start(void);
static int s_rain_lens = 1;                              /* 1 = rain drops are made on the lens by the GPU pass (lens_water.c); 0 = the old layered-window drops */

#define FX_BLOOD 0
#define FX_DIRT  1
#define FX_RAIN  2                           /* raindrops: not triggered one by one but sustained (recomp_screenfx_rain) */
#define FX_KINDS 3
#define FX_PICS  16
#define FX_MAX   72                          /* splatters on screen at once (all kinds) */
#define FX_RAIN_CAP 48                       /* ... of which at most this many are raindrops, so rain never starves blood / dirt */
#define FX_QUEUE 8

typedef struct { uint32_t *px; int w, h; } FxPic;       /* straight alpha 0xAARRGGBB */
typedef struct {
    int on, kind;
    int w, h;
    uint32_t *pm;                            /* premultiplied, scaled, already flipped */
    float xf, yf;                            /* centre as a fraction of the game window */
    DWORD born, life;
    float peak, drip;                        /* peak opacity 0..1, slide down as a fraction of the window height */
    float sa, sb;                            /* raindrops: the slide runs at constant speed from life fraction sa to sb */
} FxSplat;
typedef struct { int kind; float strength; } FxReq;

static FxPic s_pics[FX_KINDS][FX_PICS];
static int s_npics[FX_KINDS];
static FxSplat s_sp[FX_MAX];
static FxReq s_q[FX_QUEUE];
static int s_qn, s_respawn;
static CRITICAL_SECTION s_cs;
static HANDLE s_ev, s_thread;
static volatile HWND s_game;
static volatile LONG s_started;
static volatile int s_level[FX_KINDS] = { 2, 2, 0 };      /* 0 off, 1 low, 2 normal, 3 high; rain starts off */
static DWORD s_last_trig[FX_KINDS];
static volatile DWORD s_rain_until;                       /* raining while GetTickCount() is before this (refreshed by the game side) */
static volatile LONG s_rain_x1000;                        /* rain strength 0..1 x 1000 */
static int s_rain_force;                                  /* RECOMP_SCREEN_RAIN_FORCE=1: always raining (to judge the look) */
static int (*volatile s_menu_cb)(void);                   /* returns 1 while a menu / the pause screen is up: nothing is drawn then */
static volatile DWORD s_bar_until;                        /* the HUD bar is drawn while GetTickCount() is before this (refreshed by the game side) */
static volatile DWORD s_tm_until;                         /* the countdown number is drawn while GetTickCount() is before this */
static volatile LONG s_tm_v[3];                           /* countdown left, top (window fractions x1000), digit height as a fraction x1000, and the value in tenths of a second */
static volatile LONG s_tm_val;
static volatile DWORD s_rd_until;                         /* the rounds-left number (mounted MG42 belt) is drawn while GetTickCount() is before this */
static volatile LONG s_rd_v[4];                           /* centre x, centre y (window fractions x10000), digit height (window-height fraction x10000), rounds left */
static volatile LONG s_bar_v[5];
static volatile DWORD s_st_until;                         /* the air strike countdown is drawn while GetTickCount() is before this */
static volatile LONG s_st_v[4];                           /* centre x, centre y (window fractions x10000), digit height (x10000), seconds left */
#define FX_WARN_MAX 12
static volatile DWORD s_fm_until;                         /* the fire mode badge is drawn while GetTickCount() is before this */
static volatile LONG s_fm_mode, s_fm_ms;                  /* 0 auto, 1 burst, 2 single, 3 smoke grenades; how long it was asked to stay (for the fade) */
static volatile LONG s_fm_n;                              /* mode 3: how many smoke grenades are carried */
static volatile LONG s_fm_xf[4] = { 0, 0, 1000, 1000 };   /* Customize HUD: move x, move y (picture fractions x1000), size x1000, opacity x1000 (0 = hidden) */
/* the layout of the badge (hud_layout.c, element "firemode"): dx, dy as fractions of the picture, scale, opacity 0..1 (0 = hidden) */
void recomp_screenfx_fm_xf(float dxf, float dyf, float scale, float alpha)
{
    s_fm_xf[0] = (LONG)(dxf * 1000.0f);
    s_fm_xf[1] = (LONG)(dyf * 1000.0f);
    s_fm_xf[2] = (LONG)(scale * 1000.0f);
    s_fm_xf[3] = (LONG)(alpha * 1000.0f);
}
static volatile DWORD s_pr_until;                         /* the button prompt (MELEE COUNTER) is drawn while GetTickCount() is before this */
static char s_pr_pre[24], s_pr_key[24], s_pr_post[24];    /* the words before and after the key cap, and its label (set under s_cs) */
static int s_pr_anc, s_pr_anc_x, s_pr_anc_y;              /* the overlay thread's copy while it draws an anchored prompt */
static volatile LONG s_pr_at[2] = { -1, -1 };            /* anchored prompt (MOUNT): the point it points at, window fractions x10000; -1 = the middle of the screen */
static volatile DWORD s_wn_until;                         /* warning icons are drawn while GetTickCount() is before this */
static volatile LONG s_wn_n;
static volatile LONG s_wn_v[FX_WARN_MAX][3];              /* centre x, y (window fractions x1000), danger 0..1000 (1000 = about to blow) */
static volatile LONG s_wn_size;                           /* icon height as a window-height fraction x1000 */
static volatile DWORD s_wt_until;                         /* the weight indicator is drawn while GetTickCount() is before this */
static volatile LONG s_wt_v[6];                           /* centre x, centre y, icon height (picture fractions x10000), load x1000, kilograms x10, opacity x1000 */

/* The weight indicator (Weight setting): called every move update of the player while the setting is on. x, y = the centre of the whole badge,
 * h = the icon's height, all picture fractions; load 0..1 colours the kettlebell; kg is the number. It is redrawn only when a value changes. */
void recomp_screenfx_weight(float x, float y, float h, float load, float kg, float alpha)
{
    DWORD now = GetTickCount();
    int was_off = (int)(s_wt_until - now) <= 0;
    s_wt_v[0] = (LONG)(x * 10000.0f + 0.5f);
    s_wt_v[1] = (LONG)(y * 10000.0f + 0.5f);
    s_wt_v[2] = (LONG)(h * 10000.0f + 0.5f);
    s_wt_v[3] = (LONG)(floorf(load * 50.0f + 0.5f) * 20.0f);        /* 1/50 steps: a slow change does not redraw every frame */
    s_wt_v[4] = (LONG)(floorf(kg + 0.5f) * 10.0f);                  /* whole kilograms: shooting a round does not redraw */
    s_wt_v[5] = (LONG)(alpha * 1000.0f + 0.5f);
    s_wt_until = now + 300;
    if (was_off && s_ev)
        SetEvent(s_ev);
}

/* The game thread publishes the active layout. Overlay threads never read guest memory. */
static volatile LONG s_split_active;
void recomp_screenfx_set_split(int active)
{
    InterlockedExchange(&s_split_active, active != 0);
}
static int fx_split_screen(void)
{
    return s_split_active != 0;
}

void recomp_screenfx_set_menu_cb(int (*cb)(void))
{
    s_menu_cb = cb;
    lens_water_set_pause_cb(cb);
    wpn_water_set_pause_cb(cb);
}

int recomp_screenfx_rain_style_get(void)
{
    fx_start();
    return s_rain_lens;
}

void recomp_screenfx_rain_style(int lens)
{
    fx_start();
    s_rain_lens = lens != 0;
    if (!s_rain_lens)
        lens_water_clear();
}

void recomp_screenfx_bar(float x0, float y0, float x1, float y1, float fill)
{
    DWORD now = GetTickCount();
    int was_off = (int)(s_bar_until - now) <= 0;

    s_bar_v[0] = (LONG)(x0 * 1000.0f);
    s_bar_v[1] = (LONG)(y0 * 1000.0f);
    s_bar_v[2] = (LONG)(x1 * 1000.0f);
    s_bar_v[3] = (LONG)(y1 * 1000.0f);
    s_bar_v[4] = (LONG)(fill * 1000.0f + 0.5f);
    s_bar_until = now + 200;
    /* an idle overlay thread sleeps with no timeout, so wake it when the bar comes back. Only on that change: this runs every
     * game frame, and a wake per call would composite at game fps. */
    if (was_off && s_ev)
        SetEvent(s_ev);
}

/* Rounds left in the belt of the mounted gun: x, y = the centre of the number as window fractions, h = digit height as a window-height fraction.
 * Call every game frame while he is on the gun; it vanishes 250 ms after the last call. */
void recomp_screenfx_rounds(float x, float y, float h, int left)
{
    DWORD now = GetTickCount();
    int was_off = (int)(s_rd_until - now) <= 0;

    s_rd_v[0] = (LONG)(x * 10000.0f + 0.5f);
    s_rd_v[1] = (LONG)(y * 10000.0f + 0.5f);
    s_rd_v[2] = (LONG)(h * 10000.0f + 0.5f);
    s_rd_v[3] = left < 0 ? 0 : left;
    s_rd_until = now + 250;
    if (was_off && s_ev)
        SetEvent(s_ev);
}

/* Seconds until the air strike is ready again (airstrike.c): x, y = the centre of the badge as window fractions, h = digit height as a
 * window-height fraction. Call every game frame while it counts; it vanishes 250 ms after the last call. It is a still HUD piece: the
 * overlay is redrawn only when the number changes. */
void recomp_screenfx_strike(float x, float y, float h, int secs)
{
    DWORD now = GetTickCount();
    int was_off = (int)(s_st_until - now) <= 0;

    s_st_v[0] = (LONG)(x * 10000.0f + 0.5f);
    s_st_v[1] = (LONG)(y * 10000.0f + 0.5f);
    s_st_v[2] = (LONG)(h * 10000.0f + 0.5f);
    s_st_v[3] = secs < 0 ? 0 : secs > 599 ? 599 : secs;
    s_st_until = now + 250;
    if (was_off && s_ev)
        SetEvent(s_ev);
}

/* The grenade countdown: x, y = top-left as window fractions, h = digit height as a window-height fraction, tenths = time left. */
void recomp_screenfx_timer(float x, float y, float h, int tenths)
{
    DWORD now = GetTickCount();
    int was_off = (int)(s_tm_until - now) <= 0;

    s_tm_v[0] = (LONG)(x * 1000.0f);
    s_tm_v[1] = (LONG)(y * 1000.0f);
    s_tm_v[2] = (LONG)(h * 1000.0f);
    s_tm_val = tenths;
    s_tm_until = now + 200;
    if (was_off && s_ev)
        SetEvent(s_ev);
}

/* The fire mode badge (bullet icons + the word): shown for ms milliseconds, fading out over the last 400. mode 0 Auto, 1 Burst, 2 Single. */
void recomp_screenfx_firemode(int mode, int ms)
{
    DWORD now = GetTickCount();
    int was_off = (int)(s_fm_until - now) <= 0;

    s_fm_mode = mode;
    s_fm_ms = ms;
    s_fm_until = now + (DWORD)ms;
    if (s_ev)
        SetEvent(s_ev);                  /* a press is rare: always wake the thread (it may be asleep with no timeout) */
    (void)was_off;
}

/* The smoke grenade badge (same plate as the fire mode one, mode 3): n canisters carried, shown for ms milliseconds. */
void recomp_screenfx_smoke(int n, int ms)
{
    s_fm_n = n < 0 ? 0 : n > 9 ? 9 : n;
    recomp_screenfx_firemode(3, ms);
}

/* A button prompt in the middle of the screen: "pre [KEY] post" with the key on a pulsing cap, shown for ms milliseconds (call again to keep it
 * up; ms = 0 takes it away). Plain letters and digits only (the overlay font is 5x7). */
static void fx_prompt_set(const char *pre, const char *key, const char *post, int ms, LONG ax, LONG ay)
{
    if (ax != -2 && s_pr_at[0] == -2 && (int)(s_pr_until - GetTickCount()) > 0 && !(post && !strcmp(post, "TO ENGAGE")))   /* the melee counter cannot wait */
        return;                                               /* a banner along the top (air support) is up: it wins until it ends */
    DWORD now = GetTickCount();
    if (ms <= 0) {
        s_pr_until = now;
        return;
    }
    if (s_started) {
        EnterCriticalSection(&s_cs);
        snprintf(s_pr_pre, sizeof s_pr_pre, "%s", pre ? pre : "");
        snprintf(s_pr_key, sizeof s_pr_key, "%s", key ? key : "");
        snprintf(s_pr_post, sizeof s_pr_post, "%s", post ? post : "");
        s_pr_at[0] = ax;
        s_pr_at[1] = ay;
        LeaveCriticalSection(&s_cs);
    }
    s_pr_until = now + (DWORD)ms;
    if (s_ev)
        SetEvent(s_ev);
}

void recomp_screenfx_prompt(const char *pre, const char *key, const char *post, int ms)
{
    fx_prompt_set(pre, key, post, ms, -1, -1);
}

/* The same plate along the top of the picture (air support messages). */
void recomp_screenfx_banner(const char *pre, const char *key, const char *post, int ms)
{
    fx_prompt_set(pre, key, post, ms, -2, -2);
}

/* The same prompt pinned to a point of the picture (x, y = window fractions, 0..1; the plate sits above the point with a short stem down to it):
 * the MOUNT prompt over the ledge the gun would rest on. Call every frame while it should stay (the point moves with the camera). */
void recomp_screenfx_prompt_at(const char *pre, const char *key, const char *post, int ms, float x, float y)
{
    x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
    y = y < 0.0f ? 0.0f : y > 1.0f ? 1.0f : y;
    if ((int)(s_pr_until - GetTickCount()) > 0 && s_pr_at[0] < 0)
        return;                                               /* a centred prompt (the melee counter) is up: it wins */
    fx_prompt_set(pre, key, post, ms, (LONG)(x * 10000.0f), (LONG)(y * 10000.0f));
}

/* takes the anchored prompt away; a centred one (the melee counter) is left alone */
void recomp_screenfx_prompt_at_clear(void)
{
    if (s_pr_at[0] >= 0)
        s_pr_until = GetTickCount();
}

/* Grenade warning icons: n icons (one per live enemy grenade), xyd[3*i] = bearing in radians (0 ahead, +pi/2 to the right), xyd[3*i+1]
 * unused, xyd[3*i+2] = danger 0..1. size = icon height as a window-height fraction. Call every game frame while any exists; the icons vanish 200 ms after the last call. */
void recomp_screenfx_warn(int n, const float *xyd, float size)
{
    DWORD now = GetTickCount();
    int was_off = (int)(s_wn_until - now) <= 0, i;

    if (n > FX_WARN_MAX)
        n = FX_WARN_MAX;
    for (i = 0; i < n; i++) {
        s_wn_v[i][0] = (LONG)(xyd[3 * i] * 1000.0f);
        s_wn_v[i][1] = (LONG)(xyd[3 * i + 1] * 1000.0f);
        s_wn_v[i][2] = (LONG)(xyd[3 * i + 2] * 1000.0f);
    }
    s_wn_size = (LONG)(size * 1000.0f);
    s_wn_n = n;
    s_wn_until = now + 200;
    if (was_off && s_ev)
        SetEvent(s_ev);
}

/* ---- picture files through GDI+ (loaded at run time, nothing extra linked) ---- */
typedef struct { UINT w, h; INT stride; INT fmt; void *scan0; UINT_PTR reserved; } fx_bitmapdata;
typedef struct { INT x, y, w, h; } fx_rect;
typedef struct { UINT32 version; void *callback; BOOL no_thread; BOOL no_codecs; } fx_startup;

static uint32_t *fx_load_picture(const char *path, int *out_w, int *out_h)
{
    typedef int (WINAPI *startup_fn)(ULONG_PTR *, const fx_startup *, void *);
    typedef int (WINAPI *fromfile_fn)(const WCHAR *, void **);
    typedef int (WINAPI *dim_fn)(void *, UINT *);
    typedef int (WINAPI *lock_fn)(void *, const fx_rect *, UINT, INT, fx_bitmapdata *);
    typedef int (WINAPI *unlock_fn)(void *, fx_bitmapdata *);
    typedef int (WINAPI *dispose_fn)(void *);
    static ULONG_PTR token;
    HMODULE gp = LoadLibraryExA("gdiplus.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    startup_fn startup;
    fromfile_fn fromfile;
    dim_fn get_w, get_h;
    lock_fn lock;
    unlock_fn unlock;
    dispose_fn dispose;
    WCHAR wide[MAX_PATH], full[MAX_PATH];
    fx_startup su;
    void *bmp = NULL;
    UINT w = 0, h = 0, y;
    fx_rect rc;
    fx_bitmapdata bd;
    uint32_t *px = NULL;

    if (!gp)
        return NULL;
    startup  = (startup_fn)GetProcAddress(gp, "GdiplusStartup");
    fromfile = (fromfile_fn)GetProcAddress(gp, "GdipCreateBitmapFromFile");
    get_w    = (dim_fn)GetProcAddress(gp, "GdipGetImageWidth");
    get_h    = (dim_fn)GetProcAddress(gp, "GdipGetImageHeight");
    lock     = (lock_fn)GetProcAddress(gp, "GdipBitmapLockBits");
    unlock   = (unlock_fn)GetProcAddress(gp, "GdipBitmapUnlockBits");
    dispose  = (dispose_fn)GetProcAddress(gp, "GdipDisposeImage");
    if (!startup || !fromfile || !get_w || !get_h || !lock || !unlock || !dispose)
        return NULL;
    if (!token) {
        memset(&su, 0, sizeof su);
        su.version = 1;
        if (startup(&token, &su, NULL) != 0) {
            token = 0;
            return NULL;
        }
    }
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH) || !GetFullPathNameW(wide, MAX_PATH, full, NULL))
        return NULL;
    if (fromfile(full, &bmp) != 0 || !bmp)
        return NULL;
    get_w(bmp, &w);
    get_h(bmp, &h);
    if (w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        rc.x = 0; rc.y = 0; rc.w = (INT)w; rc.h = (INT)h;
        memset(&bd, 0, sizeof bd);
        if (lock(bmp, &rc, 1u, 0x0026200A, &bd) == 0) {     /* read, 32bpp ARGB (straight) */
            px = (uint32_t *)malloc((size_t)w * h * sizeof(uint32_t));
            if (px)
                for (y = 0; y < h; y++)
                    memcpy(px + (size_t)y * w, (const BYTE *)bd.scan0 + (ptrdiff_t)y * bd.stride, (size_t)w * sizeof(uint32_t));
            unlock(bmp, &bd);
        }
    }
    dispose(bmp);
    *out_w = (int)w;
    *out_h = (int)h;
    return px;
}

static void fx_load_all(void)
{
    static const char *k_name[FX_KINDS] = { "blood", "dirt", "rain" };
    int k, i;
    char path[MAX_PATH];
    for (k = 0; k < FX_KINDS; k++)
        for (i = 1; i <= FX_PICS; i++) {
            FxPic *p = &s_pics[k][s_npics[k]];
            snprintf(path, sizeof path, "mods\\recomp\\screenfx\\%s_%02d.png", k_name[k], i);
            p->px = fx_load_picture(path, &p->w, &p->h);
            if (p->px)
                s_npics[k]++;
        }
    fprintf(stderr, "[SCREENFX] pictures: %d blood, %d dirt, %d rain (mods/recomp/screenfx)\n", s_npics[0], s_npics[1], s_npics[2]);
}

/* ---- splatters ---- */
static unsigned fx_rng(void)
{
    static unsigned s = 0x9E3779B9u;
    s = s * 1664525u + 1013904223u;
    return s >> 8;
}

static float fx_rand(float lo, float hi)
{
    return lo + (hi - lo) * (float)(fx_rng() & 0xFFFF) / 65535.0f;
}

/* scale a straight-alpha picture to w x h (bilinear), optionally mirrored, into premultiplied 0xAARRGGBB */
static uint32_t *fx_scale(const FxPic *p, int w, int h, int flip)
{
    uint32_t *d = (uint32_t *)malloc((size_t)w * h * sizeof(uint32_t));
    int x, y;
    if (!d)
        return NULL;
    for (y = 0; y < h; y++) {
        float fy = ((float)y + 0.5f) * (float)p->h / (float)h - 0.5f;
        int y0 = (int)floorf(fy), y1;
        float wy = fy - (float)y0;
        if (y0 < 0) { y0 = 0; wy = 0.0f; }
        y1 = y0 + 1 < p->h ? y0 + 1 : p->h - 1;
        if (y0 >= p->h) y0 = y1 = p->h - 1;
        for (x = 0; x < w; x++) {
            float fx = ((float)(flip ? w - 1 - x : x) + 0.5f) * (float)p->w / (float)w - 0.5f;
            int x0 = (int)floorf(fx), x1;
            float wx = fx - (float)x0, a = 0, r = 0, g = 0, b = 0;
            int k;
            if (x0 < 0) { x0 = 0; wx = 0.0f; }
            x1 = x0 + 1 < p->w ? x0 + 1 : p->w - 1;
            if (x0 >= p->w) x0 = x1 = p->w - 1;
            for (k = 0; k < 4; k++) {
                uint32_t c = p->px[(k & 2 ? y1 : y0) * p->w + (k & 1 ? x1 : x0)];
                float cw = (k & 1 ? wx : 1.0f - wx) * (k & 2 ? wy : 1.0f - wy);
                float ca = (float)(c >> 24) * cw;
                a += ca;
                r += (float)((c >> 16) & 255) * ca;
                g += (float)((c >> 8) & 255) * ca;
                b += (float)(c & 255) * ca;
            }
            if (a <= 0.5f) {
                d[y * w + x] = 0;
            } else {
                float inv = 1.0f / a;                /* straight colour = r/a; premultiplied = colour * a / 255 */
                uint32_t pa = (uint32_t)(a + 0.5f);
                d[y * w + x] = (pa << 24)
                    | ((uint32_t)(r * inv * a / 255.0f + 0.5f) << 16)
                    | ((uint32_t)(g * inv * a / 255.0f + 0.5f) << 8)
                    | (uint32_t)(b * inv * a / 255.0f + 0.5f);
            }
        }
    }
    return d;
}

static void fx_spawn(int kind, float strength, int winw, int winh)
{
    int i, slot = -1, n = s_npics[kind];
    float mult = s_level[kind] == 1 ? 0.55f : s_level[kind] == 3 ? 1.6f : 1.0f;
    float size, str = strength < 0.15f ? 0.15f : strength > 1.0f ? 1.0f : strength;
    FxSplat *s;
    DWORD now = GetTickCount();
    if (!n || winw < 64 || winh < 64)
        return;
    if (kind == FX_RAIN) {                  /* raindrops stay under their own cap */
        int cap = s_level[FX_RAIN] == 1 ? 16 : s_level[FX_RAIN] == 3 ? FX_RAIN_CAP : 30, have = 0;
        for (i = 0; i < FX_MAX; i++)
            if (s_sp[i].on && s_sp[i].kind == FX_RAIN)
                have++;
        if (have >= cap)
            return;
    }
    for (i = 0; i < FX_MAX; i++)
        if (!s_sp[i].on) {
            slot = i;
            break;
        }
    if (slot < 0) {                         /* replace the oldest (never a raindrop for blood / dirt unless nothing else is on) */
        DWORD oldest = 0;
        if (kind == FX_RAIN)
            return;
        for (i = 0; i < FX_MAX; i++)
            if (s_sp[i].kind != FX_RAIN && now - s_sp[i].born >= oldest) {
                oldest = now - s_sp[i].born;
                slot = i;
            }
        if (slot < 0)
            slot = 0;
        free(s_sp[slot].pm);
        s_sp[slot].pm = NULL;
        s_sp[slot].on = 0;
    }
    s = &s_sp[slot];
    if (kind == FX_BLOOD)
        size = fx_rand(0.28f, 0.50f) * (0.65f + 0.5f * str) * (0.75f + 0.25f * mult);
    else if (kind == FX_RAIN)
        size = (fx_rng() % 100 < 12) ? fx_rand(0.07f, 0.12f) : fx_rand(0.018f, 0.06f);
    else
        size = fx_rand(0.70f, 1.10f) * (0.7f + 0.4f * str);
    s->w = (int)((float)winh * size);
    s->h = s->w;
    if (kind == FX_RAIN && s->w < 10)
        s->w = s->h = 10;
    if (s->w > winw * 2) s->w = s->h = winw * 2;
    s->pm = fx_scale(&s_pics[kind][fx_rng() % (unsigned)n], s->w, s->h, (int)(fx_rng() & 1));
    if (!s->pm)
        return;
    s->kind = kind;
    if (kind == FX_RAIN) {
        /* A raindrop can land anywhere on the glass, a little more often towards the edges (rejection sampling), and it
         * keeps the middle usable: the density there is a quarter of the edge's. */
        for (i = 0; i < 12; i++) {
            float u, v, e, k;
            s->xf = fx_rand(0.01f, 0.99f);
            s->yf = fx_rand(0.01f, 0.99f);
            u = (s->xf - 0.5f) * 2.0f;
            v = (s->yf - 0.5f) * 2.0f;
            e = sqrtf(u * u + v * v);
            k = e <= 0.30f ? 0.0f : e >= 0.95f ? 1.0f : (e - 0.30f) / 0.65f;
            k = k * k * (3.0f - 2.0f * k);
            if (fx_rand(0.0f, 1.0f) < 0.25f + 0.75f * k)
                break;
        }
        s->born = now;
        s->life = (DWORD)(fx_rand(4500.0f, 9500.0f) * (mult < 1.0f ? 0.8f : 1.0f));
        s->peak = fx_rand(0.55f, 0.95f);
        /* most beads sit still; about a quarter run down the glass a short way (bigger ones further) at constant speed:
         * 2.5-7% of the window height per second, starting after the drop has sat a while */
        s->drip = (fx_rng() % 100 < 25) ? fx_rand(0.04f, 0.20f) * (0.6f + (float)s->w / (float)winh * 6.0f) : 0.0f;
        if (s->drip > 0.35f) s->drip = 0.35f;
        s->sa = fx_rand(0.08f, 0.30f);
        s->sb = s->sa + s->drip / fx_rand(0.025f, 0.07f) * 1000.0f / (float)s->life;
        if (s->sb > 0.95f) {                /* not enough life left for the whole run: shorten it, same speed */
            s->drip *= (0.95f - s->sa) / (s->sb - s->sa);
            s->sb = 0.95f;
        }
        s->on = 1;
        return;
    }
    {   /* whatever the picture is, it never ends in a hard edge: its outer 10% fades to nothing on every side */
        int fx, fy, band = s->w / 10 > 1 ? s->w / 10 : 1;
        for (fy = 0; fy < s->h; fy++)
            for (fx = 0; fx < s->w; fx++) {
                int m = fx < s->w - 1 - fx ? fx : s->w - 1 - fx, m2 = fy < s->h - 1 - fy ? fy : s->h - 1 - fy;
                uint32_t p = s->pm[fy * s->w + fx], a;
                float k;
                if (m2 < m) m = m2;
                if (m >= band || !(p >> 24))
                    continue;
                k = (float)m / (float)band;
                k = k * k * (3.0f - 2.0f * k);
                a = (uint32_t)(k * 256.0f);
                s->pm[fy * s->w + fx] = ((((p >> 24) * a) >> 8) << 24) | (((((p >> 16) & 255) * a) >> 8) << 16)
                                      | (((((p >> 8) & 255) * a) >> 8) << 8) | ((((p & 255) * a) >> 8));
            }
    }
    /* The middle of the view stays clear: the centre of a splatter sits in a band along the left / right edge (or the top /
     * bottom edge), and whatever still reaches inward is faded out by an elliptical mask over the middle of the screen. */
    if (fx_rng() % 10 < 7) {
        s->xf = (fx_rng() & 1) ? fx_rand(0.03f, 0.18f) : fx_rand(0.82f, 0.97f);
        s->yf = fx_rand(0.12f, 0.88f);
    } else {
        s->xf = fx_rand(0.08f, 0.92f);
        s->yf = (fx_rng() & 1) ? fx_rand(0.05f, 0.18f) : fx_rand(0.82f, 0.95f);
    }
    {
        const float e0 = kind == FX_BLOOD ? 0.50f : 0.42f, e1 = kind == FX_BLOOD ? 0.86f : 0.95f;
        int mx, my, ox = (int)(s->xf * (float)winw) - s->w / 2, oy = (int)(s->yf * (float)winh) - s->h / 2;
        for (my = 0; my < s->h; my++) {
            float v = ((float)(oy + my) / (float)winh - 0.5f) * 2.0f;
            for (mx = 0; mx < s->w; mx++) {
                float u = ((float)(ox + mx) / (float)winw - 0.5f) * 2.0f;
                float e = sqrtf(u * u + v * v), k;
                uint32_t p = s->pm[my * s->w + mx], a;
                if (e >= e1 || !(p >> 24))
                    continue;
                k = e <= e0 ? 0.0f : (e - e0) / (e1 - e0);
                k = k * k * (3.0f - 2.0f * k);
                a = (uint32_t)(k * 256.0f);
                s->pm[my * s->w + mx] = ((((p >> 24) * a) >> 8) << 24) | (((((p >> 16) & 255) * a) >> 8) << 16)
                                      | (((((p >> 8) & 255) * a) >> 8) << 8) | ((((p & 255) * a) >> 8));
            }
        }
    }
    s->born = now;
    if (kind == FX_BLOOD) {
        s->life = (DWORD)(4200.0f * (0.8f + 0.25f * mult));
        s->peak = (0.78f + 0.2f * str) * (mult < 1.0f ? 0.8f : 1.0f);
        s->drip = fx_rand(0.05f, 0.10f);
    } else {
        s->life = (DWORD)(4600.0f * (0.85f + 0.2f * mult));
        s->peak = (0.55f + 0.3f * str) * (mult < 1.0f ? 0.8f : 1.0f);
        s->drip = fx_rand(0.015f, 0.04f);
    }
    if (s->peak > 1.0f) s->peak = 1.0f;
    s->on = 1;
}

static float fx_factor(const FxSplat *s, DWORD now)
{
    float t = (float)(now - s->born) / (float)s->life;
    float hold = s->kind == FX_RAIN ? 0.62f : 0.40f;
    if (t >= 1.0f)
        return 0.0f;
    if (t < 0.04f)
        return t / 0.04f;
    if (t < hold)
        return 1.0f;
    t = (t - hold) / (1.0f - hold);
    return powf(1.0f - t, 1.6f);
}

static void fx_over(uint32_t *d, uint32_t s)
{
    uint32_t ia = 255u - (s >> 24), out = 0, sh;
    for (sh = 0; sh < 32; sh += 8) {
        uint32_t v = ((s >> sh) & 255u) + ((((*d >> sh) & 255u) * ia + 127u) / 255u);
        out |= (v > 255u ? 255u : v) << sh;
    }
    *d = out;
}

/* Premultiplied 0xAARRGGBB: a dark frame, an empty see-through channel and the yellow fill. */
static void fx_bar(uint32_t *bits, int W, int H, RECT *dirty)
{
    int l = (int)((float)s_bar_v[0] * (float)W * 0.001f), t = (int)((float)s_bar_v[1] * (float)H * 0.001f);
    int r = (int)((float)s_bar_v[2] * (float)W * 0.001f), b = (int)((float)s_bar_v[3] * (float)H * 0.001f);
    int bd = H >= 900 ? 3 : 2, fill_r, x, y;

    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > W) r = W;
    if (b > H) b = H;
    if (r - l <= 2 * bd || b - t <= 2 * bd)
        return;
    fill_r = l + bd + (int)((float)(r - l - 2 * bd) * (float)s_bar_v[4] * 0.001f + 0.5f);
    int fill_t = b - bd - (int)((float)(b - t - 2 * bd) * (float)s_bar_v[4] * 0.001f + 0.5f);
    int vertical = (b - t) > (r - l);

    for (y = t; y < b; y++)
        for (x = l; x < r; x++) {
            uint32_t c;
            if (x < l + bd || x >= r - bd || y < t + bd || y >= b - bd)
                c = 0xE6242424u;
            else if (vertical ? (y >= fill_t) : (x < fill_r))
                c = 0xFFD3D3D3u; // Light Grey (matches stance icons)
            else
                c = 0x96000000u;
            fx_over(&bits[(size_t)y * W + x], c);
        }
    if (l < dirty->left) dirty->left = l;
    if (t < dirty->top) dirty->top = t;
    if (r > dirty->right) dirty->right = r;
    if (b > dirty->bottom) dirty->bottom = b;
}

/* seven-segment digits: bits a(top) b(top right) c(bottom right) d(bottom) e(bottom left) f(top left) g(middle) */
static const unsigned char k_seg[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

static void fx_rect_fill(uint32_t *bits, int W, int H, int x0, int y0, int x1, int y1, uint32_t c, RECT *dirty)
{
    int x, y;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
            fx_over(&bits[(size_t)y * W + x], c);
    if (x0 < dirty->left) dirty->left = x0;
    if (y0 < dirty->top) dirty->top = y0;
    if (x1 > dirty->right) dirty->right = x1;
    if (y1 > dirty->bottom) dirty->bottom = y1;
}

static void fx_digit(uint32_t *bits, int W, int H, int x, int y, int dh, int d, uint32_t c, RECT *dirty)
{
    int t = dh / 7 > 2 ? dh / 7 : 2, dw = dh / 2, m = dh / 2;
    unsigned sg = k_seg[d];
    if (sg & 1)   fx_rect_fill(bits, W, H, x, y, x + dw, y + t, c, dirty);
    if (sg & 2)   fx_rect_fill(bits, W, H, x + dw - t, y, x + dw, y + m, c, dirty);
    if (sg & 4)   fx_rect_fill(bits, W, H, x + dw - t, y + m, x + dw, y + dh, c, dirty);
    if (sg & 8)   fx_rect_fill(bits, W, H, x, y + dh - t, x + dw, y + dh, c, dirty);
    if (sg & 16)  fx_rect_fill(bits, W, H, x, y + m, x + t, y + dh, c, dirty);
    if (sg & 32)  fx_rect_fill(bits, W, H, x, y, x + t, y + m, c, dirty);
    if (sg & 64)  fx_rect_fill(bits, W, H, x, y + m - t / 2, x + dw, y + m - t / 2 + t, c, dirty);
}

/* The grenade countdown: a small disc at the side of the screen with the whole seconds left inside. White, yellow from 3 s,
 * red from 1.5 s. Position / size come from recomp_screenfx_timer (x, y = centre, h = diameter as window fractions). */
static void fx_timer(uint32_t *bits, int W, int H, RECT *dirty)
{
    float cx = (float)s_tm_v[0] * (float)W * 0.001f, cy = (float)s_tm_v[1] * (float)H * 0.001f;
    float rad = (float)s_tm_v[2] * (float)H * 0.001f * 0.5f;
    int tenths = (int)s_tm_val, x, y, x0, y0, x1, y1, dh, secs;
    uint32_t col, ink = 0xFF1A1A1Au;

    if (rad < 8.0f || tenths < 0)
        return;
    col = tenths > 30 ? 0xFFF5F5F5u : tenths > 15 ? 0xFFFFD21Eu : 0xFFE62828u;
    x0 = (int)(cx - rad - 3); y0 = (int)(cy - rad - 3); x1 = (int)(cx + rad + 3); y1 = (int)(cy + rad + 3);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy);
            float cov = rad - d + 0.5f, a;
            uint32_t c;
            if (cov <= 0.0f)
                continue;
            if (cov > 1.0f)
                cov = 1.0f;
            c = d > rad - 3.0f ? 0xFF202020u : col;             /* thin dark rim */
            a = cov;
            fx_over(&bits[(size_t)y * W + x], ((uint32_t)(a * 235.0f) << 24)
                | ((((c >> 16) & 255u) * (uint32_t)(a * 235.0f) / 255u) << 16)
                | ((((c >> 8) & 255u) * (uint32_t)(a * 235.0f) / 255u) << 8)
                | (((c & 255u) * (uint32_t)(a * 235.0f) / 255u)));
        }
    if (x0 < dirty->left) dirty->left = x0;
    if (y0 < dirty->top) dirty->top = y0;
    if (x1 > dirty->right) dirty->right = x1;
    if (y1 > dirty->bottom) dirty->bottom = y1;
    secs = (tenths + 9) / 10;
    if (secs > 9)
        secs = 9;
    dh = (int)(rad * 1.0f);
    fx_digit(bits, W, H, (int)(cx - (float)dh * 0.25f), (int)(cy - (float)dh * 0.5f), dh, secs, ink, dirty);
}

/* The rounds-left number over the overheat icon: seven-segment digits on a dark plate. White, yellow under 30, red under 10 and blinking at 0. */
static void fx_rounds(uint32_t *bits, int W, int H, DWORD now, RECT *dirty)
{
    float cx = (float)s_rd_v[0] * 0.0001f * (float)W, cy = (float)s_rd_v[1] * 0.0001f * (float)H, hh = (float)s_rd_v[2] * 0.0001f * (float)H;
    int left = (int)s_rd_v[3], nd, i, dh, dw, gap, total, x0, y0, pad;
    char num[8];
    uint32_t col;
    if (hh < 8.0f)
        return;
    if (left > 999)
        left = 999;
    col = left > 30 ? 0xFFF5F5F5u : left > 10 ? 0xFFFFD21Eu : 0xFFE62828u;
    if (left == 0 && ((now / 300u) & 1u))
        col = 0xFF801010u;
    snprintf(num, sizeof num, "%d", left);
    nd = (int)strlen(num);
    dh = (int)hh;
    dw = dh / 2;
    gap = dh / 5 > 2 ? dh / 5 : 2;
    pad = dh / 4 > 3 ? dh / 4 : 3;
    total = nd * dw + (nd - 1) * gap;
    x0 = (int)(cx - (float)total * 0.5f);
    y0 = (int)(cy - (float)dh * 0.5f);
    fx_rect_fill(bits, W, H, x0 - pad, y0 - pad, x0 + total + pad, y0 + dh + pad, 0xB4000000u, dirty);
    for (i = 0; i < nd; i++)
        fx_digit(bits, W, H, x0 + i * (dw + gap), y0, dh, num[i] - '0', col, dirty);
}

/* The air strike countdown: a small fighter seen from above and M:SS on a dark plate. */
static void fx_strike(uint32_t *bits, int W, int H, RECT *dirty)
{
    float cx = (float)s_st_v[0] * 0.0001f * (float)W, cy = (float)s_st_v[1] * 0.0001f * (float)H, hh = (float)s_st_v[2] * 0.0001f * (float)H;
    int secs = (int)s_st_v[3], nd, i, dh, dw, gap, dot, total, x0, y0, pad, x, mid, half;
    char num[8];
    if (hh < 8.0f)
        return;
    snprintf(num, sizeof num, "%d%02d", secs / 60, secs % 60);
    nd = (int)strlen(num);
    dh = (int)hh;
    dw = dh / 2;
    gap = dh / 6 > 2 ? dh / 6 : 2;
    dot = dh / 7 > 2 ? dh / 7 : 2;
    pad = dh / 4 > 3 ? dh / 4 : 3;
    total = dh + 2 * gap + nd * dw + (nd - 1) * gap + dot + gap;
    x0 = (int)(cx - (float)total * 0.5f);
    y0 = (int)(cy - (float)dh * 0.5f);
    fx_rect_fill(bits, W, H, x0 - pad, y0 - pad, x0 + total + pad, y0 + dh + pad, 0x96000000u, dirty);
    mid = x0 + dh / 2;                                                                  /* the fighter: body, wings, tail */
    half = dh / 12 > 1 ? dh / 12 : 1;
    fx_rect_fill(bits, W, H, mid - half, y0, mid + half, y0 + dh, 0xFFE8C45Au, dirty);
    fx_rect_fill(bits, W, H, x0, y0 + dh * 30 / 100, x0 + dh, y0 + dh * 50 / 100, 0xFFE8C45Au, dirty);
    fx_rect_fill(bits, W, H, mid - dh / 4, y0 + dh * 80 / 100, mid + dh / 4, y0 + dh * 92 / 100, 0xFFE8C45Au, dirty);
    x = x0 + dh + 2 * gap;
    for (i = 0; i < nd; i++) {
        if (i == nd - 2) {                                                              /* the colon */
            fx_rect_fill(bits, W, H, x, y0 + dh * 25 / 100, x + dot, y0 + dh * 25 / 100 + dot, 0xFFF5F5F5u, dirty);
            fx_rect_fill(bits, W, H, x, y0 + dh * 65 / 100, x + dot, y0 + dh * 65 / 100 + dot, 0xFFF5F5F5u, dirty);
            x += dot + gap;
        }
        fx_digit(bits, W, H, x, y0, dh, num[i] - '0', 0xFFF5F5F5u, dirty);
        x += dw + gap;
    }
}

/* One warning triangle: yellow body, dark rim, dark exclamation mark. Turns orange then red as the grenade gets close to blowing
 * (danger 0..1) and pulses faster. Edge coverage is anti-aliased with the signed distance to the three sides. */
static void fx_warn_one(uint32_t *bits, int W, int H, float cx, float cy, float sz, float danger, DWORD now, RECT *dirty)
{
    float hw = sz * 0.58f, top = cy - sz * 0.55f, bot = cy + sz * 0.45f;      /* half base width, apex y, base y */
    float pulse = 0.85f + 0.15f * sinf((float)(now % 100000u) * (0.012f + 0.02f * danger));
    int x0 = (int)(cx - hw - 3), x1 = (int)(cx + hw + 3), y0 = (int)(top - 3), y1 = (int)(bot + 3), x, y;
    float len = sqrtf((hw * 2.0f) * (hw * 2.0f) / 4.0f + (bot - top) * (bot - top));   /* length of a slanted side */
    float nx = (bot - top) / len, ny = hw / len;                             /* outward normal of the right side (left mirrored) */
    uint32_t r = 255u, g = (uint32_t)(210.0f - 150.0f * danger), b = 30u;
    int ex = (int)(sz * 0.07f) > 1 ? (int)(sz * 0.07f) : 1;

    if (sz < 10.0f)
        return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) {
            float px = (float)x + 0.5f - cx, py = (float)y + 0.5f - cy;
            float dr = px * nx - (py - (top - cy)) * ny;                        /* signed distance to the right side, > 0 outside */
            float dl = -px * nx - (py - (top - cy)) * ny;
            float db = (float)y + 0.5f - bot;
            float d = dr > dl ? dr : dl, cov, a, edge;
            uint32_t col, al;
            /* the apex: the two slanted sides meet at (cx, top), the sides above it are covered by both tests already */
            if (db > d) d = db;
            if (py < top - cy)
                d = 1.0f;
            cov = 0.5f - d;
            if (cov <= 0.0f)
                continue;
            if (cov > 1.0f)
                cov = 1.0f;
            edge = -d;
            col = edge < sz * 0.07f ? 0x202020u : ((r << 16) | (g << 8) | b);
            a = cov * 0.92f * pulse;
            al = (uint32_t)(a * 255.0f);
            fx_over(&bits[(size_t)y * W + x], (al << 24) | ((((col >> 16) & 255u) * al / 255u) << 16) | ((((col >> 8) & 255u) * al / 255u) << 8)
                    | ((col & 255u) * al / 255u));
        }
    {   /* exclamation mark: a bar and a dot */
        int bx0 = (int)(cx - (float)ex), bx1 = (int)(cx + (float)ex);
        int by0 = (int)(cy - sz * 0.18f), by1 = (int)(cy + sz * 0.10f), dy0 = (int)(cy + sz * 0.17f), dy1 = dy0 + ex * 2;
        fx_rect_fill(bits, W, H, bx0, by0, bx1, by1, 0xF0141414u, dirty);
        fx_rect_fill(bits, W, H, bx0, dy0, bx1, dy1, 0xF0141414u, dirty);
    }
    if (x0 < dirty->left) dirty->left = x0;
    if (y0 < dirty->top) dirty->top = y0;
    if (x1 > dirty->right) dirty->right = x1;
    if (y1 > dirty->bottom) dirty->bottom = y1;
}

static void fx_warn(uint32_t *bits, int W, int H, DWORD now, RECT *dirty)
{
    int i, n = (int)s_wn_n;
    float sz = (float)s_wn_size * (float)H * 0.001f;
    if (n > FX_WARN_MAX)
        n = FX_WARN_MAX;
    for (i = 0; i < n; i++) {        /* the icon sits on a ring round the screen centre, at the bearing of its grenade (0 = ahead, +90 deg = right) */
        float th = (float)s_wn_v[i][0] * 0.001f, ring = 0.30f * (float)H;
        fx_warn_one(bits, W, H, (float)W * 0.5f + ring * sinf(th), (float)H * 0.5f - ring * cosf(th), sz, (float)s_wn_v[i][2] * 0.001f, now, dirty);
    }
}

/* a 5x7 pixel font, only the letters the fire mode words need: A U T O B R S E I N G L (rows top to bottom, bit 4 = left) */
static const unsigned char *fx_glyph(char ch)
{
    static const unsigned char k_az[26][7] = {
        { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E },   /* A B */
        { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E }, { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E },   /* C D */
        { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 },   /* E F */
        { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E }, { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },   /* G H */
        { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C },   /* I J */
        { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },   /* K L */
        { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 }, { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 },   /* M N */
        { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 },   /* O P */
        { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D }, { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },   /* Q R */
        { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },   /* S T */
        { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 },   /* U V */
        { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A }, { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 },   /* W X */
        { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 }, { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F },   /* Y Z */
    };
    static const unsigned char k_09[10][7] = {
        { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },   /* 0 1 */
        { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E },   /* 2 3 */
        { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },   /* 4 5 */
        { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },   /* 6 7 */
        { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },   /* 8 9 */
    };
    static const unsigned char g_dash[7] = { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 };
    static const unsigned char g_plus[7] = { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 };
    if (ch >= 'a' && ch <= 'z')
        ch = (char)(ch - 32);
    if (ch >= 'A' && ch <= 'Z')
        return k_az[ch - 'A'];
    if (ch >= '0' && ch <= '9')
        return k_09[ch - '0'];
    if (ch == '-')
        return g_dash;
    if (ch == '+')
        return g_plus;
    return NULL;
}

static uint32_t fx_scale_argb(uint32_t c, int k)         /* a premultiplied colour faded by k/256 */
{
    return ((((c >> 24) & 255u) * (uint32_t)k >> 8) << 24) | ((((c >> 16) & 255u) * (uint32_t)k >> 8) << 16)
         | ((((c >> 8) & 255u) * (uint32_t)k >> 8) << 8) | (((c & 255u) * (uint32_t)k) >> 8);
}

/* One bullet standing upright, centre x, bottom y: a light case with a copper tip. */
static void fx_bullet(uint32_t *bits, int W, int H, int cx, int by, int bw, int bh, int k, RECT *dirty)
{
    int tip = bh * 2 / 5;
    fx_rect_fill(bits, W, H, cx - bw / 2, by - bh + tip, cx + (bw + 1) / 2, by, fx_scale_argb(0xFFE6E6E6u, k), dirty);
    fx_rect_fill(bits, W, H, cx - bw / 2, by - bh + tip / 2, cx + (bw + 1) / 2, by - bh + tip, fx_scale_argb(0xFFD08A2Eu, k), dirty);
    fx_rect_fill(bits, W, H, cx - bw / 2 + bw / 4, by - bh, cx + (bw + 1) / 2 - bw / 4, by - bh + tip / 2, fx_scale_argb(0xFFD08A2Eu, k), dirty);
}

/* The fire mode badge, bottom centre: 5 bullets + AUTO (green), 3 bullets + BURST (yellow), 1 bullet + SINGLE (white). */
static void fx_firemode(uint32_t *bits, int W, int H, DWORD now, RECT *dirty)
{
    static const char *const k_name[3] = { "AUTO", "BURST", "SINGLE" };
    static const int k_n[3] = { 5, 3, 1 };
    static const uint32_t k_col[5] = { 0xFF5CD65Cu, 0xFFFFD21Eu, 0xFFF5F5F5u, 0xFFCFE3F2u, 0xFF8FD0FFu };
    int mode = (int)s_fm_mode, left = (int)(s_fm_until - now), k = 256, n, u, bh, bw, gap, pad, tw, iw, total, x0, y0, x, i;
    const char *name;
    char smk[16];
    if (mode < 0 || mode > 4 || left <= 0)
        return;
    if (left < 400)
        k = left * 256 / 400;
    if (mode == 3) {                                        /* smoke grenades carried: "SMOKE 2" and that many canisters */
        snprintf(smk, sizeof smk, "SMOKE %d", (int)s_fm_n);
        name = smk;
        n = (int)s_fm_n > 5 ? 5 : (int)s_fm_n;
    } else {
        name = mode == 4 ? "MOUNTED" : k_name[mode];
        n = mode == 4 ? 0 : k_n[mode];
    }
    if (s_fm_xf[3] <= 0)                                    /* Customize HUD: hidden */
        return;
    bh = (int)((float)H * 0.062f * (float)s_fm_xf[2] * 0.001f);
    if (bh < 24)
        return;
    k = k * (int)s_fm_xf[3] / 1000;
    u = bh / 11 > 2 ? bh / 11 : 2;                         /* one pixel of the font */
    bw = bh / 8 > 3 ? bh / 8 : 3;                          /* a bullet's width */
    gap = bw / 2 + 2;
    pad = bh / 4;
    iw = 5 * (bw + gap) - gap;                             /* the icon slot is always five bullets wide: the word never jumps */
    tw = (int)strlen(name) * 6 * u - u;
    total = pad + iw + pad + tw + pad;
    x0 = (W - total) / 2 + (int)((float)s_fm_xf[0] * 0.001f * (float)W);
    y0 = (int)((float)H * (0.80f + 0.031f) + (float)s_fm_xf[1] * 0.001f * (float)H) - bh / 2;           /* centre of the default plate, moved */
    fx_rect_fill(bits, W, H, x0, y0, x0 + total, y0 + bh, fx_scale_argb(0xB4000000u, k), dirty);          /* dark plate, thin light rim */
    fx_rect_fill(bits, W, H, x0, y0, x0 + total, y0 + 2, fx_scale_argb(0xE6242424u, k), dirty);
    fx_rect_fill(bits, W, H, x0, y0 + bh - 2, x0 + total, y0 + bh, fx_scale_argb(0xE6242424u, k), dirty);
    fx_rect_fill(bits, W, H, x0, y0, x0 + 2, y0 + bh, fx_scale_argb(0xE6242424u, k), dirty);
    fx_rect_fill(bits, W, H, x0 + total - 2, y0, x0 + total, y0 + bh, fx_scale_argb(0xE6242424u, k), dirty);
    x = x0 + pad + (5 - n) * (bw + gap) / 2;               /* the bullets sit centred in their slot */
    for (i = 0; i < n; i++, x += bw + gap) {
        if (mode == 3) {                                     /* a canister: grey body, orange band, dark cap */
            int cx = x + bw / 2, by = y0 + bh - bh / 8, ch = bh * 3 / 4, hw = bw * 3 / 4 > 2 ? bw * 3 / 4 : 2;
            fx_rect_fill(bits, W, H, cx - hw, by - ch + ch / 6, cx + hw, by, fx_scale_argb(0xFF9AA0A4u, k), dirty);
            fx_rect_fill(bits, W, H, cx - hw, by - ch / 2 - ch / 8, cx + hw, by - ch / 2 + ch / 8, fx_scale_argb(0xFFE8841Cu, k), dirty);
            fx_rect_fill(bits, W, H, cx - hw / 2, by - ch, cx + hw / 2, by - ch + ch / 6, fx_scale_argb(0xFF4A4E50u, k), dirty);
        } else
            fx_bullet(bits, W, H, x + bw / 2, y0 + bh - bh / 8, bw, bh * 3 / 4, k, dirty);
    }
    if (mode == 4) {                                        /* mounted: a gun barrel resting on a ledge */
        int lx0 = x0 + pad, lx1 = x0 + pad + iw, ly = y0 + bh - bh / 4;
        fx_rect_fill(bits, W, H, lx0, ly, lx1, y0 + bh - bh / 8, fx_scale_argb(0xFF9AA0A4u, k), dirty);                               /* the ledge */
        fx_rect_fill(bits, W, H, lx0 + iw / 8, ly - bh / 7 - 1, lx1 - iw / 12, ly, fx_scale_argb(0xFFE8E8E8u, k), dirty);             /* the barrel on it */
        fx_rect_fill(bits, W, H, lx0 + iw / 8, ly - bh / 3, lx0 + iw / 8 + iw / 5, ly - bh / 7 - 1, fx_scale_argb(0xFFE8E8E8u, k), dirty);   /* the sight */
    }
    x = x0 + pad + iw + pad;
    for (i = 0; name[i]; i++, x += 6 * u) {
        const unsigned char *g = fx_glyph(name[i]);
        int r, c;
        if (!g)
            continue;
        for (r = 0; r < 7; r++)
            for (c = 0; c < 5; c++)
                if (g[r] & (0x10 >> c))
                    fx_rect_fill(bits, W, H, x + c * u, y0 + (bh - 7 * u) / 2 + r * u, x + (c + 1) * u,
                                 y0 + (bh - 7 * u) / 2 + (r + 1) * u, fx_scale_argb(k_col[mode], k), dirty);
    }
}

/* ---- the weight indicator (Recomp Settings "Weight"): a kettlebell that goes green -> yellow -> red with the load, and the kilograms ---- */
static uint32_t fx_wt_pm(uint32_t col, float a)           /* straight 0xRRGGBB at coverage a -> premultiplied 0xAARRGGBB */
{
    uint32_t A = (uint32_t)(a * 255.0f + 0.5f);
    if (A > 255u) A = 255u;
    return (A << 24) | ((((col >> 16) & 255u) * A / 255u) << 16) | ((((col >> 8) & 255u) * A / 255u) << 8) | ((col & 255u) * A / 255u);
}

/* coverage (0..1) of the kettlebell at a pixel, grown by e pixels (the dark rim): round body, a ring handle above it, a flat base */
static float fx_wt_shape(float px, float py, float ix, float iy, float hh, float e)
{
    float dx = px - ix, dy = py - (iy + 0.14f * hh), c1, c2, c3, rx, ry, rd, bx, by, c;
    c1 = 0.34f * hh + e - sqrtf(dx * dx + dy * dy) + 0.5f;
    rx = px - ix; ry = py - (iy - 0.14f * hh);
    rd = fabsf(sqrtf(rx * rx + ry * ry) - 0.20f * hh);
    c2 = 0.055f * hh + e - rd + 0.5f;
    bx = fabsf(px - ix) - 0.27f * hh; by = fabsf(py - (iy + 0.46f * hh)) - 0.04f * hh;
    c3 = e - (bx > by ? bx : by) + 0.5f;
    c = c1 > c2 ? c1 : c2;
    if (c3 > c) c = c3;
    return c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
}

static void fx_wt_text(uint32_t *bits, int W, int H, int x, int y, int u, const char *s, uint32_t col, int k, RECT *dirty)
{
    int pass, i, r, c, sh = u / 2 > 1 ? u / 2 : 1;
    for (pass = 0; pass < 2; pass++) {                       /* the shadow first, then the letters */
        int xx = x + (pass ? 0 : sh), yy = y + (pass ? 0 : sh);
        for (i = 0; s[i]; i++, xx += 6 * u) {
            const unsigned char *g = fx_glyph(s[i]);
            if (!g)
                continue;
            for (r = 0; r < 7; r++)
                for (c = 0; c < 5; c++)
                    if (g[r] & (0x10 >> c))
                        fx_rect_fill(bits, W, H, xx + c * u, yy + r * u, xx + (c + 1) * u, yy + (r + 1) * u,
                                     pass ? fx_scale_argb(col, k) : fx_scale_argb(0xC0000000u, k), dirty);
        }
    }
}

static void fx_weight(uint32_t *bits, int W, int H, RECT *dirty)
{
    float cx = (float)s_wt_v[0] * 0.0001f * (float)W, cy = (float)s_wt_v[1] * 0.0001f * (float)H, hh = (float)s_wt_v[2] * 0.0001f * (float)H;
    float load = (float)s_wt_v[3] * 0.001f, t, rim, ix, iy;
    int kg = (int)((float)s_wt_v[4] * 0.1f + 0.5f), k = (int)((float)s_wt_v[5] * 0.256f), r, g, b, u, u2, nw, kw, gap, iw, total, x, y, x0, y0, x1, y1;
    uint32_t col;
    char num[12];
    if (hh < 12.0f || k <= 0)
        return;
    if (k > 256) k = 256;
    if (load < 0.5f) { t = load * 2.0f; r = (int)(92 + 163 * t); g = (int)(214 - 4 * t); b = (int)(92 - 62 * t); }
    else { t = (load - 0.5f) * 2.0f; r = (int)(255 - 25 * t); g = (int)(210 - 170 * t); b = (int)(30 + 10 * t); }
    col = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    snprintf(num, sizeof num, "%d", kg < 0 ? 0 : kg > 999 ? 999 : kg);
    u = (int)(hh / 11.0f) > 2 ? (int)(hh / 11.0f) : 2;       /* a pixel of the number's font */
    u2 = u * 6 / 10 > 1 ? u * 6 / 10 : 1;                    /* ... of the small "KG" */
    nw = (int)strlen(num) * 6 * u - u;
    kw = 2 * 6 * u2 - u2;
    gap = u * 2;
    iw = (int)(hh * 0.70f);
    total = iw + gap + nw + u + kw;
    x = (int)(cx - (float)total * 0.5f);
    ix = (float)x + (float)iw * 0.5f;
    iy = cy;
    rim = hh * 0.035f > 1.0f ? hh * 0.035f : 1.0f;
    x0 = (int)(ix - 0.40f * hh - rim - 1.0f); x1 = (int)(ix + 0.40f * hh + rim + 1.0f);
    y0 = (int)(iy - 0.42f * hh - rim - 1.0f); y1 = (int)(iy + 0.52f * hh + rim + 1.0f);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (y = y0; y < y1; y++)
        for (int xx = x0; xx < x1; xx++) {
            float px = (float)xx + 0.5f, py = (float)y + 0.5f, co = fx_wt_shape(px, py, ix, iy, hh, rim), ci;
            if (co <= 0.0f)
                continue;
            ci = fx_wt_shape(px, py, ix, iy, hh, 0.0f);
            fx_over(&bits[(size_t)y * W + xx], fx_wt_pm(0x101010u, co * 0.85f * (float)k / 256.0f));
            if (ci > 0.0f)
                fx_over(&bits[(size_t)y * W + xx], fx_wt_pm(col & 0xFFFFFFu, ci * (float)k / 256.0f));
        }
    if (x0 < dirty->left) dirty->left = x0;
    if (y0 < dirty->top) dirty->top = y0;
    if (x1 > dirty->right) dirty->right = x1;
    if (y1 > dirty->bottom) dirty->bottom = y1;
    x += iw + gap;
    fx_wt_text(bits, W, H, x, (int)(cy - 3.5f * (float)u), u, num, col, k, dirty);
    fx_wt_text(bits, W, H, x + nw + u, (int)(cy + 3.5f * (float)u) - 7 * u2, u2, "KG", 0xFFE6E6E6u, k, dirty);
}

/* ---- the prompt text: a real font (Segoe UI bold, smoothed) drawn through GDI into a small mask, then blended into the overlay ---- */
static HFONT s_pr_font;
static int s_pr_font_h, s_pr_font_face;
static int s_pr_face;                                         /* 0 = Impact (the game's HD font), 1 = Arial bold (the letter on the key cap, as the menu key icons) */
static HFONT fx_pr_font(int h)
{
    if (!s_pr_font || s_pr_font_h != h || s_pr_font_face != s_pr_face) {
        if (s_pr_font)
            DeleteObject(s_pr_font);
        s_pr_font = s_pr_face ? CreateFontA(-h, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                            DEFAULT_PITCH | FF_SWISS, "Arial")
                              : CreateFontA(-h, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                            DEFAULT_PITCH | FF_SWISS, "Impact");
        s_pr_font_h = h;
        s_pr_font_face = s_pr_face;
    }
    return s_pr_font;
}
static SIZE fx_gtext_size(const char *t, int h)
{
    SIZE sz = { 0, h };
    HDC dc;
    HGDIOBJ old;
    if (!t[0])
        return sz;
    dc = CreateCompatibleDC(NULL);
    old = SelectObject(dc, fx_pr_font(h));
    GetTextExtentPoint32A(dc, t, (int)strlen(t), &sz);
    SelectObject(dc, old);
    DeleteDC(dc);
    return sz;
}
/* draws t with its top-left at x, y; the colour col (0xRRGGBB) at strength k/256 */
static void fx_gtext(uint32_t *bits, int W, int H, int x, int y, int h, const char *t, uint32_t col, int k, RECT *dirty)
{
    SIZE sz = fx_gtext_size(t, h);
    BITMAPINFO bi;
    HDC dc;
    HBITMAP bmp, old;
    HGDIOBJ oldf;
    uint32_t *px = NULL;
    int tw = sz.cx + 4, th = sz.cy, r, c;
    if (!t[0] || tw < 2 || th < 2)
        return;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = tw;
    bi.bmiHeader.biHeight = -th;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    dc = CreateCompatibleDC(NULL);
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    if (!bmp || !px) {
        DeleteDC(dc);
        return;
    }
    old = (HBITMAP)SelectObject(dc, bmp);
    oldf = SelectObject(dc, fx_pr_font(h));
    memset(px, 0, (size_t)tw * (size_t)th * 4u);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    TextOutA(dc, 2, 0, t, (int)strlen(t));
    GdiFlush();
    for (r = 0; r < th; r++) {
        int dy = y + r;
        if (dy < 0 || dy >= H)
            continue;
        for (c = 0; c < tw; c++) {
            int dx = x - 2 + c, a = (int)(px[r * tw + c] & 0xFFu) * k >> 8;
            uint32_t d, sr, sg, sb;
            if (!a || dx < 0 || dx >= W)
                continue;
            d = bits[dy * W + dx];
            sr = ((col >> 16) & 255u) * (uint32_t)a / 255u;
            sg = ((col >> 8) & 255u) * (uint32_t)a / 255u;
            sb = (col & 255u) * (uint32_t)a / 255u;
            sr += ((d >> 16) & 255u) * (uint32_t)(255 - a) / 255u;
            sg += ((d >> 8) & 255u) * (uint32_t)(255 - a) / 255u;
            sb += (d & 255u) * (uint32_t)(255 - a) / 255u;
            a = a + (int)((d >> 24) & 255u) * (255 - a) / 255;
            bits[dy * W + dx] = ((uint32_t)a << 24) | (sr << 16) | (sg << 8) | sb;
        }
    }
    if (x - 2 < dirty->left) dirty->left = x - 2;
    if (y < dirty->top) dirty->top = y;
    if (x - 2 + tw > dirty->right) dirty->right = x - 2 + tw;
    if (y + th > dirty->bottom) dirty->bottom = y + th;
    SelectObject(dc, oldf);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
}

/* a rounded filled rectangle, the corner edge pixels blended by their coverage */
static void fx_rrect(uint32_t *bits, int W, int H, int l, int t, int r, int b, int rad, uint32_t c, int k, RECT *dirty)
{
    int y;
    if (rad * 2 > r - l) rad = (r - l) / 2;
    if (rad * 2 > b - t) rad = (b - t) / 2;
    for (y = t; y < b; y++) {
        float dy = y + 0.5f < t + rad ? (t + rad) - (y + 0.5f) : y + 0.5f > b - rad ? (y + 0.5f) - (b - rad) : 0.0f;
        float inset = dy > 0.0f ? (float)rad - sqrtf((float)rad * (float)rad - dy * dy) : 0.0f;
        int in = (int)inset, fr = (int)((inset - (float)in) * 256.0f);
        fx_rect_fill(bits, W, H, l + in + 1, y, r - in - 1, y + 1, fx_scale_argb(c, k), dirty);
        if (fr < 256) {
            int a = k * (256 - fr) >> 8;
            fx_rect_fill(bits, W, H, l + in, y, l + in + 1, y + 1, fx_scale_argb(c, a), dirty);
            fx_rect_fill(bits, W, H, r - in - 1, y, r - in, y + 1, fx_scale_argb(c, a), dirty);
        }
    }
}

/* The button prompt: a small dark plate, "PRESS", the key on a keyboard key cap (the look of the menu's key icons), "TO ENGAGE". Above the middle of the screen. */
static void fx_prompt(uint32_t *bits, int W, int H, DWORD now, RECT *dirty)
{
    char pre[24], key[24], post[24];
    int left = (int)(s_pr_until - now), k = 256, bh, th, pad, gap, x0, y0, x, total, kw, ch, cy0;
    SIZE sp, sk, sq;
    float pulse;
    if (left <= 0)
        return;
    if (left < 150)
        k = left * 256 / 150;
    EnterCriticalSection(&s_cs);
    memcpy(pre, s_pr_pre, sizeof pre);
    memcpy(key, s_pr_key, sizeof key);
    memcpy(post, s_pr_post, sizeof post);
    LeaveCriticalSection(&s_cs);
    pre[23] = key[23] = post[23] = 0;
    bh = (int)((float)H * 0.045f);
    if (bh < 22)
        bh = 22;
    th = bh * 11 / 20;                                        /* the font height: a bit over half the plate */
    pad = bh / 2;
    gap = bh / 4;
    th = bh * 3 / 5;                                          /* Impact is narrow: a little larger than the old Segoe text */
    s_pr_face = 0;
    sp = fx_gtext_size(pre, th);
    sq = fx_gtext_size(post, th);
    s_pr_face = 1;
    sk = fx_gtext_size(key, th * 9 / 10);
    s_pr_face = 0;
    ch = bh * 8 / 10;                                         /* the key cap's height (face + the side below it) */
    kw = sk.cx + th;                                          /* the label plus half a font height each side */
    if (kw < ch) kw = ch;                                     /* never narrower than tall: a single letter is a square key */
    if (!key[0])
        kw = 0;                                               /* no key: a plain text plate (LOW AMMO, YOU ARE HURT) */
    total = pad + (sp.cx ? sp.cx + gap : 0) + kw + (sq.cx ? (kw ? gap : 0) + sq.cx : 0) + pad;
    if (!key[0] && sp.cx && sq.cx)
        total += gap;                                         /* two phrases side by side: a wider space between them */
    x0 = (W - total) / 2;
    y0 = (int)((float)H * 0.62f);
    if (s_pr_at[0] == -2)
        y0 = (int)((float)H * 0.09f);                         /* the banner */
    {   /* pinned to a point (MOUNT): the plate sits above it, kept inside the picture */
        LONG pax = s_pr_at[0], pay = s_pr_at[1];
        s_pr_anc = pax >= 0 && pay >= 0;
        if (s_pr_anc) {
            s_pr_anc_x = (int)((float)pax * 0.0001f * (float)W);
            s_pr_anc_y = (int)((float)pay * 0.0001f * (float)H);
            x0 = s_pr_anc_x - total / 2;
            y0 = s_pr_anc_y - bh - bh * 3 / 4;
            if (x0 < 4) x0 = 4;
            if (x0 + total > W - 4) x0 = W - 4 - total;
            if (y0 < 4) y0 = 4;
        }
    }
    pulse = 0.5f + 0.5f * sinf((float)(now % 700u) * (6.2831853f / 700.0f));
    fx_rect_fill(bits, W, H, x0, y0, x0 + total, y0 + bh, fx_scale_argb(0xB4000000u, k), dirty);
    fx_rect_fill(bits, W, H, x0, y0 + bh - 2, x0 + total, y0 + bh, fx_scale_argb(0xE6B02020u, k), dirty);
    if (s_pr_anc) {                                           /* the stem and the dot on the ledge */
        int sx = s_pr_anc_x < x0 + 6 ? x0 + 6 : s_pr_anc_x > x0 + total - 6 ? x0 + total - 6 : s_pr_anc_x;
        fx_rect_fill(bits, W, H, sx - 1, y0 + bh, sx + 1, s_pr_anc_y, fx_scale_argb(0xCCF2F2F2u, k), dirty);
        fx_rect_fill(bits, W, H, s_pr_anc_x - 3, s_pr_anc_y - 3, s_pr_anc_x + 3, s_pr_anc_y + 3, fx_scale_argb(0xE6B02020u, k), dirty);
    }
    x = x0 + pad;
    if (sp.cx) {
        fx_gtext(bits, W, H, x, y0 + (bh - sp.cy) / 2, th, pre, 0xF2F2F2u, k, dirty);
        x += sp.cx + gap;
    }
    if (!key[0]) {
        if (sp.cx && sq.cx)
            x += gap;                                         /* `x` already passed the gap after the first phrase */
        if (sq.cx)
            fx_gtext(bits, W, H, x, y0 + (bh - sq.cy) / 2, th, post, 0xF2F2F2u, k, dirty);
        return;
    }
    cy0 = y0 + (bh - ch) / 2;
    {   /* the key cap, same make as the menu's key icons: grey side, dark rim, light face with a dark letter; it dips a little in the beat of the pulse */
        int dip = (int)(pulse * (float)(ch / 14 > 1 ? ch / 14 : 1)), rad = ch / 5, fh = ch * 8 / 10, rim = ch / 24 > 1 ? ch / 24 : 1;
        int ky = cy0 + dip;
        fx_rrect(bits, W, H, x, ky + ch / 7 - dip, x + kw, cy0 + ch, rad, 0xFF6C6C6Cu, k, dirty);                      /* the side */
        fx_rrect(bits, W, H, x, ky, x + kw, ky + fh, rad, 0xFF151515u, k, dirty);                                       /* the rim */
        fx_rrect(bits, W, H, x + rim * 2, ky + rim * 2, x + kw - rim * 2, ky + fh - rim * 2, rad - rim, 0xFFF1F1F1u, k, dirty);
        s_pr_face = 1;
        fx_gtext(bits, W, H, x + (kw - sk.cx) / 2, ky + (fh - sk.cy) / 2, th * 9 / 10, key, 0x1B1B1Bu, k, dirty);
        s_pr_face = 0;
        x += kw;
    }
    if (sq.cx) {
        x += gap;
        fx_gtext(bits, W, H, x, y0 + (bh - sq.cy) / 2, th, post, 0xF2F2F2u, k, dirty);
    }
}

/* ---- the overlay window and its thread ---- */
static LRESULT CALLBACK fx_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (m == WM_ERASEBKGND)
        return 1;
    return DefWindowProcA(h, m, w, l);
}

static DWORD WINAPI fx_thread(LPVOID unused)
{
    HWND wnd = NULL;
    HDC mem = NULL;
    HBITMAP dib = NULL, old = NULL;
    uint32_t *bits = NULL;
    int bw = 0, bh = 0, shown = 0, wt_drawn_only = 0;
    unsigned wt_sig = 0;
    RECT prev = { 0, 0, 0, 0 };
    DWORD last_top = 0, last_tick = 0, rain_tick_ms = 100;
    float rain_acc = 0.0f;
    int rain_hz = 10;
    (void)unused;
    {   /* raindrops are composited this many times a second while it is only rain on screen (blood / dirt use ~30) */
        const char *e = getenv("RECOMP_SCREEN_RAIN_HZ");
        if (e && atoi(e) >= 2 && atoi(e) <= 30)
            rain_hz = atoi(e);
        rain_tick_ms = (DWORD)(1000 / rain_hz);
    }

    fx_load_all();
    {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = fx_wndproc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.lpszClassName = "RecompScreenFx";
        RegisterClassA(&wc);
    }
    for (;;) {
        int active = 0, i, other = 0, raining, moving = 0, paused, bar, wtv = 0, splat_on = 0;
        HWND game = s_game;
        MSG msg;
        DWORD now;
        RECT cr;
        POINT org = { 0, 0 };
        int W, H;

        now = GetTickCount();
        paused = (s_menu_cb && s_menu_cb()) || fx_split_screen();
        raining = !s_rain_lens && !paused && s_level[FX_RAIN] > 0 && (s_rain_force || (int)(s_rain_until - now) > 0);
        bar = !paused && ((int)(s_bar_until - now) > 0 || (int)(s_tm_until - now) > 0 || (int)(s_wn_until - now) > 0 || (int)(s_fm_until - now) > 0 || (int)(s_pr_until - now) > 0 || (int)(s_rd_until - now) > 0);   /* read again: the game may have set it while this thread slept */
        wtv = !paused && ((int)(s_wt_until - now) > 0 || (int)(s_st_until - now) > 0);    /* the still pieces: weight, strike timer */
        for (i = 0; i < FX_MAX; i++)
            if (s_sp[i].on) {
                active = 1;
                if (s_sp[i].kind != FX_RAIN)
                    other = 1;
                else if (s_sp[i].drip > 0.0f) {          /* a raindrop that is running down right now needs the faster tick */
                    float t = (float)(now - s_sp[i].born) / (float)s_sp[i].life;
                    if (t > s_sp[i].sa && t < s_sp[i].sb)
                        moving = 1;
                }
            }
        /* idle: sleep until a request wakes us; with a menu up, poll, so the bar comes back as soon as the menu closes */
        MsgWaitForMultipleObjects(1, &s_ev, FALSE, (active || raining || bar || wtv) ? ((other || moving || bar) ? 33 : ((active || raining) ? rain_tick_ms : 100)) : (paused ? 100 : INFINITE), QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!game || !IsWindow(game))
            continue;
        GetClientRect(game, &cr);
        ClientToScreen(game, &org);
        W = cr.right;
        H = cr.bottom;
        now = GetTickCount();

        /* queued requests become splatters */
        EnterCriticalSection(&s_cs);
        {
            FxReq q[FX_QUEUE];
            int n = s_qn, reset = s_respawn;
            s_respawn = 0;
            memcpy(q, s_q, sizeof q);
            s_qn = 0;
            LeaveCriticalSection(&s_cs);
            if (reset) {
                for (i = 0; i < FX_MAX; i++) {
                    if (!s_sp[i].on || s_sp[i].kind == FX_RAIN) continue;
                    free(s_sp[i].pm);
                    s_sp[i].pm = NULL;
                    s_sp[i].on = 0;
                }
            }
            for (i = 0; i < n; i++)
                fx_spawn(q[i].kind, q[i].strength, W, H);
        }
        /* sustained rain: new drops at a steady rate (per second: low 1.5, normal 3, high 6, scaled by the rain strength) */
        paused = (s_menu_cb && s_menu_cb()) || fx_split_screen();
        raining = !s_rain_lens && !paused && s_level[FX_RAIN] > 0 && (s_rain_force || (int)(s_rain_until - now) > 0);
        bar = !paused && ((int)(s_bar_until - now) > 0 || (int)(s_tm_until - now) > 0 || (int)(s_wn_until - now) > 0 || (int)(s_fm_until - now) > 0 || (int)(s_pr_until - now) > 0 || (int)(s_rd_until - now) > 0);   /* read again: the game may have set it while this thread slept */
        wtv = !paused && ((int)(s_wt_until - now) > 0 || (int)(s_st_until - now) > 0);    /* the still pieces: weight, strike timer */
        if (paused) {                       /* a menu / the pause screen is up: no raindrops, and the overlay is hidden */
            for (i = 0; i < FX_MAX; i++)
                if (s_sp[i].on && s_sp[i].kind == FX_RAIN) {
                    free(s_sp[i].pm);
                    s_sp[i].pm = NULL;
                    s_sp[i].on = 0;
                }
            if (shown && wnd) {
                ShowWindow(wnd, SW_HIDE);
                shown = 0;
            }
            last_tick = now;
            continue;
        }
        if (raining) {
            float dt = last_tick ? (float)(now - last_tick) * 0.001f : 0.0f;
            float rate = (s_level[FX_RAIN] == 1 ? 1.5f : s_level[FX_RAIN] == 3 ? 6.0f : 3.0f)
                       * (s_rain_force ? 1.0f : (float)s_rain_x1000 * 0.001f);
            if (dt > 0.25f)
                dt = 0.25f;
            rain_acc += rate * dt;
            while (rain_acc >= 1.0f) {
                fx_spawn(FX_RAIN, 1.0f, W, H);
                rain_acc -= 1.0f;
            }
        } else {
            rain_acc = 0.0f;
        }
        last_tick = now;
        for (i = 0; i < FX_MAX; i++)
            if (s_sp[i].on && now - s_sp[i].born >= s_sp[i].life) {
                free(s_sp[i].pm);
                s_sp[i].pm = NULL;
                s_sp[i].on = 0;
            }
        active = bar || wtv;
        for (i = 0; i < FX_MAX; i++)
            if (s_sp[i].on) {
                active = 1;
                splat_on = 1;
            }
        if (!active || IsIconic(game) || GetForegroundWindow() != game || W < 64 || H < 64) {
            if (shown && wnd) {
                ShowWindow(wnd, SW_HIDE);
                shown = 0;
            }
            if (!active)
                continue;
            if (IsIconic(game) || GetForegroundWindow() != game)
                continue;
        }
        {   /* only the still pieces (weight indicator, strike timer) are up and nothing in them changed: the window still holds the last picture, leave it (a still HUD
             * piece must not cost a recomposite 30 times a second); it is redrawn anyway every 1.5 s to stay on top */
            unsigned sig = (unsigned)(s_wt_v[0] * 31 + s_wt_v[1] * 17 + s_wt_v[2] * 13 + s_wt_v[3] * 7 + s_wt_v[4] * 5 + s_wt_v[5] * 3 + W * 11 + H * 19 + (g_recomp_hud_hidden ? 1 : 0));
            int wt_only = wtv && !bar && !splat_on;
            sig = sig * 31u + (unsigned)((int)(s_wt_until - now) > 0) * 2u + (unsigned)((int)(s_st_until - now) > 0);
            sig = sig * 31u + (unsigned)(s_st_v[0] * 7 + s_st_v[1] * 5 + s_st_v[2] * 3 + s_st_v[3] * 101);
            if (wt_only && wt_drawn_only && shown && sig == wt_sig && (DWORD)(now - last_top) <= 1500u)
                continue;
            wt_sig = sig;
            wt_drawn_only = wt_only;
        }
        if (!wnd) {
            wnd = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                  "RecompScreenFx", "", WS_POPUP, org.x, org.y, W, H, NULL, NULL, GetModuleHandleA(NULL), NULL);
            if (!wnd)
                continue;
        }
        if (!dib || bw != W || bh != H) {
            BITMAPINFO bi;
            if (dib) {
                SelectObject(mem, old);
                DeleteObject(dib);
            }
            if (!mem)
                mem = CreateCompatibleDC(NULL);
            memset(&bi, 0, sizeof bi);
            bi.bmiHeader.biSize = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth = W;
            bi.bmiHeader.biHeight = -H;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            dib = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
            if (!dib) {
                bw = bh = 0;
                continue;
            }
            old = (HBITMAP)SelectObject(mem, dib);
            bw = W;
            bh = H;
            prev.left = 0; prev.top = 0; prev.right = W; prev.bottom = H;   /* clear all of it once */
        }

        /* clear what was drawn last time, then composite every splatter */
        {
            RECT dirty = { W, H, 0, 0 };
            int y;
            for (y = prev.top; y < prev.bottom && y < H; y++)
                if (prev.right > prev.left)
                    memset(bits + (size_t)y * W + prev.left, 0, (size_t)(prev.right - prev.left) * 4);
            for (i = 0; i < FX_MAX; i++) {
                FxSplat *s = &s_sp[i];
                float f, t;
                int k, x0, y0, x, sx0, sy0, sx1, sy1, ox, oy, rh;
                uint32_t fw = 0;
                float oyf;
                if (!s->on || !s->pm)
                    continue;
                f = fx_factor(s, now) * s->peak;
                if (f <= 0.002f)
                    continue;
                t = (float)(now - s->born) / (float)s->life;
                k = (int)(f * 256.0f);
                ox = (int)(s->xf * (float)W) - s->w / 2;
                if (s->kind == FX_RAIN) {           /* constant speed from sa to sb; a vertical sub-pixel lerp keeps it smooth */
                    float run = t <= s->sa ? 0.0f : t >= s->sb ? 1.0f : (t - s->sa) / (s->sb - s->sa);
                    oyf = s->yf * (float)H - (float)(s->h / 2) + s->drip * (float)H * run;
                } else {
                    oyf = s->yf * (float)H - (float)(s->h / 2) + s->drip * (float)H * (1.0f - (1.0f - t) * (1.0f - t));
                }
                oy = (int)floorf(oyf);
                if (s->kind == FX_RAIN)
                    fw = (uint32_t)((oyf - (float)oy) * 256.0f) & 255u;
                rh = s->h + (fw ? 1 : 0);
                sx0 = ox < 0 ? -ox : 0;
                sy0 = oy < 0 ? -oy : 0;
                sx1 = ox + s->w > W ? W - ox : s->w;
                sy1 = oy + rh > H ? H - oy : rh;
                if (sx1 <= sx0 || sy1 <= sy0)
                    continue;
                for (y0 = sy0; y0 < sy1; y0++) {
                    const uint32_t *src = s->pm + (size_t)(y0 < s->h ? y0 : s->h - 1) * s->w;
                    const uint32_t *srcb = s->pm + (size_t)(y0 > 0 ? y0 - 1 : 0) * s->w;
                    uint32_t *dst = bits + (size_t)(oy + y0) * W + ox;
                    for (x0 = sx0; x0 < sx1; x0++) {
                        uint32_t p = src[x0], d;
                        uint32_t a, r, g, b, ia;
                        if (fw) {                   /* dest row y0 lies between source rows y0-1 (weight fw) and y0 */
                            uint32_t pa = y0 < s->h ? p : 0, pb = y0 > 0 ? srcb[x0] : 0;
                            p = ((((pa >> 24) * (256 - fw) + (pb >> 24) * fw) >> 8) << 24)
                              | (((((pa >> 16) & 255) * (256 - fw) + ((pb >> 16) & 255) * fw) >> 8) << 16)
                              | (((((pa >> 8) & 255) * (256 - fw) + ((pb >> 8) & 255) * fw) >> 8) << 8)
                              | ((((pa & 255) * (256 - fw) + (pb & 255) * fw) >> 8));
                        }
                        if (!(p >> 24))
                            continue;
                        a = ((p >> 24) * (uint32_t)k) >> 8;
                        r = (((p >> 16) & 255) * (uint32_t)k) >> 8;
                        g = (((p >> 8) & 255) * (uint32_t)k) >> 8;
                        b = ((p & 255) * (uint32_t)k) >> 8;
                        d = dst[x0];
                        ia = 256 - a;
                        dst[x0] = ((a + (((d >> 24) * ia) >> 8)) << 24)
                                | ((r + ((((d >> 16) & 255) * ia) >> 8)) << 16)
                                | ((g + ((((d >> 8) & 255) * ia) >> 8)) << 8)
                                | (b + (((d & 255) * ia) >> 8));
                    }
                }
                (void)x;
                (void)rh;
                if (ox + sx0 < dirty.left) dirty.left = ox + sx0;
                if (oy + sy0 < dirty.top) dirty.top = oy + sy0;
                if (ox + sx1 > dirty.right) dirty.right = ox + sx1;
                if (oy + sy1 > dirty.bottom) dirty.bottom = oy + sy1;
            }
            if (bar && !g_recomp_hud_hidden && (int)(s_bar_until - now) > 0)
                fx_bar(bits, W, H, &dirty);
            if (bar && !g_recomp_hud_hidden && (int)(s_tm_until - now) > 0)
                fx_timer(bits, W, H, &dirty);
            if (bar && !g_recomp_hud_hidden && (int)(s_rd_until - now) > 0)
                fx_rounds(bits, W, H, now, &dirty);
            if (bar && !g_recomp_hud_hidden && (int)(s_wn_until - now) > 0)
                fx_warn(bits, W, H, now, &dirty);
            if (bar && !g_recomp_hud_hidden && (int)(s_fm_until - now) > 0)
                fx_firemode(bits, W, H, now, &dirty);
            if (wtv && !g_recomp_hud_hidden && (int)(s_wt_until - now) > 0)
                fx_weight(bits, W, H, &dirty);
            if (wtv && !g_recomp_hud_hidden && (int)(s_wt_until - now) > 0)
                fx_weight(bits, W, H, &dirty);
            if (wtv && !g_recomp_hud_hidden && (int)(s_st_until - now) > 0)
                fx_strike(bits, W, H, &dirty);
            if (bar && (int)(s_pr_until - now) > 0)
                fx_prompt(bits, W, H, now, &dirty);
            {
                RECT upd = dirty;
                POINT dst = org, src = { 0, 0 };
                SIZE sz = { W, H };
                BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                UPDATELAYEREDWINDOWINFO ui;
                if (prev.right > prev.left) {              /* the area to refresh is last frame's plus this frame's */
                    if (prev.left < upd.left) upd.left = prev.left;
                    if (prev.top < upd.top) upd.top = prev.top;
                    if (prev.right > upd.right) upd.right = prev.right;
                    if (prev.bottom > upd.bottom) upd.bottom = prev.bottom;
                }
                if (upd.right <= upd.left || upd.bottom <= upd.top) {
                    upd.left = 0; upd.top = 0; upd.right = 1; upd.bottom = 1;
                }
                if (upd.left < 0) upd.left = 0;
                if (upd.top < 0) upd.top = 0;
                if (upd.right > W) upd.right = W;
                if (upd.bottom > H) upd.bottom = H;
                memset(&ui, 0, sizeof ui);
                ui.cbSize = sizeof ui;
                ui.hdcDst = NULL;
                ui.pptDst = &dst;
                ui.psize = &sz;
                ui.hdcSrc = mem;
                ui.pptSrc = &src;
                ui.pblend = &bf;
                ui.dwFlags = ULW_ALPHA;
                ui.prcDirty = &upd;
                if (!shown || now - last_top > 1500) {
                    SetWindowPos(wnd, HWND_TOPMOST, org.x, org.y, W, H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    last_top = now;
                    shown = 1;
                    ui.prcDirty = NULL;                    /* full update after (re)showing */
                }
                UpdateLayeredWindowIndirect(wnd, &ui);
                prev = dirty.right > dirty.left ? dirty : upd;
            }
        }
    }
    return 0;
}

/* ---- HURT: layered blood over the whole view while the player is hurt ----
 * Five full-screen pictures (mods/recomp/screenfx/hurt_1..5.png, tools/screenfx/gen_hurt.py) lie on top of each other: each hit the player takes
 * brings the next layer in at once on every side of the screen, and from the third layer on the edges also tint red (and darken when
 * critical), computed per pixel with dithering so it never bands. The level is the higher of "hits taken lately" (decays after a few
 * quiet seconds) and a floor from the health left (recomp_screenfx_hp), so it also follows the health back up. Own window and thread:
 * the mix is rebuilt only while the layers fade; a steady state costs nothing, the critical pulse only changes the window's constant alpha. */
#define HURT_N 5
static void fx_start(void);
static CRITICAL_SECTION s_hcs;
static HANDLE s_hev, s_hthread;
static float s_heat;                                      /* hits taken lately, 0..5 (under s_hcs) */
static DWORD s_hit_ms, s_hurt_last;
static volatile LONG s_hp_x1000 = 1000;                   /* health fraction x1000 */
static int s_hurt_clear;                                  /* under s_hcs: drop everything at once (mission restart / level load) */

static int hurt_floor(float f)
{
    return f <= 0.25f ? 5 : f <= 0.40f ? 4 : f <= 0.55f ? 3 : f <= 0.70f ? 2 : f <= 0.85f ? 1 : 0;
}

static float hurt_lerp(const float *tab, float v)         /* tab[0..5] at v = 0..5 */
{
    int i = (int)v;
    if (i >= HURT_N)
        return tab[HURT_N];
    return tab[i] + (tab[i + 1] - tab[i]) * (v - (float)i);
}

static DWORD WINAPI fx_hurt_thread(LPVOID unused)
{
    static const float k_red[HURT_N + 1] = { 0.0f, 0.10f, 0.18f, 0.28f, 0.42f, 0.60f };
    static const float k_dark[HURT_N + 1] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.28f, 0.50f };
    FxPic pics[HURT_N];
    uint32_t *lay[HURT_N];
    uint16_t *vt = NULL;                                  /* edge weight per pixel 0..65535 (the vignette shape) */
    HWND wnd = NULL;
    HDC mem = NULL;
    HBITMAP dib = NULL, old = NULL;
    uint32_t *bits = NULL;
    float al[HURT_N];
    int bw = 0, bh = 0, shown = 0, sw = 0, sh = 0, i, last_sig = -1, ox = -99999, oy = -99999, npic = 0, pulsed = 0;
    DWORD last_ms = GetTickCount(), last_top = 0;
    (void)unused;
    memset(pics, 0, sizeof pics);
    memset(lay, 0, sizeof lay);
    memset(al, 0, sizeof al);
    for (i = 0; i < HURT_N; i++) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "mods\\recomp\\screenfx\\hurt_%d.png", i + 1);
        pics[i].px = fx_load_picture(path, &pics[i].w, &pics[i].h);
        if (pics[i].px)
            npic++;
    }
    fprintf(stderr, "[SCREENFX] hurt layers: %d of %d pictures\n", npic, HURT_N);
    {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = fx_wndproc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.lpszClassName = "RecompScreenFxHurt";
        RegisterClassA(&wc);
    }
    for (;;) {
        HWND game = s_game;
        DWORD now = GetTickCount(), wait;
        float dt = (float)(now - last_ms) * 0.001f, hpf, vlevel = 0.0f, crit;
        int tgt, floor_, force = 0, paused, anim = 0, sig = 0, W, H, lvl = s_level[0];
        RECT cr;
        POINT org = { 0, 0 };

        last_ms = now;
        if (dt > 0.1f) dt = 0.1f;
        EnterCriticalSection(&s_hcs);
        if (s_hurt_clear) {
            s_hurt_clear = 0;
            s_heat = 0.0f;
            memset(al, 0, sizeof al);
            force = 1;
        }
        if (s_heat > 0.0f && (int)(now - s_hit_ms) > 3000) {      /* 3 s without a hit (each hit restarts the count): the blood drains away, top layer first */
            s_heat -= 2.5f * dt;
            if (s_heat < 0.0f) s_heat = 0.0f;
        }
        hpf = (float)s_hp_x1000 * 0.001f;
        floor_ = 0;                                       /* the blood no longer follows the health left: it fades 3 s after the last hit */
        (void)hpf;
        tgt = (int)ceilf(s_heat - 0.001f);
        LeaveCriticalSection(&s_hcs);
        if (floor_ > tgt) tgt = floor_;
        if (tgt > HURT_N) tgt = HURT_N;
        if (lvl <= 0) tgt = 0;
        paused = (s_menu_cb && s_menu_cb()) || fx_split_screen();
        if (!paused)
            for (i = 0; i < HURT_N; i++) {
                float want = i < tgt ? 1.0f : 0.0f;
                if (al[i] < want) { al[i] += dt / 0.10f; if (al[i] > want) al[i] = want; }
                else if (al[i] > want) { al[i] -= dt / 0.6f; if (al[i] < want) al[i] = want; }
                if (al[i] != want) anim = 1;
            }
        for (i = 0; i < HURT_N; i++) {
            vlevel += al[i];
            sig = sig * 31 + (int)(al[i] * 255.0f);
        }
        crit = al[HURT_N - 1];

        if (!game || !IsWindow(game) || paused || IsIconic(game) || GetForegroundWindow() != game || vlevel <= 0.001f) {
            if (shown && wnd) {
                ShowWindow(wnd, SW_HIDE);
                shown = 0;
                last_sig = -1;
            }
            wait = (tgt == 0 && s_heat <= 0.0f && vlevel <= 0.001f && !paused) ? INFINITE : 100;
            WaitForSingleObject(s_hev, wait);
            continue;
        }
        GetClientRect(game, &cr);
        ClientToScreen(game, &org);
        W = cr.right;
        H = cr.bottom;
        if (W < 64 || H < 64) {
            WaitForSingleObject(s_hev, 100);
            continue;
        }
        if (W != sw || H != sh) {                         /* scale the pictures to the window, once */
            int x, y;
            for (i = 0; i < HURT_N; i++) {
                free(lay[i]);
                lay[i] = pics[i].px ? fx_scale(&pics[i], W, H, 0) : NULL;
            }
            free(vt);
            vt = (uint16_t *)malloc((size_t)W * H * sizeof(uint16_t));
            if (vt)
                for (y = 0; y < H; y++) {
                    float dy = ((float)y + 0.5f - (float)H * 0.5f) / (float)H;
                    for (x = 0; x < W; x++) {
                        float dx = ((float)x + 0.5f - (float)W * 0.5f) / (float)H, d = sqrtf(dx * dx + dy * dy);
                        float t = (d - 0.35f) / 0.60f;
                        vt[(size_t)y * W + x] = (uint16_t)((t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t) * 65535.0f);
                    }
                }
            sw = W;
            sh = H;
            last_sig = -1;
        }
        if (!wnd) {
            wnd = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                  "RecompScreenFxHurt", "", WS_POPUP, org.x, org.y, W, H, NULL, NULL, GetModuleHandleA(NULL), NULL);
            if (!wnd) {
                WaitForSingleObject(s_hev, 100);
                continue;
            }
        }
        if (!dib || bw != W || bh != H) {
            BITMAPINFO bi;
            if (dib) {
                SelectObject(mem, old);
                DeleteObject(dib);
            }
            if (!mem)
                mem = CreateCompatibleDC(NULL);
            memset(&bi, 0, sizeof bi);
            bi.bmiHeader.biSize = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth = W;
            bi.bmiHeader.biHeight = -H;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            dib = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
            if (!dib) {
                bw = bh = 0;
                WaitForSingleObject(s_hev, 100);
                continue;
            }
            old = (HBITMAP)SelectObject(mem, dib);
            bw = W;
            bh = H;
            last_sig = -1;
        }
        if (force || sig != last_sig || org.x != ox || org.y != oy || !shown) {
            float peak = lvl == 1 ? 0.45f : lvl == 2 ? 0.75f : 1.0f;
            float kr = hurt_lerp(k_red, vlevel) * peak, kd = hurt_lerp(k_dark, vlevel) * peak;
            int x, y;
            uint32_t kl[HURT_N];
            int tc[3], tinted = game_screenblood_tint(tc);          /* the Blood colour rows: the layers' red (mean 106) is re-coloured to it */
            uint32_t tm[3];
            float vr = 120.0f, vg = 0.0f, vb = 0.0f;
            for (i = 0; i < 3; i++)
                tm[i] = tinted ? (uint32_t)(tc[i] * 256 / 106) : 0u;
            if (tinted) {
                vr = (float)tc[0] * 1.13f; vg = (float)tc[1] * 1.13f; vb = (float)tc[2] * 1.13f;
            }
            for (i = 0; i < HURT_N; i++)
                kl[i] = (uint32_t)(al[i] * peak * 256.0f);
            for (y = 0; y < H; y++) {
                uint32_t *row = bits + (size_t)y * W;
                for (x = 0; x < W; x++) {
                    uint32_t px = 0;
                    if (vt && (kr > 0.0f || kd > 0.0f)) {                       /* the tint: red edges, then a dark rim */
                        float t = (float)vt[(size_t)y * W + x] * (1.0f / 65535.0f);
                        float t2 = 1.2f * t - 0.1f, va = t * kr, da, n;
                        uint32_t h = ((uint32_t)x * 73856093u) ^ ((uint32_t)y * 19349663u);
                        float a, r, g, b;
                        h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
                        n = (float)(h & 1023u) * (1.0f / 1024.0f);
                        da = (t2 < 0.0f ? 0.0f : t2) * kd;
                        a = da + va * (1.0f - da);
                        r = vr * va * (1.0f - da) + 20.0f * da;
                        g = vg * va * (1.0f - da) + 20.0f * da;
                        b = vb * va * (1.0f - da) + 20.0f * da;
                        px = ((uint32_t)(a * 255.0f + n) << 24) | ((uint32_t)(r + n) << 16) | ((uint32_t)(g + n) << 8) | (uint32_t)(b + n);
                        if (!(px >> 24))
                            px = 0;
                        else {
                            uint32_t pa = px >> 24, pr = (px >> 16) & 255u, pg = (px >> 8) & 255u, pb = px & 255u;
                            if (pr > pa) pr = pa;
                            if (pg > pa) pg = pa;
                            if (pb > pa) pb = pa;
                            px = (pa << 24) | (pr << 16) | (pg << 8) | pb;
                        }
                    }
                    for (i = 0; i < HURT_N; i++) {
                        uint32_t p, a, r, g, b, ia;
                        if (!kl[i] || !lay[i])
                            continue;
                        p = lay[i][(size_t)y * W + x];
                        if (!(p >> 24))
                            continue;
                        a = ((p >> 24) * kl[i]) >> 8;
                        r = (((p >> 16) & 255u) * kl[i]) >> 8;
                        g = (((p >> 8) & 255u) * kl[i]) >> 8;
                        b = ((p & 255u) * kl[i]) >> 8;
                        if (tinted) {                                   /* shade of the layer (its red) times the chosen colour */
                            uint32_t sh = r;
                            r = (sh * tm[0]) >> 8; if (r > a) r = a;
                            g = (sh * tm[1]) >> 8; if (g > a) g = a;
                            b = (sh * tm[2]) >> 8; if (b > a) b = a;
                        }
                        ia = 256u - a;
                        px = ((a + (((px >> 24) * ia) >> 8)) << 24) | ((r + ((((px >> 16) & 255u) * ia) >> 8)) << 16)
                           | ((g + ((((px >> 8) & 255u) * ia) >> 8)) << 8) | (b + (((px & 255u) * ia) >> 8));
                    }
                    row[x] = px;
                }
            }
            {
                POINT dst = org, src = { 0, 0 };
                SIZE sz = { W, H };
                BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                if (!shown || now - last_top > 1500) {
                    SetWindowPos(wnd, HWND_TOPMOST, org.x, org.y, W, H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    last_top = now;
                    shown = 1;
                }
                UpdateLayeredWindow(wnd, NULL, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
                pulsed = 0;
            }
            last_sig = sig;
            ox = org.x;
            oy = org.y;
        }
        if (crit > 0.01f) {                                /* critical: the whole picture breathes with a heartbeat-like pulse */
            BLENDFUNCTION bf = { AC_SRC_OVER, 0, 0, AC_SRC_ALPHA };
            float p = 0.5f + 0.5f * sinf((float)(now % 100000u) * (6.2831853f / 800.0f));
            bf.SourceConstantAlpha = (BYTE)(255.0f * (1.0f - 0.18f * crit * p));
            UpdateLayeredWindow(wnd, NULL, NULL, NULL, NULL, NULL, 0, &bf, ULW_ALPHA);
            pulsed = 1;
            anim = 1;
        } else if (pulsed) {
            BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
            UpdateLayeredWindow(wnd, NULL, NULL, NULL, NULL, NULL, 0, &bf, ULW_ALPHA);
            pulsed = 0;
        }
        WaitForSingleObject(s_hev, anim ? 33 : s_heat > 0.0f ? 66 : 150);
    }
    return 0;
}

/* The player was hit: one more layer of blood (the bigger the hit, the more). drop_frac = health lost as a fraction of the full health.
 * Ignored with Screen blood off; at most once per 120 ms (one bullet may report twice). */
void recomp_screenfx_hurt(float drop_frac)
{
    DWORD now = GetTickCount();
    float add;
    fx_start();
    if (s_level[0] <= 0 || !s_game || fx_split_screen())
        return;
    if (now - s_hurt_last < 120)
        return;
    s_hurt_last = now;
    add = 1.0f + (drop_frac > 0.25f ? 0.5f : 0.0f);
    if (s_level[0] == 3)
        add *= 1.5f;
    else if (s_level[0] == 1)
        add *= 0.5f;                                      /* Low: a hit brings half a layer, so the screen is not covered after two or three hits */
    else
        add *= 0.8f;
    EnterCriticalSection(&s_hcs);
    s_heat += add;
    {
        float cap = s_level[0] == 1 ? 3.0f : s_level[0] == 2 ? 4.0f : (float)HURT_N;   /* Low never goes past three layers, Normal past four */
        if (s_heat > cap) s_heat = cap;
    }
    s_hit_ms = now;
    LeaveCriticalSection(&s_hcs);
    SetEvent(s_hev);
}

/* Every game frame: the player's health as a fraction of the full health (keeps the blood level from the health left). */
void recomp_screenfx_hp(float frac)
{
    LONG v = (LONG)((frac < 0.0f ? 0.0f : frac > 1.0f ? 1.0f : frac) * 1000.0f);
    fx_start();
    if (hurt_floor((float)v * 0.001f) != hurt_floor((float)s_hp_x1000 * 0.001f)) {
        s_hp_x1000 = v;
        SetEvent(s_hev);
    } else {
        s_hp_x1000 = v;
    }
}

static void fx_start(void)
{
    if (InterlockedCompareExchange(&s_started, 1, 0))
        return;
    InitializeCriticalSection(&s_cs);
    InitializeCriticalSection(&s_hcs);
    s_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    s_hev = CreateEventA(NULL, FALSE, FALSE, NULL);
    {
        const char *b = getenv("RECOMP_SCREEN_BLOOD"), *d = getenv("RECOMP_SCREEN_DIRT"), *r = getenv("RECOMP_SCREEN_RAIN");
        const char *rf = getenv("RECOMP_SCREEN_RAIN_FORCE");
        if (b && *b) s_level[FX_BLOOD] = atoi(b) < 0 ? 0 : atoi(b) > 3 ? 3 : atoi(b);
        if (d && *d) s_level[FX_DIRT] = atoi(d) < 0 ? 0 : atoi(d) > 3 ? 3 : atoi(d);
        if (r && *r) s_level[FX_RAIN] = atoi(r) < 0 ? 0 : atoi(r) > 3 ? 3 : atoi(r);
        s_rain_force = rf && *rf == '1';
        {
            const char *rl = getenv("RECOMP_RAIN_LENS");
            if (rl && *rl)
                s_rain_lens = atoi(rl) != 0;
        }
    }
    s_thread = CreateThread(NULL, 0, fx_thread, NULL, 0, NULL);
    s_hthread = CreateThread(NULL, 0, fx_hurt_thread, NULL, 0, NULL);
}

/* called by the framebuffer window thread once the game window exists */
void recomp_screenfx_set_game_window(void *hwnd)
{
    s_game = (HWND)hwnd;
    fx_start();
}

int recomp_screenfx_get(int kind)
{
    fx_start();
    return s_level[kind < 0 ? 0 : kind >= FX_KINDS ? FX_KINDS - 1 : kind];
}

void recomp_screenfx_set(int kind, int level)
{
    fx_start();
    s_level[kind < 0 ? 0 : kind >= FX_KINDS ? FX_KINDS - 1 : kind] = level < 0 ? 0 : level > 3 ? 3 : level;
}

/* The game side calls this every frame (or every few) while the player is out in the rain: strength 0..1 keeps the
 * raindrops coming for the next 1.5 s; 0 lets the rain stop (existing drops finish their life). */
void recomp_screenfx_rain(float strength)
{
    nv2a_gpu_weapon_rain(strength);           /* the first-person weapon gets wet too, whatever the screen drops are set to */
    fx_start();
    lens_water_rain(s_rain_lens && s_game ? (s_rain_force ? 1.0f : strength) : 0.0f, s_level[FX_RAIN]);
    if (strength <= 0.0f || !s_game) {
        s_rain_until = 0;
        return;
    }
    s_rain_x1000 = (LONG)((strength > 1.0f ? 1.0f : strength) * 1000.0f);
    s_rain_until = GetTickCount() + 1500;
    SetEvent(s_ev);
}

/* 1 while drops are being made (for the log line on the game side) */
int recomp_screenfx_rain_on(void)
{
    return s_level[FX_RAIN] > 0 && (s_rain_force || (int)(s_rain_until - GetTickCount()) > 0);   /* (the lens style gets the same times from the game side) */
}

/* A mission restarted or a level loaded: the blood / dirt / rain drops on the view go at once (they would otherwise carry over from the
 * life before). Every live splatter is made to expire (the overlay thread removes expired ones), the queue is emptied. */
void recomp_screenfx_clear(void)
{
    int i;
    lens_water_clear();
    if (!s_started)
        return;
    EnterCriticalSection(&s_cs);
    s_qn = 0;
    for (i = 0; i < FX_MAX; i++)
        if (s_sp[i].on) {
            s_sp[i].born = 0;
            s_sp[i].life = 1;
        }
    LeaveCriticalSection(&s_cs);
    s_rain_until = 0;
    SetEvent(s_ev);
    EnterCriticalSection(&s_hcs);                /* the blood of the last life goes too */
    s_heat = 0.0f;
    s_hurt_clear = 1;
    LeaveCriticalSection(&s_hcs);
    SetEvent(s_hev);
}

/* A picture file (any format GDI+ reads) as straight-alpha 0xAARRGGBB, malloc'ed, or NULL; the settings menu uses it for its thumbnails. */
uint32_t *recomp_screenfx_load_picture(const char *path, int *w, int *h)
{
    return fx_load_picture(path, w, h);
}

/* Let the compositor release the previous life's decals on its own thread. */
void recomp_screenfx_respawn(void)
{
    fx_start();
    if (!s_game) return;
    EnterCriticalSection(&s_cs);
    s_qn = 0;
    s_respawn = 1;
    LeaveCriticalSection(&s_cs);
    SetEvent(s_ev);
}

/* strength 0..1. Ignored while that effect is off, and at most one new splatter per 140 ms per kind. */
void recomp_screenfx_trigger(int kind, float strength)
{
    DWORD now = GetTickCount();
    kind = kind == 1 ? 1 : 0;
    nv2a_gpu_weapon_trigger(kind, strength);  /* dust / blood on the first-person weapon (its own switch, not the screen effect's) */
    fx_start();
    if (kind == 0)
        return;                               /* the old random blood splats are gone: recomp_screenfx_hurt draws the layered blood */
    if (s_level[kind] <= 0 || !s_game)
        return;
    if (now - s_last_trig[kind] < 140)
        return;
    s_last_trig[kind] = now;
    EnterCriticalSection(&s_cs);
    if (s_qn < FX_QUEUE) {
        s_q[s_qn].kind = kind;
        s_q[s_qn].strength = strength;
        s_qn++;
    }
    LeaveCriticalSection(&s_cs);
    SetEvent(s_ev);
}
