/* The live preview of the screen filter in the F1 menu: mods\recomp\filters\preview.png (a clean picture from the game) with the chosen filter
 * applied by the CPU copy of the pixel shader (sf_render_preview in the toolkit's screen_filter.c, the same numbers as the game).
 * The picture is scaled to the box once per size and the filter is run again only when the choice, the strength or the size changes,
 * so it costs the game nothing. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

extern uint32_t *recomp_screenfx_load_picture(const char *path, int *w, int *h);
extern void sf_render_preview(int mode, int str, const uint32_t *src, uint32_t *dst, int w, int h, uint32_t seed);

static uint32_t *s_src;                    /* the picture as loaded, 0xAARRGGBB */
static int s_sw, s_sh, s_tried;
static uint32_t *s_scaled, *s_out;         /* the picture at the box's size / the filtered result */
static int s_bw, s_bh, s_cmode = -1, s_cstr = -1;

static void fp_load(void)
{
    char p[MAX_PATH];
    const char *e;
    if (s_tried)
        return;
    s_tried = 1;
    e = getenv("RECOMP_MODS_DIR");
    snprintf(p, sizeof p, "%s\\recomp\\filters\\preview.png", e && e[0] ? e : "mods");
    s_src = recomp_screenfx_load_picture(p, &s_sw, &s_sh);
    if (s_src && (s_sw < 16 || s_sh < 16)) {
        free(s_src);
        s_src = NULL;
    }
}

/* box filter: every destination pixel is the average of the source pixels it covers */
static void fp_scale(const uint32_t *src, int sw, int sh, uint32_t *dst, int dw, int dh)
{
    int x, y;
    for (y = 0; y < dh; y++) {
        int y0 = (int)((long long)y * sh / dh), y1 = (int)((long long)(y + 1) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (x = 0; x < dw; x++) {
            int x0 = (int)((long long)x * sw / dw), x1 = (int)((long long)(x + 1) * sw / dw), xx, yy, n = 0;
            unsigned r = 0, g = 0, b = 0;
            if (x1 <= x0) x1 = x0 + 1;
            for (yy = y0; yy < y1 && yy < sh; yy++)
                for (xx = x0; xx < x1 && xx < sw; xx++) {
                    uint32_t v = src[yy * sw + xx];
                    r += (v >> 16) & 255u; g += (v >> 8) & 255u; b += v & 255u;
                    n++;
                }
            if (!n) n = 1;
            dst[y * dw + x] = 0xFF000000u | ((r / (unsigned)n) << 16) | ((g / (unsigned)n) << 8) | (b / (unsigned)n);
        }
    }
}

/* Draw the filtered picture inside `avail` (kept at the picture's shape, centred). Returns 0 when there is no picture. */
int fprev_paint(HDC dc, const RECT *avail, int mode, int str)
{
    int aw = avail->right - avail->left, ah = avail->bottom - avail->top, bw, bh;
    RECT box;
    BITMAPINFO bi;
    fp_load();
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
    if (bw != s_bw || bh != s_bh || !s_scaled) {
        free(s_scaled);
        free(s_out);
        s_scaled = (uint32_t *)malloc((size_t)bw * (size_t)bh * 4u);
        s_out = (uint32_t *)malloc((size_t)bw * (size_t)bh * 4u);
        if (!s_scaled || !s_out) {
            free(s_scaled); free(s_out);
            s_scaled = s_out = NULL; s_bw = s_bh = 0;
            return 0;
        }
        fp_scale(s_src, s_sw, s_sh, s_scaled, bw, bh);
        s_bw = bw; s_bh = bh;
        s_cmode = -1;
    }
    if (mode != s_cmode || str != s_cstr) {
        sf_render_preview(mode, str, s_scaled, s_out, bw, bh, 7u);
        s_cmode = mode; s_cstr = str;
    }
    box.left = avail->left + (aw - bw) / 2;
    box.top = avail->top + (ah - bh) / 2;
    box.right = box.left + bw;
    box.bottom = box.top + bh;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = bw;
    bi.bmiHeader.biHeight = -bh;              /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    {   /* a light edge round the picture */
        HBRUSH br = CreateSolidBrush(RGB(120, 118, 108));
        RECT e = box;
        InflateRect(&e, 2, 2);
        FillRect(dc, &e, br);
        DeleteObject(br);
    }
    SetDIBitsToDevice(dc, box.left, box.top, (DWORD)bw, (DWORD)bh, 0, 0, 0, (UINT)bh, s_out, &bi, DIB_RGB_COLORS);
    return 1;
}

#include "lens_preview.inc"
