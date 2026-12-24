/* BLOOD STAINS (2026-11-20): blood on walls and floor when a soldier is hit, when one dies, and when the player is hurt.
 * Included at the end of game_patches.c (macros, g_* registers and the guest memory helpers live there).
 *
 * It rides on the game's own bullet-hole system (DecalManager, see memory moh-blood-decals-stains.md):
 *   - the manager [0x3C5A78] keeps type records (0x34 bytes, vector at +0x124..+0x128, key at +0, texture object at +4,
 *     size floats at +8/+0xC and a scale range at +0x10/+0x14); a node of a type is taken by sub_000AA880 (thiscall ecx =
 *     manager, args key + &record, ret 8) and filled by sub_000AAD50 (args node, record, hit, flip; ret 16), the same two
 *     calls sub_000AB580 makes for a bullet hit. A hit record is only a normal (+0..8) and a position (+0x10..0x18).
 *   - one rarely used type (key 9DDC3F55, texture "brick", 32x32 P8, used by one material that almost never gets hit) is
 *     taken for blood: its pixels + palette are rewritten in place with a blood splat (the GPU reads the game's memory,
 *     tested live 2026-11-20 by tinting a palette), in the blood colour of the Blood colour setting.
 *   - where to put a stain comes from the game's own world ray sub_002236B0 (thiscall ecx = Havok world [0x3DEA20],
 *     args query + result, ret 8; same layout as the bullet's test in sub_000FA8C0): along the bullet for a wall, straight
 *     down for the floor.
 *   - the node pool (100 nodes at 0x3C3FE8, shared by all bullet holes) is replaced by a bigger one (hand edit in
 *     sub_000AA880, marker BLOOD-STAIN): game_decal_base() / game_decal_cap().
 * Every pointer read from the game is checked first; a ray result that does not look right is dropped (no stain).
 * Env: RECOMP_BLOOD_STAINS 0..3 (Off / Low = deaths only / Normal / High), RECOMP_STAIN_SCALE (size multiplier, default 1),
 * RECOMP_STAIN_LOG=1 (log every ray and spawn, default: the first 40). */

#define ST_KEY       0x9DDC3F55u
#define ST_CAP_DEF   1500u                                /* node pool size (RECOMP_STAIN_NODES / ini stain_nodes: 100..8000) */
#define ST_CAP_OLD   100u

#include "blood_atlas_tab.h"   /* StEnt + the UV rectangles of mods\recomp\blood\atlas.png (tools_dbg\make_blood_atlas.py) */

extern uint32_t *stain_atlas_load(uint32_t *w, uint32_t *h);
extern void texmod_downsample(const uint32_t *src, uint32_t sw, uint32_t sh, uint32_t *dst);
extern volatile const uint32_t *volatile g_stain_atlas;
extern volatile uint32_t g_stain_atlas_w, g_stain_atlas_h, g_stain_atlas_total;

extern void game_blood_stain_rgb(int rgb[3]);
extern int game_blood_style_get(void);
static int st_atlas_ready(const int rgb[3]);

static int s_st_atlas_on;                                 /* the hi-res atlas is loaded and published to the GPU side */

static int s_st_level = -1;
static float s_st_scale = 1.0f;

static void st_init(void)
{
    const char *e = getenv("RECOMP_BLOOD_STAINS"), *s = getenv("RECOMP_STAIN_SCALE");
    s_st_level = e && *e ? atoi(e) : 2;
    if (s_st_level < 0) s_st_level = 0;
    if (s_st_level > 3) s_st_level = 3;
    if (s && atof(s) > 0.05) s_st_scale = (float)atof(s);
}

int game_stain_get(void)
{
    if (s_st_level < 0) st_init();
    return s_st_level;
}

void game_stain_set(int l)
{
    if (s_st_level < 0) st_init();
    s_st_level = l < 0 ? 0 : l > 3 ? 3 : l;
    fprintf(stderr, "[STAIN] blood stains level %d\n", s_st_level);
}

static int st_ok(uint32_t a)
{
    return (a >= 0x10000u && a < 0x00800000u) || (a >= 0x80010000u && a < 0x83FF0000u);
}

static int st_log_on(void)
{
    static int on = -1, n;
    if (on < 0) {
        const char *e = getenv("RECOMP_STAIN_LOG");
        on = e && *e == '1';
    }
    return on || n++ < 40;
}

static uint32_t s_st_rng = 0x1234567u;
static float st_rand(void)
{
    s_st_rng = s_st_rng * 1664525u + 1013904223u;
    return (float)((s_st_rng >> 8) & 0xFFFFFFu) / 16777216.0f;
}

/* ---- node pool: the game keeps 100 decal nodes; stains need more room ---- */
static uint32_t s_dec_base = 0x3C3FE8u, s_dec_cap = ST_CAP_OLD;
static int s_dec_tried;

static uint32_t s_st_nodes_set;                           /* 0 = not set from the menu: env / default */

static uint32_t st_cap_new(void)
{
    const char *e = getenv("RECOMP_STAIN_NODES");
    long v = s_st_nodes_set ? (long)s_st_nodes_set : e && *e ? atol(e) : (long)ST_CAP_DEF;
    return (uint32_t)(v < 100 ? 100 : v > 8000 ? 8000 : v);
}

uint32_t game_stain_nodes(void) { return st_cap_new(); }

/* Recomp Settings "Stain limit": the pool is made when a level loads (the nodes live in lists, so it cannot be resized
 * under them), so a new value applies from the next level load */
void game_stain_nodes_set(uint32_t n)
{
    s_st_nodes_set = n < 100 ? 100 : n > 8000 ? 8000 : n;
    fprintf(stderr, "[STAIN] stain limit %u (applies at the next level load)\n", (unsigned)s_st_nodes_set);
}

int game_stain_nodes_pending(void)
{
    return s_dec_tried && s_dec_cap > ST_CAP_OLD && st_cap_new() != s_dec_cap;
}

static void st_pool(void)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi,
             s_ebp = g_ebp, s_esp = esp, p, cap = st_cap_new();
    if (s_dec_tried)
        return;
    s_dec_tried = 1;
    if (game_stain_get() <= 0)
        return;
    PUSH32(esp, 0x400u);
    PUSH32(esp, cap * 0x44u);
    PUSH32(esp, 0x310620u);
    PUSH32(esp, 0x000AB4E7u);
    RECOMP_ABI_CALL(0x00155010u, sub_00155010);
    p = g_eax;
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; esp = s_esp;
    {
        int rgb[3];
        game_blood_stain_rgb(rgb);
        s_st_atlas_on = st_atlas_ready(rgb);                      /* the picture is read now, not in the middle of a firefight */
    }
    if (st_ok(p) && !(p & 3u)) {
        memset((void *)XBOX_PTR(p), 0, cap * 0x44u);
        s_dec_base = p;
        s_dec_cap = cap;
        fprintf(stderr, "[STAIN] decal node pool: %u nodes at %08X (the game's own: %u)\n", (unsigned)s_dec_cap, (unsigned)p,
                (unsigned)ST_CAP_OLD);
    } else {
        fprintf(stderr, "[STAIN] decal node pool: allocation failed (%08X), the game's own %u nodes stay\n", (unsigned)p,
                (unsigned)ST_CAP_OLD);
    }
}

/* a new manager = a new level: its nodes start from nothing, so the pool is made again (the old one is not freed: if the
 * game's heap was reset with the level its memory is not ours any more, and 21 KB is not worth the risk) */
static uint32_t s_dec_mgr;

static void st_pool_level(void)
{
    uint32_t m = MEM32(0x3C5A78);
    if (m != s_dec_mgr) {
        s_dec_mgr = m;
        s_dec_tried = 0;
        s_dec_base = 0x3C3FE8u;
        s_dec_cap = ST_CAP_OLD;
    }
    st_pool();
}

uint32_t game_decal_cap(void)  { st_pool_level(); return s_dec_cap; }
uint32_t game_decal_base(void) { st_pool_level(); return s_dec_base; }

/* ---- the blood splat texture (32x32, 8 bit palette, Xbox swizzled) ---- */
static uint8_t s_st_pix[1024];
static uint32_t s_st_pal[256];
static int s_st_rgb[3] = { -1, -1, -1 };
static uint32_t s_st_n;                                   /* the size (16 or 32) the arrays above were made for */

static uint32_t st_morton(uint32_t x, uint32_t y)
{
    uint32_t z = 0, b;
    for (b = 0; b < 5; b++)
        z |= ((x >> b) & 1u) << (2 * b) | ((y >> b) & 1u) << (2 * b + 1);
    return z;
}

static float st_smooth(float e0, float e1, float x)
{
    float t = (x - e0) / (e1 - e0);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return t * t * (3.0f - 2.0f * t);
}

/* smooth value noise on an integer lattice, 0..1 */
static float st_hash2(int x, int y)
{
    uint32_t h = (uint32_t)(x * 374761393 + y * 668265263);
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return (float)(h & 0xFFFFu) / 65535.0f;
}

static float st_noise(float x, float y)
{
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - (float)ix, fy = y - (float)iy;
    float sx = fx * fx * (3.0f - 2.0f * fx), sy = fy * fy * (3.0f - 2.0f * fy);
    float a = st_hash2(ix, iy), b = st_hash2(ix + 1, iy), c = st_hash2(ix, iy + 1), d = st_hash2(ix + 1, iy + 1);
    return (a + (b - a) * sx) + ((c + (d - c) * sx) - (a + (b - a) * sx)) * sy;
}

static int st_idx(float v, uint32_t zm)                  /* thickness 0..1 -> palette index (0 = clear, else zm..255) */
{
    int i;
    if (v < 0.002f)
        return 0;
    i = (int)((float)zm + v * (255.0f - (float)zm) + 0.5f);
    return i < (int)zm ? (int)zm : i > 255 ? 255 : i;
}

static void st_make_tex(const int rgb[3], uint32_t n)
{
    /* A splash: an uneven pool with a ragged edge and a few thin tongues, small round and stretched drops round it.
     * The pixel value is how thick the blood is. The game blends decals as src + dst * (1 - alpha) (premultiplied: the
     * original bullet holes have black where they are clear), so the palette colour is multiplied by its alpha.
     *
     * THE SQUARE (cause found 2026-11-20 with the [STAINTEX] log): the texture has one level, but its palette does NOT
     * start right after the pixels: the GPU's palette address is pixels + n*n + 0x40 (a 64 byte gap). Writing the palette
     * at +0 shifted every colour by 16 entries, and the "clear" index 0 showed entry 16 (a faint colour) = the square.
     * (A mip chain stored in the palette bytes was tried first: wrong guess, levels = 1. The code is kept, zm = 0.) */
    static const float dx[9] = { 0.62f, -0.70f, 0.20f, -0.30f, 0.80f, -0.58f, 0.05f, 0.45f, -0.82f };
    static const float dy[9] = { 0.38f, 0.28f, -0.76f, -0.68f, -0.22f, 0.70f, 0.84f, -0.58f, -0.12f };
    static const float dr[9] = { 0.075f, 0.05f, 0.09f, 0.045f, 0.04f, 0.065f, 0.04f, 0.055f, 0.035f };
    static const float tg[5] = { 0.4f, 1.9f, 3.0f, 4.3f, 5.5f };       /* tongue angles */
    static const float tl[5] = { 0.22f, 0.30f, 0.16f, 0.26f, 0.20f };  /* how far they reach beyond the pool */
    static const float tw[5] = { 0.16f, 0.12f, 0.20f, 0.14f, 0.18f };  /* their width (radians) */
    float lvl[1024], nxt[256];
    uint32_t chain = 0, m, zm, off = 0, lw;
    uint8_t *pb = (uint8_t *)s_st_pal;
    int x, y, k;
    (void)chain; (void)m;
    zm = 0;                                                   /* the texture has ONE level (measured, [STAINTEX]): no mip bytes */
    memset(s_st_pix, 0, sizeof s_st_pix);
    for (y = 0; y < (int)n; y++)
        for (x = 0; x < (int)n; x++) {
            float u = ((float)x + 0.5f) / (0.5f * (float)n) - 1.0f, v = ((float)y + 0.5f) / (0.5f * (float)n) - 1.0f;
            float r = sqrtf(u * u + v * v), th = atan2f(v, u);
            float r0 = 0.34f + 0.16f * (st_noise(2.4f * cosf(th) + 7.0f, 2.4f * sinf(th) + 3.0f) - 0.5f) * 2.0f
                     + 0.05f * (st_noise(7.0f * cosf(th) + 1.0f, 7.0f * sinf(th) + 9.0f) - 0.5f) * 2.0f;
            float a, edge;
            for (k = 0; k < 5; k++) {
                float da = fabsf(th - tg[k]);
                if (da > 3.14159f) da = 6.28318f - da;
                r0 += tl[k] * expf(-(da * da) / (tw[k] * tw[k]));
            }
            a = st_smooth(r0 + 0.045f, r0 - 0.06f, r);
            for (k = 0; k < 9; k++) {
                float ddx = u - dx[k], ddy = v - dy[k], d = sqrtf(ddx * ddx + ddy * ddy), rad = atan2f(dy[k], dx[k]);
                float along = ddx * cosf(rad) + ddy * sinf(rad), across = -ddx * sinf(rad) + ddy * cosf(rad);
                float e = sqrtf((along / 1.6f) * (along / 1.6f) + across * across);   /* stretched away from the centre */
                float b = st_smooth(dr[k] + 0.03f, dr[k] - 0.025f, k & 1 ? e : d);
                if (b > a) a = b;
            }
            a *= 0.86f + 0.14f * st_noise(5.0f * u + 11.0f, 5.0f * v + 5.0f);       /* thicker and thinner patches */
            edge = st_smooth(1.0f, 0.82f, fmaxf(fabsf(u), fabsf(v)));            /* nothing reaches the texture's border */
            a *= edge;
            lvl[y * (int)n + x] = a;
            s_st_pix[st_morton((uint32_t)x, (uint32_t)y)] = (uint8_t)st_idx(a, zm);
        }
    for (k = 0; k < 256; k++) {
        float t = k >= (int)zm ? (float)(k - (int)zm) / (255.0f - (float)zm) : 0.0f, al = powf(t, 0.75f) * 0.96f;
        float core = t * t;                                              /* thick blood is dark, the thin edge is bright red */
        int c[3], j;
        for (j = 0; j < 3; j++) {
            float rim = (float)rgb[j] * (j == 0 ? 1.15f : 1.35f), dk = (float)rgb[j] * 0.45f;
            float col = rim + (dk - rim) * core;                         /* straight alpha: the decals blend SRC_ALPHA / ONE_MINUS_SRC_ALPHA */
            c[j] = (int)(col + 0.5f);
            if (c[j] > 255) c[j] = 255;
        }
        s_st_pal[k] = ((uint32_t)(al * 255.0f + 0.5f) << 24) | ((uint32_t)c[0] << 16) | ((uint32_t)c[1] << 8) | (uint32_t)c[2];
    }
    for (lw = n; lw > 1 && zm; lw /= 2) {                     /* (mip chain, unused: zm = 0) */
        uint32_t hw = lw / 2;
        for (y = 0; y < (int)hw; y++)
            for (x = 0; x < (int)hw; x++) {
                float s = lvl[(2 * y) * (int)lw + 2 * x] + lvl[(2 * y) * (int)lw + 2 * x + 1]
                        + lvl[(2 * y + 1) * (int)lw + 2 * x] + lvl[(2 * y + 1) * (int)lw + 2 * x + 1];
                nxt[y * (int)hw + x] = s * 0.25f;
                pb[off + st_morton((uint32_t)x, (uint32_t)y)] = (uint8_t)st_idx(s * 0.25f, zm);
            }
        memcpy(lvl, nxt, (size_t)hw * hw * sizeof(float));
        off += hw * hw;
    }
    s_st_n = n;
}

/* ---- the hi-res atlas: the user's blood pictures (mods\recomp\blood\atlas.png, 2048x2048), tinted with the blood colour and given
 * a full mip chain; the GPU side (nv2a_pb_exec.c texdec_stain_hires) draws the decal texture from it ---- */
static uint32_t *s_at_src;
static uint32_t s_at_w, s_at_h;
static int s_at_state, s_at_rgb[3] = { -1, -1, -1 };      /* state: 0 not tried, 1 loaded, 2 built for s_at_rgb, -1 no atlas */

/* the drip pictures, drawn here (ARGB, the red channel = how dark the blood is, g/b = the white shine of a wet drop):
 * a trail (thin, a little wavy, fading in at the top, 128x256 at x 1024) and a bead (a tear drop, 128x256 at x 1152) */
static void st_paint_drips(uint32_t *src, uint32_t w)
{
    uint32_t x, y;
    for (y = 0; y < 256; y++)
        for (x = 0; x < 128; x++) {
            float fy = (float)y, fx = (float)x - 64.0f;
            /* like a real run of blood: a fat straight line of even width with a glossy stripe on one side, and a round bulb on its end */
            /* the node is a tiny rectangle on screen, so the picture is read from a high mip level where thin shapes smear into
             * their neighbours: the trail fills its whole width (the node's width IS the line's width) and the bead fills its cell */
            float hw = 64.0f;
            float al = (hw - fabsf(fx)) / 14.0f, tt = (fy - 12.0f) / 220.0f;
            float bx = fx, by = fy - 128.0f, hb;
            uint32_t a, r, gb = 0;
            if (al < 0.0f) al = 0.0f;
            if (al > 1.0f) al = 1.0f;
            a = (uint32_t)(al * 240.0f);
            r = (uint32_t)fmaxf(120.0f, 205.0f - 70.0f * fminf(1.0f, fabsf(fx) / hw));
            if (fx > -40.0f && fx < -16.0f && fy > 20.0f) gb = 105u;   /* the gloss */
            src[(768u + y) * w + 1024u + x] = (a << 24) | (r << 16) | (gb << 8) | gb;
            /* the bead: a round drop (drawn 2 x taller because the picture is stretched to a quad, 128 x 256 texels) */
            /* a water drop: a soft point at the top that fattens down to a round, heavy belly (widest at 65%) */
            if (tt <= 0.0f || tt >= 1.0f) hb = 0.0f;
            else hb = 50.0f * sqrtf(fmaxf(0.0f, sinf(3.14159265f * powf(tt, 1.6f))));
            al = (hb - fabsf(bx)) / 9.0f;                         /* a wide soft edge: no hard rim */
            if (al < 0.0f) al = 0.0f;
            if (al > 1.0f) al = 1.0f;
            a = (uint32_t)(al * 245.0f);
            r = (uint32_t)fmaxf(120.0f, 215.0f - 50.0f * fminf(1.0f, fabsf(bx) / (hb + 0.1f)));
            gb = 0;
            if ((bx + 20.0f) * (bx + 20.0f) + (fy - 150.0f) * (fy - 150.0f) / 4.0f < 150.0f && hb > 20.0f) gb = 150u;   /* the wet shine */
            src[(768u + y) * w + 1152u + x] = (a << 24) | (r << 16) | (gb << 8) | gb;
        }
}

static int st_atlas_ready(const int rgb[3])
{
    uint32_t total = 0, w, h, n = 0, lo[12], lw[12], lh[12], i, k, *buf;
    float c[3], mx = (float)(rgb[0] > rgb[1] ? (rgb[0] > rgb[2] ? rgb[0] : rgb[2]) : (rgb[1] > rgb[2] ? rgb[1] : rgb[2])), s, lut[256];
    if (s_at_state == 0) {
        s_at_src = stain_atlas_load(&s_at_w, &s_at_h);
        if (s_at_src && s_at_w == 2048 && s_at_h == 3072) {
            s_at_state = 1;
        } else {
            if (s_at_src)
                fprintf(stderr, "[STAIN] atlas has the wrong size (%ux%u, it must be 2048x3072)\n", (unsigned)s_at_w, (unsigned)s_at_h);
            free(s_at_src);
            s_at_src = NULL;
            s_at_state = -1;
        }
    }
    if (s_at_state < 0)
        return 0;
    if (s_at_state == 2 && rgb[0] == s_at_rgb[0] && rgb[1] == s_at_rgb[1] && rgb[2] == s_at_rgb[2])
        return 1;
    w = s_at_w;
    h = s_at_h;
    for (;;) {                                                    /* the layout the GPU side expects (texdec_relayout) */
        lw[n] = w; lh[n] = h; lo[n] = total;
        total += w * h;
        n++;
        if ((w <= 1 && h <= 1) || n >= 12)
            break;
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    buf = (uint32_t *)malloc((size_t)total * 4);
    if (!buf)
        return s_at_state == 2;
    if (mx < 8.0f) { c[0] = 1.0f; c[1] = 0.0f; c[2] = 0.0f; s = 1.0f; }
    else { c[0] = rgb[0] / mx; c[1] = rgb[1] / mx; c[2] = rgb[2] / mx; s = mx / 77.0f; }
    if (s < 0.45f) s = 0.45f;
    if (s > 2.2f) s = 2.2f;
    for (k = 0; k < 256; k++)
        lut[k] = powf((float)k / 255.0f, 1.9f) * 0.46f * s;     /* the pictures' red channel is how dark the blood is (deep, dark red like real blood; the first 0.62 shone too bright on walls) */
    for (i = 0; i < s_at_w * s_at_h; i++) {
        uint32_t p = s_at_src[i], a = p >> 24, r = (p >> 16) & 255u, g = (p >> 8) & 255u, b = p & 255u, o = a << 24;
        float v, spec;
        int j;
        if (!a) { buf[i] = 0; continue; }
        v = lut[r];
        spec = (float)(g < b ? g : b) / 255.0f;                   /* the white shine of wet drops */
        for (j = 0; j < 3; j++) {
            float tone = j == 0 ? 0.80f : 0.80f * c[j] + 0.09f;       /* a touch of brown in the dark red: pure saturated red looked painted on the wall */
            float x = (j == 0 ? c[j] : 1.0f) * tone * v * (1.0f - spec) + spec * (v + 0.15f > 1.0f ? 1.0f : v + 0.15f) * 0.4f;
            int q = (int)(x * 255.0f + 0.5f);
            o |= (uint32_t)(q > 255 ? 255 : q) << (16 - 8 * j);
        }
        buf[i] = o;
    }
    for (k = 1; k < n; k++)
        texmod_downsample(buf + lo[k - 1], lw[k - 1], lh[k - 1], buf + lo[k]);
    g_stain_atlas_w = s_at_w;
    g_stain_atlas_h = s_at_h;
    g_stain_atlas_total = total;
    MemoryBarrier();
    g_stain_atlas = buf;                                          /* the old buffer is left (the GPU side may be reading it) */
    s_at_rgb[0] = rgb[0]; s_at_rgb[1] = rgb[1]; s_at_rgb[2] = rgb[2];
    s_at_state = 2;
    fprintf(stderr, "[STAIN] atlas ready (blood colour %d %d %d)\n", rgb[0], rgb[1], rgb[2]);
    return 1;
}

extern void game_blood_stain_rgb(int rgb[3]);

extern volatile uint32_t g_stain_tex_pix, g_stain_tex_pal;    /* nv2a_pb_exec.c: logs what the GPU decodes of this texture */

/* a record whose texture is a palettised 16x16 or 32x32 picture (SHPX object, header 7B 40 .. at tex+tex[+0x14]): its size, else 0 */
static uint32_t st_rec_size(uint32_t rec, uint32_t *hdr_out)
{
    uint32_t tex = MEM32(rec + 4), hdr, w, h;
    if (!st_ok(tex) || MEM32(tex) != 0x58504853u /* "SHPX" */ || MEM32(tex + 0x14) < 0x20u || MEM32(tex + 0x14) > 0x200u)
        return 0;
    hdr = tex + MEM32(tex + 0x14);
    if (!st_ok(hdr) || MEM8(hdr) != 0x7Bu)
        return 0;
    w = MEM16(hdr + 4);
    h = MEM16(hdr + 6);
    if (w != h || (w != 16 && w != 32))
        return 0;
    if (!(MEMF(rec + 0x1C) < 1.5f && MEMF(rec + 0x20) < 1.5f))
        return 0;                                                 /* an atlas of several pictures: the splat would be cut */
    *hdr_out = hdr;
    return w;
}

/* the record of the blood type: its key is remembered per decal manager (the game builds a new manager with its own set
 * of records for every level, and the set differs: the key 9DDC3F55 of the first level is not in all of them) */
static uint32_t s_st_selmgr, s_st_selbeg, s_st_selkey;
unsigned snow_surface_redirects;
/* Native surface marks must never sample the atlas borrowed by st_record.
 * Only the game's surface caller goes through here, not custom stains. */
uint32_t game_surface_key(uint32_t mgr,uint32_t key)
{
    if(!key || !s_st_selkey || mgr!=s_st_selmgr || !st_ok(mgr))return key;
    uint32_t beg=MEM32(mgr+0x124),end=MEM32(mgr+0x128);
    if(beg!=s_st_selbeg || end<=beg || end-beg>64*0x34 || (end-beg)%0x34 || !st_ok(end))return key;
    uint32_t src=0,atlas=0,best=0;
    for(uint32_t r=beg;r<end;r+=0x34){
        if(MEM32(r)==s_st_selkey)atlas=MEM32(r+4);
        if(MEM32(r)==key)src=r;
    }
    if(!src || !atlas || MEM32(src+4)!=atlas)return key;
    float score=1e9f;
    for(uint32_t r=beg;r<end;r+=0x34){
        uint32_t tex=MEM32(r+4);
        if(!MEM32(r) || tex==atlas || !st_ok(tex) || MEM32(tex)!=0x58504853u)continue;
        float d=fabsf(MEMF(src+8)-MEMF(r+8))+fabsf(MEMF(src+12)-MEMF(r+12));
        if(d<score){score=d;best=MEM32(r);}
    }
    snow_surface_redirects++;
    return best;
}

static uint32_t st_pick(uint32_t mgr, uint32_t beg, uint32_t end)
{
    uint32_t rec, best = 0;
    int best_score = -1, idx = 0;
    for (rec = beg; rec < end; rec += 0x34u, idx++) {
        uint32_t hdr = 0, n = st_rec_size(rec, &hdr), tex = MEM32(rec + 4);
        int score = -1;
        if (n) {
            score = 1 + (MEM32(rec) == ST_KEY ? 100 : 0) + (MEM32(rec + 0x2C) == 0 ? 10 : 0) + (n == 32 ? 5 : 0);
            if (st_ok(tex) && MEM32(tex + 0x10) == 0x63697262u /* "bric" */)
                score += 50;
        }
        fprintf(stderr, "[STAIN] manager %08X record %d key %08X tex %08X name %.4s hdr %08X %s size %u live %u -> score %d\n",
                (unsigned)mgr, idx, (unsigned)MEM32(rec), (unsigned)tex, st_ok(tex) ? (const char *)XBOX_PTR(tex + 0x10) : "----",
                (unsigned)hdr, n ? "P8" : "not usable", (unsigned)n, (unsigned)MEM32(rec + 0x2C), score);
        if (score > best_score) { best_score = score; best = rec; }
    }
    if (best)
        fprintf(stderr, "[STAIN] manager %08X: record key %08X taken for blood\n", (unsigned)mgr, (unsigned)MEM32(best));
    else
        fprintf(stderr, "[STAIN] manager %08X: no usable record (needs a 16x16 or 32x32 palettised texture): no stains here\n", (unsigned)mgr);
    s_st_selmgr = mgr;
    s_st_selbeg = beg;
    s_st_selkey = best ? MEM32(best) : 0;
    return best;
}

/* finds the record of the blood type and puts the splat into its texture; returns the record or 0 */
static uint32_t st_record(uint32_t mgr)
{
    uint32_t beg = MEM32(mgr + 0x124), end = MEM32(mgr + 0x128), rec = 0, hdr = 0, n, pix, pal;
    int rgb[3];
    if (!st_ok(beg) || !st_ok(end) || end <= beg || end - beg > 0x34u * 64u)
        return 0;
    if (mgr == s_st_selmgr && beg == s_st_selbeg) {
        if (!s_st_selkey)
            return 0;                                             /* this level has no usable record (logged once) */
        for (rec = beg; rec < end; rec += 0x34u)
            if (MEM32(rec) == s_st_selkey)
                break;
        if (rec >= end)
            rec = 0;
    }
    if (!rec)
        rec = st_pick(mgr, beg, end);
    if (!rec)
        return 0;
    n = st_rec_size(rec, &hdr);
    if (!n)
        return 0;
    pix = hdr + 0x10;
    if (g_stain_tex_pix != pix) {
        g_stain_tex_pix = pix;
        g_stain_tex_pal = 0;                                      /* the GPU tells us its palette address at its first decode */
    }
    pal = pix + n * n + 0x40u;                                    /* measured on 32x32: 64 bytes after the pixels */
    if (g_stain_tex_pal >= pix + n * n && g_stain_tex_pal <= pix + n * n + 0x200u && !(g_stain_tex_pal & 3u))
        pal = g_stain_tex_pal;
    game_blood_stain_rgb(rgb);
    s_st_atlas_on = st_atlas_ready(rgb);                          /* before the 32x32 bytes change: that change decodes the slot again */
    if (rgb[0] != s_st_rgb[0] || rgb[1] != s_st_rgb[1] || rgb[2] != s_st_rgb[2] || s_st_n != n) {
        s_st_rgb[0] = rgb[0]; s_st_rgb[1] = rgb[1]; s_st_rgb[2] = rgb[2];
        st_make_tex(rgb, n);
    }
    if (memcmp((const void *)XBOX_PTR(pix), s_st_pix, n * n) || memcmp((const void *)XBOX_PTR(pal), s_st_pal, 1024)) {
        memcpy((void *)XBOX_PTR(pix), s_st_pix, n * n);
        memcpy((void *)XBOX_PTR(pal), s_st_pal, 1024);
        if (st_log_on())
            fprintf(stderr, "[STAIN] blood splat (%ux%u) written into the texture at %08X, palette %08X (colour %d %d %d)\n", (unsigned)n,
                    (unsigned)n, (unsigned)pix, (unsigned)pal, rgb[0], rgb[1], rgb[2]);
    }
    return rec;
}

/* ---- calls into the game (guest stack scratch; every register the hook's caller may hold is put back) ---- */
typedef struct { uint32_t eax, ecx, edx, ebx, esi, edi, ebp, esp; RecompXmm x[8]; double fs[8]; int ft; } StSave;

static void st_save(StSave *s)
{
    s->eax = g_eax; s->ecx = g_ecx; s->edx = g_edx; s->ebx = g_ebx; s->esi = g_esi; s->edi = g_edi; s->ebp = g_ebp; s->esp = esp;
    s->x[0] = g_xmm0; s->x[1] = g_xmm1; s->x[2] = g_xmm2; s->x[3] = g_xmm3; s->x[4] = g_xmm4; s->x[5] = g_xmm5; s->x[6] = g_xmm6; s->x[7] = g_xmm7;
    memcpy(s->fs, g_fp_stack, sizeof s->fs);
    s->ft = g_fp_top;
}

static void st_load(const StSave *s)
{
    g_eax = s->eax; g_ecx = s->ecx; g_edx = s->edx; g_ebx = s->ebx; g_esi = s->esi; g_edi = s->edi; g_ebp = s->ebp; esp = s->esp;
    g_xmm0 = s->x[0]; g_xmm1 = s->x[1]; g_xmm2 = s->x[2]; g_xmm3 = s->x[3]; g_xmm4 = s->x[4]; g_xmm5 = s->x[5]; g_xmm6 = s->x[6]; g_xmm7 = s->x[7];
    memcpy(g_fp_stack, s->fs, sizeof s->fs);
    g_fp_top = s->ft;
}

static float st_len(float x, float y, float z) { return sqrtf(x * x + y * y + z * z); }

static uint32_t s_ray_obj;                                        /* what the last st_ray hit, as the game reported it */
static int st_hit_is_soldier(void) { return st_ok(s_ray_obj) && MEM32(s_ray_obj) == 0x317008u; }
/* the world ray from a to b. 1 = hit: point p, unit normal n (n_ok = 0 when the game's result did not hold a sane normal) */
static int st_ray(const float a[3], const float b[3], float p[3], float n[3], int *n_ok)
{
    StSave sv;
    uint32_t world = MEM32(0x3DEA20), base, Q, R, obj, i;
    float frac, w = MEMF(0x3210B0), nr[3];
    *n_ok = 0;
    if (!st_ok(world))
        return 0;
    st_save(&sv);
    base = (sv.esp - 0x300u) & ~0xFu;
    Q = base;
    R = base + 0x30u;
    for (i = 0; i < 0xC0u; i += 4)
        MEM32(base + i) = 0;
    MEMF(Q + 0x00) = a[0]; MEMF(Q + 0x04) = a[1]; MEMF(Q + 0x08) = a[2]; MEMF(Q + 0x0C) = w;
    MEMF(Q + 0x10) = b[0]; MEMF(Q + 0x14) = b[1]; MEMF(Q + 0x18) = b[2]; MEMF(Q + 0x1C) = w;
    MEM8(Q + 0x20) = 1;
    MEM32(Q + 0x24) = 0x4006u;
    MEMF(R + 0x14) = 1.0f;
    MEM32(R + 0x20) = 0;
    esp = base - 0x40u;
    g_ecx = world;
    PUSH32(esp, R);
    PUSH32(esp, Q);
    PUSH32(esp, 0x000FAA1Bu);
    RECOMP_ABI_CALL(0x002236B0u, sub_002236B0);
    obj = MEM32(R + 0x20);
    s_ray_obj = obj;
    frac = MEMF(R + 0x14);
    /* THE NORMAL IS AT R+0 (x y z w). Until 2026-12-16 a second guess at R+4 was also read and taken when its length was "closer to 1": that
     * is the same vector shifted by one float, (ny nz w), so every FLAT floor (nx = 0) came back as a wall facing +y. Flat floors got stretched
     * vertical streaks instead of spatters, pool probes called the floor "blocked", and axis-facing walls missed their marks. */
    for (i = 0; i < 3; i++)
        nr[i] = MEMF(R + 4u * i);
    st_load(&sv);
    if (st_log_on())
        fprintf(stderr, "[STAIN] ray (%.2f %.2f %.2f)->(%.2f %.2f %.2f): obj %08X frac %.3f normal (%.2f %.2f %.2f)\n",
                (double)a[0], (double)a[1], (double)a[2], (double)b[0], (double)b[1], (double)b[2], (unsigned)obj, (double)frac,
                (double)nr[0], (double)nr[1], (double)nr[2]);
    if (!obj || !(frac > 0.0f) || !(frac < 1.0f))
        return 0;
    for (i = 0; i < 3; i++)
        p[i] = a[i] + (b[i] - a[i]) * frac;
    {
        float l = st_len(nr[0], nr[1], nr[2]);
        if (fabsf(l - 1.0f) < 0.12f) {                             /* a NaN fails this too */
            n[0] = nr[0] / l; n[1] = nr[1] / l; n[2] = nr[2] / l;
            *n_ok = 1;
        }
    }
    return 1;
}

/* ---- living wall blood: a splat starts small and spreads, drips run down from it ----
 * The game's decal nodes have no age, so the corners (node +0..+0x2C) are rewritten every frame from our own clock. A node
 * the pool gave to someone else (its corners differ from what we wrote last) is dropped from the list. */
typedef struct {
    uint32_t node;
    DWORD t0;
    int kind;                        /* 1 growing splat, 2 drip trail (stretches), 3 drip head (a bead that slides down) */
    float dur, run;                  /* seconds to full size; metres a drip runs */
    float c[3], off[4][3], up[3], side[3];
    float last[12];
    int seg;                         /* drip trail: which of its 3 pieces (a bent line = 3 straight pieces joined end to end) */
    float jo[4], jw[4];              /* the joints between the pieces: sideways bend (m) and half width (m); jo[3] is the bead's */
} StAnim;
#define ST_ANIMS 128
static StAnim s_anim[ST_ANIMS];
static int s_anim_mode;              /* set by st_wall / st_floor: 0 none, 1 growing splat, 2 drip trail, 3 drip bead */
static float s_anim_up[3], s_anim_run, s_anim_dur;
static int s_anim_seg, s_anim_idx;
static float s_anim_jo[4], s_anim_jw[4];

#define ST_DRIP_LEN 0.30f            /* metres of drip the picture in the atlas shows (26 mm x 300 mm) */
static float s_anim_n[3];

static void st_anim_apply(StAnim *a, float u)
{
    float e = 1.0f - (1.0f - u) * (1.0f - u) * (1.0f - u), s = 0.25f + 0.75f * e;
    int k, j;
    if (a->kind >= 2)                                             /* a drip runs like a thick liquid: it starts fast, then slows */
        e = 1.0f - powf(1.0f - u, 1.7f);
    if (a->kind == 2) {                                           /* uv window of the drip picture: the lower part of it, as long as the drip is */
        float frac = a->run * e / ST_DRIP_LEN;
        MEMF(a->node + 0x34) = (1008.0f - (frac > 1.0f ? 1.0f : frac) * 224.0f) / 3072.0f;
        MEMF(a->node + 0x3C) = 1008.0f / 3072.0f;
    }
    for (k = 0; k < 4; k++) {
        float o[3], v = a->off[k][0] * a->up[0] + a->off[k][1] * a->up[1] + a->off[k][2] * a->up[2];
        /* the game's quad: corner k has uv (u0 | u1, v0 | v1) = (k even | odd, k < 2 | k >= 2) (the draw loop, sub_000AA9CB..):
         * corners 0, 1 are the TOP of the picture, 1 and 3 its right side; our frame (up, side) is built here, not taken from its quad */
        int top = k < 2;
        float sk = (k & 1) ? 1.0f : -1.0f;
        for (j = 0; j < 3; j++) {
            float h = a->off[k][j] - a->up[j] * v;
            /* the drip has its real size in metres, whatever size the game's decal call turns into */
            if (a->kind == 2)                                     /* ONE picture (a line with a round drop at its end) as long as the drip has run */
                o[j] = a->c[j] + a->side[j] * (sk * a->jw[0] + (top ? 0.0f : a->jo[1] * e)) + a->up[j] * (top ? 0.004f : -a->run * e);
            else
                o[j] = a->c[j] + (h + a->up[j] * v) * s;
        }
        for (j = 0; j < 3; j++) {
            MEMF(a->node + 4u * (uint32_t)(k * 3 + j)) = o[j];
            a->last[k * 3 + j] = o[j];
        }
    }
}

void game_stain_anim(void)
{
    static DWORD s_t;
    int i;
    DWORD now = GetTickCount();
    if (now == s_t)
        return;
    s_t = now;
    for (i = 0; i < ST_ANIMS; i++) {
        StAnim *a = &s_anim[i];
        uint32_t lo = s_dec_base, hi = s_dec_base + s_dec_cap * 0x44u;
        float u;
        int k, same = 1;
        if (!a->node)
            continue;
        if (a->node < lo || a->node >= hi) { a->node = 0; continue; }
        for (k = 0; k < 12; k++)
            if (MEMF(a->node + 4u * (uint32_t)k) != a->last[k])
                same = 0;
        if (!same) { a->node = 0; continue; }                     /* stolen and reused by the pool */
        u = (float)(now - a->t0) / (a->dur * 1000.0f);
        if (u >= 1.0f) {
            st_anim_apply(a, 1.0f);
            a->node = 0;                                          /* finished: the node stays as the game keeps it */
            continue;
        }
        st_anim_apply(a, u);
    }
}

static void st_anim_add(uint32_t node)
{
    int i, k, j, slot = -1;
    StAnim *a;
    DWORD now = GetTickCount(), oldest = 0xFFFFFFFFu;
    for (i = 0; i < ST_ANIMS; i++)
        if (!s_anim[i].node) { slot = i; break; }
        else if (s_anim[i].t0 < oldest) { oldest = s_anim[i].t0; slot = i; }
    a = &s_anim[slot];
    memset(a, 0, sizeof *a);
    a->node = node; a->t0 = now; a->dur = s_anim_dur; a->run = s_anim_run; a->kind = s_anim_mode;
    for (j = 0; j < 3; j++) {
        a->up[j] = s_anim_up[j];
        a->c[j] = 0.0f;
    }
    for (k = 0; k < 4; k++)
        for (j = 0; j < 3; j++) {
            a->off[k][j] = MEMF(node + 4u * (uint32_t)(k * 3 + j));
            a->c[j] += a->off[k][j] * 0.25f;
        }
    for (k = 0; k < 4; k++)
        for (j = 0; j < 3; j++)
            a->off[k][j] -= a->c[j];
    {                                                             /* the sideways direction along the wall: our own frame, up x normal (the picture's right) */
        float sx = a->up[1] * s_anim_n[2] - a->up[2] * s_anim_n[1], sy = a->up[2] * s_anim_n[0] - a->up[0] * s_anim_n[2],
              sz = a->up[0] * s_anim_n[1] - a->up[1] * s_anim_n[0], l = sqrtf(sx * sx + sy * sy + sz * sz);
        l = l > 1e-6f ? 1.0f / l : 0.0f;
        a->side[0] = sx * l; a->side[1] = sy * l; a->side[2] = sz * l;
    }
    if (st_log_on() && a->kind == 2) {                            /* [DRIP]: how the game's own quad lies against our frame (first ones only) */
        static int logged;
        if (logged < 12) {
            float ty = 0.0f, tx = 0.0f, ru = 0.0f, rs = 0.0f;
            for (j = 0; j < 3; j++) {
                ty += (a->off[0][j] - a->off[2][j]) * a->up[j];     /* corner 0 - corner 2: the picture's v direction */
                tx += (a->off[1][j] - a->off[0][j]) * a->side[j];   /* corner 1 - corner 0: the picture's u direction */
            }
            (void)ru; (void)rs;
            logged++;
            fprintf(stderr, "[DRIP] game quad: top-bottom along up %.3f, left-right along side %.3f (size 2*|x| = %.3f; top-bottom > 0 = upright)\n",
                    (double)ty, (double)tx, (double)(st_len(a->off[0][0] - a->off[2][0], a->off[0][1] - a->off[2][1], a->off[0][2] - a->off[2][2])));
        }
    }
    a->seg = s_anim_seg;
    memcpy(a->jo, s_anim_jo, sizeof a->jo);
    memcpy(a->jw, s_anim_jw, sizeof a->jw);
    st_anim_apply(a, 0.0f);                                      /* never one frame at full size */
}

/* one stain: position, unit normal (pointing out of the surface), size */
static unsigned s_sp_ok, s_sp_no;          /* decals the game's decal manager took / refused (the [JETMARK] counters) */
static int s_wall_done;                     /* st_wall got as far as making its mark */
static uint32_t s_sp_node;                  /* the node the last st_spawn made, 0 = none */
static int st_spawn(const float p[3], const float n[3], float size, const StEnt *ent, int flip, int norot)
{
    StSave sv;
    uint32_t mgr = MEM32(0x3C5A78), rec, node, base, B, out, i;
    float o8, oC, o10, o14, o18;
    s_sp_node = 0;
    if (!st_ok(mgr))
        return 0;
    rec = st_record(mgr);
    if (!rec)
        return 0;
    if (!s_st_atlas_on)
        ent = NULL;                                               /* the small drawn splat: the whole texture */
    o8 = MEMF(rec + 8); oC = MEMF(rec + 0xC); o10 = MEMF(rec + 0x10); o14 = MEMF(rec + 0x14); o18 = MEMF(rec + 0x18);
    MEMF(rec + 8) = size; MEMF(rec + 0xC) = size; MEMF(rec + 0x10) = 1.0f; MEMF(rec + 0x14) = 1.0f;
    if (norot)
        MEMF(rec + 0x18) = 0.0f;                                  /* a wall splat keeps its drips pointing down */
    st_save(&sv);
    base = (sv.esp - 0x200u) & ~0xFu;
    B = base;
    out = base + 0x40u;
    for (i = 0; i < 0x50u; i += 4)
        MEM32(base + i) = 0;
    MEMF(B + 0x00) = n[0]; MEMF(B + 0x04) = n[1]; MEMF(B + 0x08) = n[2];
    MEMF(B + 0x10) = p[0] + n[0] * 0.004f; MEMF(B + 0x14) = p[1] + n[1] * 0.004f; MEMF(B + 0x18) = p[2] + n[2] * 0.004f;
    MEMF(B + 0x1C) = 1.0f;
    esp = base - 0x40u;
    g_ecx = mgr;
    PUSH32(esp, out);
    PUSH32(esp, MEM32(rec));
    PUSH32(esp, 0x000AB5C5u);
    RECOMP_ABI_CALL(0x000AA880u, sub_000AA880);
    node = g_eax;
    if (st_ok(node) || (node >= 0x3C3FE8u && node < 0x3C5A78u)) {
        PUSH32(esp, 0);
        PUSH32(esp, B);
        PUSH32(esp, rec);
        PUSH32(esp, node);
        PUSH32(esp, 0x000AB5DBu);
        RECOMP_ABI_CALL(0x000AAD50u, sub_000AAD50);
        if (ent) {                                                /* the node's picture: a rectangle of the atlas (UV at +0x30..+0x3C) */
            float ua = flip ? ent->u1 : ent->u0, ub = flip ? ent->u0 : ent->u1;
            MEMF(node + 0x30) = ua; MEMF(node + 0x34) = ent->v0 * (2048.0f / 3072.0f);   /* the tables count in 2048 both ways; atlas3 is 3072 high */
            MEMF(node + 0x38) = ub; MEMF(node + 0x3C) = ent->v1 * (2048.0f / 3072.0f);
        }
        if (s_anim_mode)
            st_anim_add(node);
    } else {
        node = 0;
    }
    st_load(&sv);
    s_sp_node = node;
    if (node) s_sp_ok++; else s_sp_no++;
    MEMF(rec + 8) = o8; MEMF(rec + 0xC) = oC; MEMF(rec + 0x10) = o10; MEMF(rec + 0x14) = o14; MEMF(rec + 0x18) = o18;
    if (st_log_on())
        fprintf(stderr, "[STAIN] spawn at %.2f %.2f %.2f normal %.2f %.2f %.2f size %.2f -> %s (live %u of %u)\n", (double)p[0], (double)p[1],
                (double)p[2], (double)n[0], (double)n[1], (double)n[2], (double)size, node ? "ok" : "no node", (unsigned)MEM32(mgr + 0x120),
                (unsigned)s_dec_cap);
    return node != 0;
}

static float s_st_cap;                                            /* > 0: the wall splat's fitted size (st_wall) */
/* two pictures drawn in code into the free strip of the atlas (x 1024..1279, y 768..1023; the crops end at y 768) */
static const StEnt k_st_trail = { 0.50049f, 0.375245f, 0.56201f, 0.499755f, 1.0f, 0 };
static const StEnt k_st_head  = { 0.56299f, 0.375245f, 0.62451f, 0.499755f, 1.0f, 0 };

/* ---- SHEETS (2026-12-18): a big stain is not one flat square that hangs past the wall's end: the picture is cut into tiles, every tile
 * corner is checked with the game's ray, and only the tiles that lie on the surface are made (a tile on the edge is tried in quarters).
 * On a floor the corners also follow its height. up x n = the picture's right; hw, hh = half width and height in metres. ---- */
#include "blood_impact_tab.h"
static int st_sheet_empty(const StEnt *e, int flip, float u0, float v0, float u1, float v1)     /* nothing painted in this part of the picture */
{
    int x, y, n = 0, x0, x1, y0, y1;
    float a = flip ? 1.0f - u1 : u0, b = flip ? 1.0f - u0 : u1;
    if (!s_at_src)
        return 0;
    x0 = (int)((e->u0 + (e->u1 - e->u0) * a) * 2048.0f); x1 = (int)((e->u0 + (e->u1 - e->u0) * b) * 2048.0f);
    y0 = (int)((e->v0 + (e->v1 - e->v0) * v0) * 2048.0f); y1 = (int)((e->v0 + (e->v1 - e->v0) * v1) * 2048.0f);
    for (y = y0; y < y1 && y < (int)s_at_h; y += 2)
        for (x = x0; x < x1 && x < (int)s_at_w; x += 2)
            if ((s_at_src[(uint32_t)y * s_at_w + (uint32_t)x] >> 24) > 60u && ++n > 2)
                return 0;
    return 1;
}
typedef struct { float w[3]; int ok; } StPt;
static void st_sheet_pt(const float p[3], const float n[3], const float up[3], const float side[3], float X, float Y, int floor, StPt *o)
{
    float a[3], b[3], q[3], n2[3], dist, reach = floor ? 0.6f : 0.25f;
    int j, ok2;
    for (j = 0; j < 3; j++) {
        o->w[j] = p[j] + side[j] * X + up[j] * Y;
        a[j] = o->w[j] + n[j] * reach;
        b[j] = o->w[j] - n[j] * reach;
    }
    o->ok = 0;
    if (st_ray(a, b, q, n2, &ok2)) {
        dist = (q[0] - p[0]) * n[0] + (q[1] - p[1]) * n[1] + (q[2] - p[2]) * n[2];
        if (st_hit_is_soldier()) { o->ok = 1; dist = 0.0f; }          /* a man lies there: the surface goes on under him */
        else o->ok = fabsf(dist) < (floor ? 0.35f : 0.05f + 0.012f * sqrtf(X * X + Y * Y));
        if (o->ok && floor)
            for (j = 0; j < 3; j++) o->w[j] += n[j] * dist;
    }
}
static int st_sheet_tile(const float n[3], const StPt *c[4], const StEnt *e, int flip, float u0, float v0, float u1, float v1, float lift)
{
    StEnt t = *e;
    float a = flip ? 1.0f - u0 : u0, b = flip ? 1.0f - u1 : u1, mid[3];
    int k, j;
    if (st_sheet_empty(e, flip, u0, v0, u1, v1))
        return 0;
    t.u0 = e->u0 + (e->u1 - e->u0) * a; t.u1 = e->u0 + (e->u1 - e->u0) * b;
    t.v0 = e->v0 + (e->v1 - e->v0) * v0; t.v1 = e->v0 + (e->v1 - e->v0) * v1;
    for (j = 0; j < 3; j++) mid[j] = 0.25f * (c[0]->w[j] + c[1]->w[j] + c[2]->w[j] + c[3]->w[j]);
    if (!st_spawn(mid, n, 0.5f * st_len(c[1]->w[0] - c[0]->w[0], c[1]->w[1] - c[0]->w[1], c[1]->w[2] - c[0]->w[2]), &t, 0, 1) || !s_sp_node)
        return 0;
    for (k = 0; k < 4; k++)                                       /* corners 0, 1 = the picture's top, 1, 3 = its right side (the draw loop's order) */
        for (j = 0; j < 3; j++)
            MEMF(s_sp_node + 4u * (uint32_t)(k * 3 + j)) = c[k]->w[j] + n[j] * lift;
    return 1;
}
#define ST_SHEET 12
static int st_sheet(const float p[3], const float n[3], const float up[3], float cx, float cy, float hw, float hh, const StEnt *e, int flip, int floor)
{
    static StPt g[ST_SHEET + 1][ST_SHEET + 1];
    float side[3], m = hw > hh ? hw : hh;
    int nx, ny, x, y, made = 0, part = 0, cap = floor ? ST_SHEET : 8, old = s_anim_mode;
    static float lift = 0.004f;
    side[0] = up[1] * n[2] - up[2] * n[1]; side[1] = up[2] * n[0] - up[0] * n[2]; side[2] = up[0] * n[1] - up[1] * n[0];
    if (s_dec_cap <= ST_CAP_OLD) cap = 3;                         /* the game's small pool */
    nx = (int)ceilf(2.0f * hw / 0.45f); ny = (int)ceilf(2.0f * hh / 0.45f);
    if (m < 0.35f) nx = ny = 2;
    nx = nx < 1 ? 1 : nx > cap ? cap : nx; ny = ny < 1 ? 1 : ny > cap ? cap : ny;
    if (flip) cx = -cx;
    lift = lift > 0.0065f ? 0.004f : lift + 0.0005f;              /* big stains over each other must not fight for the same depth */
    s_anim_mode = 0;
    for (y = 0; y <= ny; y++)
        for (x = 0; x <= nx; x++)
            st_sheet_pt(p, n, up, side, cx - hw + 2.0f * hw * (float)x / (float)nx, cy + hh - 2.0f * hh * (float)y / (float)ny, floor, &g[y][x]);
    for (y = 0; y < ny; y++)
        for (x = 0; x < nx; x++) {
            const StPt *c[4] = { &g[y][x], &g[y][x + 1], &g[y + 1][x], &g[y + 1][x + 1] };
            int k = c[0]->ok + c[1]->ok + c[2]->ok + c[3]->ok, i, j;
            float u0 = (float)x / (float)nx, u1 = (float)(x + 1) / (float)nx, v0 = (float)y / (float)ny, v1 = (float)(y + 1) / (float)ny;
            if (k == 4) { made += st_sheet_tile(n, c, e, flip, u0, v0, u1, v1, lift); continue; }
            if (!k || part >= 14 || st_sheet_empty(e, flip, u0, v0, u1, v1)) continue;
            part++;
            {   /* on the edge: its four quarters */
                StPt s[3][3];
                for (j = 0; j < 3; j++)
                    for (i = 0; i < 3; i++) {
                        if (!(i & 1) && !(j & 1)) { s[j][i] = g[y + j / 2][x + i / 2]; continue; }
                        st_sheet_pt(p, n, up, side, cx - hw + 2.0f * hw * ((float)x + 0.5f * (float)i) / (float)nx,
                                    cy + hh - 2.0f * hh * ((float)y + 0.5f * (float)j) / (float)ny, floor, &s[j][i]);
                    }
                for (j = 0; j < 2; j++)
                    for (i = 0; i < 2; i++) {
                        const StPt *d[4] = { &s[j][i], &s[j][i + 1], &s[j + 1][i], &s[j + 1][i + 1] };
                        if (d[0]->ok && d[1]->ok && d[2]->ok && d[3]->ok)
                            made += st_sheet_tile(n, d, e, flip, u0 + (u1 - u0) * 0.5f * (float)i, v0 + (v1 - v0) * 0.5f * (float)j,
                                                  u0 + (u1 - u0) * 0.5f * (float)(i + 1), v0 + (v1 - v0) * 0.5f * (float)(j + 1), lift);
                    }
            }
        }
    s_anim_mode = old;
    return made;
}
/* impact picture i (0..11), its blood about 2 * half metres across, its centre on p, turned by ang (no drips in it: any angle is right) */
static int st_impact(const float p[3], const float n[3], float half, int i, float ang, int flip, int floor)
{
    const float *t = k_st_imp[i];
    float up[3], ref[3], a[3], l, s = 2.0f * half / (t[2] > t[3] ? t[2] : t[3]), ca = cosf(ang), sa = sinf(ang);
    StEnt e;
    int j;
    ref[0] = ref[1] = ref[2] = 0.0f;
    ref[fabsf(n[2]) > 0.7f ? 0 : 2] = 1.0f;
    l = ref[0] * n[0] + ref[1] * n[1] + ref[2] * n[2];
    for (j = 0; j < 3; j++) ref[j] -= n[j] * l;
    l = st_len(ref[0], ref[1], ref[2]);
    for (j = 0; j < 3; j++) ref[j] /= l;
    a[0] = ref[1] * n[2] - ref[2] * n[1]; a[1] = ref[2] * n[0] - ref[0] * n[2]; a[2] = ref[0] * n[1] - ref[1] * n[0];
    for (j = 0; j < 3; j++) up[j] = ref[j] * ca + a[j] * sa;
    e.u0 = t[0] / 2048.0f; e.u1 = (t[0] + t[2]) / 2048.0f; e.v0 = t[1] / 2048.0f; e.v1 = (t[1] + t[3]) / 2048.0f; e.scale = 1.0f; e.nodrip = 0;
    return st_sheet(p, n, up, (0.5f * t[2] - t[4]) * s, (t[5] - 0.5f * t[3]) * s, 0.5f * t[2] * s, 0.5f * t[3] * s, &e, flip, floor);
}

/* what kind of stain: a hit (a spatter), a death (a pool; satellites round it are hits) */
enum { ST_HIT = 0, ST_POOL = 1, ST_CHUNK = 2, ST_BLAST = 3 };   /* ST_CHUNK: a gib chunk landed: mult is the stain's WIDTH in metres (st_spawn takes the half width) */

int game_blood_flow_size_get(void);
static float st_user_mult(void)                                   /* the F1 row "Wall blood size" */
{
    static const float k[5] = { 1.0f, 1.4f, 1.8f, 3.9f, 11.7f };   /* Huge was 2.3; Extremely huge = 3 x Huge */
    int v = game_blood_flow_size_get();
    return k[v < 0 ? 0 : v > 4 ? 4 : v];
}

/* one stain on a surface with unit normal n. mult scales everything (level, the scale setting). With the hi-res atlas the
 * picture and size follow the surface: a wall takes one of the three big splats (never rotated: the drips hang down), a
 * floor a clean crop of droplets and spatter, a death on a floor the pool. Without the atlas the small drawn splat. */
static void st_put(const float p[3], const float n[3], float mult, int kind)
{
    int wall = fabsf(n[2]) < 0.6f;
    float r = st_rand();
    uint32_t mgr = MEM32(0x3C5A78);
    float um = (wall && s_anim_mode < 2) ? st_user_mult() : 1.0f; /* F1 "Wall blood size" sizes the wall splat only (not the drips, not the floor stains) */
    mult *= um;
    if (st_ok(mgr))
        (void)st_record(mgr);                                     /* settles s_st_atlas_on (and writes the texture) before the picture is chosen */
    if (!s_st_atlas_on) {
        st_spawn(p, n, wall && s_st_cap > 0.0f ? s_st_cap * 0.6f * um : (wall ? 0.16f + 0.14f * r : kind == ST_POOL ? 0.30f + 0.14f * r : 0.07f + 0.07f * r) * mult, NULL, 0, 0);
    } else if (kind == ST_POOL && !wall) {
        st_spawn(p, n, (0.34f + 0.14f * r) * mult, &k_st_pool[0], st_rand() < 0.5f, 0);
    } else if (wall && s_anim_mode >= 2) {                        /* a drip: our own drawn trail / bead (st_paint_drips), moved by st_anim_apply */
        StEnt de;                                                 /* drip i: its line at x 1024 + 128 i, its bulb 64 texels to the right (atlas strip y 768..1023) */
        float x0 = 1536.0f;                                       /* the one drip picture: atlas x 1536..1599, y 768..1023, empty all round (mips mix neighbours) */
        de.u0 = (x0 + 4.0f) / 2048.0f; de.u1 = (x0 + 60.0f) / 2048.0f; de.v0 = 784.0f / 2048.0f; de.v1 = 1008.0f / 2048.0f; de.scale = 1.0f;   /* the picture inside its padding */
        st_spawn(p, n, s_st_cap, &de, 0, 1);
    } else if (wall) {
        /* the three old splats, the seven pictures of 2026-12-17 (the ones with drips never turn) and the 12 impacts (10..21), from a
         * shuffled deck: each one comes once before any comes twice */
        static int deck[22], dn;
        int wi, i, fl = st_rand() < 0.5f;
        float half = fminf(3.2f, s_st_cap > 0.0f ? s_st_cap * um : (0.26f + 0.18f * r) * mult);
        if (dn <= 0)
            for (i = 0; i < 22; i++) {
                int j = (int)(st_rand() * (float)(i + 1) * 0.9999f);
                deck[i] = deck[j]; deck[j] = i; dn = 22;
            }
        wi = deck[--dn];
        if (wi >= 10) {
            i = st_impact(p, n, half, wi - 10, st_rand() * 6.2831853f, fl, 0);
        } else {
            const StEnt *we = wi < 3 ? &k_st_wall[wi] : &k_st_wall2[wi - 3];
            i = 1;
            if (half > 0.45f) {                                   /* big: in tiles, so it ends where the wall ends */
                float up[3] = { -n[0] * n[2], -n[1] * n[2], 1.0f - n[2] * n[2] }, l = st_len(up[0], up[1], up[2]);
                up[0] /= l; up[1] /= l; up[2] /= l;
                i = st_sheet(p, n, up, 0.0f, 0.0f, half, half, we, fl, 0);
            } else
                st_spawn(p, n, half, we, fl, wi < 3 ? 1 : we->nodrip);
        }
        {
            static unsigned nl;
            if (nl++ < 150)
                fprintf(stderr, "[STAIN] wall picture %d (10..21 = the impacts), %.2f m across, %d tiles\n", wi, (double)half * 2.0, i);
        }
    } else {
        const StEnt *e = &k_st_crop[(int)(st_rand() * 11.999f)];
        st_spawn(p, n, 0.5f * e->scale * (0.8f + 0.7f * r) * mult, e, st_rand() < 0.5f, 0);
    }
}

/* the chunk stains' counters (the [GIBS] line in gibs.c prints them): queued / dropped before the queue, no floor hit, too close, soldier, made, refused, size range */
static unsigned s_ck_q, s_ck_drop, s_ck_nohit, s_ck_close, s_ck_sold, s_ck_ok, s_ck_no;
static float s_ck_min = 9.0f, s_ck_max;

/* F1 "Blast blood stain" (2026-12-18): the one big stain on the floor where a body is blown apart. 0 = as before (no extra stain), 1 Big,
 * 2 Huge, 3 Extremely huge */
static int s_st_blast = -1;
int game_blast_stain_get(void)
{
    if (s_st_blast < 0) {
        const char *e = getenv("RECOMP_BLAST_STAIN");
        s_st_blast = e && *e ? atoi(e) : 1;
        if (s_st_blast < 0) s_st_blast = 1;
        if (s_st_blast > 2) s_st_blast = 2;
    }
    return s_st_blast;
}
void game_blast_stain_set(int v)
{
    s_st_blast = v < 0 ? 0 : v > 2 ? 2 : v;
}
/* a star of blood thrown out from the place (one of the rounder impacts) with a pool in its middle; tiles that follow the floor */
static void st_blast(float x, float y, float z, float mult)
{
    static const float width[4] = { 0.0f, 3.6f, 5.5f, 8.5f };
    static const int star[5] = { 8, 10, 2, 9, 11 };
    static int last;
    float a[3] = { x, y, z + 0.3f }, b[3] = { x, y, z - 3.0f }, p[3], n[3] = { 0.0f, 0.0f, 1.0f }, up[3], ang, half;
    uint32_t mgr = MEM32(0x3C5A78);
    int k, nok, lv = game_blast_stain_get(), t1, t2;
    LARGE_INTEGER q0, q1, hz;
    if (lv <= 0 || !st_ok(mgr))
        return;
    QueryPerformanceFrequency(&hz); QueryPerformanceCounter(&q0);
    (void)st_record(mgr);
    if (!s_st_atlas_on)
        return;
    for (k = 0; ; k++) {                                          /* past the men lying there */
        if (k >= 5 || !st_ray(a, b, p, n, &nok))
            return;
        if (!st_hit_is_soldier() && !(nok && n[2] < 0.5f))
            break;
        a[2] = p[2] - 0.05f;
    }
    if (!nok) { n[0] = n[1] = 0.0f; n[2] = 1.0f; }
    half = 0.5f * width[lv] * mult * (0.92f + 0.16f * st_rand());
    ang = st_rand() * 6.2831853f;
    last = (last + 1 + (int)(st_rand() * 2.999f)) % 5;
    t1 = st_impact(p, n, half, star[last], ang, st_rand() < 0.5f, 1);
    up[0] = cosf(ang) * n[2]; up[1] = sinf(ang) * n[2]; up[2] = -(cosf(ang) * n[0] + sinf(ang) * n[1]);
    { float l = st_len(up[0], up[1], up[2]); up[0] /= l; up[1] /= l; up[2] /= l; }
    t2 = st_sheet(p, n, up, 0.0f, 0.0f, half * 0.42f, half * 0.42f, &k_st_pool[0], st_rand() < 0.5f, 1);
    QueryPerformanceCounter(&q1);
    fprintf(stderr, "[GIBS] blast stain: %.1f m across, star %d, %d + %d tiles, %.2f ms\n", (double)half * 2.0, star[last], t1, t2,
            (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)hz.QuadPart);
}

/* the floor under (x, y, z): straight down; a floor facing up is a good floor */
static void st_floor(float x, float y, float z, float mult, int kind)
{
    float a[3], b[3], p[3], n[3];
    int n_ok;
    if (kind == ST_BLAST) { st_blast(x, y, z, mult); return; }
    a[0] = x; a[1] = y; a[2] = z + 0.05f;
    b[0] = x; b[1] = y; b[2] = z - 3.0f;
    if (!st_ray(a, b, p, n, &n_ok)) {
        if (kind == ST_CHUNK) s_ck_nohit++;
        return;
    }
    if (a[2] - p[2] < 0.15f) {
        if (kind == ST_CHUNK) s_ck_close++;
        return;                                                   /* the ray stopped on the soldier or a prop right under it, not the floor */
    }
    if (kind == ST_CHUNK && st_hit_is_soldier()) {
        s_ck_sold++;
        return;
    }
    if (!n_ok || n[2] < 0.5f) { n[0] = 0.0f; n[1] = 0.0f; n[2] = 1.0f; }
    if (kind == ST_CHUNK) {                                       /* a gib chunk: one of the 18 splat shapes, as big as the chunk says */
        uint32_t mgr = MEM32(0x3C5A78);
        if (st_ok(mgr))
            (void)st_record(mgr);
        {
            int ok;
            if (!s_st_atlas_on)
                ok = st_spawn(p, n, mult * 0.25f, NULL, 0, 0);    /* size is the half width of the decal */
            else
                ok = st_spawn(p, n, mult * 0.5f, &k_st_chunk[(int)(st_rand() * 17.999f)], st_rand() < 0.5f, 0);
            if (ok) s_ck_ok++; else s_ck_no++;
            if (mult < s_ck_min) s_ck_min = mult;
            if (mult > s_ck_max) s_ck_max = mult;
        }
        return;
    }
    st_put(p, n, mult, kind);                                     /* floor stains appear at once (the body is gone when it dies) */
}

/* ---- BLOOD FLOW (blood_flow.c): the wall blood that runs. A hit on a wall pours blood into the patch that covers it, or opens a new
 * patch, whose wall mask (7 x 7 rays over its 0.6 m: the wall must be there within 3 cm of the hit's plane) is probed here. ---- */
static int s_bflow = -1;
int game_blood_flow_get(void)
{
    if (s_bflow < 0) {
        const char *e = getenv("RECOMP_BLOOD_FLOW");
        s_bflow = e && *e ? atoi(e) != 0 : 1;
    }
    return s_bflow;
}
void game_blood_flow_set(int v)                                   /* F1 row "Blood flow": live; off = the old wall splat again */
{
    game_blood_flow_get();
    s_bflow = v ? 1 : 0;
}

static int s_bflow_size = -1;                                     /* F1 row "Wall blood size": 0 = as the game gives, 1..4 = bigger (st_user_mult, blood_flow_patch_k) */
int game_blood_flow_size_get(void)
{
    if (s_bflow_size < 0) {
        const char *e = getenv("RECOMP_BLOOD_FLOW_SIZE");
        s_bflow_size = e && *e ? atoi(e) : 1;
        if (s_bflow_size < 0) s_bflow_size = 1;
        if (s_bflow_size > 3) s_bflow_size = 3;                    /* an ini with the removed "Extremely huge" */
    }
    return s_bflow_size;
}
void game_blood_flow_size_set(int v)
{
    game_blood_flow_size_get();
    s_bflow_size = v < 0 ? 0 : v > 3 ? 3 : v;
}

/* BLOOD POOLS (blood_pool.c, 2026-12-10): the pool that spreads under a dead soldier, dries, and the marks the severed-limb jets leave */
static int s_bpool = -1;
int game_blood_pool_get(void)
{
    if (s_bpool < 0) {
        const char *e = getenv("RECOMP_BLOOD_POOL");
        s_bpool = e && *e ? atoi(e) != 0 : 1;
    }
    return s_bpool;
}
void game_blood_pool_set(int v)                                   /* F1 row "Blood pools": live; off = the old decal pool again */
{
    game_blood_pool_get();
    s_bpool = v ? 1 : 0;
}
int game_blood_fx_get(void)                                       /* the world-end marker, the camera feed and the flow draw pass are needed for either */
{
    return game_blood_flow_get() || game_blood_pool_get();
}

#include "blood_flow_dims.h"                                          /* the patch's size (1 m x 1 m) and the probe grid over it */
static void st_flow(const float p[3], const float n[3], const float d[3], float size)
{
    extern int blood_flow_deposit(const float p[3], const float n[3], const float d[3], float size);
    extern void blood_flow_new(const float p[3], const float n[3], const float d[3], const uint8_t mask[BF_PROBES_X * BF_PROBES_Y], float size, float k);
    extern float blood_flow_patch_k(int set);
    static DWORD last_new;
    float D[3], T[3], l;
    uint8_t m7[BF_PROBES_X * BF_PROBES_Y];
    int ix, iy, j, hits = 0, need;
    float k = blood_flow_patch_k(game_blood_flow_size_get()), nn[3];
    DWORD now = GetTickCount();
    if (!game_blood_flow_get() || fabsf(n[2]) >= 0.6f)
        return;
    if (blood_flow_deposit(p, n, d, size))
        return;
    if ((int)(now - last_new) < 60)
        return;                                                   /* opening a patch costs 121 rays: not more than ~16 a second */
    if (k > 1.0f) {                                               /* a big patch shows a small tilt: the game's own normal is more exact than the four rays' */
        float a[3], b[3], q[3], n2[3];
        int ok2;
        for (j = 0; j < 3; j++) { a[j] = p[j] + n[j] * 0.25f; b[j] = p[j] - n[j] * 0.25f; }
        if (st_ray(a, b, q, n2, &ok2) && ok2 && n2[0] * n[0] + n2[1] * n[1] + n2[2] * n[2] > 0.985f) {
            nn[0] = n2[0]; nn[1] = n2[1]; nn[2] = n2[2];
            n = nn;
        }
    }
    D[0] = n[2] * n[0]; D[1] = n[2] * n[1]; D[2] = -1.0f + n[2] * n[2];
    l = st_len(D[0], D[1], D[2]);
    if (!(l > 0.5f))
        return;
    D[0] /= l; D[1] /= l; D[2] /= l;                              /* the same frame as blood_flow_new */
    T[0] = D[1] * n[2] - D[2] * n[1]; T[1] = D[2] * n[0] - D[0] * n[2]; T[2] = D[0] * n[1] - D[1] * n[0];
    l = st_len(T[0], T[1], T[2]);
    T[0] /= l; T[1] /= l; T[2] /= l;
again:
    need = k > 3.0f ? 10 : k > 1.0f ? 24 : BF_PROBE_HITS;         /* floor and ceiling cut most of a 5 x 8 m patch */
    hits = 0;
    for (iy = 0; iy < BF_PROBES_Y; iy++)
        for (ix = 0; ix < BF_PROBES_X; ix++) {
            float gx = (float)ix / (float)(BF_PROBES_X - 1) * (float)BF_W - BF_CX, gy = (float)iy / (float)(BF_PROBES_Y - 1) * (float)BF_H - BF_CY, w[3], a[3], b[3], q[3], n2[3];
            int ok2, hit;
            for (j = 0; j < 3; j++) {
                w[j] = p[j] + (T[j] * gx + D[j] * gy) * BF_CELL * k;
                a[j] = w[j] + n[j] * 0.25f;
                b[j] = w[j] - n[j] * 0.25f;
            }
            hit = st_ray(a, b, q, n2, &ok2) && fabsf((q[0] - p[0]) * n[0] + (q[1] - p[1]) * n[1] + (q[2] - p[2]) * n[2]) < (k > 1.0f ? 0.08f : 0.05f);
            m7[iy * BF_PROBES_X + ix] = hit ? 1 : 0;
            hits += hit;
        }
    if (hits < need && k > 1.0f) { k = 1.0f; goto again; }        /* no room for a big one: the normal patch */
    if (hits < need)
        return;                                                   /* a pillar or a corner: no flat wall to run down (the same share as before: 14 of 66) */
    if (k > 1.0f) {                                               /* the probes are far apart here (50 cm): the mask reaches one further, the shader cuts it at the wall's real end */
        uint8_t w7[BF_PROBES_X * BF_PROBES_Y];
        memcpy(w7, m7, sizeof w7);
        for (iy = 0; iy < BF_PROBES_Y; iy++)
            for (ix = 0; ix < BF_PROBES_X; ix++)
                for (j = 0; j < 9 && !m7[iy * BF_PROBES_X + ix]; j++) {
                    int x2 = ix + j % 3 - 1, y2 = iy + j / 3 - 1;
                    if (x2 >= 0 && y2 >= 0 && x2 < BF_PROBES_X && y2 < BF_PROBES_Y && w7[y2 * BF_PROBES_X + x2])
                        m7[iy * BF_PROBES_X + ix] = 1;
                }
    }
    last_new = now;
    blood_flow_new(p, n, d, m7, size, k);
    if (st_log_on())
        fprintf(stderr, "[FLOW] new patch at %.2f %.2f %.2f normal %.2f %.2f %.2f, wall under %d of %d probes, size %.2f\n", (double)p[0], (double)p[1],
                (double)p[2], (double)n[0], (double)n[1], (double)n[2], hits, BF_PROBES_X * BF_PROBES_Y, (double)size);
}

/* a wall behind the hit, along the bullet's direction d (unit) */
static void st_wall(float x, float y, float z, const float d[3], float mult)
{
    float a[3], b[3], p[3], n[3], dot;
    int n_ok;
    float t1[3], t2[3], tl, size, e;
    int tries;
    a[0] = x + d[0] * 0.2f; a[1] = y + d[1] * 0.2f; a[2] = z + d[2] * 0.2f;
    b[0] = x + d[0] * 4.5f; b[1] = y + d[1] * 4.5f; b[2] = z + d[2] * 4.5f;
    if (!st_ray(a, b, p, n, &n_ok))
        return;
    /* the game's normal is not trusted (a stain stood upright on a floor): the plane is measured with four parallel rays
     * round the hit, and the same rays at the splat's own size say whether it fits (a pillar edge or a prop = smaller or none) */
    t1[0] = d[1]; t1[1] = -d[0]; t1[2] = 0.0f;                    /* d x up */
    tl = st_len(t1[0], t1[1], 0.0f);
    if (!(tl > 0.3f))
        return;                                                   /* shot straight up or down: no wall */
    t1[0] /= tl; t1[1] /= tl;
    t2[0] = t1[1] * d[2] - t1[2] * d[1]; t2[1] = t1[2] * d[0] - t1[0] * d[2]; t2[2] = t1[0] * d[1] - t1[1] * d[0];
    tl = st_len(t2[0], t2[1], t2[2]);
    t2[0] /= tl; t2[1] /= tl; t2[2] /= tl;
    {
        float q[4][3];
        int k;
        e = 0.06f;
        for (k = 0; k < 4; k++) {
            float s = (k & 1) ? -e : e, *t = (k & 2) ? t2 : t1, a2[3], b2[3], n2[3];
            int ok2, j;
            for (j = 0; j < 3; j++) { a2[j] = a[j] + t[j] * s; b2[j] = b[j] + t[j] * s; }
            if (!st_ray(a2, b2, q[k], n2, &ok2))
                return;
        }
        n[0] = (q[0][1] - q[1][1]) * (q[2][2] - q[3][2]) - (q[0][2] - q[1][2]) * (q[2][1] - q[3][1]);
        n[1] = (q[0][2] - q[1][2]) * (q[2][0] - q[3][0]) - (q[0][0] - q[1][0]) * (q[2][2] - q[3][2]);
        n[2] = (q[0][0] - q[1][0]) * (q[2][1] - q[3][1]) - (q[0][1] - q[1][1]) * (q[2][0] - q[3][0]);
        tl = st_len(n[0], n[1], n[2]);
        if (!(tl > 1e-6f))
            return;
        n[0] /= tl; n[1] /= tl; n[2] /= tl;
        for (k = 0; k < 4; k++)
            if (fabsf((q[k][0] - p[0]) * n[0] + (q[k][1] - p[1]) * n[1] + (q[k][2] - p[2]) * n[2]) > 0.025f)
                return;                                           /* not one flat plane here (an edge, a corner, a curve) */
    }
    dot = n[0] * d[0] + n[1] * d[1] + n[2] * d[2];
    if (dot > 0.0f) { n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2]; dot = -dot; } /* facing the shooter */
    if (fabsf(dot) < 0.25f || fabsf(n[2]) >= 0.6f)
        return;                                                   /* grazing = a streak; a floor or ceiling = the floor stain does it */
    size = (0.13f + 0.10f * st_rand()) * mult;
    for (tries = 0; tries < 4; tries++) {
        float q[3];
        int k, fit = 1;
        if (game_blood_flow_size_get() >= 3)
            break;                                                /* Huge and up: the tiles / the patch's mask end it at the wall's end, no shrinking */
        e = size * 1.1f;
        for (k = 0; k < 4 && fit; k++) {
            float s1 = (k & 1) ? -e : e, s2 = (k & 2) ? -e : e, a2[3], b2[3], n2[3];
            int ok2, j;
            for (j = 0; j < 3; j++) { a2[j] = a[j] + t1[j] * s1 + t2[j] * s2; b2[j] = b[j] + t1[j] * s1 + t2[j] * s2; }
            if (!st_ray(a2, b2, q, n2, &ok2) ||
                fabsf((q[0] - p[0]) * n[0] + (q[1] - p[1]) * n[1] + (q[2] - p[2]) * n[2]) > 0.04f)
                fit = 0;
        }
        if (fit)
            break;
        size *= 0.6f;
    }
    if (tries >= 4 || size < 0.05f)
        return;                                                   /* no flat room for it */
    s_wall_done = 1;
    {
        float up[3], ul, rr;
        int nd, k;
        up[0] = -n[0] * n[2]; up[1] = -n[1] * n[2]; up[2] = 1.0f - n[2] * n[2];   /* world up along the wall */
        ul = st_len(up[0], up[1], up[2]);
        up[0] /= ul; up[1] /= ul; up[2] /= ul;
        st_flow(p, n, d, size);
        s_st_cap = size;
        s_anim_mode = 0; s_anim_run = 0.0f; s_anim_dur = 4.0f + 4.0f * st_rand();   /* the splat appears at its full size */
        s_anim_up[0] = up[0]; s_anim_up[1] = up[1]; s_anim_up[2] = up[2];
        if (!game_blood_flow_get())                               /* Blood flow replaces the old wall splat (floor stains stay) */
            st_put(p, n, mult, ST_HIT);                           /* it starts small and spreads */
        /* drips run down from the upper half of it */
        nd = 0;                                                   /* no running drips (the user does not want them) */
        for (k = 0; k < nd; k++) {
            float dp[3], q[3], n2[3], a3[3], b3[3], run = 0.14f + 0.16f * st_rand(), ds = 0.022f + 0.02f * st_rand();
            int ok2, j;
            rr = (st_rand() - 0.5f) * size * 1.2f;
            for (j = 0; j < 3; j++)
                dp[j] = p[j] + up[j] * size * 0.25f + (t1[j] * rr);
            for (j = 0; j < 3; j++) {                              /* the wall must carry the whole run */
                float f = (up[j] * -run) - d[j] * 0.0f;
                a3[j] = a[j] + (dp[j] - p[j]) + f;
                b3[j] = b[j] + (dp[j] - p[j]) + f;
            }
            if (!st_ray(a3, b3, q, n2, &ok2) || fabsf((q[0] - p[0]) * n[0] + (q[1] - p[1]) * n[1] + (q[2] - p[2]) * n[2]) > 0.03f)
                continue;
            s_anim_run = run; s_anim_dur = 3.0f + 4.0f * st_rand();
            s_st_cap = ds;
            s_anim_jo[0] = 0.0f; s_anim_jo[1] = (st_rand() - 0.5f) * 0.008f;   /* the line leans a few mm to one side */
            s_anim_jw[0] = s_anim_jw[1] = 0.013f;                 /* the picture is 26 mm wide (the line in it about 10 mm) */
            s_anim_idx = 0;                                       /* the one drip picture */
            s_anim_n[0] = n[0]; s_anim_n[1] = n[1]; s_anim_n[2] = n[2];
            s_anim_mode = 2; st_put(dp, n, mult, ST_HIT);         /* ONE node: the picture of a line with a round drop at its end */
            s_anim_mode = 1;
        }
        s_anim_mode = 0; s_anim_run = 0.0f;
        s_st_cap = 0.0f;
    }
}

/* ---- triggers ---- */
static float s_st_dir[3];
static DWORD s_st_dir_t;

/* sub_000FB7C0 after the hit test succeeded (hook loc_000FB861): obj = the bullet / contact object whose segment ran from
 * +0x1C0 to +0x60 (the vector sub_000FA8C0 tests) */
void game_stain_prep(uint32_t obj)
{
    float dx, dy, dz, l;
    if (game_stain_get() <= 0 || !st_ok(obj))
        return;
    dx = MEMF(obj + 0x60) - MEMF(obj + 0x1C0);
    dy = MEMF(obj + 0x64) - MEMF(obj + 0x1C4);
    dz = MEMF(obj + 0x68) - MEMF(obj + 0x1C8);
    l = st_len(dx, dy, dz);
    if (!(l > 0.0001f) || !(l < 1000.0f))
        return;
    s_st_dir[0] = dx / l; s_st_dir[1] = dy / l; s_st_dir[2] = dz / l;
    s_st_dir_t = GetTickCount();
}

static struct { uint32_t sol; float p[3]; DWORD t; } s_st_hit[16];

static int st_pos_ok(float x, float y, float z)
{
    return x == x && y == y && z == z && fabsf(x) < 100000.0f && fabsf(y) < 100000.0f && fabsf(z) < 100000.0f;
}

/* BLOOD PUFFS, wall test (Blood style "3D"): once per frame on the game thread (gun_sway_view, main view). A few puffs per
 * frame, the ones that waited longest, get the game's world ray from the eye to a little before the puff; a hit = a wall (or
 * another solid) is in front of it, so it is hidden (blood_puff.c fades it out and back in as the answers change). */
void game_puff_occlusion(void)
{
    extern int blood_puff_test_pick(float eye[3], float pos[3], int *idx, unsigned *serial);
    extern void blood_puff_vis(int idx, unsigned serial, int visible);
    static int rays = -1;
    static LARGE_INTEGER freq;
    static double acc_us;
    static int acc_n, logged;
    int k;
    game_stain_anim();
    if (rays < 0) {
        const char *e = getenv("RECOMP_PUFF_RAYS");
        rays = e && *e ? atoi(e) : 8;
        if (rays < 0) rays = 0;
        if (rays > 40) rays = 40;
        QueryPerformanceFrequency(&freq);
    }
    for (k = 0; k < rays; k++) {
        float eye[3], pos[3], d[3], end[3], hp[3], hn[3], l;
        unsigned serial;
        int idx, nok, hit;
        LARGE_INTEGER t0, t1;
        if (!blood_puff_test_pick(eye, pos, &idx, &serial))
            break;
        d[0] = pos[0] - eye[0]; d[1] = pos[1] - eye[1]; d[2] = pos[2] - eye[2];
        l = st_len(d[0], d[1], d[2]);
        if (!st_pos_ok(pos[0], pos[1], pos[2]) || !st_pos_ok(eye[0], eye[1], eye[2]) || l < 0.6f) {
            blood_puff_vis(idx, serial, 1);                  /* next to the eye, or nonsense: show it */
            continue;
        }
        end[0] = pos[0] - d[0] / l * 0.25f; end[1] = pos[1] - d[1] / l * 0.25f; end[2] = pos[2] - d[2] / l * 0.25f;
        QueryPerformanceCounter(&t0);
        hit = st_ray(eye, end, hp, hn, &nok);
        QueryPerformanceCounter(&t1);
        blood_puff_vis(idx, serial, !hit);
        acc_us += (double)(t1.QuadPart - t0.QuadPart) * 1e6 / (double)freq.QuadPart;
        if (++acc_n >= 600 && logged < 5) {
            logged++;
            fprintf(stderr, "[PUFF] wall test: %d rays, %.1f us each (%d per frame)\n", acc_n, acc_us / acc_n, rays);
            acc_n = 0; acc_us = 0.0;
        }
    }
    {   /* COLLISION: a puff flies until the game's world ray says a wall or a solid is in the way, then it stays where it hit */
        extern int blood_puff_coll_pick(float a[3], float b[3], int *idx, unsigned *serial, int *seg, float *ta, float *tb);
        extern void blood_puff_coll_set(int idx, unsigned serial, int seg, float ta, float tb, int hit, float frac);
        static int crays = -1;
        if (crays < 0) {
            const char *e = getenv("RECOMP_PUFF_CRAYS");
            crays = e && *e ? atoi(e) : 12;
            if (crays < 0) crays = 0;
            if (crays > 60) crays = 60;
        }
        for (k = 0; k < crays; k++) {
            float a[3], b[3], ta, tb, hp[3], hn[3], l, lh;
            unsigned serial;
            int idx, seg, nok, hit;
            if (!blood_puff_coll_pick(a, b, &idx, &serial, &seg, &ta, &tb))
                break;
            l = st_len(b[0] - a[0], b[1] - a[1], b[2] - a[2]);
            if (!st_pos_ok(a[0], a[1], a[2]) || !st_pos_ok(b[0], b[1], b[2]) || l < 0.05f) {
                blood_puff_coll_set(idx, serial, seg, ta, tb, 0, 0.0f);
                continue;
            }
            hit = st_ray(a, b, hp, hn, &nok);
            lh = hit ? st_len(hp[0] - a[0], hp[1] - a[1], hp[2] - a[2]) : 0.0f;
            {   static unsigned n_t, n_h, n_near;
                n_t++;
                if (hit) { n_h++; if (lh < 0.08f) n_near++; }
                if (n_t % 400u == 0 && n_t <= 2000u)
                    fprintf(stderr, "[PUFFCOLL] %u rays, %u hits, %u of them within 8 cm of the start\n", n_t, n_h, n_near);
            }
            blood_puff_coll_set(idx, serial, seg, ta, tb, hit, hit ? lh / l : 0.0f);
        }
    }
}

/* BLOOD FLOW wall test (game thread, gun_sway_view main view): 3 rays a frame, one per tested point of the patch that waited longest: eye
 * to a little before the point; a hit = something solid is in front of it (blood_flow.c shows a patch while any of its three points is
 * seen). The shader's per-pixel depth test does the rest. */
/* ---- BLOOD POOLS, game thread side (blood_pool.c). A death opens a pool at the floor under the last hit; its 11 x 11 floor probes are
 * cast here, a few a frame (game_pool_tick, from game_flow_occlusion's call). The jets of a severed limb push their arcs here
 * (game_jet_mark_push, any thread); the tick walks an arc with a few rays and leaves a mark where it ends on a floor or a wall. ---- */
typedef struct { float p[3], v[3], drag, grav; } JetMark;
#define JM_MAX 32
static JetMark s_jm[JM_MAX];
static int s_jm_n;
static SRWLOCK s_jm_lk = SRWLOCK_INIT;
static struct { unsigned pushed, dropped, floor, wall, wall_small, ceil, nohit, near_body, measured, guessed; } s_jmc;   /* where the jets' marks go */

void game_jet_mark_push(const float p[3], const float v[3], float drag, float grav)
{
    if (!game_blood_pool_get() || game_stain_get() <= 0)
        return;
    AcquireSRWLockExclusive(&s_jm_lk);
    s_jmc.pushed++;
    if (s_jm_n >= JM_MAX) {                         /* full: the OLDEST goes (it was the new one, silently) */
        memmove(s_jm, s_jm + 1, sizeof s_jm[0] * (JM_MAX - 1));
        s_jm_n = JM_MAX - 1;
        s_jmc.dropped++;
    }
    {
        JetMark *m = &s_jm[s_jm_n++];
        memcpy(m->p, p, sizeof m->p);
        memcpy(m->v, v, sizeof m->v);
        m->drag = drag;
        m->grav = grav;
    }
    ReleaseSRWLockExclusive(&s_jm_lk);
}

/* the game gave no normal: measure the surface with two more rays beside the first one. 1 = n filled (facing against d) */
static int st_measure_n(const float a[3], const float d[3], const float hp[3], float n[3])
{
    float u[3], w[3], q[2][3], e1[3], e2[3], l, len = st_len(hp[0] - a[0], hp[1] - a[1], hp[2] - a[2]) + 0.25f;
    int k, j, ok;
    if (fabsf(d[2]) < 0.9f) { u[0] = d[1]; u[1] = -d[0]; u[2] = 0.0f; } else { u[0] = 0.0f; u[1] = d[2]; u[2] = -d[1]; }
    l = st_len(u[0], u[1], u[2]);
    if (!(l > 1e-4f))
        return 0;
    u[0] /= l; u[1] /= l; u[2] /= l;
    w[0] = d[1] * u[2] - d[2] * u[1]; w[1] = d[2] * u[0] - d[0] * u[2]; w[2] = d[0] * u[1] - d[1] * u[0];
    for (k = 0; k < 2; k++) {
        const float *o = k ? w : u;
        float a2[3], b2[3], n2[3];
        for (j = 0; j < 3; j++) { a2[j] = a[j] + o[j] * 0.04f; b2[j] = a2[j] + d[j] * len; }
        if (!st_ray(a2, b2, q[k], n2, &ok))
            return 0;
    }
    for (j = 0; j < 3; j++) { e1[j] = q[0][j] - hp[j]; e2[j] = q[1][j] - hp[j]; }
    n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    l = st_len(n[0], n[1], n[2]);
    if (!(l > 1e-6f) || st_len(e1[0], e1[1], e1[2]) > 0.4f || st_len(e2[0], e2[1], e2[2]) > 0.4f)
        return 0;
    for (j = 0; j < 3; j++) n[j] /= l;
    if (n[0] * d[0] + n[1] * d[1] + n[2] * d[2] > 0.0f) { n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2]; }
    return 1;
}

/* where the arc ends: 0.04 s steps up to 2 s, one ray per step (the same ballistic formula as bp_pos in blood_puff.c) */
static void st_jet_mark(const JetMark *m)
{
    float prev[3], t, mult = (game_stain_get() >= 3 ? 1.3f : 1.0f) * s_st_scale;
    int k;
    prev[0] = m->p[0]; prev[1] = m->p[1]; prev[2] = m->p[2];
    for (k = 1; k <= 50; k++) {
        float cur[3], e, hp[3], hn[3];
        int nok;
        t = (float)k * 0.04f;
        e = (1.0f - expf(-m->drag * t)) / m->drag;
        cur[0] = m->p[0] + m->v[0] * e;
        cur[1] = m->p[1] + m->v[1] * e;
        cur[2] = m->p[2] + m->v[2] * e - 0.5f * m->grav * t * t;
        if (!st_pos_ok(cur[0], cur[1], cur[2]))
            return;
        if (st_ray(prev, cur, hp, hn, &nok)) {
            float d[3], l = st_len(cur[0] - prev[0], cur[1] - prev[1], cur[2] - prev[2]);
            if (!(l > 1e-4f))
                return;
            d[0] = (cur[0] - prev[0]) / l; d[1] = (cur[1] - prev[1]) / l; d[2] = (cur[2] - prev[2]) / l;
            /* the jet met a soldier (usually the one it came out of): blood marks the world behind him, so the arc goes on */
            if (st_hit_is_soldier()) {
                s_jmc.near_body++;
                prev[0] = cur[0]; prev[1] = cur[1]; prev[2] = cur[2];
                continue;
            }
            if (!nok && st_measure_n(prev, d, hp, hn)) { nok = 1; s_jmc.measured++; }
            if (!nok) {                                                  /* still nothing: a falling jet has met a floor, a flat one a wall */
                if (d[2] < -0.7f) { hn[0] = 0.0f; hn[1] = 0.0f; hn[2] = 1.0f; }
                else { float hl = st_len(d[0], d[1], 0.0f); hn[0] = -d[0] / hl; hn[1] = -d[1] / hl; hn[2] = 0.0f; }
                s_jmc.guessed++;
            }
            if (hn[0] * d[0] + hn[1] * d[1] + hn[2] * d[2] > 0.0f) { hn[0] = -hn[0]; hn[1] = -hn[1]; hn[2] = -hn[2]; }
            if (hn[2] > 0.5f) {
                st_put(hp, hn, mult * 0.7f, ST_HIT);                     /* the floor: a spatter */
                s_jmc.floor++;
            } else if (hn[2] < -0.5f) {
                s_jmc.ceil++;
            } else {
                /* A WALL. st_wall starts its own ray 0.2 m past the point it is given and needs a level direction: it was handed the point
                 * 5 cm before the wall and the jet's own (mostly downward) direction, so its ray began BEHIND the wall or was refused. */
                float wd[3], hl = st_len(hn[0], hn[1], 0.0f);
                if (!(hl > 0.2f))
                    return;
                wd[0] = -hn[0] / hl; wd[1] = -hn[1] / hl; wd[2] = 0.0f;
                s_wall_done = 0;
                st_wall(hp[0] - wd[0] * 0.35f, hp[1] - wd[1] * 0.35f, hp[2], wd, mult * 0.6f);
                if (s_wall_done)
                    s_jmc.wall++;
                else {                                                   /* a rough, narrow or broken spot: a small spatter on it */
                    s_jmc.wall_small++;
                    st_spawn(hp, hn, (0.07f + 0.05f * st_rand()) * mult, s_st_atlas_on ? &k_st_crop[(int)(st_rand() * 11.999f)] : NULL, st_rand() < 0.5f, 0);
                }
            }
            return;
        }
        prev[0] = cur[0]; prev[1] = cur[1]; prev[2] = cur[2];
    }
    s_jmc.nohit++;
}

/* A killed soldier does not lie where he fell: the death animation walks him away and the physics push him. The pool waits until his body has come
 * to rest; the renderer follows his draws (nv2a_pb_exec.c, POOL ANCHOR) and tells the centre of his torso and how long it has been still. */
typedef struct { int on; uint32_t sol; float hit[3], root[3]; DWORD t0; float R; } PoolPend;
static PoolPend s_pp[8];
extern void nv2a_pool_anchor_add(uint32_t id, float x, float y, float z);
extern void nv2a_pool_anchor_drop(uint32_t id);
extern void nv2a_pool_anchor_clear(void);
extern int nv2a_pool_anchor_get(uint32_t id, float ctr[3], int *have, float feet[3], float *age, float *still, float *seen);

void game_pool_pend_clear(void)
{
    memset(s_pp, 0, sizeof s_pp);
    nv2a_pool_anchor_clear();
}

/* the floor under (at.x, at.y): five rays (the middle and 30 cm round it) from a little above the body's feet level, the lowest hit near that
 * level wins (a ray that lands on the body itself is higher than one that reaches the floor) */
static int pool_floor_under(const float at[3], float zref, float out[3])
{
    static const float off[5][2] = { { 0.0f, 0.0f }, { 0.30f, 0.0f }, { -0.30f, 0.0f }, { 0.0f, 0.30f }, { 0.0f, -0.30f } };
    int i, got = 0;
    for (i = 0; i < 5; i++) {
        float a[3], b[3], p[3], n[3];
        int nok;
        a[0] = b[0] = at[0] + off[i][0]; a[1] = b[1] = at[1] + off[i][1];
        a[2] = zref + 0.7f; b[2] = zref - 1.5f;
        if (!st_ray(a, b, p, n, &nok) || st_hit_is_soldier() || (nok && n[2] < 0.6f))
            continue;
        if (p[2] < zref - 0.9f || p[2] > zref + 0.3f)
            continue;
        if (!got || p[2] < out[2]) {
            out[0] = at[0]; out[1] = at[1]; out[2] = p[2];
            got = 1;
        }
    }
    return got;
}

static void pool_pend_tick(void)
{
    extern int blood_pool_new(const float O[3], float R);
    int i;
    DWORD now = GetTickCount();
    for (i = 0; i < 8; i++) {
        PoolPend *pp = &s_pp[i];
        float ctr[3] = { 0, 0, 0 }, feet[3] = { 0, 0, 0 }, at[3], fl[3] = { 0, 0, 0 }, zref, anc_age = 0.0f, still = 0.0f, seen = -1.0f, age;
        int have = 0, known, go = 0, ok;
        const char *why = "";
        if (!pp->on)
            continue;
        age = (float)(int)(now - pp->t0) * 0.001f;
        known = nv2a_pool_anchor_get(pp->sol, ctr, &have, feet, &anc_age, &still, &seen);
        if (!known) { go = 1; why = "no anchor"; }
        else if (have && age >= 2.6f && still >= 1.2f && seen >= 0.0f && seen < 0.5f) { go = 1; why = "at rest"; }
        else if (have && age >= 4.0f && seen >= 0.5f) { go = 1; why = "out of sight"; }
        else if (!have && seen >= 0.0f && seen < 0.5f && age >= 2.0f && still >= 1.0f) { go = 1; why = "at rest (matrix only)"; }
        else if (age >= 7.0f) { go = 1; why = "timeout"; }
        if (!go)
            continue;
        if (known && have) {
            at[0] = ctr[0]; at[1] = ctr[1]; at[2] = ctr[2];
            zref = fabsf(ctr[2] - feet[2]) < 1.5f ? feet[2] : ctr[2] - 0.2f;
            if (feet[2] > ctr[2] + 0.35f)                       /* the matrix stayed up where he stood, the body lies below: the body wins */
                zref = ctr[2] - 0.2f;
        } else if (known && seen >= 0.0f) {
            at[0] = feet[0]; at[1] = feet[1]; at[2] = feet[2];
            zref = feet[2];
        } else {
            at[0] = pp->root[0]; at[1] = pp->root[1]; at[2] = pp->root[2];
            if (st_ok(pp->sol) && st_pos_ok(MEMF(pp->sol + 0x60), MEMF(pp->sol + 0x64), MEMF(pp->sol + 0x68))) {
                at[0] = MEMF(pp->sol + 0x60); at[1] = MEMF(pp->sol + 0x64); at[2] = MEMF(pp->sol + 0x68);
            }
            zref = at[2];
        }
        ok = 0;
        if (st_pos_ok(at[0], at[1], zref)) {
            if (!pool_floor_under(at, zref, fl)) {
                fl[0] = at[0]; fl[1] = at[1]; fl[2] = zref;                /* no ray reached a floor: the probes will tell */
            }
            ok = blood_pool_new(fl, pp->R);
        }
        fprintf(stderr, "[POOL] death: hit %.2f %.2f %.2f, root %.2f %.2f %.2f, waited %.1f s (%s): torso %s %.2f %.2f %.2f, matrix feet %.2f %.2f %.2f, floor %.2f, radius %.2f ok %d\n",
                (double)pp->hit[0], (double)pp->hit[1], (double)pp->hit[2], (double)pp->root[0], (double)pp->root[1], (double)pp->root[2], (double)age, why,
                known && have ? "seen" : "unknown", (double)(known ? ctr[0] : 0.0f), (double)(known ? ctr[1] : 0.0f), (double)(known ? ctr[2] : 0.0f),
                (double)(known ? feet[0] : 0.0f), (double)(known ? feet[1] : 0.0f), (double)(known ? feet[2] : 0.0f), (double)fl[2], (double)pp->R, ok);
        if (!ok) {
            float d[3] = { pp->hit[0], pp->hit[1], pp->hit[2] };
            st_floor(d[0], d[1], d[2], 1.0f * s_st_scale, ST_POOL);        /* the old decal pool where he was hit */
        }
        nv2a_pool_anchor_drop(pp->sol);
        pp->on = 0;
    }
}

static void wj_tick(void);
/* LIMB BLEED (2026-12-18, his request + agreed spec): a severed limb bleeds from its cut face. At the cut a burst, then drops all through the
 * flight and the tumble (each drop's arc is followed to the floor and marked there, like the jets' marks); once the piece lies still a small
 * pool starts under the cut face (blood_pool_new, merges with a pool within 30 cm) and is fed twice more while it still drips into it. Strong
 * at first, weaker, over after ~10 s. Comes with the Dismemberment row (the kernel makes no pieces without it); RECOMP_LIMB_BLEED=0 turns it
 * off. Where the pieces are: nv2a_limb_bleed_get (nv2a_pb_exec.c). */
#define LB_MAX 64
typedef struct { int on, id, pool, adds; float t, acc, drip, fl[3], rest_t; } LimbBleed;
static LimbBleed s_lb[LB_MAX];

static void limb_bleed_tick(void)
{
    extern int nv2a_limb_bleed_get(int max, int *id, float (*out)[11]);
    extern void blood_puff_drip(const float p[3], const float v0[3], float k);
    extern int blood_pool_new(const float O[3], float R);
    static int on = -1;
    static unsigned nlog;
    int id[LB_MAX], n, i, j;
    float o[LB_MAX][11];
    if (on < 0) {
        const char *e = getenv("RECOMP_LIMB_BLEED");
        on = !(e && e[0] == '0');
    }
    if (!on)
        return;
    n = nv2a_limb_bleed_get(LB_MAX, id, o);
    for (i = 0; i < n; i++) {
        const float *p = o[i], *dir = o[i] + 3, *vel = o[i] + 6;
        float t = o[i][9], dt, k, v0[3];
        int rest = o[i][10] > 0.5f, guard = 0;
        LimbBleed *s = NULL;
        for (j = 0; j < LB_MAX; j++)                    /* the same cut: same limb, and its age did not go back */
            if (s_lb[j].on && s_lb[j].id == id[i] && t >= s_lb[j].t - 0.05f) { s = &s_lb[j]; break; }
        if (!s) {
            for (j = 0; j < LB_MAX && !s; j++)
                if (!s_lb[j].on || (s_lb[j].id == id[i]))
                    s = &s_lb[j];
            if (!s) {                                   /* full: the oldest bleeder goes */
                s = &s_lb[0];
                for (j = 1; j < LB_MAX; j++)
                    if (s_lb[j].t > s->t) s = &s_lb[j];
            }
            memset(s, 0, sizeof *s);
            s->on = 1; s->id = id[i]; s->t = t;
            if (nlog++ < 40)
                fprintf(stderr, "[LBLEED] limb %d of entry %d bleeds: cut face %.2f %.2f %.2f, out %.2f %.2f %.2f, speed %.2f %.2f %.2f\n", id[i] & 7, id[i] >> 3,
                        (double)p[0], (double)p[1], (double)p[2], (double)dir[0], (double)dir[1], (double)dir[2], (double)vel[0], (double)vel[1], (double)vel[2]);
        }
        dt = t - s->t;
        if (dt < 0.0f) dt = 0.0f;
        if (dt > 0.1f) dt = 0.1f;
        s->t = t;
        k = t < 10.0f ? 1.0f - t / 10.0f : 0.0f;
        k = k * sqrtf(k);                               /* strong at first, then weaker: (1 - t/10)^1.5 */
        if (k <= 0.0f)
            continue;
        if (!rest) {                                    /* in the air / tumbling: drops leave the cut with the piece's speed and a little push out of it */
            float iv = t < 0.25f ? 0.03f : 0.055f + 0.10f * (1.0f - k);
            s->acc += dt;
            while (s->acc >= iv && guard++ < 3) {
                float push = t < 0.25f ? 1.4f + 1.2f * st_rand() : 0.25f + 0.9f * k * st_rand();
                s->acc -= iv;
                for (j = 0; j < 3; j++)
                    v0[j] = vel[j] + dir[j] * push;
                blood_puff_drip(p, v0, k);
            }
            if (s->acc > iv) s->acc = 0.0f;
            continue;
        }
        if (!s->pool) {                                 /* it lies still: the small pool under the cut face */
            int ok = 0;
            s->pool = 1;
            s->rest_t = t;
            if (game_blood_pool_get() && game_stain_get() > 0 && pool_floor_under(p, p[2] - 0.05f, s->fl))
                ok = blood_pool_new(s->fl, 0.12f + 0.08f * k);
            else
                s->fl[2] = -1e9f;
            if (nlog++ < 40)
                fprintf(stderr, "[LBLEED] limb %d of entry %d at rest after %.1f s: cut face %.2f %.2f %.2f, floor %.2f, pool %d\n", id[i] & 7, id[i] >> 3, (double)t,
                        (double)p[0], (double)p[1], (double)p[2], (double)s->fl[2], ok);
        } else if (s->fl[2] > -1e8f && s->adds < 2 && t - s->rest_t > 2.5f * (float)(s->adds + 1) && k > 0.15f) {
            s->adds++;                                  /* still bleeding into it: the pool takes more (blood_pool_new merges within 30 cm) */
            blood_pool_new(s->fl, 0.11f + 0.06f * k);
        }
        s->drip += dt;                                  /* slow drops falling from the cut into the pool */
        if (s->drip >= 0.35f + 0.5f * (1.0f - k) && k > 0.2f) {
            s->drip = 0.0f;
            for (j = 0; j < 3; j++)
                v0[j] = dir[j] * 0.15f;
            blood_puff_drip(p, v0, k * 0.6f);
        }
    }
    for (j = 0; j < LB_MAX; j++) {                      /* the bleeders the kernel no longer lists (old, or the corpse is gone) */
        int seen = 0;
        for (i = 0; i < n && !seen; i++)
            seen = s_lb[j].on && s_lb[j].id == id[i];
        if (s_lb[j].on && !seen)
            s_lb[j].on = 0;
    }
}

void game_pool_tick(void)
{
    extern void blood_pool_probe_set(int idx, unsigned serial, int k, int hit, const float q[3]);
    extern int blood_pool_probe_pick(float a[3], float b[3], int *idx, unsigned *serial, int *k);
    extern int blood_pool_failed(float o[3]);
    extern void blood_pool_clear(void);
    extern int blood_pool_vis_pick(float eye[3], float pos[3], int *idx, unsigned *serial, int *k);
    extern void blood_pool_vis_set(int idx, unsigned serial, int k, int visible);
    int i;
    float o[3];
    wj_tick();
    limb_bleed_tick();
    if (!game_blood_pool_get())
        return;
    pool_pend_tick();
    for (i = 0; i < 4; i++) {                                     /* POOL VISIBILITY: a ray from the eye to a point of a pool; a hit = something solid is in front of it */
        float eye[3], pos[3], d[3], end[3], hp[3], hn[3], l;
        unsigned serial;
        int idx, k, nok;
        if (!blood_pool_vis_pick(eye, pos, &idx, &serial, &k))
            break;
        d[0] = pos[0] - eye[0]; d[1] = pos[1] - eye[1]; d[2] = pos[2] - eye[2];
        l = st_len(d[0], d[1], d[2]);
        if (!st_pos_ok(pos[0], pos[1], pos[2]) || !st_pos_ok(eye[0], eye[1], eye[2]) || l < 0.8f) {
            blood_pool_vis_set(idx, serial, k, 1);                /* next to the eye, or nonsense: show it */
            continue;
        }
        end[0] = pos[0] - d[0] / l * 0.14f; end[1] = pos[1] - d[1] / l * 0.14f; end[2] = pos[2] - d[2] / l * 0.14f + 0.03f;    /* a little short and a little high: the floor's own roughness (+-1.5 cm) must not hide the point */
        blood_pool_vis_set(idx, serial, k, !st_ray(eye, end, hp, hn, &nok) || st_hit_is_soldier());    /* a body does not hide the pool: soldiers are drawn over it */
    }
    for (i = 0; i < 18; i++) {                                    /* a ray is ~20 us: 18 a frame, only while a pool is finding its floor */
        float a[3], b[3], q[3], n[3];
        int idx, k, nok, hit;
        unsigned serial;
        if (!blood_pool_probe_pick(a, b, &idx, &serial, &k))
            break;
        {
            int rh = st_ray(a, b, q, n, &nok);
            /* 0 nothing, 1 a floor, 2 something in the way, 3 a soldier */
            hit = !rh ? 0 : st_hit_is_soldier() ? 3 : (((!nok || n[2] > 0.6f) && a[2] - q[2] > 0.05f) ? 1 : 2);
        }
        blood_pool_probe_set(idx, serial, k, hit, q);
    }
    while (blood_pool_failed(o))                                  /* a floor the pool could not use: the old decal pool, once, where he lay */
        st_floor(o[0], o[1], o[2] + 0.3f, 1.0f * s_st_scale, ST_POOL);
    for (i = 0; i < 2; i++) {
        JetMark m;
        int have = 0;
        AcquireSRWLockExclusive(&s_jm_lk);
        if (s_jm_n > 0) {
            m = s_jm[--s_jm_n];
            have = 1;
        }
        ReleaseSRWLockExclusive(&s_jm_lk);
        if (!have)
            break;
        st_jet_mark(&m);
    }
    {   /* where the jets' marks went, every 10 s while there are any */
        static DWORD t0;
        static unsigned last;
        DWORD now = GetTickCount();
        if (now - t0 >= 10000u && s_jmc.pushed != last) {
            t0 = now;
            last = s_jmc.pushed;
            fprintf(stderr, "[JETMARK] pushed %u (dropped old %u): floor %u, wall %u, small on rough wall %u, ceiling %u, no surface %u; past a soldier %u, normal measured %u / guessed %u; decals made %u refused %u\n",
                    s_jmc.pushed, s_jmc.dropped, s_jmc.floor, s_jmc.wall, s_jmc.wall_small, s_jmc.ceil, s_jmc.nohit, s_jmc.near_body, s_jmc.measured, s_jmc.guessed, s_sp_ok, s_sp_no);
        }
    }
}

void game_flow_occlusion(void)
{
    extern int blood_flow_test_pick(float eye[3], float pos[3], int *idx, unsigned *serial, int *pt);
    extern void blood_flow_vis(int idx, unsigned serial, int pt, int visible);
    int k;
    game_pool_tick();
    if (!game_blood_flow_get())
        return;
    for (k = 0; k < 3; k++) {
        float eye[3], pos[3], d[3], end[3], hp[3], hn[3], l;
        unsigned serial;
        int idx, pt, nok, hit;
        if (!blood_flow_test_pick(eye, pos, &idx, &serial, &pt))
            break;
        d[0] = pos[0] - eye[0]; d[1] = pos[1] - eye[1]; d[2] = pos[2] - eye[2];
        l = st_len(d[0], d[1], d[2]);
        if (!st_pos_ok(pos[0], pos[1], pos[2]) || !st_pos_ok(eye[0], eye[1], eye[2]) || l < 0.8f) {
            blood_flow_vis(idx, serial, pt, 1);                  /* next to the eye, or nonsense: show it */
            continue;
        }
        end[0] = pos[0] - d[0] / l * 0.15f; end[1] = pos[1] - d[1] / l * 0.15f; end[2] = pos[2] - d[2] / l * 0.15f;
        hit = st_ray(eye, end, hp, hn, &nok);
        blood_flow_vis(idx, serial, pt, !hit);
    }
}

/* WOUND JETS: some hits on a soldier open a spurting wound (like the jets of a severed limb): a burst, then a pumping stream for ~1.2 s that
 * follows the soldier (the wound's offset from his feet), each streak also marking the floor / wall where it lands (blood_puff_jet/_stream).
 * RECOMP_HIT_JET=0 turns it off, RECOMP_HIT_JET_PCT sets the chance (default 30). */
typedef struct { uint32_t sol; float off[3], dir[3]; DWORD t0, next_sp, next_st; int n; } WoundJet;
static WoundJet s_wj[6];
static int wj_pct(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("RECOMP_HIT_JET"), *p = getenv("RECOMP_HIT_JET_PCT");
        v = (e && e[0] == '0') ? 0 : (p ? atoi(p) : 30);
        if (v > 100) v = 100;
    }
    return v;
}
static void wj_fan(const float base[3], float ang, float spread, float out[3])
{
    float u[3], w[3], l;
    if (fabsf(base[2]) < 0.9f) { u[0] = -base[1]; u[1] = base[0]; u[2] = 0.0f; }
    else { u[0] = 1.0f; u[1] = 0.0f; u[2] = 0.0f; }
    l = st_len(u[0], u[1], u[2]);
    u[0] /= l; u[1] /= l; u[2] /= l;
    w[0] = base[1] * u[2] - base[2] * u[1]; w[1] = base[2] * u[0] - base[0] * u[2]; w[2] = base[0] * u[1] - base[1] * u[0];
    out[0] = base[0] + spread * (cosf(ang) * u[0] + sinf(ang) * w[0]);
    out[1] = base[1] + spread * (cosf(ang) * u[1] + sinf(ang) * w[1]);
    out[2] = base[2] + spread * (cosf(ang) * u[2] + sinf(ang) * w[2]);
    l = st_len(out[0], out[1], out[2]);
    out[0] /= l; out[1] /= l; out[2] /= l;
}
static void wj_add(uint32_t sol, float hx, float hy, float hz, const float bullet[3])
{
    int i, slot = 0;
    float b[3], l;
    DWORD now = GetTickCount();
    if (!st_ok(sol) || !st_pos_ok(MEMF(sol + 0x60), MEMF(sol + 0x64), MEMF(sol + 0x68)))
        return;
    for (i = 0; i < 6; i++) {
        if (s_wj[i].sol == sol && now - s_wj[i].t0 < 1300)
            return;                                               /* he is already spurting */
        if (s_wj[i].t0 < s_wj[slot].t0)
            slot = i;
    }
    b[0] = -bullet[0] * 0.6f; b[1] = -bullet[1] * 0.6f; b[2] = -bullet[2] * 0.6f + 0.55f;      /* back toward the shooter and up */
    l = st_len(b[0], b[1], b[2]);
    b[0] /= l; b[1] /= l; b[2] /= l;
    s_wj[slot].sol = sol;
    s_wj[slot].off[0] = hx - MEMF(sol + 0x60); s_wj[slot].off[1] = hy - MEMF(sol + 0x64); s_wj[slot].off[2] = hz - MEMF(sol + 0x68);
    memcpy(s_wj[slot].dir, b, sizeof b);
    s_wj[slot].t0 = now; s_wj[slot].next_sp = now + 140; s_wj[slot].next_st = now; s_wj[slot].n = 0;
}
static void wj_tick(void)
{
    int i;
    DWORD now = GetTickCount();
    for (i = 0; i < 6; i++) {
        WoundJet *j = &s_wj[i];
        float age, w[3], d[3];
        if (!j->sol)
            continue;
        age = (float)(now - j->t0) * 0.001f;
        if (age > 1.2f || !st_ok(j->sol) || !st_pos_ok(MEMF(j->sol + 0x60), MEMF(j->sol + 0x64), MEMF(j->sol + 0x68))) {
            j->sol = 0;
            continue;
        }
        w[0] = MEMF(j->sol + 0x60) + j->off[0]; w[1] = MEMF(j->sol + 0x64) + j->off[1]; w[2] = MEMF(j->sol + 0x68) + j->off[2];
        if (!j->n) {
            int k;
            extern void blood_puff_jet(const float p[3], const float dir[3], float scale, int n);
            for (k = 0; k < 3; k++) {
                wj_fan(j->dir, (float)k * 2.094f + st_rand() * 1.0f, 0.38f, d);
                blood_puff_jet(w, d, 1.1f, 4);
            }
            j->n = 1;
        } else if (now >= j->next_sp) {
            extern void blood_puff_jet(const float p[3], const float dir[3], float scale, int n);
            wj_fan(j->dir, st_rand() * 6.283f, 0.25f, d);
            blood_puff_jet(w, d, 0.9f, 2);
            j->next_sp = now + 140;
        }
        if (now >= j->next_st) {
            extern void blood_puff_stream(const float p[3], const float dir[3], float pressure, float scale);
            float pr = 1.0f - age / 1.2f;
            pr = pr * pr * (0.7f + 0.3f * sinf(age * 10.0f));
            blood_puff_stream(w, j->dir, pr * 0.75f, 0.85f);
            j->next_st = now + 28;
        }
    }
}

/* sub_000FB7C0's blood block (hook loc_000FBC77): a soldier was hit at (hx, hy, hz) */
void game_stain_hit(uint32_t sol, float hx, float hy, float hz)
{
    int lv = game_stain_get(), i, slot = 0;
    float d[3], mult;
    DWORD now = GetTickCount();
    static DWORD last_ms;
    if (wj_pct() > 0 && st_pos_ok(hx, hy, hz) && st_rand() * 100.0f < (float)wj_pct()) {
        uint32_t cam = MEM32(0x3E8D08);
        if (st_ok(cam) && sol != cam) {
            float bd[3], bl = 0.0f;
            bd[0] = hx - MEMF(cam + 0x90); bd[1] = hy - MEMF(cam + 0x94); bd[2] = hz - MEMF(cam + 0x98);
            bl = st_len(bd[0], bd[1], bd[2]);
            if (bl > 1.0f) {
                bd[0] /= bl; bd[1] /= bl; bd[2] /= bl;
                wj_add(sol, hx, hy, hz, bd);
            }
        }
    }
    if (st_pos_ok(hx, hy, hz) && game_blood_style_get() >= 2) {   /* Blood style "3D": puffs drawn by the present thread */
        uint32_t cam = MEM32(0x3E8D08);
        if (st_ok(cam)) {
            float p[3], l;
            extern void blood_puff_hit(const float p[3], const float dir[3], float scale);
            p[0] = hx; p[1] = hy; p[2] = hz;
            d[0] = hx - MEMF(cam + 0x90); d[1] = hy - MEMF(cam + 0x94); d[2] = hz - MEMF(cam + 0x98);
            l = st_len(d[0], d[1], d[2]);
            if (l > 1.5f && sol != cam) {      /* the player's own wounds (at the eye) are not puffs: Screen blood covers them */
                d[0] /= l; d[1] /= l; d[2] /= l;
                blood_puff_hit(p, d, 1.0f);
                if (st_rand() < 0.65f) {                      /* the bullet's way out: a jet from the far side */
                    extern void blood_puff_exit(const float p[3], const float dir[3], float scale);
                    blood_puff_exit(p, d, 1.0f);
                }
            }
        }
    }
    if (lv <= 0 || !st_pos_ok(hx, hy, hz))
        return;
    for (i = 0; i < 16; i++)
        if (s_st_hit[i].sol == sol) { slot = i; break; }
        else if (s_st_hit[i].t < s_st_hit[slot].t) slot = i;
    s_st_hit[slot].sol = sol;
    s_st_hit[slot].p[0] = hx; s_st_hit[slot].p[1] = hy; s_st_hit[slot].p[2] = hz;
    s_st_hit[slot].t = now;
    if (lv < 2 || (int)(now - last_ms) < 25)
        return;                                                   /* Low = only deaths; a burst of hits: one stain every 25 ms */
    last_ms = now;
    mult = (lv >= 3 ? 1.4f : 1.0f) * s_st_scale;
    if ((int)(now - s_st_dir_t) < 100) {
        d[0] = s_st_dir[0]; d[1] = s_st_dir[1]; d[2] = s_st_dir[2];
    } else {                                                      /* no bullet segment: along the line from the camera */
        uint32_t cam = lan_local_actor(MEM32(0x3E8D08));
        float l;
        if (!st_ok(cam))
            return;
        d[0] = hx - MEMF(cam + 0x90); d[1] = hy - MEMF(cam + 0x94); d[2] = hz - MEMF(cam + 0x98);
        l = st_len(d[0], d[1], d[2]);
        if (!(l > 0.01f))
            return;
        d[0] /= l; d[1] /= l; d[2] /= l;
    }
    if (lv >= 3 || st_rand() < 0.6f)
        st_wall(hx, hy, hz, d, mult);
    if (lv >= 3 || st_rand() < 0.5f) {
        st_floor(hx, hy, hz, mult, ST_HIT);
        if (s_st_atlas_on && (lv >= 3 || st_rand() < 0.5f)) {     /* drops fall round the first one */
            float a = st_rand() * 6.2832f, rr = 0.15f + 0.4f * st_rand();
            st_floor(hx + cosf(a) * rr, hy + sinf(a) * rr, hz, mult, ST_HIT);
        }
    }
}

/* a soldier died (game_lod_dead): a pool on the floor where he was last hit */
static int gib_is_gibbed(uint32_t v);   /* gibs.c, included later */
void game_stain_death(uint32_t sol)
{
    int lv = game_stain_get(), i;
    DWORD now = GetTickCount();
    if (lv <= 0 || gib_is_gibbed(sol))  /* blown apart: its own blood, no pool under a body that is not there */
        return;
    for (i = 0; i < 16; i++)
        if (s_st_hit[i].sol == sol && (int)(now - s_st_hit[i].t) < 1500) {
            float mult = (lv >= 3 ? 1.3f : 1.0f) * s_st_scale, x = s_st_hit[i].p[0], y = s_st_hit[i].p[1], z = s_st_hit[i].p[2];
            int k, pooled = 0;
            if (game_blood_pool_get() && st_ok(sol)) {                /* BLOOD POOLS: the pool opens under the body once it has come to rest (pool_pend_tick) */
                PoolPend *pp = &s_pp[0];
                int j;
                for (j = 0; j < 8; j++)
                    if (!s_pp[j].on) { pp = &s_pp[j]; break; }
                    else if (s_pp[j].t0 < pp->t0) pp = &s_pp[j];
                if (pp->on)
                    nv2a_pool_anchor_drop(pp->sol);
                memset(pp, 0, sizeof *pp);
                pp->on = 1;
                pp->sol = sol;
                pp->hit[0] = x; pp->hit[1] = y; pp->hit[2] = z;
                pp->root[0] = MEMF(sol + 0x60); pp->root[1] = MEMF(sol + 0x64); pp->root[2] = MEMF(sol + 0x68);
                if (!st_pos_ok(pp->root[0], pp->root[1], pp->root[2])) {
                    pp->root[0] = x; pp->root[1] = y; pp->root[2] = z - 1.0f;
                }
                pp->t0 = now;
                pp->R = (0.40f + 0.12f * st_rand()) * s_st_scale * (lv >= 3 ? 1.2f : lv <= 1 ? 0.85f : 1.0f);
                nv2a_pool_anchor_add(sol, pp->root[0], pp->root[1], pp->root[2]);
                pooled = 1;
            }
            if (!pooled)
                st_floor(x, y, z, mult, ST_POOL);
            if (s_st_atlas_on)
                for (k = 0; k < 2 + (lv >= 3); k++) {              /* drops and a small spatter round the pool */
                    float a = st_rand() * 6.2832f, rr = 0.35f + 0.55f * st_rand();
                    st_floor(x + cosf(a) * rr, y + sinf(a) * rr, z, mult, ST_HIT);
                }
            s_st_hit[i].sol = 0;
            return;
        }
    /* killed without a recorded hit in the last 1.5 s (a grenade, a fall, a hit the game never reported to us): the pool still opens, under his body */
    if (game_blood_pool_get() && st_ok(sol)) {
        PoolPend *pp = &s_pp[0];
        int j;
        float rx = MEMF(sol + 0x60), ry = MEMF(sol + 0x64), rz = MEMF(sol + 0x68);
        if (!st_pos_ok(rx, ry, rz))
            return;
        for (j = 0; j < 8; j++)
            if (!s_pp[j].on) { pp = &s_pp[j]; break; }
            else if (s_pp[j].t0 < pp->t0) pp = &s_pp[j];
        if (pp->on)
            nv2a_pool_anchor_drop(pp->sol);
        memset(pp, 0, sizeof *pp);
        pp->on = 1;
        pp->sol = sol;
        pp->hit[0] = rx; pp->hit[1] = ry; pp->hit[2] = rz + 1.0f;
        pp->root[0] = rx; pp->root[1] = ry; pp->root[2] = rz;
        pp->t0 = now;
        pp->R = (0.40f + 0.12f * st_rand()) * s_st_scale * (lv >= 3 ? 1.2f : lv <= 1 ? 0.85f : 1.0f);
        nv2a_pool_anchor_add(sol, rx, ry, rz);
        fprintf(stderr, "[POOL] death of soldier %08X without a recorded hit: the pool follows his body anyway\n", (unsigned)sol);
    }
}

/* the player lost health (game_pain_poll): blood on the floor under the player and on the screen */
void game_stain_player_hurt(float drop, float maxhp)
{
    int lv = game_stain_get();
    uint32_t cam = lan_local_actor(MEM32(0x3E8D08));
    float s = 0.35f + 2.0f * drop / (maxhp > 20.0f ? maxhp : 100.0f);
    static DWORD last_ms;
    DWORD now = GetTickCount();
    extern void recomp_screenfx_hurt(float drop_frac);
    recomp_screenfx_hurt(drop / (maxhp > 20.0f ? maxhp : 100.0f));   /* layered screen blood; the "Screen blood" row decides whether it shows */
    if ((int)(now - last_ms) < 250)
        return;
    last_ms = now;
    if (lv < 2 || !st_ok(cam))
        return;
    st_floor(MEMF(cam + 0x90), MEMF(cam + 0x94), MEMF(cam + 0x98) - 0.2f, (lv >= 3 ? 1.4f : 1.0f) * s_st_scale, ST_HIT);
}
