/* The rain-on-the-lens preview (the "Rain drops" page of the F1 menu); included at the end of filter_preview.c, which owns the picture.
 * The picture is bent through the real drop map of lens_water.c by the CPU copy of the pixel shader in nv2a_gpu.c (k_lw_hlsl: the same numbers,
 * with the player's size / bending / clear circle settings), so it shows exactly what the game will do. */
#include <math.h>
extern const uint8_t *lens_water_acquire(int *w, int *h, uint32_t *seq);
extern void lens_water_release(void);
extern void lens_water_preview(void);
extern float lens_water_fog(void);
extern float lens_water_bend_scale(void);
extern float lens_water_circle(void);
extern int lens_water_param_get(int i);
extern float lens_water_look(int i);     /* the highlight / edge dark / shadow multipliers, 1.0 at the default */

static uint32_t *s_lscaled, *s_lout;
static int s_lbw, s_lbh;
static uint32_t lp_levels[7][256 * 144];
static uint8_t *lp_snapshot;
static size_t lp_capacity;

static float lp_sat(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float lp_ss(float a, float b, float x) { float t = lp_sat((x - a) / (b - a)); return t * t * (3.0f - 2.0f * t); }
static float lp_mir(float p) { return fabsf(p - 2.0f * floorf((p + 1.0f) * 0.5f)); }

/* the drop map at (u, v) in 0..1, bilinear: o = r, g, b, a in 0..1 */
static void lp_map(const uint8_t *m, int mw, int mh, float u, float v, float *o)
{
    float fx = u * (float)mw - 0.5f, fy = v * (float)mh - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy), k;
    float tx = fx - (float)x0, ty = fy - (float)y0;
    int xa = x0 < 0 ? 0 : x0 > mw - 1 ? mw - 1 : x0, xb = x0 + 1 < 0 ? 0 : x0 + 1 > mw - 1 ? mw - 1 : x0 + 1;
    int ya = y0 < 0 ? 0 : y0 > mh - 1 ? mh - 1 : y0, yb = y0 + 1 < 0 ? 0 : y0 + 1 > mh - 1 ? mh - 1 : y0 + 1;
    for (k = 0; k < 4; k++) {
        float a = (float)m[((size_t)ya * mw + xa) * 4 + k] * (1.0f / 255.0f), b = (float)m[((size_t)ya * mw + xb) * 4 + k] * (1.0f / 255.0f);
        float c = (float)m[((size_t)yb * mw + xa) * 4 + k] * (1.0f / 255.0f), d = (float)m[((size_t)yb * mw + xb) * 4 + k] * (1.0f / 255.0f);
        o[k] = (a + (b - a) * tx) * (1.0f - ty) + (c + (d - c) * tx) * ty;
    }
}

static void lp_src(const uint32_t *s, int w, int h, float u, float v, float *rgb)
{
    int x = (int)(u * (float)w), y = (int)(v * (float)h);
    uint32_t p;
    if (x < 0) x = 0;
    if (x > w - 1) x = w - 1;
    if (y < 0) y = 0;
    if (y > h - 1) y = h - 1;
    p = s[(size_t)y * w + x];
    rgb[0] = (float)((p >> 16) & 255u) * (1.0f / 255.0f);
    rgb[1] = (float)((p >> 8) & 255u) * (1.0f / 255.0f);
    rgb[2] = (float)(p & 255u) * (1.0f / 255.0f);
}

static void lp_taps(float u, float v, float dx, float dy, float weight, float *sum)
{
    float ratio = (float)s_lbh / s_lbw;
    for (int i = 0; i < 4; ++i) {
        float rgb[3], old = dx;
        lp_src(s_lscaled, s_lbw, s_lbh, lp_mir(u + dx * ratio), lp_mir(v + dy), rgb);
        for (int k = 0; k < 3; ++k) sum[k] += weight * rgb[k];
        dx = -dy; dy = old;
    }
}

/* normalised half vector between the light (lx, ly, lz) and the view (0, 0, 1), dotted with n, raised to e */
static float lp_spec(const float *n, float lx, float ly, float lz, float e)
{
    float ll = sqrtf(lx * lx + ly * ly + lz * lz), hx, hy, hz, hl;
    lx /= ll; ly /= ll; lz /= ll;
    hx = lx; hy = ly; hz = lz + 1.0f;
    hl = sqrtf(hx * hx + hy * hy + hz * hz);
    return powf(fmaxf((n[0] * hx + n[1] * hy + n[2] * hz) / hl, 0.0f), e);
}

int lprev_paint(HDC dc, const RECT *avail)
{
    int aw = avail->right - avail->left, ah = avail->bottom - avail->top, bw, bh, x, y, mw = 0, mh = 0;
    static uint32_t seq0 = 0xFFFFFFFFu;
    static DWORD last_frame;
    static uint64_t p0 = UINT64_MAX;
    uint32_t seq = 0;
    const uint8_t *map;
    RECT box;
    BITMAPINFO bi;
    float refr = 0.34f * lens_water_bend_scale(), circ = lens_water_circle();
    float k_hi = lens_water_look(0), k_edge = lens_water_look(1), k_shd = lens_water_look(2);
    uint64_t psig = 0;
    for (int i = 0; i < 12; ++i)
        psig = (psig << 5) | (unsigned)lens_water_param_get(i);
    fp_load();
    lens_water_preview();                                      /* keep the drops falling while this page is open */
    if (!s_src || aw < 40 || ah < 30)
        return 0;
    bw = aw;
    bh = (int)((long long)bw * s_sh / s_sw);
    if (bh > ah) {
        bh = ah;
        bw = (int)((long long)bh * s_sw / s_sh);
    }
    if (bw < 16 || bh < 16)
        return 0;
    if (bw != s_lbw || bh != s_lbh || !s_lscaled) {
        free(s_lscaled);
        free(s_lout);
        s_lscaled = (uint32_t *)malloc((size_t)bw * (size_t)bh * 4u);
        s_lout = (uint32_t *)malloc((size_t)bw * (size_t)bh * 4u);
        if (!s_lscaled || !s_lout) {
            free(s_lscaled); free(s_lout);
            s_lscaled = s_lout = NULL; s_lbw = s_lbh = 0;
            return 0;
        }
        fp_scale(s_src, s_sw, s_sh, s_lscaled, bw, bh);
        fp_scale(s_src, s_sw, s_sh, lp_levels[0], 256, 144);
        for (int i = 1; i <= 6; ++i)
            fp_scale(lp_levels[i-1], 512 >> i, 288 >> i, lp_levels[i], 256 >> i, 144 >> i);
        memcpy(s_lout, s_lscaled, (size_t)bw * (size_t)bh * 4u);
        s_lbw = bw; s_lbh = bh;
        seq0 = 0xFFFFFFFFu;
    }
    /* Reuse the frame during rapid menu navigation. Slider edits still render immediately. */
    DWORD now = GetTickCount();
    map = (seq0 == 0xFFFFFFFFu || psig != p0 || now - last_frame >= 50u)
        ? lens_water_acquire(&mw, &mh, &seq) : NULL;
    if (map) {
        size_t bytes = (size_t)mw * mh * 4;
        if (bytes > lp_capacity) {
            uint8_t *tmp = (uint8_t *)realloc(lp_snapshot, bytes);
            if (tmp) { lp_snapshot = tmp; lp_capacity = bytes; }
        }
        if (bytes <= lp_capacity && (seq != seq0 || psig != p0)) {
            memcpy(lp_snapshot, map, bytes);
            map = lp_snapshot;
        } else map = NULL;
        lens_water_release();
    }
    if (map) {
        float wet = lens_water_fog() * 0.2f * lens_water_param_get(9);
        float width = 0.028f * lens_water_param_get(10);
        int blur = lens_water_param_get(11);
        float lod = fmaxf(0, (blur - 1) * 0.6f);
        int level = (int)lod;
        for (y = 0; y < bh; y++)
            for (x = 0; x < bw; x++) {
                float u = ((float)x + 0.5f) / (float)bw, v = ((float)y + 0.5f) / (float)bh;
                float m[4], m2[4], s0[3], t[3], o[2], n[3], col[3], a, a2, sd, cl = 1.0f, d, mag, z, nl, sp1, sp2, rim, up, dn, big;
                int k;
                lp_src(s_lscaled, bw, bh, u, v, s0);
                lp_map(map, mw, mh, u, v, m);
                if (circ > 0.0f) {
                    float cx = ((float)x + 0.5f - (float)bw * 0.5f) / (float)bh, cy = ((float)y + 0.5f - (float)bh * 0.5f) / (float)bh;
                    cl = lp_ss(circ, circ * 1.12f + 0.004f, sqrtf(cx * cx + cy * cy));
                }
                a = lp_sat((m[3] - 0.25f) * 14.0f) * cl;
                float ex = width > 0 ? 1 - lp_ss(0, width, fminf(u, 1-u) * bw / bh) : 0;
                float ey = width > 0 ? 1 - lp_ss(0, width, fminf(v, 1-v)) : 0;
                float fog = lp_sat((ex + ey - 0.75f * ex * ey) * cl * wet * 0.56f);
                if (fog > 0) {
                    const float tint[3] = {0.76f, 0.82f, 0.86f};
                    float diffuse[3] = {0};
                    lp_taps(u, v, 0.0016f, 0.0016f, 0.25f, diffuse);
                    for (k = 0; k < 3; ++k)
                        s0[k] += fog * (diffuse[k] * 0.76f + tint[k] * 0.24f - s0[k]);
                }
                lp_map(map, mw, mh, u - 0.0012f * 0.6f * 1.6f, v - 0.0034f * 0.6f * 1.6f, m2);
                a2 = lp_sat((m2[3] - 0.25f) * 14.0f) * cl;
                sd = lp_sat(a2 - a) * 0.5f * 0.6f * k_shd * (0.25f + 0.75f * lp_ss(0.0f, 0.45f, m2[2]));
                if (a <= 0.0f && sd <= 0.0f) {
                    col[0] = s0[0]; col[1] = s0[1]; col[2] = s0[2];
                } else {
                    o[0] = (m[0] - 0.5f) * 2.0f;
                    o[1] = (m[1] - 0.5f) * 2.0f;
                    d = m[2];
                    mag = refr * (0.45f + 0.55f * d);
                    float pu = u - o[0] * mag * ((float)bh / bw), pv = v - o[1] * mag;
                    lp_src(s_lscaled, bw, bh, lp_mir(pu), lp_mir(pv), t);
                    if (blur > 0 && a > 0) {
                        float lo[4], hi[4], mix = lod - level;
                        lp_map((const uint8_t *)lp_levels[level], 256 >> level, 144 >> level, lp_mir(pu), lp_mir(pv), lo);
                        lp_map((const uint8_t *)lp_levels[level+1], 128 >> level, 72 >> level, lp_mir(pu), lp_mir(pv), hi);
                        for (k = 0; k < 3; ++k) {
                            float soft = lo[2-k] + mix * (hi[2-k] - lo[2-k]);
                            t[k] = blur == 1 ? (t[k] + soft) * 0.5f : soft;
                        }
                    }
                    z = sqrtf(fmaxf(0.0f, 1.0f - o[0] * o[0] - o[1] * o[1]));
                    n[0] = o[0]; n[1] = o[1]; n[2] = z + 0.12f;
                    nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    n[0] /= nl; n[1] /= nl; n[2] /= nl;
                    sp1 = lp_spec(n, -0.5f, -0.6f, 0.65f, 90.0f);
                    sp2 = lp_spec(n, 0.55f, 0.5f, 0.6f, 30.0f) * 0.25f;
                    big = lp_ss(0.0f, 0.5f, d);
                    rim = (1.0f - z) * (1.0f - z);
                    up = lp_sat(-o[1] * 1.2f + 0.2f);
                    dn = lp_sat(o[1] * 1.2f + 0.2f);
                    for (k = 0; k < 3; k++) {
                        float c = t[k] * (1.0f - lp_sat(0.6f * k_edge) * rim * (0.2f + 0.8f * up) * (0.35f + 0.65f * big));
                        c += c * rim * dn * 0.9f;
                        c *= 1.05f;
                        c += (k == 0 ? 0.82f : k == 1 ? 0.9f : 1.0f) * rim * rim * dn * 0.18f * big;
                        c += (sp1 * (0.4f + 0.6f * d) + sp2 * 0.4f * big) * k_hi;
                        col[k] = (s0[k] + (c - s0[k]) * a) * (1.0f - sd);
                    }
                }
                {
                    int r = (int)(lp_sat(col[0]) * 255.0f), g = (int)(lp_sat(col[1]) * 255.0f), b = (int)(lp_sat(col[2]) * 255.0f);
                    s_lout[(size_t)y * bw + x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
                }
            }
        seq0 = seq;
        last_frame = now;
        p0 = psig;
    }
    box.left = avail->left + (aw - bw) / 2;
    box.top = avail->top + (ah - bh) / 2;
    box.right = box.left + bw;
    box.bottom = box.top + bh;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = bw;
    bi.bmiHeader.biHeight = -bh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    {
        HBRUSH br = CreateSolidBrush(RGB(120, 118, 108));
        RECT e = box;
        InflateRect(&e, 2, 2);
        FillRect(dc, &e, br);
        DeleteObject(br);
    }
    SetDIBitsToDevice(dc, box.left, box.top, (DWORD)bw, (DWORD)bh, 0, 0, 0, (UINT)bh, s_lout, &bi, DIB_RGB_COLORS);
    return 1;
}
