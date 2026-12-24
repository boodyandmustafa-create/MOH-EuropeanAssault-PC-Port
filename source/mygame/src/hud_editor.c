/*
 * hud_editor.c -- the page "HUD editor" of the Recomp Settings window (F1 > Customize HUD > Open).
 *
 * A still picture of the screen (not the game): the HUD pictures themselves, cut out of the game's HUD sheets
 * (mods\recomp\hud\hud_sheet.png and hud_rally.png), drawn where the game draws them, with a side list of the elements.
 * The player grabs an element in the list and drops it on the screen, drags the pictures already there, sizes the chosen
 * one with the wheel (or + / - or the corner handle), nudges it with the arrow keys, and right-clicks it to put it back.
 * Also per element: opacity, hide; three layout slots (save / load); a snap grid with guide lines.
 * The result goes through hudlay_set() (hud_layout.c), so the game uses it as soon as the window closes.
 *
 * Measured against the game's own screenshots (2560 x 1440): a layout unit is screen width / 640 across, screen height / 480
 * down, and the game draws every picture 8.47 % taller than its layout height (HF below). Elements nest like the game's
 * (hudlay_affine): the stance figure belongs to the revive icon, which belongs to the compass; the ammo, grenade, adrenaline and
 * overheat pictures belong to the ammo panel group. A few elements are our own overlays (stamina capsule, fire mode badge,
 * grenade countdown) or have no picture sheet cell (the damage ring): those are drawn with plain shapes.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#pragma comment(lib, "msimg32.lib")

extern uint32_t *recomp_screenfx_load_picture(const char *path, int *w, int *h);

int  hudlay_count(void);
void hudlay_get(int i, int *dx, int *dy, int *pct);
void hudlay_set(int i, int dx, int dy, int pct);
void hudlay_get2(int i, int *alpha, int *hide);
void hudlay_set2(int i, int alpha, int hide);
void hudlay_reset_all(void);
void hudlay_default(int i, float *x, float *y, float *w, float *h);
void hudlay_affine(int i, float *S, float *Ox, float *Oy);
int  hudlay_preset_exists(int n);
int  hudlay_preset_save(int n);
int  hudlay_preset_load(int n);

#define HF 1.0847f                           /* the game draws a picture this much taller than its layout height */
#define ED_N 16
#define GRID 10.0f                           /* snap step, layout units */

/* ---- what each element looks like ---------------------------------------------------------------------------------- */

typedef struct { int sh; float c0, r0, c1, r1; float x, y, w, h; float fill; } Part;   /* a cell of a sheet, drawn at x,y,w,h (layout units, relative to the element) */
typedef struct { float x, y, hgt; int right; const char *s; } Txt;                      /* a number: centre (or right end) and height in layout units */
/* kind: 0 pictures from the sheets (np = 0: a group, its box is its children's), 1 damage ring, 2 stamina capsule, 3 fire mode badge, 4 grenade countdown */
typedef struct { const char *name; int hl, parent, np, nt, kind; Part p[2]; Txt t[1]; float ux, uy, uw, uh; } Ed;

/* cells are in the sheet's own 256-pixel space (hudart2.xml), ends inclusive; sheet 0 = shared (256 x 256), 1 = rally (256 x 128) */
static Ed s_ed[ED_N] = {
    /* 0 */ { "Compass and health",   0, -1, 1, 1, 0, { { 0, 0, 0, 127, 127, 0, 0, 128, 128, 1 } }, { { 72.3f, 124.3f, 17, 0, "1" } } },
    /* 1 */ { "Stance figure",        1,  2, 1, 0, 0, { { 0, 31, 135, 58, 196, 0, 0, 28, 61, 1 } } },
    /* 2 */ { "Revive",               3,  0, 1, 1, 0, { { 0, 0, 197, 40, 227, 0, 0, 40, 30, 1 } }, { { 29, 20.3f, 17, 0, "1" } } },
    /* 3 */ { "All ammo panels",      4, -1, 0, 0, 0 },
    /* 4 */ { "Ammo",                 5,  3, 1, 1, 0, { { 0, 100, 197, 191, 227, 0, 0, 91, 30, 1 } }, { { 81.5f, 20.3f, 17, 1, "70/71" } } },
    /* 5 */ { "Grenades",             6,  3, 1, 1, 0, { { 0, 41, 197, 90, 227, 0, 0, 59, 30, 1 } }, { { 45.5f, 20.3f, 17, 0, "4" } } },
    /* 6 */ { "Adrenaline bar",       7,  3, 2, 0, 0, { { 1, 149, 103, 246, 117, 44, 3, 97, 14, 0.55f }, { 1, 0, 101, 149, 122, -4, 0, 149, 21, 1 } } },
    /* 7 */ { "Overheat meter",       8,  3, 1, 0, 0, { { 0, 100, 226, 191, 255, 0, 0, 90, 29, 1 } } },
    /* 8 */ { "Stopwatch",            9, -1, 1, 0, 0, { { 0, 170, 135, 235, 196, 0, 0, 64, 64, 1 } } },
    /* 9 */ { "Damage direction ring", 10, -1, 0, 0, 1 },
    /* 10 */ { "Stamina bar (capsule)", 11, 1, 0, 0, 2 },
    /* 11 */ { "Fire mode badge",     12, -1, 0, 0, 3 },
    /* 12 */ { "Grenade countdown",   13, -1, 0, 0, 4 },
    /* 13 */ { "Weight indicator",    14, -1, 0, 0, 5 },
    /* 14 */ { "Mounted gun rounds",  15,  7, 0, 0, 6 },
    /* 15 */ { "Air strike timer",    16, -1, 0, 0, 7 },
};

/* ---- the sheets ----------------------------------------------------------------------------------------------------- */

typedef struct { uint32_t *px; int w, h; float nw, nh; } Sheet;   /* premultiplied 0xAARRGGBB; nw, nh = the size the game's cell numbers refer to */
static Sheet s_sh[2];
static int s_loaded;                                              /* 0 not tried, 1 shared sheet loaded, 2 failed */

static const char *mods_dir(void)
{
    static char d[MAX_PATH];
    const char *e = getenv("RECOMP_MODS_DIR");
    snprintf(d, sizeof d, "%s\\recomp\\hud", e && e[0] ? e : "mods");
    return d;
}

/* the green blocks of the health ring, painted into the sheet's compass cell (the game draws them live) */
static void ring_paint(uint32_t *px, int w, int h)
{
    float c = 0.25f * (float)w, r1 = 0.158f * (float)w, r2 = 0.1895f * (float)w, pi = 3.14159265f, gap = 0.5f;
    int x, y, x0 = (int)(c - r2 - 2), x1 = (int)(c + r2 + 2);
    (void)h;
    for (y = x0; y <= x1; y++)
        for (x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - c, dy = (float)y + 0.5f - c, r = sqrtf(dx * dx + dy * dy), th, seg, f, v;
            uint32_t g;
            if (r < r1 || r > r2)
                continue;
            th = atan2f(dx, -dy);
            if (fabsf(th) > pi - gap)
                continue;
            seg = (th + (pi - gap)) / (2.0f * pi - 2.0f * gap) * 28.0f;
            f = seg - floorf(seg);
            if (f > 0.80f)
                continue;
            v = 0.72f + 0.28f * sinf(pi * (r - r1) / (r2 - r1));
            g = (uint32_t)(185.0f * v);
            px[y * w + x] = 0xFF000000u | ((uint32_t)(30.0f * v) << 16) | (g << 8) | (uint32_t)(45.0f * v);
        }
}

static int sheet_load(int k, const char *name, float nw, float nh, int ring)
{
    char p[MAX_PATH];
    int w = 0, h = 0, i;
    uint32_t *px;
    snprintf(p, sizeof p, "%s\\%s", mods_dir(), name);
    px = recomp_screenfx_load_picture(p, &w, &h);
    if (!px)
        return 0;
    if (ring)
        ring_paint(px, w, h);
    for (i = 0; i < w * h; i++) {                           /* straight -> premultiplied */
        uint32_t v = px[i], a = v >> 24, r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
        px[i] = (a << 24) | ((r * a / 255) << 16) | ((g * a / 255) << 8) | (b * a / 255);
    }
    s_sh[k].px = px; s_sh[k].w = w; s_sh[k].h = h; s_sh[k].nw = nw; s_sh[k].nh = nh;
    return 1;
}

static void sheets_init(void)
{
    if (s_loaded)
        return;
    s_loaded = sheet_load(0, "hud_sheet.png", 256, 256, 1) ? 1 : 2;
    sheet_load(1, "hud_rally.png", 256, 128, 0);
}

static void texel(const Sheet *s, int x, int y, float *o)
{
    uint32_t v;
    if (x < 0) x = 0; else if (x >= s->w) x = s->w - 1;
    if (y < 0) y = 0; else if (y >= s->h) y = s->h - 1;
    v = s->px[y * s->w + x];
    o[0] = (float)(v >> 24); o[1] = (float)((v >> 16) & 255); o[2] = (float)((v >> 8) & 255); o[3] = (float)(v & 255);
}

static void bilin(const Sheet *s, float u, float v, float *o)
{
    float a[4], b[4], c[4], d[4], fx, fy;
    int x0, y0, k;
    u -= 0.5f; v -= 0.5f;
    x0 = (int)floorf(u); y0 = (int)floorf(v);
    fx = u - (float)x0; fy = v - (float)y0;
    texel(s, x0, y0, a); texel(s, x0 + 1, y0, b); texel(s, x0, y0 + 1, c); texel(s, x0 + 1, y0 + 1, d);
    for (k = 0; k < 4; k++)
        o[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c[k] * (1 - fx) + d[k] * fx) * fy;
}

static uint32_t clamp8(float v) { return v <= 0 ? 0u : v >= 255 ? 255u : (uint32_t)(v + 0.5f); }

/* the cell u0..u1 x v0..v1 (sheet pixels) shrunk or stretched to dw x dh, premultiplied */
static void resample(const Sheet *s, float u0, float v0, float u1, float v1, int dw, int dh, uint32_t *dst)
{
    float du = (u1 - u0) / (float)dw, dv = (v1 - v0) / (float)dh;
    int nx = du > 1.0f ? (int)ceilf(du) : 1, ny = dv > 1.0f ? (int)ceilf(dv) : 1, x, y, i, j;
    if (nx > 4) nx = 4;
    if (ny > 4) ny = 4;
    for (y = 0; y < dh; y++)
        for (x = 0; x < dw; x++) {
            float acc[4] = { 0, 0, 0, 0 }, o[4], inv = 1.0f / (float)(nx * ny);
            for (j = 0; j < ny; j++)
                for (i = 0; i < nx; i++) {
                    bilin(s, u0 + ((float)x + ((float)i + 0.5f) / (float)nx) * du, v0 + ((float)y + ((float)j + 0.5f) / (float)ny) * dv, o);
                    acc[0] += o[0]; acc[1] += o[1]; acc[2] += o[2]; acc[3] += o[3];
                }
            dst[y * dw + x] = (clamp8(acc[0] * inv) << 24) | (clamp8(acc[1] * inv) << 16) | (clamp8(acc[2] * inv) << 8) | clamp8(acc[3] * inv);
        }
}

/* ---- a small cache of the cut-out pictures at the sizes in use ------------------------------------------------------ */

typedef struct { int key, dw, dh; HBITMAP hb; } SC;
static SC s_sc[96];
static int s_scn;

static HBITMAP cut(int key, const Part *p, int dw, int dh)
{
    int i;
    const Sheet *s = &s_sh[p->sh];
    SC *e;
    BITMAPINFO bi;
    void *bits = NULL;
    float sx, sy;
    for (i = 0; i < (int)(sizeof s_sc / sizeof s_sc[0]); i++)
        if (s_sc[i].hb && s_sc[i].key == key && s_sc[i].dw == dw && s_sc[i].dh == dh)
            return s_sc[i].hb;
    e = &s_sc[s_scn++ % (int)(sizeof s_sc / sizeof s_sc[0])];
    if (e->hb)
        DeleteObject(e->hb);
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = dw;
    bi.bmiHeader.biHeight = -dh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    e->hb = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    e->key = key; e->dw = dw; e->dh = dh;
    if (!e->hb || !bits)
        return NULL;
    sx = (float)s->w / s->nw; sy = (float)s->h / s->nh;
    resample(s, p->c0 * sx, p->r0 * sy, (p->c1 + 1) * sx, (p->r1 + 1) * sy, dw, dh, (uint32_t *)bits);
    return e->hb;
}

/* part pi of element ei, onto dc at the pixel rectangle l,t,w,h; alpha 0..255 */
static void blit(HDC dc, HDC md, int ei, int pi, float l, float t, float w, float h, int alpha)
{
    const Part *p = &s_ed[ei].p[pi];
    int x0, y0, x1, y1, dw, dh;
    HBITMAP hb;
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (!s_sh[p->sh].px)
        return;
    if (p->fill < 1.0f)                                      /* a bar filled to a fraction: the cell is cut, not squeezed */
        w *= p->fill;
    x0 = (int)floorf(l + 0.5f); y0 = (int)floorf(t + 0.5f);
    x1 = (int)floorf(l + w + 0.5f); y1 = (int)floorf(t + h + 0.5f);
    dw = x1 - x0; dh = y1 - y0;
    if (dw < 1 || dh < 1 || dw > 4000 || dh > 4000)
        return;
    {
        Part q = *p;
        if (p->fill < 1.0f)
            q.c1 = q.c0 + (p->c1 + 1 - p->c0) * p->fill - 1;
        hb = cut(ei * 4 + pi + (p->fill < 1.0f ? 1000 : 0) + (int)(p->fill * 100) * 10000, &q, dw, dh);
    }
    if (!hb)
        return;
    bf.SourceConstantAlpha = (BYTE)alpha;
    SelectObject(md, hb);
    AlphaBlend(dc, x0, y0, dw, dh, md, 0, 0, dw, dh, bf);
}

/* ---- colours and text ---------------------------------------------------------------------------------------------- */

static int s_na = 255;                                       /* opacity of the element being drawn, 0..255 */

/* a colour at the current opacity over the dark scene (GDI shapes cannot blend, so they are mixed by hand) */
static COLORREF mixc(COLORREF c)
{
    int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
    r = 30 + (r - 30) * s_na / 255; g = 32 + (g - 32) * s_na / 255; b = 30 + (b - 30) * s_na / 255;
    return RGB(r, g, b);
}

static HFONT s_hf;
static int s_hfpx;

/* a string centred at cx, or ending at cx (right), its height h pixels */
static void put_text(HDC dc, const char *str, float cx, float cy, float px, int right, COLORREF col)
{
    RECT r;
    int h = (int)(px + 0.5f);
    if (h < 8)
        return;
    if (!s_hf || s_hfpx != h) {
        if (s_hf)
            DeleteObject(s_hf);
        s_hf = CreateFontA(-h, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Arial");
        s_hfpx = h;
    }
    SelectObject(dc, s_hf);
    SetBkMode(dc, TRANSPARENT);
    r.top = (int)cy - h; r.bottom = (int)cy + h;
    if (right) { r.right = (int)cx; r.left = r.right - 8 * h; }
    else       { r.left = (int)cx - 4 * h; r.right = (int)cx + 4 * h; }
    {
        UINT f = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | (right ? DT_RIGHT : DT_CENTER);
        RECT s = r;
        OffsetRect(&s, h / 14 + 1, h / 14 + 1);
        SetTextColor(dc, mixc(RGB(0, 0, 0)));
        DrawTextA(dc, str, -1, &s, f);
        SetTextColor(dc, mixc(col));
        DrawTextA(dc, str, -1, &r, f);
    }
}

static void number(HDC dc, const Txt *t, float cx, float cy, float px)
{
    put_text(dc, t->s, cx, cy, px, t->right, RGB(232, 230, 222));
}

/* ---- geometry --------------------------------------------------------------------------------------------------------- */

static int s_sel, s_hover = -1;
static int s_drag;                           /* 0 none, 1 an element taken from the list, 2 a picture on the screen, 3 the size handle */
static float s_gx, s_gy;                     /* where in the picture it was taken (pixels from its centre) */
static float s_d0, s_pct0;                   /* size handle: distance and size when it was taken */
static int s_mx, s_my;
static int s_snap = 1;                       /* snap to the grid and the guide lines */
static float s_guide_x = -1e9f, s_guide_y = -1e9f;   /* guide lines to show (pixels), while a snap holds */
static int s_pex[3] = { -1, -1, -1 };        /* layout slots: file there? (-1 = not looked yet) */
static int s_W, s_H, s_lineh;
static RECT s_cv, s_band, s_panel, s_hint, s_rowsr, s_row[ED_N], s_btn1, s_btn2, s_info;
static RECT s_bhide, s_bopm, s_bopp, s_bopl, s_bsnap, s_ps[3], s_pl[3], s_psl, s_pll;
static float s_kx, s_ky;                     /* pixels per layout unit, across and down */

/* the union rectangle of each element's pictures (layout units, relative to the element's default place), once */
static void union_init(void)
{
    static int done;
    int e, i;
    if (done)
        return;
    done = 1;
    for (e = 0; e < ED_N; e++) {
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, dx, dy, dw, dh;
        hudlay_default(s_ed[e].hl, &dx, &dy, &dw, &dh);
        if (s_ed[e].kind == 1) {                              /* the damage ring: eight arrows round the screen centre */
            s_ed[e].ux = 196.0f - dx; s_ed[e].uy = 127.0f - dy; s_ed[e].uw = 248.0f; s_ed[e].uh = 222.0f / HF;
            continue;
        }
        if (s_ed[e].kind) {                                   /* our own overlays: the plate as the game draws it (no HF) */
            s_ed[e].ux = 0; s_ed[e].uy = 0; s_ed[e].uw = dw; s_ed[e].uh = dh / HF;
            continue;
        }
        for (i = 0; i < s_ed[e].np; i++) {
            const Part *p = &s_ed[e].p[i];
            if (p->x < x0) x0 = p->x;
            if (p->y < y0) y0 = p->y;
            if (p->x + p->w > x1) x1 = p->x + p->w;
            if (p->y + p->h > y1) y1 = p->y + p->h;
        }
        if (s_ed[e].np) {
            s_ed[e].ux = x0; s_ed[e].uy = y0; s_ed[e].uw = x1 - x0; s_ed[e].uh = y1 - y0;
        }
    }
}

static void layout(HDC dc, int W, int H)
{
    TEXTMETRICA tm;
    union_init();
    int pad = H / 60 < 8 ? 8 : H / 60, tbh = H / 15, lw = W / 4, ct, cb, infoH, btnH, rh2, ax, aw, ay, ah, cw, ch, y;
    GetTextMetricsA(dc, &tm);
    s_lineh = tm.tmHeight + 2;
    s_W = W; s_H = H;
    s_band.left = pad; s_band.right = W - pad; s_band.top = pad; s_band.bottom = pad + tbh;
    ct = pad * 2 + tbh;
    s_hint.left = pad; s_hint.right = W - pad; s_hint.bottom = H - pad; s_hint.top = H - pad - s_lineh * 3 / 2;
    cb = s_hint.top - pad;
    s_panel.left = pad; s_panel.right = pad + lw; s_panel.top = ct; s_panel.bottom = cb;
    btnH = s_lineh * 3 / 2 + 2; rh2 = s_lineh * 3 / 2 + 2; infoH = s_lineh * 3;
    y = s_panel.bottom - pad / 2;
    s_btn1.left = s_panel.left + pad / 2; s_btn1.right = (s_panel.left + s_panel.right) / 2 - 2;
    s_btn2.left = s_btn1.right + 4; s_btn2.right = s_panel.right - pad / 2;
    s_btn1.bottom = s_btn2.bottom = y;
    s_btn1.top = s_btn2.top = y - btnH;
    y = s_btn1.top - 4;
    {   /* the two layout rows: a label, three slot buttons */
        int x0 = s_panel.left + pad / 2, x1 = s_panel.right - pad / 2, lw2 = (x1 - x0) * 34 / 100, i, bw = (x1 - x0 - lw2) / 3;
        s_pll.left = x0; s_pll.right = x0 + lw2; s_pll.bottom = y; s_pll.top = y - rh2;
        for (i = 0; i < 3; i++) {
            s_pl[i].left = x0 + lw2 + i * bw + 2; s_pl[i].right = x0 + lw2 + (i + 1) * bw - 2; s_pl[i].top = s_pll.top; s_pl[i].bottom = s_pll.bottom;
        }
        y = s_pll.top - 4;
        s_psl.left = x0; s_psl.right = x0 + lw2; s_psl.bottom = y; s_psl.top = y - rh2;
        for (i = 0; i < 3; i++) {
            s_ps[i].left = s_pl[i].left; s_ps[i].right = s_pl[i].right; s_ps[i].top = s_psl.top; s_ps[i].bottom = s_psl.bottom;
        }
        y = s_psl.top - 4;
    }
    {   /* hide | opacity - 100% + | snap */
        int x0 = s_panel.left + pad / 2, x1 = s_panel.right - pad / 2, w = x1 - x0, mb = rh2;
        s_bhide.left = x0; s_bhide.right = x0 + w * 22 / 100; s_bhide.bottom = y; s_bhide.top = y - rh2;
        s_bsnap.right = x1; s_bsnap.left = x1 - w * 24 / 100; s_bsnap.bottom = y; s_bsnap.top = y - rh2;
        s_bopm.left = s_bhide.right + 6; s_bopm.right = s_bopm.left + mb; s_bopm.bottom = y; s_bopm.top = y - rh2;
        s_bopp.right = s_bsnap.left - 6; s_bopp.left = s_bopp.right - mb; s_bopp.bottom = y; s_bopp.top = y - rh2;
        s_bopl.left = s_bopm.right; s_bopl.right = s_bopp.left; s_bopl.bottom = y; s_bopl.top = y - rh2;
        y = s_bhide.top - 4;
    }
    s_info.left = s_panel.left + pad; s_info.right = s_panel.right - pad; s_info.bottom = y; s_info.top = y - infoH;
    s_rowsr.left = s_panel.left + pad / 2; s_rowsr.right = s_panel.right - pad / 2; s_rowsr.top = s_panel.top + pad / 2; s_rowsr.bottom = s_info.top - pad / 2;
    {
        int rh = (s_rowsr.bottom - s_rowsr.top) / ED_N, i;
        if (rh > H / 11) rh = H / 11;
        if (rh < 6) rh = 6;
        for (i = 0; i < ED_N; i++) {
            s_row[i].left = s_rowsr.left; s_row[i].right = s_rowsr.right;
            s_row[i].top = s_rowsr.top + i * rh; s_row[i].bottom = s_row[i].top + rh - 2;
        }
    }
    ax = s_panel.right + pad; aw = W - pad - ax; ay = ct; ah = cb - ct;
    cw = aw; ch = aw * 9 / 16;
    if (ch > ah) { ch = ah; cw = ah * 16 / 9; }
    s_cv.left = ax + (aw - cw) / 2; s_cv.top = ay + (ah - ch) / 2; s_cv.right = s_cv.left + cw; s_cv.bottom = s_cv.top + ch;
    s_kx = (float)cw / 640.0f; s_ky = (float)ch / 480.0f;
}

/* where the window's red band ends (client pixels): the window can be moved by it */
int hued_band_bottom(void) { return s_band.bottom; }

/* element e with its own change (S, Ox, Oy: layout = S * default + O), as the game composes it with its parents */
static void eff(int e, float *S, float *Ox, float *Oy)
{
    hudlay_affine(s_ed[e].hl, S, Ox, Oy);
}

/* the chain opacity (0..255) and whether any element up the chain is hidden */
static int eff_alpha(int e, int *hidden)
{
    int a = 100, al, hd;
    *hidden = 0;
    for (; e >= 0; e = s_ed[e].parent) {
        hudlay_get2(s_ed[e].hl, &al, &hd);
        a = a * al / 100;
        if (hd)
            *hidden = 1;
    }
    return a * 255 / 100;
}

/* the pixel rectangle that holds element e's pictures (a group: its children's) */
static void box(int e, float *l, float *t, float *w, float *h)
{
    float S, Ox, Oy, x, y, dw, dh;
    if (s_ed[e].np == 0 && s_ed[e].kind == 0) {
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        int c, any = 0;
        for (c = 0; c < ED_N; c++)
            if (s_ed[c].parent == e) {
                float cl, ct, cw, ch;
                box(c, &cl, &ct, &cw, &ch);
                if (cl < x0) x0 = cl;
                if (ct < y0) y0 = ct;
                if (cl + cw > x1) x1 = cl + cw;
                if (ct + ch > y1) y1 = ct + ch;
                any = 1;
            }
        if (any) {
            *l = x0; *t = y0; *w = x1 - x0; *h = y1 - y0;
            return;
        }
    }
    eff(e, &S, &Ox, &Oy);
    hudlay_default(s_ed[e].hl, &x, &y, &dw, &dh);
    *l = (float)s_cv.left + (S * (x + s_ed[e].ux) + Ox) * s_kx;
    *t = (float)s_cv.top + (S * (y + s_ed[e].uy) + Oy) * s_ky;
    *w = S * s_ed[e].uw * s_kx;
    *h = S * s_ed[e].uh * s_ky * HF;
}

static int inside(int e, int px, int py)
{
    float l, t, w, h;
    box(e, &l, &t, &w, &h);
    return (float)px >= l && (float)px <= l + w && (float)py >= t && (float)py <= t + h;
}

static int hit(int px, int py)
{
    int i, best = -1;
    float ba = 1e30f;
    if (!PtInRect(&s_cv, (POINT){ px, py }))
        return -1;
    if (inside(s_sel, px, py) && !(s_ed[s_sel].np == 0 && s_ed[s_sel].kind == 0))
        return s_sel;                                    /* the chosen one wins where pictures overlap (a group has no picture of its own) */
    for (i = 0; i < ED_N; i++) {
        if (s_ed[i].np == 0 && s_ed[i].kind == 0)
            continue;                                    /* a group is chosen from the list or with Ctrl+click on a picture of it */
        if (inside(i, px, py)) {
            float l, t, w, h;
            box(i, &l, &t, &w, &h);
            if (w * h < ba) { ba = w * h; best = i; }
        }
    }
    return best;
}

/* the nearest snap line within a few pixels for the three marks lo, mid, hi (layout units): the shift to apply, and the line */
static int snap_axis(float lo, float mid, float hi, float k, float *shift, float *line)
{
    float v[3], best = 1e9f;
    int i, got = 0;
    v[0] = lo; v[1] = mid; v[2] = hi;
    for (i = 0; i < 3; i++) {
        float d = floorf(v[i] / GRID + 0.5f) * GRID - v[i];
        if (fabsf(d) * k <= 5.0f && fabsf(d) < best) {
            best = fabsf(d);
            *shift = d;
            *line = v[i] + d;
            got = 1;
        }
    }
    return got;
}

/* put the centre of element e at the screen point sx, sy (snapping to the grid and the screen's middle / edges) */
static void place(int e, float sx, float sy)
{
    float bl, bt, bw, bh, mx, my, sh, ln;
    int dx, dy, pct;
    if (sx < (float)s_cv.left) sx = (float)s_cv.left; else if (sx > (float)s_cv.right) sx = (float)s_cv.right;
    if (sy < (float)s_cv.top) sy = (float)s_cv.top; else if (sy > (float)s_cv.bottom) sy = (float)s_cv.bottom;
    hudlay_get(s_ed[e].hl, &dx, &dy, &pct);
    box(e, &bl, &bt, &bw, &bh);
    mx = (sx - (bl + bw * 0.5f)) / s_kx;                 /* how far the picture's middle has to travel, in layout units */
    my = (sy - (bt + bh * 0.5f)) / s_ky;
    s_guide_x = s_guide_y = -1e9f;
    if (s_snap && !(GetKeyState(VK_MENU) & 0x8000)) {
        float lo = (bl - (float)s_cv.left) / s_kx + mx, hi = (bl + bw - (float)s_cv.left) / s_kx + mx;
        float to = (bt - (float)s_cv.top) / s_ky + my, bo = (bt + bh - (float)s_cv.top) / s_ky + my;
        if (snap_axis(lo, (lo + hi) * 0.5f, hi, s_kx, &sh, &ln)) { mx += sh; s_guide_x = (float)s_cv.left + ln * s_kx; }
        if (snap_axis(to, (to + bo) * 0.5f, bo, s_ky, &sh, &ln)) { my += sh; s_guide_y = (float)s_cv.top + ln * s_ky; }
    }
    hudlay_set(s_ed[e].hl, dx + (int)floorf(mx + 0.5f), dy + (int)floorf(my + 0.5f), pct);
}

/* ---- painting --------------------------------------------------------------------------------------------------------- */

static void fillrc(HDC dc, const RECT *r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, r, b);
    DeleteObject(b);
}

static void frame(HDC dc, const RECT *r, COLORREF c, int th)
{
    RECT q = *r;
    HBRUSH b = CreateSolidBrush(c);
    while (th-- > 0) {
        FrameRect(dc, &q, b);
        InflateRect(&q, -1, -1);
    }
    DeleteObject(b);
}

static void text(HDC dc, const char *t, RECT *r, UINT fmt, COLORREF c)
{
    SetTextColor(dc, c);
    DrawTextA(dc, t, -1, r, fmt | DT_NOPREFIX);
}

static void line(HDC dc, int x0, int y0, int x1, int y1, COLORREF c, int style)
{
    HPEN pen = CreatePen(style, 1, c), op = (HPEN)SelectObject(dc, pen);
    MoveToEx(dc, x0, y0, NULL);
    LineTo(dc, x1, y1);
    SelectObject(dc, op);
    DeleteObject(pen);
}

/* the shapes of the elements that have no picture in the sheets, inside the pixel rectangle l,t,w,h (the element's box) */
static void draw_custom(HDC dc, int kind, float l, float t, float w, float h)
{
    HBRUSH nb = (HBRUSH)GetStockObject(NULL_BRUSH);
    if (kind == 1) {                                           /* the damage ring: eight arrows round the middle */
        float cx = l + w * 0.5f, cy = t + h * 0.5f, rx = w * 82.5f / 248.0f, ry = h * 82.5f / 222.0f, u = w / 248.0f, pi = 3.14159265f;
        int k;
        HBRUSH fb = CreateSolidBrush(mixc(RGB(200, 52, 44))), ob;
        HPEN pen = CreatePen(PS_SOLID, 1, mixc(RGB(255, 150, 130))), op = (HPEN)SelectObject(dc, pen);
        ob = (HBRUSH)SelectObject(dc, fb);
        for (k = 0; k < 8; k++) {
            float a = (float)k * pi / 4.0f, sx = sinf(a), sy = -cosf(a), px = cx + rx * sx, py = cy + ry * sy;
            POINT p[3];
            p[0].x = (long)(px + sx * 13.0f * u);        p[0].y = (long)(py + sy * 13.0f * u);                              /* the tip, outward */
            p[1].x = (long)(px - sx * 8.0f * u - sy * 14.0f * u); p[1].y = (long)(py - sy * 8.0f * u + sx * 14.0f * u);
            p[2].x = (long)(px - sx * 8.0f * u + sy * 14.0f * u); p[2].y = (long)(py - sy * 8.0f * u - sx * 14.0f * u);
            Polygon(dc, p, 3);
        }
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fb);
        DeleteObject(pen);
        return;
    }
    if (kind == 2) {                                           /* the stamina capsule: a dark track, filled gold from below */
        HBRUSH tb = CreateSolidBrush(mixc(RGB(36, 38, 36))), ob;
        HPEN pen = CreatePen(PS_SOLID, 1, mixc(RGB(190, 190, 180))), op = (HPEN)SelectObject(dc, pen);
        int rr = (int)w;
        ob = (HBRUSH)SelectObject(dc, tb);
        RoundRect(dc, (int)l, (int)t, (int)(l + w), (int)(t + h), rr, rr);
        SelectObject(dc, ob);
        DeleteObject(tb);
        {
            HBRUSH gb = CreateSolidBrush(mixc(RGB(236, 184, 58)));
            ob = (HBRUSH)SelectObject(dc, gb);
            SelectObject(dc, GetStockObject(NULL_PEN));
            RoundRect(dc, (int)l + 2, (int)(t + h * 0.35f), (int)(l + w) - 1, (int)(t + h) - 1, rr, rr);
            SelectObject(dc, ob);
            DeleteObject(gb);
        }
        SelectObject(dc, op);
        DeleteObject(pen);
        return;
    }
    if (kind == 3) {                                           /* the fire mode badge: dark plate, bullets, the word */
        RECT r = { (int)l, (int)t, (int)(l + w), (int)(t + h) };
        int k;
        float bw = w * 0.028f, gap = w * 0.044f, x = l + w * 0.07f;
        fillrc(dc, &r, mixc(RGB(20, 20, 20)));
        frame(dc, &r, mixc(RGB(70, 70, 66)), 1);
        for (k = 0; k < 5; k++, x += bw + gap) {
            RECT b = { (int)x, (int)(t + h * 0.2f), (int)(x + bw), (int)(t + h * 0.86f) };
            fillrc(dc, &b, mixc(RGB(226, 208, 150)));
        }
        put_text(dc, "AUTO", l + w * 0.73f, t + h * 0.5f, h * 0.5f, 0, RGB(92, 214, 92));
        (void)nb;
        return;
    }
    if (kind == 4) {                                           /* the grenade countdown: a dark disc and the seconds */
        HBRUSH fb = CreateSolidBrush(mixc(RGB(24, 24, 22))), ob;
        HPEN pen = CreatePen(PS_SOLID, 2, mixc(RGB(220, 170, 60))), op = (HPEN)SelectObject(dc, pen);
        ob = (HBRUSH)SelectObject(dc, fb);
        Ellipse(dc, (int)l, (int)t, (int)(l + w), (int)(t + h));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fb);
        DeleteObject(pen);
        put_text(dc, "4.5", l + w * 0.5f, t + h * 0.5f, h * 0.36f, 0, RGB(250, 240, 220));
        return;
    }
    if (kind == 5) {                                           /* the weight indicator: a kettlebell and the kilograms */
        HBRUSH fb = CreateSolidBrush(mixc(RGB(236, 200, 60))), ob;
        HPEN pen = CreatePen(PS_SOLID, 1, mixc(RGB(20, 20, 20))), op = (HPEN)SelectObject(dc, pen);
        float bx = l + w * 0.17f, bd = h * 0.62f;
        ob = (HBRUSH)SelectObject(dc, fb);
        Ellipse(dc, (int)(bx - bd * 0.5f), (int)(t + h * 0.36f), (int)(bx + bd * 0.5f), (int)(t + h * 0.36f + bd));
        SelectObject(dc, nb);
        Ellipse(dc, (int)(bx - bd * 0.3f), (int)(t + h * 0.05f), (int)(bx + bd * 0.3f), (int)(t + h * 0.05f + bd * 0.6f));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fb);
        DeleteObject(pen);
        put_text(dc, "12 KG", l + w * 0.62f, t + h * 0.5f, h * 0.42f, 0, RGB(236, 200, 60));
        return;
    }
    if (kind == 6) {                                           /* the mounted gun's rounds left: a dark plate and the number */
        HBRUSH fb = CreateSolidBrush(mixc(RGB(20, 20, 20))), ob = (HBRUSH)SelectObject(dc, fb);
        HPEN pen = CreatePen(PS_SOLID, 1, mixc(RGB(90, 90, 84))), op = (HPEN)SelectObject(dc, pen);
        Rectangle(dc, (int)(l + w * 0.2f), (int)(t + h * 0.18f), (int)(l + w * 0.8f), (int)(t + h * 0.82f));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fb);
        DeleteObject(pen);
        put_text(dc, "64", l + w * 0.5f, t + h * 0.5f, h * 0.5f, 0, RGB(245, 245, 245));
    }
    if (kind == 7) {                                           /* the air strike countdown: a dark plate, the fighter and M:SS */
        HBRUSH fb = CreateSolidBrush(mixc(RGB(24, 24, 22))), ob = (HBRUSH)SelectObject(dc, fb);
        HPEN pen = CreatePen(PS_SOLID, 1, mixc(RGB(90, 90, 84))), op = (HPEN)SelectObject(dc, pen);
        HBRUSH amber = CreateSolidBrush(mixc(RGB(232, 196, 90)));
        RECT r;
        Rectangle(dc, (int)l, (int)t, (int)(l + w), (int)(t + h));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fb);
        DeleteObject(pen);
        r.left = (int)(l + w * 0.17f); r.right = (int)(l + w * 0.21f) + 1; r.top = (int)(t + h * 0.2f); r.bottom = (int)(t + h * 0.82f);
        FillRect(dc, &r, amber);
        r.left = (int)(l + w * 0.07f); r.right = (int)(l + w * 0.31f); r.top = (int)(t + h * 0.38f); r.bottom = (int)(t + h * 0.5f) + 1;
        FillRect(dc, &r, amber);
        r.left = (int)(l + w * 0.13f); r.right = (int)(l + w * 0.25f); r.top = (int)(t + h * 0.7f); r.bottom = (int)(t + h * 0.77f) + 1;
        FillRect(dc, &r, amber);
        DeleteObject(amber);
        put_text(dc, "1:30", l + w * 0.65f, t + h * 0.5f, h * 0.55f, 0, RGB(245, 245, 245));
    }
}

/* draw element e: its pictures at layout origin (x0, y0) in pixels with the unit sizes ux (across) and uy (down) */
static void draw_parts(HDC dc, HDC md, int e, float x0, float y0, float ux, float uy, int alpha)
{
    int i;
    if (s_loaded != 1) {
        float l = x0 + s_ed[e].ux * ux, t = y0 + s_ed[e].uy * uy;
        RECT r;
        r.left = (int)l; r.top = (int)t; r.right = (int)(l + s_ed[e].uw * ux); r.bottom = (int)(t + s_ed[e].uh * uy * HF);
        fillrc(dc, &r, mixc(RGB(70, 76, 72)));
        frame(dc, &r, mixc(RGB(150, 150, 140)), 1);
        return;
    }
    for (i = 0; i < s_ed[e].np; i++) {
        const Part *p = &s_ed[e].p[i];
        blit(dc, md, e, i, x0 + p->x * ux, y0 + p->y * uy, p->w * ux, p->h * uy * HF, alpha);
    }
    for (i = 0; i < s_ed[e].nt; i++) {
        const Txt *t = &s_ed[e].t[i];
        number(dc, t, x0 + t->x * ux, y0 + t->y * uy, t->hgt * uy);
    }
}

static void draw_el(HDC dc, HDC md, int e)
{
    float S, Ox, Oy, x, y, w, h;
    int hidden, a = eff_alpha(e, &hidden);
    if (s_ed[e].np == 0 && s_ed[e].kind == 0)
        return;                                          /* a group: its children draw themselves */
    if (hidden)
        a = a / 4 < 40 ? 40 : a / 4;                     /* a hidden one stays on this picture, faint, so it can be found and shown again */
    s_na = a;
    if (s_ed[e].kind) {
        float l, t, bw, bh;
        box(e, &l, &t, &bw, &bh);
        draw_custom(dc, s_ed[e].kind, l, t, bw, bh);
    } else {
        eff(e, &S, &Ox, &Oy);
        hudlay_default(s_ed[e].hl, &x, &y, &w, &h);
        draw_parts(dc, md, e, (float)s_cv.left + (S * x + Ox) * s_kx, (float)s_cv.top + (S * y + Oy) * s_ky, S * s_kx, S * s_ky, a);
    }
    s_na = 255;
}

/* a small picture of element e that fits the box r */
static void draw_thumb(HDC dc, HDC md, int e, const RECT *r, int alpha)
{
    float bw = (float)(r->right - r->left), bh = (float)(r->bottom - r->top), k, x0, y0, uw, uh;
    s_na = alpha;
    if (s_ed[e].np == 0 && s_ed[e].kind == 0) {          /* a group: two of its pictures side by side */
        RECT a = *r, b = *r;
        a.right = (r->left + r->right) / 2; b.left = a.right;
        draw_thumb(dc, md, 4, &a, alpha);
        draw_thumb(dc, md, 5, &b, alpha);
        s_na = 255;
        return;
    }
    uw = s_ed[e].uw; uh = s_ed[e].uh;
    if (s_ed[e].kind) {
        float rw = uw, rh = uh * HF, kk = bw / rw < bh / rh ? bw / rw : bh / rh;
        draw_custom(dc, s_ed[e].kind, (float)r->left + (bw - rw * kk) * 0.5f, (float)r->top + (bh - rh * kk) * 0.5f, rw * kk, rh * kk);
        s_na = 255;
        return;
    }
    k = bw / uw < bh / uh ? bw / uw : bh / uh;
    x0 = (float)r->left + (bw - uw * k) * 0.5f - s_ed[e].ux * k;
    y0 = (float)r->top + (bh - uh * k) * 0.5f - s_ed[e].uy * k / HF;
    draw_parts(dc, md, e, x0, y0, k, k / HF, alpha);
    s_na = 255;
}

static void scene(HDC dc)
{
    int i, h = s_cv.bottom - s_cv.top, hor = s_cv.top + h * 55 / 100;
    for (i = s_cv.top; i < s_cv.bottom; i++) {
        float t = i < hor ? (float)(i - s_cv.top) / (float)(hor - s_cv.top) : (float)(i - hor) / (float)(s_cv.bottom - hor);
        RECT r = { s_cv.left, i, s_cv.right, i + 1 };
        COLORREF c = i < hor ? RGB((int)(18 + 22 * t), (int)(22 + 24 * t), (int)(30 + 22 * t))
                             : RGB((int)(40 - 26 * t), (int)(42 - 27 * t), (int)(40 - 27 * t));
        fillrc(dc, &r, c);
    }
    if (s_snap) {                                        /* the snap grid: faint lines every 4 steps, the middle a little brighter */
        int g;
        for (g = 40; g < 640; g += 40) {
            int x = s_cv.left + (int)((float)g * s_kx + 0.5f);
            line(dc, x, s_cv.top, x, s_cv.bottom, g == 320 ? RGB(66, 78, 84) : RGB(40, 46, 48), PS_SOLID);
        }
        for (g = 40; g < 480; g += 40) {
            int y = s_cv.top + (int)((float)g * s_ky + 0.5f);
            line(dc, s_cv.left, y, s_cv.right, y, g == 240 ? RGB(66, 78, 84) : RGB(40, 46, 48), PS_SOLID);
        }
    }
    {   /* the aiming circle of the game, in the middle, as a guide */
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(120, 124, 120)), op = (HPEN)SelectObject(dc, pen);
        HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
        int cx = (s_cv.left + s_cv.right) / 2, cy = (s_cv.top + s_cv.bottom) / 2, rr = h / 40;
        Ellipse(dc, cx - rr, cy - rr, cx + rr, cy + rr);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(pen);
    }
}

static void button(HDC mem, const RECT *r, const char *s, COLORREF bg, COLORREF fg)
{
    RECT t = *r;
    fillrc(mem, r, bg);
    text(mem, s, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE, fg);
}

void hued_paint(HDC mem, int W, int H, HFONT fnorm, HFONT fsmall)
{
    RECT r = { 0, 0, W, H };
    int i;
    char buf[160];
    HDC md = CreateCompatibleDC(mem);
    sheets_init();
    SetBkMode(mem, TRANSPARENT);
    SelectObject(mem, fsmall);
    layout(mem, W, H);
    fillrc(mem, &r, RGB(16, 16, 15));
    for (i = 0; i < 3; i++)
        if (s_pex[i] < 0)
            s_pex[i] = hudlay_preset_exists(i);

    /* title band (the red band moves the window, like in the other pages) */
    fillrc(mem, &s_band, RGB(139, 22, 20));
    r = s_band; r.left += W / 60;
    SelectObject(mem, fnorm);
    text(mem, "HUD EDITOR", &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(240, 232, 215));
    r.right = s_band.right - W / 60;
    SelectObject(mem, fsmall);
    text(mem, "Esc: back (everything is saved)", &r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, RGB(240, 200, 190));

    /* the screen picture and the elements on it */
    scene(mem);
    {
        int order[ED_N], n = 0;
        for (i = 0; i < ED_N; i++)
            if (i != s_sel) order[n++] = i;
        order[n++] = s_sel;
        for (i = 0; i < n; i++)
            draw_el(mem, md, order[i]);
    }
    if (s_drag && s_snap) {                              /* the guide lines of a snap that holds */
        if (s_guide_x > -1e8f)
            line(mem, (int)s_guide_x, s_cv.top, (int)s_guide_x, s_cv.bottom, RGB(90, 200, 230), PS_SOLID);
        if (s_guide_y > -1e8f)
            line(mem, s_cv.left, (int)s_guide_y, s_cv.right, (int)s_guide_y, RGB(90, 200, 230), PS_SOLID);
    }
    frame(mem, &s_cv, RGB(90, 94, 92), 1);
    if (s_hover >= 0 && s_hover != s_sel && !s_drag) {
        float l, t, w, h;
        RECT q;
        box(s_hover, &l, &t, &w, &h);
        q.left = (int)l; q.top = (int)t; q.right = (int)(l + w); q.bottom = (int)(t + h);
        frame(mem, &q, RGB(200, 200, 190), 1);
    }
    {   /* the chosen one: outline, name, size handle */
        float l, t, w, h;
        RECT q, tg;
        int hs = s_lineh / 2 + 3, hd, al;
        SIZE sz;
        char nm[96];
        hudlay_get2(s_ed[s_sel].hl, &al, &hd);
        snprintf(nm, sizeof nm, "%s%s", s_ed[s_sel].name, hd ? " (hidden)" : "");
        box(s_sel, &l, &t, &w, &h);
        q.left = (int)l - 2; q.top = (int)t - 2; q.right = (int)(l + w) + 2; q.bottom = (int)(t + h) + 2;
        frame(mem, &q, RGB(255, 214, 120), 2);
        SelectObject(mem, fsmall);
        GetTextExtentPoint32A(mem, nm, (int)strlen(nm), &sz);
        tg.left = q.left; tg.right = q.left + sz.cx + 14; tg.bottom = q.top; tg.top = q.top - s_lineh;
        if (tg.top < s_cv.top) { tg.top = q.bottom; tg.bottom = tg.top + s_lineh; }
        if (tg.right > s_cv.right) { tg.left -= tg.right - s_cv.right; tg.right = s_cv.right; }
        fillrc(mem, &tg, RGB(255, 214, 120));
        text(mem, nm, &tg, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(20, 16, 10));
        {
            RECT hdl = { q.right - hs, q.bottom - hs, q.right + hs, q.bottom + hs };
            fillrc(mem, &hdl, RGB(255, 214, 120));
            frame(mem, &hdl, RGB(20, 16, 10), 1);
        }
    }

    /* the side list */
    fillrc(mem, &s_panel, RGB(26, 26, 24));
    frame(mem, &s_panel, RGB(52, 52, 48), 1);
    for (i = 0; i < ED_N; i++) {
        int dx, dy, pct, ch, al, hd;
        RECT rr = s_row[i], th, lb;
        hudlay_get(s_ed[i].hl, &dx, &dy, &pct);
        hudlay_get2(s_ed[i].hl, &al, &hd);
        ch = dx || dy || pct != 100 || al != 100 || hd;
        fillrc(mem, &rr, i == s_sel ? RGB(139, 22, 20) : RGB(40, 40, 38));
        th.left = rr.left + 6; th.top = rr.top + 3; th.bottom = rr.bottom - 3; th.right = rr.left + (rr.right - rr.left) * 2 / 5;
        draw_thumb(mem, md, i, &th, hd ? 70 : 255);
        lb.left = th.right + 10; lb.right = rr.right - 6; lb.top = rr.top; lb.bottom = rr.bottom;
        SelectObject(mem, fnorm);
        snprintf(buf, sizeof buf, "%s%s", s_ed[i].name, hd ? "  (hidden)" : ch ? "  *" : "");
        text(mem, buf, &lb, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, hd ? RGB(150, 146, 138) : RGB(240, 232, 215));
    }
    {   /* numbers of the chosen element */
        int dx, dy, pct, al, hd;
        RECT a = s_info;
        hudlay_get(s_ed[s_sel].hl, &dx, &dy, &pct);
        hudlay_get2(s_ed[s_sel].hl, &al, &hd);
        SelectObject(mem, fnorm);
        a.bottom = a.top + s_lineh * 3 / 2;
        text(mem, s_ed[s_sel].name, &a, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, RGB(255, 214, 120));
        a = s_info; a.top += s_lineh * 3 / 2;
        SelectObject(mem, fsmall);
        snprintf(buf, sizeof buf, "X %+d    Y %+d    Size %d%%    Opacity %d%%", dx, dy, pct, al);
        text(mem, buf, &a, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, RGB(220, 214, 200));
    }
    SelectObject(mem, fsmall);
    {
        int al, hd;
        hudlay_get2(s_ed[s_sel].hl, &al, &hd);
        button(mem, &s_bhide, hd ? "Show" : "Hide", hd ? RGB(110, 60, 30) : RGB(70, 44, 40), RGB(240, 232, 215));
        button(mem, &s_bopm, "-", RGB(70, 44, 40), RGB(240, 232, 215));
        button(mem, &s_bopp, "+", RGB(70, 44, 40), RGB(240, 232, 215));
        snprintf(buf, sizeof buf, "Opacity %d%%", al);
        r = s_bopl;
        text(mem, buf, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(220, 214, 200));
        button(mem, &s_bsnap, s_snap ? "Snap: on" : "Snap: off", s_snap ? RGB(36, 84, 98) : RGB(54, 52, 50), RGB(240, 232, 215));
    }
    r = s_psl;
    text(mem, "Save layout", &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(220, 214, 200));
    r = s_pll;
    text(mem, "Load layout", &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(220, 214, 200));
    for (i = 0; i < 3; i++) {
        char n[4];
        snprintf(n, sizeof n, "%d", i + 1);
        button(mem, &s_ps[i], n, RGB(60, 74, 52), RGB(240, 232, 215));
        button(mem, &s_pl[i], n, s_pex[i] > 0 ? RGB(52, 66, 86) : RGB(36, 36, 34), s_pex[i] > 0 ? RGB(240, 232, 215) : RGB(110, 108, 100));
    }
    button(mem, &s_btn1, "Reset element", RGB(70, 44, 40), RGB(240, 232, 215));
    button(mem, &s_btn2, "Reset all", RGB(70, 44, 40), RGB(240, 232, 215));

    /* what is being dragged from the list, while it is not over the screen yet */
    if (s_drag == 1 && !PtInRect(&s_cv, (POINT){ s_mx, s_my })) {
        RECT g = { s_mx - s_lineh * 3, s_my - s_lineh * 2, s_mx + s_lineh * 3, s_my + s_lineh * 2 };
        draw_thumb(mem, md, s_sel, &g, 200);
    }

    SelectObject(mem, fsmall);
    text(mem, "Drag from the list or the screen.  Wheel / + -: size.  Arrows: nudge (Shift x5).  [ ]: opacity.  H: hide.  G: snap (Alt held: free).  Ctrl+click: the parent.  Right click: put back.",
         &s_hint, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, RGB(170, 166, 156));
    DeleteDC(md);
}

/* ---- the mouse and the keys ------------------------------------------------------------------------------------------- */

static void set_alpha(int hl, int delta)
{
    int al, hd;
    hudlay_get2(hl, &al, &hd);
    hudlay_set2(hl, al + delta, hd);
}

static void toggle_hide(int hl)
{
    int al, hd;
    hudlay_get2(hl, &al, &hd);
    hudlay_set2(hl, al, !hd);
}

/* ev: 0 left down, 1 move, 2 left up, 3 right down, 4 wheel (delta). 0 = not mine, 1 = handled, 2 = handled and changed (save) */
int hued_mouse(HWND hw, int ev, int x, int y, int delta)
{
    int i, dx, dy, pct;
    s_mx = x; s_my = y;
    if (ev == 0) {
        POINT p = { x, y };
        for (i = 0; i < ED_N; i++)
            if (PtInRect(&s_row[i], p)) {
                s_sel = i;
                s_drag = 1;
                s_gx = s_gy = 0;
                SetCapture(hw);
                return 1;
            }
        if (PtInRect(&s_btn1, p)) {
            hudlay_set(s_ed[s_sel].hl, 0, 0, 100);
            hudlay_set2(s_ed[s_sel].hl, 100, 0);
            return 2;
        }
        if (PtInRect(&s_btn2, p)) {
            hudlay_reset_all();
            return 2;
        }
        if (PtInRect(&s_bhide, p)) { toggle_hide(s_ed[s_sel].hl); return 2; }
        if (PtInRect(&s_bopm, p)) { set_alpha(s_ed[s_sel].hl, -5); return 2; }
        if (PtInRect(&s_bopp, p)) { set_alpha(s_ed[s_sel].hl, 5); return 2; }
        if (PtInRect(&s_bsnap, p)) { s_snap = !s_snap; return 1; }
        for (i = 0; i < 3; i++) {
            if (PtInRect(&s_ps[i], p)) {
                s_pex[i] = hudlay_preset_save(i) ? 1 : 0;
                return 1;
            }
            if (PtInRect(&s_pl[i], p)) {
                if (s_pex[i] > 0 && hudlay_preset_load(i))
                    return 2;
                return 1;
            }
        }
        if (PtInRect(&s_cv, p)) {
            float l, t, w, h;
            int hs = s_lineh / 2 + 3;
            box(s_sel, &l, &t, &w, &h);
            if (x >= (int)(l + w) + 2 - hs - 2 && x <= (int)(l + w) + 2 + hs + 2 && y >= (int)(t + h) + 2 - hs - 2 && y <= (int)(t + h) + 2 + hs + 2) {
                float cx = l + w * 0.5f, cy = t + h * 0.5f;
                hudlay_get(s_ed[s_sel].hl, &dx, &dy, &pct);
                s_d0 = sqrtf(((float)x - cx) * ((float)x - cx) + ((float)y - cy) * ((float)y - cy));
                if (s_d0 < 4.0f) s_d0 = 4.0f;
                s_pct0 = (float)pct;
                s_drag = 3;
                SetCapture(hw);
                return 1;
            }
            i = hit(x, y);
            if (i >= 0 && (GetKeyState(VK_CONTROL) & 0x8000) && s_ed[i].parent >= 0)
                i = s_ed[i].parent;                      /* Ctrl+click chooses the element this one belongs to */
            if (i >= 0) {
                s_sel = i;
                box(i, &l, &t, &w, &h);
                s_gx = (float)x - (l + w * 0.5f);
                s_gy = (float)y - (t + h * 0.5f);
                s_drag = 2;
                SetCapture(hw);
            }
        }
        return 1;
    }
    if (ev == 1) {
        if (s_drag == 1 || s_drag == 2) {
            if (s_drag == 1 && !PtInRect(&s_cv, (POINT){ x, y }))
                return 1;
            place(s_sel, (float)x - s_gx, (float)y - s_gy);
        } else if (s_drag == 3) {
            float l, t, w, h, cx, cy, d;
            box(s_sel, &l, &t, &w, &h);
            cx = l + w * 0.5f; cy = t + h * 0.5f;
            d = sqrtf(((float)x - cx) * ((float)x - cx) + ((float)y - cy) * ((float)y - cy));
            hudlay_get(s_ed[s_sel].hl, &dx, &dy, &pct);
            hudlay_set(s_ed[s_sel].hl, dx, dy, (int)(s_pct0 * d / s_d0 / 5.0f + 0.5f) * 5);
        } else
            s_hover = hit(x, y);
        return 1;
    }
    if (ev == 2) {
        int was = s_drag;
        s_drag = 0;
        s_guide_x = s_guide_y = -1e9f;
        ReleaseCapture();
        return was ? 2 : 1;
    }
    if (ev == 3) {
        POINT p = { x, y };
        for (i = 0; i < ED_N; i++)
            if (PtInRect(&s_row[i], p)) {
                s_sel = i;
                hudlay_set(s_ed[i].hl, 0, 0, 100);
                hudlay_set2(s_ed[i].hl, 100, 0);
                return 2;
            }
        i = hit(x, y);
        if (i < 0)
            return 0;
        s_sel = i;
        hudlay_set(s_ed[i].hl, 0, 0, 100);
        hudlay_set2(s_ed[i].hl, 100, 0);
        return 2;
    }
    if (ev == 4) {
        POINT c;
        GetCursorPos(&c);
        ScreenToClient(hw, &c);
        i = hit(c.x, c.y);
        if (i >= 0)
            s_sel = i;
        hudlay_get(s_ed[s_sel].hl, &dx, &dy, &pct);
        hudlay_set(s_ed[s_sel].hl, dx, dy, pct + (delta > 0 ? 5 : -5));
        return 2;
    }
    return 0;
}

/* a key on the page: 0 = not mine (Esc goes back), 1 = handled, 2 = handled and changed */
int hued_key(WPARAM vk)
{
    int dx, dy, pct, st = (GetKeyState(VK_SHIFT) & 0x8000) ? 5 : 1, hl = s_ed[s_sel].hl;
    hudlay_get(hl, &dx, &dy, &pct);
    switch (vk) {
    case VK_LEFT:  hudlay_set(hl, dx - st, dy, pct); return 2;
    case VK_RIGHT: hudlay_set(hl, dx + st, dy, pct); return 2;
    case VK_UP:    hudlay_set(hl, dx, dy - st, pct); return 2;
    case VK_DOWN:  hudlay_set(hl, dx, dy + st, pct); return 2;
    case VK_ADD: case VK_OEM_PLUS:       hudlay_set(hl, dx, dy, pct + 5); return 2;
    case VK_SUBTRACT: case VK_OEM_MINUS: hudlay_set(hl, dx, dy, pct - 5); return 2;
    case VK_OEM_4: set_alpha(hl, -5); return 2;               /* [ */
    case VK_OEM_6: set_alpha(hl, 5); return 2;                /* ] */
    case 'H': toggle_hide(hl); return 2;
    case 'G': s_snap = !s_snap; return 1;
    case VK_TAB: case VK_NEXT: s_sel = (s_sel + 1) % ED_N; return 1;
    case VK_PRIOR: s_sel = (s_sel + ED_N - 1) % ED_N; return 1;
    case VK_DELETE: hudlay_set(hl, 0, 0, 100); hudlay_set2(hl, 100, 0); return 2;
    case VK_RETURN: case VK_SPACE: return 1;
    }
    return 0;
}
