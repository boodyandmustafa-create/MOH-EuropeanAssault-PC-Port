/* HIT STYLE: the look of the damage direction mark (the red arcs the game draws round the crosshair when you are hit, rotated to the side
 * the hit came from). The game's own mark is a cell of the HUD sheet (hudart2.xml hit_indicator, 83x57 at radius 54, alpha 128, drawn by the
 * <hitindicator> element of hud2.xml). A chosen style does two things at the next start:
 *   - icon_swap.c puts the style's picture into that cell of the HUD sheet (texture mod hash eb0d3f9abd2b0110, pseudo path "@hudhit");
 *   - hud_hide.c's hud2.xml rewrite makes the element bigger, further out and fully opaque (RECOMP_HIT_SIZE / RECOMP_HIT_RADIUS, in HUD units).
 * Styles = the PNG files in mods\recomp\screenfx\hit\ (file name = style name; any size, transparent background, curved side up). "Original" = none.
 * The F1 row shows a thumbnail of the chosen one. */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

extern uint32_t *recomp_screenfx_load_picture(const char *path, int *w, int *h);
extern void texdec_texmod_refresh(void);                 /* nv2a_pb_exec.c: every texture is decoded again (the HUD sheet is composed anew) */

#define HS_MAX 15
static char s_hs_name[HS_MAX][64];
static int s_hs_n, s_hs_sel, s_hs_applied = -1, s_hs_scanned, s_hs_op = 100;
static CRITICAL_SECTION s_hs_cs;
static volatile LONG s_hs_lock_init;

static const char *hs_dir(void)
{
    static char d[MAX_PATH];
    const char *e = getenv("RECOMP_MODS_DIR");
    snprintf(d, sizeof d, "%s\\recomp\\screenfx\\hit", e && e[0] ? e : "mods");
    return d;
}

static int hs_cmp(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }

static void hs_lock(void)
{
    if (!s_hs_lock_init) {
        if (InterlockedCompareExchange(&s_hs_lock_init, 2, 0) == 0) {
            InitializeCriticalSection(&s_hs_cs);
            s_hs_lock_init = 1;
        }
        while (s_hs_lock_init != 1)
            Sleep(0);
    }
    EnterCriticalSection(&s_hs_cs);
}

static void hs_scan(void)                       /* the lock is held */
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    const char *want = getenv("RECOMP_HIT_STYLE");
    int i;
    if (s_hs_scanned)
        return;
    s_hs_scanned = 1;
    snprintf(pat, sizeof pat, "%s\\*.png", hs_dir());
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            size_t n = strlen(fd.cFileName);
            if (s_hs_n < HS_MAX && n > 4 && n - 4 < sizeof s_hs_name[0]) {
                memcpy(s_hs_name[s_hs_n], fd.cFileName, n - 4);
                s_hs_name[s_hs_n][n - 4] = 0;
                s_hs_n++;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(s_hs_name, (size_t)s_hs_n, sizeof s_hs_name[0], hs_cmp);
    s_hs_sel = 0;
    if (want && *want)
        for (i = 0; i < s_hs_n; i++)
            if (!_stricmp(s_hs_name[i], want))
                s_hs_sel = i + 1;
    s_hs_applied = s_hs_sel;
    if (getenv("RECOMP_HIT_OPACITY") && atoi(getenv("RECOMP_HIT_OPACITY")) >= 10)
        s_hs_op = atoi(getenv("RECOMP_HIT_OPACITY")) > 100 ? 100 : atoi(getenv("RECOMP_HIT_OPACITY"));
    fprintf(stderr, "[HITSTYLE] %d style pictures in %s, chosen: %s\n", s_hs_n, hs_dir(), s_hs_sel ? s_hs_name[s_hs_sel - 1] : "Original");
}

int game_hitstyle_count(void)
{
    int n;
    hs_lock();
    hs_scan();
    n = 1 + s_hs_n;
    LeaveCriticalSection(&s_hs_cs);
    return n;
}

int game_hitstyle_get(void)
{
    int v;
    hs_lock();
    hs_scan();
    v = s_hs_sel;
    LeaveCriticalSection(&s_hs_cs);
    return v;
}

void game_hitstyle_set(int i)
{
    hs_lock();
    hs_scan();
    i = i < 0 ? 0 : i > s_hs_n ? s_hs_n : i;
    if (i != s_hs_sel) {
        s_hs_sel = i;
        LeaveCriticalSection(&s_hs_cs);
        texdec_texmod_refresh();                      /* live: the HUD sheet is composed again with the new picture */
        return;
    }
    LeaveCriticalSection(&s_hs_cs);
}

const char *game_hitstyle_name(int i)
{
    static char r[64];
    hs_lock();
    hs_scan();
    snprintf(r, sizeof r, "%s", i >= 1 && i <= s_hs_n ? s_hs_name[i - 1] : "Original");
    LeaveCriticalSection(&s_hs_cs);
    return r;
}

/* The chosen style's picture path ("" = Original, NULL = no style pictures at all: nothing is composed). Read by the texture loader, live. */
const char *game_hitstyle_path(void)
{
    static char path[MAX_PATH];
    const char *r = NULL;
    hs_lock();
    hs_scan();
    if (s_hs_n > 0) {
        if (s_hs_sel >= 1 && s_hs_sel <= s_hs_n)
            snprintf(path, sizeof path, "%s\\%s.png", hs_dir(), s_hs_name[s_hs_sel - 1]);
        else
            path[0] = 0;
        r = path;
    }
    LeaveCriticalSection(&s_hs_cs);
    return r;
}

/* the hud2.xml rewrite wants the element changed whenever style pictures exist (the style can then be switched live) */
int game_hitstyle_available(void)
{
    int v;
    hs_lock();
    hs_scan();
    v = s_hs_n > 0;
    LeaveCriticalSection(&s_hs_cs);
    return v;
}

int game_hitstyle_opacity_get(void) { hs_lock(); hs_scan(); { int v = s_hs_op; LeaveCriticalSection(&s_hs_cs); return v; } }

void game_hitstyle_opacity_set(int pct)
{
    pct = pct < 10 ? 10 : pct > 100 ? 100 : pct;
    hs_lock();
    hs_scan();
    if (pct == s_hs_op) {
        LeaveCriticalSection(&s_hs_cs);
        return;
    }
    s_hs_op = pct;
    LeaveCriticalSection(&s_hs_cs);
    texdec_texmod_refresh();
}

int game_hitstyle_pending(void) { return 0; }

void game_hitstyle_ini_write(FILE *f)
{
    fprintf(f, "hit_style=%s\nhit_opacity=%d\n", game_hitstyle_name(game_hitstyle_get()), game_hitstyle_opacity_get());
}

/* HUD units for the rewritten hud2.xml element */
void game_hitstyle_geometry(int *w, int *h, int *radius)
{
    const char *a = getenv("RECOMP_HIT_SIZE"), *b = getenv("RECOMP_HIT_RADIUS");
    int sz = a && atoi(a) > 10 ? atoi(a) : 80;
    *w = sz;
    *h = sz * 57 / 83;
    *radius = b && atoi(b) > 0 ? atoi(b) : 98;
}

/* The thumbnail beside the F1 row: the style's picture over the row's colour, box = where it goes (sel = the row is selected). */
void game_hitstyle_draw(HDC dc, const RECT *box, int sel)
{
    static uint32_t *pic;
    static int pw, ph, pic_sel = -1;
    static uint32_t *buf;
    static int bw, bh;
    int st = game_hitstyle_get(), w = box->right - box->left, h = box->bottom - box->top, x, y;
    BITMAPINFO bi;
    uint32_t bg = sel ? 0x00461614u : 0x00201E1Cu;
    if (w < 8 || h < 8)
        return;
    if (pic_sel != st) {
        free(pic);
        pic = NULL;
        pic_sel = st;
        if (st >= 1) {
            char p[MAX_PATH];
            snprintf(p, sizeof p, "%s\\%s.png", hs_dir(), game_hitstyle_name(st));
            pic = recomp_screenfx_load_picture(p, &pw, &ph);
        }
    }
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
        int dw = w - 4, dh = dw * ph / pw;
        int dx0, dy0;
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
