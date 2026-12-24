/* The thumbnail beside an F1 row (shared by the cursor and hit marker style rows): a picture, or nothing, over the row's colour. */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void style_thumb_draw(HDC dc, const RECT *box, int sel, const uint32_t *pic, int pw, int ph)
{
    static uint32_t *buf;
    static int bw, bh;
    int w = box->right - box->left, h = box->bottom - box->top, x, y;
    BITMAPINFO bi;
    uint32_t bg = sel ? 0x00461614u : 0x00201E1Cu;
    if (w < 8 || h < 8)
        return;
    if (!buf || bw != w || bh != h) {
        free(buf);
        buf = (uint32_t *)malloc((size_t)w * h * sizeof(uint32_t));
        bw = w;
        bh = h;
    }
    if (!buf)
        return;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            buf[y * w + x] = bg;
    if (pic && pw > 0 && ph > 0) {                    /* fit inside the box, area averaged */
        int dw = w - 4, dh = dw * ph / pw, dx0, dy0;
        if (dh > h - 4) {
            dh = h - 4;
            dw = dh * pw / ph;
        }
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        dx0 = (w - dw) / 2;
        dy0 = (h - dh) / 2;
        for (y = 0; y < dh; y++) {
            int sy0 = y * ph / dh, sy1 = (y + 1) * ph / dh, yy;
            if (sy1 <= sy0) sy1 = sy0 + 1;
            for (x = 0; x < dw; x++) {
                int sx0 = x * pw / dw, sx1 = (x + 1) * pw / dw, xx;
                float a = 0, r = 0, g = 0, b = 0, n;
                if (sx1 <= sx0) sx1 = sx0 + 1;
                for (yy = sy0; yy < sy1 && yy < ph; yy++)
                    for (xx = sx0; xx < sx1 && xx < pw; xx++) {
                        uint32_t c = pic[(size_t)yy * pw + xx];
                        float ca = (float)(c >> 24);
                        a += ca;
                        r += (float)((c >> 16) & 255u) * ca;
                        g += (float)((c >> 8) & 255u) * ca;
                        b += (float)(c & 255u) * ca;
                    }
                n = (float)((sy1 - sy0) * (sx1 - sx0));
                if (a > 0.5f) {
                    float al = a / n / 255.0f;
                    uint32_t d = buf[(dy0 + y) * w + dx0 + x];
                    uint32_t o_r = (uint32_t)(r / a * al + (float)((d >> 16) & 255u) * (1 - al));
                    uint32_t o_g = (uint32_t)(g / a * al + (float)((d >> 8) & 255u) * (1 - al));
                    uint32_t o_b = (uint32_t)(b / a * al + (float)(d & 255u) * (1 - al));
                    buf[(dy0 + y) * w + dx0 + x] = (o_r << 16) | (o_g << 8) | o_b;
                }
            }
        }
    }
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(dc, box->left, box->top, (DWORD)w, (DWORD)h, 0, 0, 0, (UINT)h, buf, &bi, DIB_RGB_COLORS);
}
