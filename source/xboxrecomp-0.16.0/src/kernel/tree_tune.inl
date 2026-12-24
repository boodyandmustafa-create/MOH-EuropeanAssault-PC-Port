/* TREE VALUES: what he tuned on the old F1 Trees page, now fixed per level (the page is gone); tree_level() picks the row, TC_* the value.
 * Twig density: the Russia trees use the pictures baked by mygame\tools\tree_preview\variants.py (mods\recomp\trees\<group>_<K>.png, _n alpha = wind
 * bend); the Ardennes trees get the same kind of twigs grown here, once, onto his picture. */
#include <math.h>

enum { TC_NEAR, TC_FAR, TC_THICK, TC_WIND, TC_SPEED, TC_DIR, TC_BRIGHT, TC_TONE, TC_N };
#define TREE_LEVELS 5
/* levels: 1_11, 1_15, 1_21, 1_22, 1_24, then "any other" */
static const int k_tree_cfg[TREE_LEVELS + 1][TC_N] = {
    { 5, 3, 3, 2, 2, 0, 4, 0 },
    { 5, 5, 2, 2, 2, 0, 4, 0 },
    { 5, 5, 3, 2, 2, 0, 4, 0 },
    { 5, 5, 3, 2, 2, 0, 4, 0 },
    { 3, 5, 0, 2, 2, 0, 4, 0 },
    { 0, 0, 0, 2, 2, 0, 4, 0 },
};

static int tree_level(void)
{
    extern char g_xbox_level_name[32];
    static const char *const code[TREE_LEVELS] = { "1_11", "1_15", "1_21", "1_22", "1_24" };
    for (int i = 0; i < TREE_LEVELS; i++)
        if (!strcmp(g_xbox_level_name, code[i]))
            return i;
    return TREE_LEVELS;
}

static int tree_val(int what, int count)
{
    int v = k_tree_cfg[tree_level()][what];
    return v < 0 || v >= count ? 0 : v;
}

static float tree_sway_factor(void)
{
    static const float f[8] = { 0.0f, 0.5f, 1.0f, 1.4f, 1.8f, 2.4f, 3.2f, 4.5f };
    return f[tree_val(TC_WIND, 8)];
}

static double tree_wind_speed(void)
{
    static const double f[6] = { 0.5, 0.75, 1.0, 1.5, 2.0, 2.7 };
    return f[tree_val(TC_SPEED, 6)];
}

static int tree_wind_random(void) { return tree_val(TC_DIR, 2); }   /* 0 = lean the way the snow goes, 1 = sway both ways */

/* the colour change for the shader (plx2.x, plx2.y); 0 = leave the picture as it is */
static int tree_colour(float *bright, float *tone)
{
    static const float f[8] = { 0.6f, 0.7f, 0.8f, 0.9f, 1.0f, 1.1f, 1.2f, 1.35f };
    int b = tree_val(TC_BRIGHT, 8), t = tree_val(TC_TONE, 5);
    *bright = f[b];
    *tone = (float)t;
    return b != 4 || t != 0;
}

/* the trees that are a group of several trees seen from far */
static int tree_is_far(uint64_t hash)
{
    static const uint64_t k[] = {
        0x80e448fb3ada10b4ULL, 0x00ac1154e7bafd5bULL,
        0x0ff39fa5c43d937eULL, 0x2012c487fdee93f0ULL, 0x3e7d046f508511f2ULL, 0xc710104d056a639eULL,
        0x216e4426942300bbULL, 0x2983f6c71d5b178bULL, 0x9ed2a791439c0ffeULL, 0xdee460bf8d3fd558ULL,
        0x0cd78d6bf94488cfULL, 0x0e79bd0da5a82757ULL, 0xa9e13759b78b4760ULL, 0xf5f12ec4405ef498ULL,
    };
    for (int i = 0; i < (int)(sizeof k / sizeof k[0]); i++)
        if (k[i] == hash)
            return 1;
    return 0;
}

static int tree_group(uint64_t hash)
{
    if (hash == 0x80e448fb3ada10b4ULL) return 1;
    if (hash == 0x00ac1154e7bafd5bULL) return 2;
    if (hash == 0xb9c5beadf93ac717ULL || hash == 0x72f5a874c7bd4bfbULL || hash == 0x55f04df013a896f1ULL) return 0;
    return -1;                                  /* Ardennes: twigs are grown here */
}

/* a pixel takes its most opaque neighbour, `times` rounds of a 2048-wide picture. A smaller picture (ours are 1024 since 2026-12-24) needs fewer
 * for the same branch width; what is left of a round mixes its result with the picture by that part (weighted by alpha). */
static void tree_thicken(uint32_t *px, uint32_t w, uint32_t h, int times)
{
    float left = (float)times * (float)w / 2048.0f;
    uint32_t *src = (uint32_t *)malloc((size_t)w * h * 4);
    if (!src) return;
    for (; left > 0.01f; left -= 1.0f) {
        uint32_t part = left >= 1.0f ? 256u : (uint32_t)(left * 256.0f);
        memcpy(src, px, (size_t)w * h * 4);
        for (uint32_t y = 1; y + 1 < h; y++)
            for (uint32_t x = 1; x + 1 < w; x++) {
                size_t i = (size_t)y * w + x, at[4];
                uint32_t best = src[i];
                at[0] = i - 1; at[1] = i + 1; at[2] = i - w; at[3] = i + w;
                for (int k = 0; k < 4; k++)
                    if ((src[at[k]] >> 24) > (best >> 24)) best = src[at[k]];
                if (part < 256u && best != src[i]) {
                    uint32_t wa = (src[i] >> 24) * (256u - part), wb = (best >> 24) * part, sum = wa + wb, o = ((sum + 128u) >> 8) << 24;
                    for (int sh = 0; sh < 24 && sum; sh += 8)
                        o |= ((((src[i] >> sh) & 255u) * wa + ((best >> sh) & 255u) * wb) / sum) << sh;
                    best = o;
                }
                px[i] = best;
            }
    }
    free(src);
}

typedef struct { uint32_t *px, *nx; int w, h, nw, nh; uint32_t rnd; uint32_t col; uint32_t bend; float s; } TreeTwigs;

static float tree_rand(TreeTwigs *t, float lo, float hi)
{
    t->rnd = t->rnd * 1664525u + 1013904223u;
    return lo + (hi - lo) * (float)(t->rnd >> 8) / 16777216.0f;
}

/* one soft-edged line, drawn UNDER the picture; where the picture was open the normal map becomes flat and takes the branch's wind weight */
static void tree_line(TreeTwigs *t, float x0, float y0, float x1, float y1, float width)
{
    float r = width * 0.5f, dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    int ax = (int)((x0 < x1 ? x0 : x1) - r - 1.0f), bx = (int)((x0 > x1 ? x0 : x1) + r + 1.0f);
    int ay = (int)((y0 < y1 ? y0 : y1) - r - 1.0f), by = (int)((y0 > y1 ? y0 : y1) + r + 1.0f);
    if (ax < 0) ax = 0;
    if (ay < 0) ay = 0;
    if (bx >= t->w) bx = t->w - 1;
    if (by >= t->h) by = t->h - 1;
    for (int y = ay; y <= by; y++)
        for (int x = ax; x <= bx; x++) {
            float u = len2 > 0.0f ? ((x - x0) * dx + (y - y0) * dy) / len2 : 0.0f, ex, ey, cov;
            uint32_t *p = &t->px[(size_t)y * t->w + x], a, under, out;
            u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
            ex = x - (x0 + dx * u);
            ey = y - (y0 + dy * u);
            cov = r + 0.5f - sqrtf(ex * ex + ey * ey);
            if (cov <= 0.0f)
                continue;
            if (cov > 1.0f)
                cov = 1.0f;
            a = *p >> 24;
            under = (uint32_t)(cov * (float)(255u - a) + 0.5f);
            if (!under)
                continue;
            out = a + under;
            {
                uint32_t rgb = 0;
                for (int sh = 0; sh < 24; sh += 8)
                    rgb |= (((((*p >> sh) & 255u) * a) + (((t->col >> sh) & 255u) * under)) / out) << sh;
                *p = (out << 24) | rgb;
            }
            if (a < 128u && cov > 0.5f) {
                size_t n = (size_t)(y * t->nh / t->h) * t->nw + (size_t)(x * t->nw / t->w);
                t->nx[n] = (t->bend << 24) | 0x8080FFu;
            }
        }
}

static void tree_grow(TreeTwigs *t, float x, float y, float ang, float ln, float wd, int depth)
{
    float mx, my, ex, ey, a2, s = t->s;
    ang += tree_rand(t, -0.25f, 0.25f);
    mx = x + cosf(ang) * ln * 0.55f;
    my = y + sinf(ang) * ln * 0.55f;
    a2 = ang + tree_rand(t, -0.45f, 0.45f);
    ex = mx + cosf(a2) * ln * 0.45f;
    ey = my + sinf(a2) * ln * 0.45f;
    tree_line(t, x * s, y * s, mx * s, my * s, wd * s > 1.0f ? wd * s : 1.0f);
    tree_line(t, mx * s, my * s, ex * s, ey * s, wd * s > 1.0f ? wd * s : 1.0f);
    if (depth)
        for (int k = 0; k < 2; k++) {
            float side = tree_rand(t, 0.0f, 1.0f) < 0.5f ? -1.0f : 1.0f;
            tree_grow(t, k ? ex : mx, k ? ey : my, a2 + side * tree_rand(t, 0.5f, 1.0f), ln * 0.62f, wd * 0.7f, depth - 1);
        }
}

/* grows `count` twigs from the branch edges of the picture (coordinates of a 1024-wide copy, like apply.py) */
static void tree_add_twigs(uint32_t *px, int w, int h, uint32_t *nx, int nw, int nh, int count)
{
    typedef struct { float x, y, ang; uint32_t col, bend; } Seed;
    TreeTwigs t = { px, nx, w, h, nw, nh, 7u, 0, 0, (float)w / 1024.0f };
    int hh = (int)(h / t.s), n = 0, cap = 1024 * 1100 / 9;
    Seed *sd = (Seed *)malloc((size_t)cap * sizeof *sd);
    if (!sd) return;
#define TREE_A(X, Y) ((int)(px[(size_t)(int)((Y) * t.s) * w + (int)((X) * t.s)] >> 24))
    for (int y = 4; y < (int)(hh * 0.72f) && n < cap; y += 3)
        for (int x = 4; x < 1020 && n < cap; x += 3) {
            int l, r, u, d;
            if (TREE_A(x, y) <= 128)
                continue;
            l = TREE_A(x - 3, y); r = TREE_A(x + 3, y); u = TREE_A(x, y - 3); d = TREE_A(x, y + 3);
            if (l >= 90 && r >= 90 && u >= 90 && d >= 90)
                continue;
            {
                float out = atan2f((float)(u - d), (float)(l - r ? l - r : 1));
                uint32_t p = px[(size_t)(int)(y * t.s) * w + (int)(x * t.s)];
                sd[n].x = (float)x;
                sd[n].y = (float)y;
                sd[n].ang = atan2f(sinf(out) - 0.9f, cosf(out));
                sd[n].col = p & 0xffffffu;
                sd[n].bend = nx[(size_t)((int)(y * t.s) * nh / h) * nw + (size_t)((int)(x * t.s) * nw / w)] >> 24;
                n++;
            }
        }
#undef TREE_A
    for (int i = n - 1; i > 0; i--) {                  /* shuffle */
        int j = (int)tree_rand(&t, 0.0f, (float)(i + 1));
        Seed s;
        if (j > i) j = i;
        s = sd[i]; sd[i] = sd[j]; sd[j] = s;
    }
    for (int i = 0; i < count && n; i++) {
        const Seed *q = &sd[i % n];
        t.col = q->col;
        t.bend = q->bend;
        tree_grow(&t, q->x, q->y, q->ang, tree_rand(&t, 16.0f, 34.0f), 2.1f, 2);
    }
    free(sd);
}

/* one tree's two views for the given values: read (or grown), thickened, made into textures. Any thread. */
static int tree_build(uint64_t hash, int ki, int th, ID3D11ShaderResourceView **d, ID3D11ShaderResourceView **n)
{
    static const int k_tree_k[6] = { 1, 2, 3, 5, 7, 10 };
    extern int tree_pictures(uint64_t hash, uint32_t **px, uint32_t *w, uint32_t *h, uint32_t **nx, uint32_t *nw, uint32_t *nh);
    int g = tree_group(hash), ok = 0;
    uint32_t w = 0, h = 0, nw = 0, nh = 0, *px = NULL, *nx = NULL;
    *d = *n = NULL;
    if (g >= 0) {
        const char *root = getenv("RECOMP_MODS_DIR");
        char path[MAX_PATH];
        if (!root || !root[0]) root = "mods";
        snprintf(path, sizeof path, "%s\\recomp\\trees\\%d_%d.png", root, g, k_tree_k[ki]);
        px = tree_png_load(path, &w, &h);
        snprintf(path, sizeof path, "%s\\recomp\\trees\\%d_%d_n.png", root, g, k_tree_k[ki]);
        nx = tree_png_load(path, &nw, &nh);
    } else if (tree_pictures(hash, &px, &w, &h, &nx, &nw, &nh) && ki) {
        tree_add_twigs(px, (int)w, (int)h, nx, (int)nw, (int)nh, (tree_is_far(hash) ? 650 : 260) * (k_tree_k[ki] - 1));
    }
    if (px && nx) {
        if (th) tree_thicken(px, w, h, th);
        *d = pbr_mk_rgba(px, w, h);
        *n = pbr_mk_rgba(nx, nw, nh);
        ok = *d && *n;
    }
    fprintf(stderr, "[Tree] %016llx density %d thickness %d: %s\n", (unsigned long long)hash, k_tree_k[ki], th,
            ok ? "built" : "failed (the normal texture is used)");
    free(px);
    free(nx);
    return ok;
}

/* TREES BUILT WHILE THE LEVEL LOADS (2026-12-22). Growing twigs onto 2048 x 2048 pictures (1024 since 2026-12-24) takes 0.1 to 0.3 s a tree, and it was done on the
 * render thread the first time each tree was drawn: about 2 s of standing still at the start of a snow level. The trees of every level are
 * known (tex_dump), so tree_level_opened (kernel_file.c, when the game opens level_a.str) has two threads build them with that level's values
 * during the loading screen. tree_variant takes a ready one, waits for one being built and builds one nobody has begun yet itself, so the
 * picture is the same as before in the same frame. RECOMP_TREE_AHEAD=0 = only at the first draw. */
#define TREE_AHEAD_MAX 16
enum { TA_NONE, TA_QUEUED, TA_BUILDING, TA_READY };
static struct { uint64_t hash; int key, ki, th, state, ok; ID3D11ShaderResourceView *d, *n; } s_ta[TREE_AHEAD_MAX];
static SRWLOCK s_ta_lk = SRWLOCK_INIT;
static CONDITION_VARIABLE s_ta_cv = CONDITION_VARIABLE_INIT;
static HANDLE s_ta_sem;
static volatile LONG s_ta_level = -1;

/* the trees drawn in each level (the three single Russia pictures are one: b9c5be) */
static const uint64_t k_tree_in[TREE_LEVELS][TREE_AHEAD_MAX] = {
    { 0xb9c5beadf93ac717ULL, 0x80e448fb3ada10b4ULL },
    { 0xb9c5beadf93ac717ULL, 0x00ac1154e7bafd5bULL },
    { 0x0ff39fa5c43d937eULL, 0x2012c487fdee93f0ULL, 0x3e7d046f508511f2ULL, 0xc710104d056a639eULL, 0x3ca1b0bb6890a382ULL, 0x5f0b3704a87c43afULL,
      0x8f2adfd5e9df1b35ULL, 0x9f38afde0688bed0ULL },
    { 0x216e4426942300bbULL, 0x2983f6c71d5b178bULL, 0x9ed2a791439c0ffeULL, 0xdee460bf8d3fd558ULL, 0x5f0b3704a87c43afULL, 0x658394f7cc4bcb73ULL,
      0x66e265c8a5624c0fULL, 0x8f2adfd5e9df1b35ULL, 0xa92858f7a141d1e2ULL, 0xc8bf7223fc3cea40ULL },
    { 0x0cd78d6bf94488cfULL, 0x0e79bd0da5a82757ULL, 0xa9e13759b78b4760ULL, 0xf5f12ec4405ef498ULL, 0x03e2e040005b756dULL, 0x3ca1b0bb6890a382ULL,
      0x5f0b3704a87c43afULL, 0x658394f7cc4bcb73ULL, 0x66e265c8a5624c0fULL, 0x6f0dc06e3fa65313ULL, 0x71533abeb16808c4ULL, 0x8f2adfd5e9df1b35ULL },
};

/* the values of a tree in a level row: 0 = the installed picture is used as it is */
static int tree_key(int lv, uint64_t hash, int *ki, int *th)
{
    int k = k_tree_cfg[lv][tree_is_far(hash) ? TC_FAR : TC_NEAR], t = k_tree_cfg[lv][TC_THICK];
    *ki = k < 0 || k >= 6 ? 0 : k;
    *th = t < 0 || t >= 4 ? 0 : t;
    if (tree_group(hash) < 0 && !*ki && !*th)
        return 0;
    return 1 + *ki + *th * 8;
}

static DWORD WINAPI tree_ahead_thread(LPVOID arg)
{
    (void)arg;
    for (;;) {
        int i;
        WaitForSingleObject(s_ta_sem, INFINITE);
        while (!s_pbr_done)                     /* the list of map files is filled at the first world draw (the menu) */
            Sleep(20);
        for (;;) {
            ID3D11ShaderResourceView *d = NULL, *n = NULL;
            uint64_t hash;
            int ki, th, ok;
            AcquireSRWLockExclusive(&s_ta_lk);
            for (i = 0; i < TREE_AHEAD_MAX; i++)
                if (s_ta[i].state == TA_QUEUED)
                    break;
            if (i == TREE_AHEAD_MAX) {
                ReleaseSRWLockExclusive(&s_ta_lk);
                break;
            }
            s_ta[i].state = TA_BUILDING;
            hash = s_ta[i].hash;
            ki = s_ta[i].ki;
            th = s_ta[i].th;
            ReleaseSRWLockExclusive(&s_ta_lk);
            ok = tree_build(hash, ki, th, &d, &n);
            AcquireSRWLockExclusive(&s_ta_lk);
            s_ta[i].d = d;
            s_ta[i].n = n;
            s_ta[i].ok = ok;
            s_ta[i].state = TA_READY;
            WakeAllConditionVariable(&s_ta_cv);
            ReleaseSRWLockExclusive(&s_ta_lk);
        }
    }
}

static struct { uint64_t hash; int key, ok; ID3D11ShaderResourceView *d, *n; } s_tree_var[40];

/* The game opened a level's level_a.str (any thread). */
void tree_level_opened(void)
{
    extern int texdec_texmod_get(void);
    static int on = -1;
    int lv = tree_level(), i, k, queued = 0;
    if (on < 0) {
        const char *e = getenv("RECOMP_TREE_AHEAD");
        on = !(e && *e == '0');
    }
    if (!on || !s_dev || lv == s_ta_level)
        return;
    s_ta_level = lv;
    AcquireSRWLockExclusive(&s_ta_lk);
    for (i = 0; i < TREE_AHEAD_MAX; i++)
        if (s_ta[i].state == TA_QUEUED)
            memset(&s_ta[i], 0, sizeof s_ta[i]);
    for (i = 0; i < TREE_AHEAD_MAX; i++) {      /* what the last level never drew */
        while (s_ta[i].state == TA_BUILDING)
            SleepConditionVariableSRW(&s_ta_cv, &s_ta_lk, INFINITE, 0);
        if (s_ta[i].d) ID3D11ShaderResourceView_Release(s_ta[i].d);
        if (s_ta[i].n) ID3D11ShaderResourceView_Release(s_ta[i].n);
        memset(&s_ta[i], 0, sizeof s_ta[i]);
    }
    if (lv < TREE_LEVELS && texdec_texmod_get()) {
        for (i = 0; i < TREE_AHEAD_MAX && k_tree_in[lv][i]; i++) {
            int ki, th, key = tree_key(lv, k_tree_in[lv][i], &ki, &th), have = 0;
            for (k = 0; k < 40 && !have; k++)
                have = s_tree_var[k].hash == k_tree_in[lv][i] && s_tree_var[k].key == key;
            if (!key || have)
                continue;
            s_ta[queued].hash = k_tree_in[lv][i];
            s_ta[queued].key = key;
            s_ta[queued].ki = ki;
            s_ta[queued].th = th;
            s_ta[queued].state = TA_QUEUED;
            queued++;
        }
    }
    if (queued && !s_ta_sem) {
        s_ta_sem = CreateSemaphoreA(NULL, 0, 64, NULL);
        for (i = 0; i < 2 && s_ta_sem; i++) {
            HANDLE h = CreateThread(NULL, 0, tree_ahead_thread, NULL, 0, NULL);
            if (h) CloseHandle(h);
        }
    }
    ReleaseSRWLockExclusive(&s_ta_lk);
    if (queued && s_ta_sem)
        ReleaseSemaphore(s_ta_sem, 2, NULL);
}

/* the views of one tree for its level's values */
static int tree_variant(uint64_t hash, ID3D11ShaderResourceView **d, ID3D11ShaderResourceView **n)
{
    static int last_lv = -1;
    int g = tree_group(hash), ki, th, key, i, j, taken = 0, lv = tree_level();
    if (lv != last_lv && lv < TREE_LEVELS) {    /* a new level: free the trees it does not have (about 28 MB of video memory each) */
        last_lv = lv;
        for (i = 0; i < 40; i++) {
            for (j = 0; j < TREE_AHEAD_MAX && k_tree_in[lv][j] != s_tree_var[i].hash; j++)
                ;
            if (!s_tree_var[i].hash || j < TREE_AHEAD_MAX)
                continue;
            if (s_tree_var[i].d) ID3D11ShaderResourceView_Release(s_tree_var[i].d);
            if (s_tree_var[i].n) ID3D11ShaderResourceView_Release(s_tree_var[i].n);
            s_tree_var[i].d = s_tree_var[i].n = NULL;
            s_tree_var[i].key = s_tree_var[i].ok = 0;       /* the hash stays: the slots are searched up to the first empty one */
        }
    }
    key = tree_key(lv, hash, &ki, &th);
    if (!key)
        return 0;                               /* Ardennes as installed */
    /* the three single Russia pictures are the same variant */
    if (g == 0)
        hash = 0xb9c5beadf93ac717ULL;
    for (i = 0; i < 40 && s_tree_var[i].hash && s_tree_var[i].hash != hash; i++)
        ;
    if (i == 40)
        return 0;
    if (s_tree_var[i].hash != hash || s_tree_var[i].key != key) {
        if (s_tree_var[i].d) ID3D11ShaderResourceView_Release(s_tree_var[i].d);
        if (s_tree_var[i].n) ID3D11ShaderResourceView_Release(s_tree_var[i].n);
        s_tree_var[i].d = s_tree_var[i].n = NULL;
        s_tree_var[i].hash = hash;
        s_tree_var[i].key = key;
        AcquireSRWLockExclusive(&s_ta_lk);
        for (j = 0; j < TREE_AHEAD_MAX; j++)
            if (s_ta[j].hash == hash && s_ta[j].key == key)
                break;
        if (j < TREE_AHEAD_MAX) {
            while (s_ta[j].hash == hash && s_ta[j].key == key && s_ta[j].state == TA_BUILDING)
                SleepConditionVariableSRW(&s_ta_cv, &s_ta_lk, INFINITE, 0);
            if (s_ta[j].hash == hash && s_ta[j].key == key) {
                if (s_ta[j].state == TA_READY) {
                    s_tree_var[i].d = s_ta[j].d;
                    s_tree_var[i].n = s_ta[j].n;
                    s_tree_var[i].ok = s_ta[j].ok;
                    taken = 1;
                }
                memset(&s_ta[j], 0, sizeof s_ta[j]);        /* not begun yet: built here */
            }
        }
        ReleaseSRWLockExclusive(&s_ta_lk);
        if (!taken)
            s_tree_var[i].ok = tree_build(hash, ki, th, &s_tree_var[i].d, &s_tree_var[i].n);
    }
    *d = s_tree_var[i].d;
    *n = s_tree_var[i].n;
    return s_tree_var[i].ok;
}
