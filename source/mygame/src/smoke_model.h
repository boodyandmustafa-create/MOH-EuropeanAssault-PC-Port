/* The smoke grenade's 3D model (mods\recomp\smoke\grenade.bin, baked by tools_dbg\make_smoke_model.py from the user's OBJ) drawn by a small software
 * rasteriser into an RGBA picture, which the present thread uploads and draws as a sprite. Orthographic, z-buffered, 2x2 supersampled, lit by
 * one light plus a sky fill. No dependencies: smoke.c includes it, and tools_dbg\smoke_model_test.c includes it for the offline look test. */
#ifndef SMOKE_MODEL_H
#define SMOKE_MODEL_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SMM_N 96                    /* the picture's side */
#define SMM_SS 2                    /* supersampling per axis */

#include "../../xboxrecomp-0.16.0/src/kernel/pickup_draw.h"
typedef PickupVertex SmmVert;
static SmmVert *s_smm_v;
static uint16_t *s_smm_i;
static uint8_t *s_smm_tex;
static int s_smm_nv, s_smm_nt, s_smm_tw, s_smm_th, s_smm_state;     /* state: 0 not tried, 1 loaded, -1 failed */

static int smm_load(const char *path)
{
    FILE *f;
    char mg[4];
    uint32_t h[4];
    if (s_smm_state)
        return s_smm_state > 0;
    s_smm_state = -1;
    f = fopen(path, "rb");
    if (!f)
        return 0;
    if (fread(mg, 1, 4, f) != 4 || memcmp(mg, "SGM1", 4) || fread(h, 4, 4, f) != 4 || h[0] == 0 || h[0] > 65535 || h[1] == 0 || h[1] > 200000 ||
        h[2] < 4 || h[2] > 4096 || h[3] < 4 || h[3] > 4096) {
        fclose(f);
        return 0;
    }
    s_smm_nv = (int)h[0]; s_smm_nt = (int)h[1]; s_smm_tw = (int)h[2]; s_smm_th = (int)h[3];
    s_smm_v = (SmmVert *)malloc(sizeof(SmmVert) * (size_t)s_smm_nv);
    s_smm_i = (uint16_t *)malloc(sizeof(uint16_t) * 3 * (size_t)s_smm_nt);
    s_smm_tex = (uint8_t *)malloc((size_t)s_smm_tw * (size_t)s_smm_th * 3);
    if (!s_smm_v || !s_smm_i || !s_smm_tex ||
        fread(s_smm_v, sizeof(SmmVert), (size_t)s_smm_nv, f) != (size_t)s_smm_nv ||
        fread(s_smm_i, 2, 3 * (size_t)s_smm_nt, f) != 3 * (size_t)s_smm_nt ||
        fread(s_smm_tex, 1, (size_t)s_smm_tw * (size_t)s_smm_th * 3, f) != (size_t)s_smm_tw * (size_t)s_smm_th * 3) {
        fclose(f);
        free(s_smm_v); free(s_smm_i); free(s_smm_tex);
        s_smm_v = NULL; s_smm_i = NULL; s_smm_tex = NULL;
        return 0;
    }
    fclose(f);
    s_smm_state = 1;
    return 1;
}

static void smm_tex(float u, float v, float *c)
{
    float fx, fy, wx, wy;
    int x0, y0, x1, y1, k;
    u -= floorf(u);
    v -= floorf(v);
    fx = u * (float)s_smm_tw - 0.5f;
    fy = v * (float)s_smm_th - 0.5f;
    x0 = (int)floorf(fx); y0 = (int)floorf(fy);
    wx = fx - (float)x0; wy = fy - (float)y0;
    x1 = x0 + 1; y1 = y0 + 1;
    x0 = (x0 + s_smm_tw) % s_smm_tw; x1 = (x1 + s_smm_tw) % s_smm_tw;
    y0 = (y0 + s_smm_th) % s_smm_th; y1 = (y1 + s_smm_th) % s_smm_th;
    for (k = 0; k < 3; k++) {
        float a = (float)s_smm_tex[(y0 * s_smm_tw + x0) * 3 + k], b = (float)s_smm_tex[(y0 * s_smm_tw + x1) * 3 + k];
        float d = (float)s_smm_tex[(y1 * s_smm_tw + x0) * 3 + k], e = (float)s_smm_tex[(y1 * s_smm_tw + x1) * 3 + k];
        c[k] = ((a + (b - a) * wx) * (1.0f - wy) + (d + (e - d) * wx) * wy) * (1.0f / 255.0f);
    }
}

/* axis = where the model's long (Y) axis points, in the camera's frame (x right, y up, z away); roll = turn about it, radians.
 * out = SMM_N x SMM_N RGBA, straight alpha, row 0 = the top. */
static void smm_render(uint8_t *out, const float *axis, float roll)
{
    enum { W = SMM_N * SMM_SS };
    static float zb[W * W];
    static float cb[W * W * 3];
    static uint8_t cov[W * W];
    float a[3], u[3], v[3], ref[3], R[9], l, cr, sr, S = (float)W * 0.5f;
    float *sx, *sy, *sz, *nx, *ny, *nz;
    int i, x, y;
    const float L[3] = { -0.45f, 0.62f, -0.64f };                /* the key light, in the camera's frame: from the upper left, toward the eye */
    const float F[3] = { 0.55f, -0.30f, -0.78f };                /* a dim fill from the lower right */

    if (!s_smm_state)
        return;
    l = sqrtf(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (l < 1e-4f) { a[0] = 0.0f; a[1] = 1.0f; a[2] = 0.0f; } else { a[0] = axis[0] / l; a[1] = axis[1] / l; a[2] = axis[2] / l; }
    if (fabsf(a[2]) < 0.9f) { ref[0] = 0.0f; ref[1] = 0.0f; ref[2] = 1.0f; } else { ref[0] = 1.0f; ref[1] = 0.0f; ref[2] = 0.0f; }
    u[0] = a[1] * ref[2] - a[2] * ref[1]; u[1] = a[2] * ref[0] - a[0] * ref[2]; u[2] = a[0] * ref[1] - a[1] * ref[0];
    l = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    u[0] /= l; u[1] /= l; u[2] /= l;
    v[0] = a[1] * u[2] - a[2] * u[1]; v[1] = a[2] * u[0] - a[0] * u[2]; v[2] = a[0] * u[1] - a[1] * u[0];      /* v = a x u: the camera's frame (z away) is left-handed, so the model is mirrored on the way in to look right */
    cr = cosf(roll); sr = sinf(roll);
    {   float u2[3], v2[3];
        for (i = 0; i < 3; i++) { u2[i] = u[i] * cr + v[i] * sr; v2[i] = -u[i] * sr + v[i] * cr; }
        for (i = 0; i < 3; i++) { R[i * 3 + 0] = u2[i]; R[i * 3 + 1] = a[i]; R[i * 3 + 2] = v2[i]; }          /* row i: camera axis i from the model's x, y, z */
    }
    sx = (float *)malloc(sizeof(float) * 6 * (size_t)s_smm_nv);
    if (!sx)
        return;
    sy = sx + s_smm_nv; sz = sy + s_smm_nv; nx = sz + s_smm_nv; ny = nx + s_smm_nv; nz = ny + s_smm_nv;
    for (i = 0; i < s_smm_nv; i++) {
        const SmmVert *p = &s_smm_v[i];
        float cx = R[0] * p->x + R[1] * p->y + R[2] * p->z;
        float cy = R[3] * p->x + R[4] * p->y + R[5] * p->z;
        sx[i] = (cx + 1.0f) * S;
        sy[i] = (1.0f - (R[3] * p->x + R[4] * p->y + R[5] * p->z)) * S;
        (void)cy;
        sz[i] = R[6] * p->x + R[7] * p->y + R[8] * p->z;
        nx[i] = R[0] * p->nx + R[1] * p->ny + R[2] * p->nz;
        ny[i] = R[3] * p->nx + R[4] * p->ny + R[5] * p->nz;
        nz[i] = R[6] * p->nx + R[7] * p->ny + R[8] * p->nz;
    }
    for (i = 0; i < W * W; i++) { zb[i] = 1e9f; cov[i] = 0; }
    memset(cb, 0, sizeof cb);
    for (i = 0; i < s_smm_nt; i++) {
        int i0 = s_smm_i[i * 3], i1 = s_smm_i[i * 3 + 1], i2 = s_smm_i[i * 3 + 2];
        float x0 = sx[i0], y0 = sy[i0], x1 = sx[i1], y1 = sy[i1], x2 = sx[i2], y2 = sy[i2];
        float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0), ia;
        float fnz = (nz[i0] + nz[i1] + nz[i2]) * (1.0f / 3.0f);
        int minx, maxx, miny, maxy;
        if (fnz > 0.15f)                     /* faces turned away from the eye */
            continue;
        if (fabsf(area) < 1e-6f)
            continue;
        ia = 1.0f / area;
        minx = (int)floorf(fminf(x0, fminf(x1, x2))); maxx = (int)ceilf(fmaxf(x0, fmaxf(x1, x2)));
        miny = (int)floorf(fminf(y0, fminf(y1, y2))); maxy = (int)ceilf(fmaxf(y0, fmaxf(y1, y2)));
        if (minx < 0) minx = 0;
        if (miny < 0) miny = 0;
        if (maxx > W - 1) maxx = W - 1;
        if (maxy > W - 1) maxy = W - 1;
        for (y = miny; y <= maxy; y++) {
            for (x = minx; x <= maxx; x++) {
                float px = (float)x + 0.5f, py = (float)y + 0.5f;
                float w0 = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) * ia;
                float w1 = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) * ia;
                float w2 = 1.0f - w0 - w1, z;
                if (w0 < -0.001f || w1 < -0.001f || w2 < -0.001f)
                    continue;
                z = w0 * sz[i0] + w1 * sz[i1] + w2 * sz[i2];
                if (z >= zb[y * W + x])
                    continue;
                zb[y * W + x] = z;
                {
                    float uu = w0 * s_smm_v[i0].u + w1 * s_smm_v[i1].u + w2 * s_smm_v[i2].u;
                    float vv = w0 * s_smm_v[i0].v + w1 * s_smm_v[i1].v + w2 * s_smm_v[i2].v;
                    float n0 = w0 * nx[i0] + w1 * nx[i1] + w2 * nx[i2];
                    float n1 = w0 * ny[i0] + w1 * ny[i1] + w2 * ny[i2];
                    float n2 = w0 * nz[i0] + w1 * nz[i1] + w2 * nz[i2];
                    float c[3], nl = sqrtf(n0 * n0 + n1 * n1 + n2 * n2), key, fil, sp, hx, hy, hz, hl, lit;
                    int k;
                    if (nl < 1e-5f) nl = 1.0f;
                    n0 /= nl; n1 /= nl; n2 /= nl;
                    smm_tex(uu, vv, c);
                    key = n0 * L[0] + n1 * L[1] + n2 * L[2];
                    key = key > 0.0f ? key : 0.0f;
                    fil = n0 * F[0] + n1 * F[1] + n2 * F[2];
                    fil = fil > 0.0f ? fil : 0.0f;
                    hx = L[0]; hy = L[1]; hz = L[2] - 1.0f;                    /* the half vector toward a viewer looking along +z */
                    hl = sqrtf(hx * hx + hy * hy + hz * hz);
                    sp = (n0 * hx + n1 * hy + n2 * hz) / hl;
                    sp = sp > 0.0f ? powf(sp, 36.0f) * 0.30f : 0.0f;
                    lit = 0.30f + 0.80f * key + 0.22f * fil;
                    for (k = 0; k < 3; k++) {
                        float o = c[k] * c[k];                                 /* texture to linear-ish */
                        o = o * lit + sp;
                        o = o > 1.0f ? 1.0f : o;
                        cb[(y * W + x) * 3 + k] = sqrtf(o);                    /* and back */
                    }
                    cov[y * W + x] = 1;
                }
            }
        }
    }
    free(sx);
    for (y = 0; y < SMM_N; y++) {
        for (x = 0; x < SMM_N; x++) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            int n = 0, sy2, sx2;
            for (sy2 = 0; sy2 < SMM_SS; sy2++)
                for (sx2 = 0; sx2 < SMM_SS; sx2++) {
                    int o = (y * SMM_SS + sy2) * W + (x * SMM_SS + sx2);
                    if (cov[o]) {
                        r += cb[o * 3]; g += cb[o * 3 + 1]; b += cb[o * 3 + 2];
                        n++;
                    }
                }
            if (n) {
                float inv = 255.0f / (float)n;
                out[(y * SMM_N + x) * 4 + 0] = (uint8_t)(r * inv + 0.5f);
                out[(y * SMM_N + x) * 4 + 1] = (uint8_t)(g * inv + 0.5f);
                out[(y * SMM_N + x) * 4 + 2] = (uint8_t)(b * inv + 0.5f);
                out[(y * SMM_N + x) * 4 + 3] = (uint8_t)(255 * n / (SMM_SS * SMM_SS));
            } else {
                memset(out + (y * SMM_N + x) * 4, 0, 4);
            }
        }
    }
}

#endif
