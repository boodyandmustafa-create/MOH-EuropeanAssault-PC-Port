/* SQUAD MARKER: the circled star the game floats over squad mates (P8 32x32, pixel hash 236f9ebe49b33109, white, tinted green
 * by the game). Settings, the shapes and the F1 preview; the draw itself is edited in nv2a_pb_exec.c. */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <stdint.h>
#include "squad_marker_art.h"      /* k_sqm_star[32*32]: the game's own alpha, for the preview */

volatile int g_sqm_on = 1;         /* 0: the marker is not drawn */
volatile int g_sqm_shape;          /* 0 original, 1 down arrow, 2 triangle, 3 double arrow */
volatile int g_sqm_size = 100;     /* percent, 50..150 */
volatile int g_sqm_op = 100;       /* percent, 20..100 */
volatile int g_sqm_col;            /* 0 green (the game's), 1 white, 2 blue, 3 yellow, 4 cyan */

void sqm_rgb(float out[3])
{
    static const float k[5][3] = { { 0.0f, 0.745f, 0.0f }, { 0.95f, 0.95f, 0.95f }, { 0.23f, 0.63f, 1.0f },
                                   { 1.0f, 0.82f, 0.23f }, { 0.18f, 0.88f, 0.82f } };
    int c = g_sqm_col < 0 || g_sqm_col > 4 ? 0 : g_sqm_col;
    out[0] = k[c][0]; out[1] = k[c][1]; out[2] = k[c][2];
}

static int in_poly(const float *p, int n, float x, float y)
{
    int i, j, in = 0;
    for (i = 0, j = n - 1; i < n; j = i++)
        if ((p[i * 2 + 1] > y) != (p[j * 2 + 1] > y)
            && x < (p[j * 2] - p[i * 2]) * (y - p[i * 2 + 1]) / (p[j * 2 + 1] - p[i * 2 + 1]) + p[i * 2])
            in = !in;
    return in;
}

static float seg_dist(float x, float y, float ax, float ay, float bx, float by)
{
    float dx = bx - ax, dy = by - ay, t = ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    dx = x - ax - t * dx; dy = y - ay - t * dy;
    return sqrtf(dx * dx + dy * dy);
}

/* shapes 1..3 at one point of the [-1, 1] square (y down) */
static int shape_in(int shape, float x, float y)
{
    static const float arrow[8] = { -0.8f, -0.4f, 0.0f, 0.6f, 0.8f, -0.4f, 0.0f, -0.05f };
    static const float tri[6]   = { -0.75f, -0.55f, 0.75f, -0.55f, 0.0f, 0.75f };
    int i;
    if (shape == 1)
        return in_poly(arrow, 4, x, y);
    if (shape == 2)
        return in_poly(tri, 3, x, y);
    for (i = 0; i < 2; i++) {                       /* double arrow: two chevrons */
        float o = i ? 0.30f : -0.35f;
        if (seg_dist(x, y, -0.65f, o - 0.30f, 0.0f, o + 0.25f) < 0.11f || seg_dist(x, y, 0.65f, o - 0.30f, 0.0f, o + 0.25f) < 0.11f)
            return 1;
    }
    return 0;
}

/* coverage 0..255 of pixel (px, py) of a side x side picture of the shape (0 = the game's star, sampled) */
int sqm_cov(int shape, int px, int py, int side)
{
    int i, j, n = 0;
    if (shape <= 0) {
        float fx = (px + 0.5f) * 32.0f / side - 0.5f, fy = (py + 0.5f) * 32.0f / side - 0.5f, a[4], tx, ty;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        tx = fx - x0; ty = fy - y0;
        for (i = 0; i < 4; i++) {
            int x = x0 + (i & 1), y = y0 + (i >> 1);
            x = x < 0 ? 0 : x > 31 ? 31 : x;
            y = y < 0 ? 0 : y > 31 ? 31 : y;
            a[i] = k_sqm_star[y * 32 + x];
        }
        return (int)((a[0] * (1 - tx) + a[1] * tx) * (1 - ty) + (a[2] * (1 - tx) + a[3] * tx) * ty + 0.5f);
    }
    for (j = 0; j < 4; j++)
        for (i = 0; i < 4; i++)
            n += shape_in(shape, (px + (i + 0.5f) * 0.25f) * 2.0f / side - 1.0f, (py + (j + 0.5f) * 0.25f) * 2.0f / side - 1.0f);
    return n * 255 / 16;
}

/* ---- the F1 preview: a dark scene with a near, a middle and a far squad mate ---- */

static void blend(uint32_t *d, float r, float g, float b, float a)
{
    int dr = (*d >> 16) & 255, dg = (*d >> 8) & 255, db = *d & 255;
    dr += (int)((r * 255.0f - dr) * a);
    dg += (int)((g * 255.0f - dg) * a);
    db += (int)((b * 255.0f - db) * a);
    *d = ((uint32_t)dr << 16) | ((uint32_t)dg << 8) | (uint32_t)db;
}

static void ellipse(uint32_t *px, int W, int H, float cx, float cy, float rx, float ry, uint32_t c)
{
    int x, y;
    for (y = (int)(cy - ry); y <= (int)(cy + ry); y++)
        for (x = (int)(cx - rx); x <= (int)(cx + rx); x++) {
            float u = (x - cx) / rx, v = (y - cy) / ry;
            if (x >= 0 && x < W && y >= 0 && y < H && u * u + v * v <= 1.0f)
                px[y * W + x] = c;
        }
}

void sqm_preview(HDC dc, const RECT *r)
{
    static const float man[3][3] = { { 0.17f, 0.68f, 1.0f }, { 0.50f, 0.60f, 0.45f }, { 0.82f, 0.64f, 0.72f } };  /* x, head y (of the box), scale */
    int W = r->right - r->left, H = r->bottom - r->top, i, x, y;
    BITMAPINFO bi = { 0 };
    uint32_t *px;
    float rgb[3];
    if (W < 40 || H < 40 || !(px = (uint32_t *)malloc((size_t)W * H * 4)))
        return;
    for (y = 0; y < H; y++) {                       /* cave dark above, sandy ground below */
        uint32_t c = y < H * 6 / 10 ? 0x2A1C14u : 0x4A3424u;
        for (x = 0; x < W; x++)
            px[y * W + x] = c;
    }
    ellipse(px, W, H, W * 0.55f, H * 0.42f, W * 0.17f, H * 0.34f, 0xA86A4Cu);   /* the cave mouth */
    sqm_rgb(rgb);
    for (i = 0; i < 3; i++) {
        float s = man[i][2] * H, cx = man[i][0] * W, hy = man[i][1] * H;
        int side = (int)(s * 0.30f * g_sqm_size / 100.0f);
        ellipse(px, W, H, cx, hy + s * 0.24f, s * 0.17f, s * 0.22f, 0x54462Au);
        ellipse(px, W, H, cx, hy, s * 0.09f, s * 0.09f, 0xB9B1A2u);
        if (side < 4)
            continue;
        for (y = 0; y < side; y++)
            for (x = 0; x < side; x++) {
                int ox = (int)cx - side / 2 + x, oy = (int)(hy - s * 0.30f) - side / 2 + y, a;
                if (ox < 0 || ox >= W || oy < 0 || oy >= H || !(a = sqm_cov(g_sqm_shape, x, y, side)))
                    continue;
                {
                    static const float yr[4][2] = { { 0, 0 }, { -0.40f, 0.60f }, { -0.55f, 0.75f }, { -0.65f, 0.55f } };
                    static const float hp[3] = { 1.0f, 0.6f, 0.3f };       /* health of the near, middle and far mate */
                    float ty = (y + 0.5f) * 2.0f / side - 1.0f, k = 1.0f, cr = rgb[0], cg = rgb[1], cb = rgb[2];
                    if (g_sqm_shape > 0) {
                        if (ty < yr[g_sqm_shape & 3][0] + (yr[g_sqm_shape & 3][1] - yr[g_sqm_shape & 3][0]) * (1.0f - hp[i]))
                            k = 0.30f;
                    } else {                    /* the star keeps the game's health colour: green, yellow, red */
                        cr = i == 0 ? 0.0f : i == 1 ? 0.9f : 0.9f; cg = i == 0 ? 0.745f : i == 1 ? 0.8f : 0.1f; cb = 0.0f;
                    }
                    blend(&px[oy * W + ox], cr, cg, cb, a / 255.0f * g_sqm_op / 100.0f * k);
                }
            }
    }
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    StretchDIBits(dc, r->left, r->top, W, H, 0, 0, W, H, px, &bi, DIB_RGB_COLORS, SRCCOPY);
    free(px);
}
