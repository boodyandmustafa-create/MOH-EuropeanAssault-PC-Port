/*
 * Screen filters (film grain, newsreel, bleach bypass, steel blue, vignette, chromatic aberration).
 *
 * ONE table of numbers (sf_params) feeds both the pixel shader (nv2a_gpu.c: sf_gpu_consts) and the CPU copy of the same maths
 * (sf_render_preview) that draws the live preview in the F1 menu, so the preview and the game cannot drift apart. The hash noise
 * is an integer hash written the same way in HLSL and here, so the grain pattern matches too.
 *
 * Order per pixel: chromatic aberration (shifted fetches) -> desaturate -> contrast -> bleach overlay -> tone -> grain ->
 * flicker -> dust and scratches -> vignette. Sizes that are in pixels (grain, specks, scratches) scale with the picture's height.
 */
#include <stdint.h>
#include <math.h>
#include <string.h>

#define SF_MODES 8

typedef struct {
    float grain, gsize, gchroma;     /* grain amplitude, its size in pixels at 1080 lines, how much of it is per-channel */
    float desat, contrast, bleach, bright;
    float tone_s[3], tone_h[3];      /* added to the shadows / the highlights */
    float vig, ca, flick, dust;
} SfParams;

static const char *const k_names[SF_MODES] = {
    "Off", "35mm film grain", "16mm film grain", "1940 newsreel", "Bleach bypass", "Steel blue", "Vignette", "Chromatic aberration"
};

int sf_mode_count(void) { return SF_MODES; }
const char *sf_mode_name(int m) { return k_names[m < 0 || m >= SF_MODES ? 0 : m]; }

static float sf_sat(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }

/* strength 0 Low, 1 Medium, 2 High */
static void sf_params(int mode, int str, SfParams *p)
{
    static const float ks[3] = { 0.55f, 1.0f, 1.5f };
    float k = ks[str < 0 ? 0 : str > 2 ? 2 : str];
    int i;
    memset(p, 0, sizeof *p);
    p->contrast = 1.0f;
    p->gsize = 1.0f;
    switch (mode) {
    case 1:   /* 35mm: fine grain, a little contrast, a faint warm top */
        p->grain = 0.050f; p->gsize = 1.0f; p->gchroma = 0.25f; p->desat = 0.05f; p->contrast = 1.06f; p->vig = 0.22f;
        p->tone_h[0] = 0.010f; p->tone_h[1] = 0.005f; p->tone_h[2] = -0.006f;
        break;
    case 2:   /* 16mm: coarse grain, faded, warmer, a flicker in the light */
        p->grain = 0.105f; p->gsize = 1.9f; p->gchroma = 0.18f; p->desat = 0.14f; p->contrast = 1.10f; p->vig = 0.36f; p->flick = 0.018f;
        p->tone_h[0] = 0.020f; p->tone_h[1] = 0.010f; p->tone_h[2] = -0.012f;
        p->tone_s[1] = 0.004f; p->tone_s[2] = 0.006f;
        break;
    case 3:   /* newsreel: black and white, hard contrast, coarse grain, flicker, dust and scratches, dark corners (never any frame jitter) */
        p->grain = 0.085f; p->gsize = 1.6f; p->gchroma = 0.0f; p->desat = 1.0f; p->contrast = 1.28f; p->bright = 0.02f; p->vig = 0.50f; p->flick = 0.05f; p->dust = 1.0f;
        p->tone_h[0] = 0.012f; p->tone_h[1] = 0.008f; p->tone_h[2] = -0.004f;
        break;
    case 4:   /* bleach bypass: half the colour, a hard overlay of the picture's own light */
        p->grain = 0.020f; p->gsize = 1.0f; p->desat = 0.55f; p->contrast = 1.12f; p->bleach = 0.5f; p->bright = 0.02f; p->vig = 0.08f;
        break;
    case 5:   /* desaturated cool steel blue */
        p->desat = 0.42f; p->contrast = 1.07f; p->vig = 0.12f;
        p->tone_s[0] = -0.020f; p->tone_s[1] = 0.012f; p->tone_s[2] = 0.050f;
        p->tone_h[0] = -0.018f; p->tone_h[1] = 0.000f; p->tone_h[2] = 0.040f;
        break;
    case 6:   /* vignette only */
        p->vig = 0.60f;
        break;
    case 7:   /* chromatic aberration only */
        p->ca = 0.0055f;
        break;
    default:
        return;
    }
    p->grain *= k;
    if (mode != 3) p->desat = sf_sat(p->desat * k);
    p->contrast = 1.0f + (p->contrast - 1.0f) * k;
    p->bleach = sf_sat(p->bleach * k);
    p->bright *= k;
    for (i = 0; i < 3; i++) { p->tone_s[i] *= k; p->tone_h[i] *= k; }
    p->vig = p->vig * k > 0.95f ? 0.95f : p->vig * k;
    p->ca *= k;
    p->flick *= k;
    p->dust = p->dust * k > 1.5f ? 1.5f : p->dust * k;
}

/* the same numbers as the pixel shader's constant buffer: five float4s. [16..19] = width, height, seed (set by the caller), bright */
void sf_gpu_consts(int mode, int str, float *o)
{
    SfParams p;
    sf_params(mode, str, &p);
    o[0] = p.grain;   o[1] = p.gsize;   o[2] = p.gchroma; o[3] = p.desat;
    o[4] = p.contrast; o[5] = p.bleach; o[6] = p.vig;     o[7] = p.ca;
    o[8] = p.tone_s[0]; o[9] = p.tone_s[1]; o[10] = p.tone_s[2]; o[11] = p.flick;
    o[12] = p.tone_h[0]; o[13] = p.tone_h[1]; o[14] = p.tone_h[2]; o[15] = p.dust;
    o[16] = 0.0f; o[17] = 0.0f; o[18] = 0.0f; o[19] = p.bright;
}

/* ---- the CPU copy of the pixel shader ---- */

static uint32_t sf_hu(uint32_t x)
{
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
static float sf_hf(uint32_t a, uint32_t b, uint32_t c)
{
    return (float)(sf_hu(a * 0x9E3779B1u ^ sf_hu(b * 0x85EBCA6Bu + sf_hu(c + 0x27D4EB2Fu))) >> 8) * (1.0f / 16777216.0f);
}
static float sf_lerp(float a, float b, float t) { return a + (b - a) * t; }

/* smooth value noise in [-1, 1] on a grid of grain cells (exactly the pixel value at a cell size of one) */
static float sf_gn(float px, float py, uint32_t seed, uint32_t ch)
{
    float fx = px - 0.5f, fy = py - 0.5f, ix = floorf(fx), iy = floorf(fy), tx = fx - ix, ty = fy - iy;
    uint32_t x0 = (uint32_t)(int)ix, y0 = (uint32_t)(int)iy, s = seed * 4u + ch;
    float a, b, c, d;
    tx = tx * tx * (3.0f - 2.0f * tx);
    ty = ty * ty * (3.0f - 2.0f * ty);
    a = sf_hf(x0, y0, s); b = sf_hf(x0 + 1u, y0, s); c = sf_hf(x0, y0 + 1u, s); d = sf_hf(x0 + 1u, y0 + 1u, s);
    return (sf_lerp(sf_lerp(a, b, tx), sf_lerp(c, d, tx), ty) - 0.5f) * 2.0f;
}

static void sf_fetch(const uint32_t *src, int w, int h, float u, float v, float *rgb)   /* bilinear, clamped, texel centres at +0.5 */
{
    float x = u * (float)w - 0.5f, y = v * (float)h - 0.5f, fx, fy;
    int x0, y0, x1, y1, i;
    float tx, ty;
    if (x < 0.0f) x = 0.0f;
    if (y < 0.0f) y = 0.0f;
    if (x > (float)(w - 1)) x = (float)(w - 1);
    if (y > (float)(h - 1)) y = (float)(h - 1);
    fx = floorf(x); fy = floorf(y);
    x0 = (int)fx; y0 = (int)fy; x1 = x0 + 1 < w ? x0 + 1 : x0; y1 = y0 + 1 < h ? y0 + 1 : y0;
    tx = x - fx; ty = y - fy;
    for (i = 0; i < 3; i++) {
        int sh = 16 - 8 * i;
        float a = (float)((src[y0 * w + x0] >> sh) & 255u), b = (float)((src[y0 * w + x1] >> sh) & 255u);
        float c = (float)((src[y1 * w + x0] >> sh) & 255u), d = (float)((src[y1 * w + x1] >> sh) & 255u);
        rgb[i] = sf_lerp(sf_lerp(a, b, tx), sf_lerp(c, d, tx), ty) / 255.0f;
    }
}

/* src and dst: w * h pixels of 0xAARRGGBB; a still picture, so the seed (the frame) is chosen by the caller */
void sf_render_preview(int mode, int str, const uint32_t *src, uint32_t *dst, int w, int h, uint32_t seed)
{
    SfParams p;
    int x, y, i;
    float aspect = (float)w / (float)h, hs = (float)h / 1080.0f, gs;
    float rmax = 0.5f * sqrtf(aspect * aspect + 1.0f);
    float sx[2] = { 0, 0 }, sw[2] = { 0, 0 }, sy0[2] = { 0, 0 }, sy1[2] = { 0, 0 };
    float px_[6], py_[6], pr[6], pm[6], pk[6];
    float fl = 1.0f;
    sf_params(mode, str, &p);
    gs = p.gsize * hs < 1.0f ? 1.0f : p.gsize * hs;
    if (p.flick > 0.0f)
        fl = 1.0f + p.flick * (sf_hf(seed, 0u, 777u) - 0.5f) * 2.0f;
    if (p.dust > 0.0f) {
        for (i = 0; i < 2; i++) {
            if (sf_hf(seed, (uint32_t)i, 901u) < 0.55f) {
                sx[i] = sf_hf(seed, (uint32_t)i, 902u);
                sw[i] = 0.5f * (0.0011f * (float)w < 1.0f ? 1.0f : 0.0011f * (float)w);
                sy0[i] = sf_hf(seed, (uint32_t)i, 903u) * 0.5f;
                sy1[i] = sy0[i] + 0.4f + 0.6f * sf_hf(seed, (uint32_t)i, 904u) * 0.5f;
            } else
                sw[i] = 0.0f;
        }
        for (i = 0; i < 6; i++) {
            px_[i] = sf_hf(seed, (uint32_t)i, 910u);
            py_[i] = sf_hf(seed, (uint32_t)i, 911u);
            pr[i] = (float)h * (0.0015f + 0.004f * sf_hf(seed, (uint32_t)i, 913u));
            pm[i] = sf_hf(seed, (uint32_t)i, 912u) < 0.7f ? 1.0f : 0.0f;
            pk[i] = sf_hf(seed, (uint32_t)i, 914u) < 0.5f ? -1.0f : 1.0f;
        }
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            float u = ((float)x + 0.5f) / (float)w, v = ((float)y + 0.5f) / (float)h, c[3], l, ex, ey, r, t;
            if (p.ca > 0.0f) {
                float e2x = (u - 0.5f) * 2.0f, e2y = (v - 0.5f) * 2.0f, r2 = e2x * e2x + e2y * e2y, ox = e2x * r2 * p.ca * 0.5f, oy = e2y * r2 * p.ca * 0.5f, a[3];
                sf_fetch(src, w, h, u + ox, v + oy, a); c[0] = a[0];
                sf_fetch(src, w, h, u, v, a);           c[1] = a[1];
                sf_fetch(src, w, h, u - ox, v - oy, a); c[2] = a[2];
            } else {
                uint32_t q = src[y * w + x];
                c[0] = (float)((q >> 16) & 255u) / 255.0f; c[1] = (float)((q >> 8) & 255u) / 255.0f; c[2] = (float)(q & 255u) / 255.0f;
            }
            l = c[0] * 0.299f + c[1] * 0.587f + c[2] * 0.114f;
            for (i = 0; i < 3; i++) c[i] = sf_lerp(c[i], l, p.desat);
            for (i = 0; i < 3; i++) c[i] = (c[i] - 0.3f) * p.contrast + 0.3f + p.bright;
            if (p.bleach > 0.0f)
                for (i = 0; i < 3; i++) {
                    float cc = sf_sat(c[i]), ov = cc < 0.5f ? 2.0f * cc * l : 1.0f - 2.0f * (1.0f - cc) * (1.0f - l);
                    c[i] = sf_lerp(c[i], ov, p.bleach);
                }
            l = sf_sat(c[0] * 0.299f + c[1] * 0.587f + c[2] * 0.114f);
            for (i = 0; i < 3; i++) c[i] += sf_lerp(p.tone_s[i], p.tone_h[i], l);
            if (p.grain > 0.0f) {
                float gx = ((float)x + 0.5f) / gs, gy = ((float)y + 0.5f) / gs, wl = 2.0f * l - 1.0f, wt = 0.45f + 0.55f * (1.0f - wl * wl), n0 = sf_gn(gx, gy, seed, 0u);
                for (i = 0; i < 3; i++) {
                    float nc = sf_gn(gx, gy, seed, 1u + (uint32_t)i);
                    c[i] += p.grain * wt * (n0 * (1.0f - p.gchroma) + nc * p.gchroma);
                }
            }
            if (p.flick > 0.0f)
                for (i = 0; i < 3; i++) c[i] *= fl;
            if (p.dust > 0.0f) {
                float d = 0.0f;
                for (i = 0; i < 2; i++)
                    if (sw[i] > 0.0f && v > sy0[i] && v < sy1[i]) {
                        float dx = fabsf(u - sx[i]) * (float)w;
                        if (dx < sw[i]) d += 0.22f * (1.0f - dx / sw[i]);
                    }
                for (i = 0; i < 6; i++)
                    if (pm[i] > 0.0f) {
                        float dx = (u - px_[i]) * (float)w, dy = (v - py_[i]) * (float)h, dd = sqrtf(dx * dx + dy * dy);
                        if (dd < pr[i]) { float m = 1.0f - dd / pr[i]; d += pk[i] * 0.35f * m * m; }
                    }
                for (i = 0; i < 3; i++) c[i] += d * p.dust;
            }
            if (p.vig > 0.0f) {
                ex = (u - 0.5f) * aspect; ey = v - 0.5f;
                r = sqrtf(ex * ex + ey * ey) / rmax;
                t = sf_sat((r - 0.28f) / 0.77f);
                t = 1.0f - p.vig * t * t * (3.0f - 2.0f * t);
                for (i = 0; i < 3; i++) c[i] *= t;
            }
            dst[y * w + x] = 0xFF000000u | ((uint32_t)(sf_sat(c[0]) * 255.0f + 0.5f) << 16) | ((uint32_t)(sf_sat(c[1]) * 255.0f + 0.5f) << 8) | (uint32_t)(sf_sat(c[2]) * 255.0f + 0.5f);
        }
}
