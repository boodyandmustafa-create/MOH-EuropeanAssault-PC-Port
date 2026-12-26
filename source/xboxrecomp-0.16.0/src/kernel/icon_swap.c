/**
 * icon_swap.c -- redraw the game's button prompts for the device in use (see icon_swap.h).
 *
 * The art is drawn here, nothing of the game's is shipped: GDI shapes and text on a 128 x 128
 * mask, composited in colour, then averaged down to the texture's size (so the edges are smooth
 * at 32 x 32 and at every mip level). Xbox discs and bumpers, PlayStation symbols, D-pad crosses,
 * keycaps and a mouse.
 */
#include "icon_swap.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

#include <windows.h>
#define COBJMACROS
#include <objbase.h>
#include <wincodec.h>

#include "icon_table.h"
#include "../d3d/d3d8_swizzle.h"        /* d3d8_dxt_decode_block: DXT1/DXT3/DXT5 blocks (tm_dds_native) */
#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#include "../d3d/bcdec.h"               /* bcdec_bc4 / bcdec_bc5 / bcdec_bc7: the BC4, BC5, BC7 blocks (tm_dds_native) */

#define MS 128                          /* the master art's size */

static uint32_t *tm_load_picture(const char *path, uint32_t *out_w, uint32_t *out_h);

static CRITICAL_SECTION s_cs;
static volatile LONG s_cs_ready;
static IconView s_view;                 /* the published view */
static volatile uint32_t s_serial;

static void ic_lock(void)
{
    if (!s_cs_ready) {
        static volatile LONG once;
        if (InterlockedCompareExchange(&once, 1, 0) == 0) {
            InitializeCriticalSection(&s_cs);
            s_cs_ready = 1;
        } else {
            while (!s_cs_ready)
                Sleep(0);
        }
    }
    EnterCriticalSection(&s_cs);
}

static void ic_unlock(void)
{
    LeaveCriticalSection(&s_cs);
}

void icon_swap_publish(const IconView *v)
{
    ic_lock();
    if (memcmp(&s_view, v, sizeof s_view)) {
        s_view = *v;
        s_serial++;
        static const char *const style_name[] = { " Xbox", " Xbox 360", " PS2/PS3", " PS4", " PS5" };
        fprintf(stderr, "  [ICONS] view: %s%s, pad %d %d %d %d (A B X Y) key A '%s' B '%s' Start '%s'\n",
                v->device ? "gamepad" : "keyboard",
                v->device ? style_name[v->style >= 0 && v->style < 5 ? v->style : 0] : "",
                v->pad[0], v->pad[1], v->pad[2], v->pad[3], v->key[0], v->key[1], v->key[10]);
        fflush(stderr);
    }
    ic_unlock();
}

uint32_t icon_swap_serial(void)
{
    return s_serial;
}

/* ---- matching the game's own icons ------------------------------------------------------ */

static uint64_t ic_fnv(const uint8_t *p, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    while (n--)
        h = (h ^ *p++) * 0x100000001B3ull;
    return h;
}

int icon_swap_match(uint32_t w, uint32_t h, uint32_t block, const uint8_t *level0, uint32_t bytes,
                    uint64_t *hash_out)
{
    static uint64_t seen[256];
    static int nseen;
    uint64_t hv;
    size_t i;
    int found = 0, k;

    if (block != 16 || !w || !h || w > 64 || h > 64 || bytes != w * h)
        return 0;
    hv = ic_fnv(level0, bytes);
    if (hash_out)
        *hash_out = hv;
    for (i = 0; i < sizeof k_icon_tab / sizeof k_icon_tab[0]; i++)
        if (k_icon_tab[i].hash == hv && k_icon_tab[i].w == w && k_icon_tab[i].h == h) {
            found = k_icon_tab[i].ic + 1;
            break;
        }
    for (k = 0; k < nseen && seen[k] != hv; k++)
        ;
    if (k == nseen && nseen < 256) {                 /* each small DXT texture once, matched or not */
        seen[nseen++] = hv;
        fprintf(stderr, "  [ICONS] small DXT texture %ux%u hash %016llx -> %s\n", w, h,
                (unsigned long long)hv, found ? k_icon_tab[i].name : "no match");
        fflush(stderr);
    }
    return found;
}

/* ---- the art ---------------------------------------------------------------------------------- */

static HDC s_dc;
static HBITMAP s_bmp;
static uint32_t *s_mask;                          /* the DIB's pixels: white = drawn */
static float s_cv[MS * MS][4];                    /* premultiplied r g b a */
static int s_gdi_ok = -1;

static int gdi_init(void)
{
    BITMAPINFO bi;
    HDC dc;

    if (s_gdi_ok >= 0)
        return s_gdi_ok;
    s_gdi_ok = 0;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = MS;
    bi.bmiHeader.biHeight = -MS;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    dc = GetDC(NULL);
    s_dc = CreateCompatibleDC(dc);
    ReleaseDC(NULL, dc);
    if (!s_dc)
        return 0;
    s_bmp = CreateDIBSection(s_dc, &bi, DIB_RGB_COLORS, (void **)&s_mask, NULL, 0);
    if (!s_bmp || !s_mask)
        return 0;
    SelectObject(s_dc, s_bmp);
    SetBkMode(s_dc, TRANSPARENT);
    s_gdi_ok = 1;
    return 1;
}

static void m_clear(void)
{
    GdiFlush();
    memset(s_mask, 0, sizeof(uint32_t) * MS * MS);
    SelectClipRgn(s_dc, NULL);
}

static void m_clip(int l, int t, int r, int b)
{
    HRGN rg = CreateRectRgn(l, t, r, b);
    SelectClipRgn(s_dc, rg);
    DeleteObject(rg);
}

/* white fill, no outline */
static void m_fill_begin(HGDIOBJ *ob, HGDIOBJ *op)
{
    *ob = SelectObject(s_dc, GetStockObject(WHITE_BRUSH));
    *op = SelectObject(s_dc, GetStockObject(NULL_PEN));
}

static void m_fill_end(HGDIOBJ ob, HGDIOBJ op)
{
    SelectObject(s_dc, ob);
    SelectObject(s_dc, op);
}

static void m_ellipse(int l, int t, int r, int b)
{
    HGDIOBJ ob, op;
    m_fill_begin(&ob, &op);
    Ellipse(s_dc, l, t, r + 1, b + 1);
    m_fill_end(ob, op);
}

static void m_rrect(int l, int t, int r, int b, int rad)
{
    HGDIOBJ ob, op;
    m_fill_begin(&ob, &op);
    RoundRect(s_dc, l, t, r + 1, b + 1, rad * 2, rad * 2);
    m_fill_end(ob, op);
}

static void m_poly(const POINT *p, int n)
{
    HGDIOBJ ob, op;
    m_fill_begin(&ob, &op);
    Polygon(s_dc, p, n);
    m_fill_end(ob, op);
}

/* outlines: a white pen of width w, nothing inside */
static HGDIOBJ m_pen_begin(int w, HGDIOBJ *ob)
{
    HPEN pen = CreatePen(PS_SOLID, w, RGB(255, 255, 255));
    HGDIOBJ op = SelectObject(s_dc, pen);
    *ob = SelectObject(s_dc, GetStockObject(NULL_BRUSH));
    return op;
}

static void m_pen_end(HGDIOBJ op, HGDIOBJ ob)
{
    HGDIOBJ pen = SelectObject(s_dc, op);
    SelectObject(s_dc, ob);
    DeleteObject(pen);
}

static void m_ring(int l, int t, int r, int b, int w)
{
    HGDIOBJ ob, op = m_pen_begin(w, &ob);
    Ellipse(s_dc, l, t, r + 1, b + 1);
    m_pen_end(op, ob);
}

static void m_box(int l, int t, int r, int b, int w)
{
    HGDIOBJ ob, op = m_pen_begin(w, &ob);
    Rectangle(s_dc, l, t, r + 1, b + 1);
    m_pen_end(op, ob);
}

static void m_line(int x0, int y0, int x1, int y1, int w)
{
    HGDIOBJ ob, op = m_pen_begin(w, &ob);
    MoveToEx(s_dc, x0, y0, NULL);
    LineTo(s_dc, x1, y1);
    m_pen_end(op, ob);
}

static void m_polyline(const POINT *p, int n, int w)
{
    HGDIOBJ ob, op = m_pen_begin(w, &ob);
    Polygon(s_dc, p, n);
    m_pen_end(op, ob);
}

/* centred text, shrunk until it is at most max_w wide */
static void m_text(const wchar_t *s, int cx, int cy, int h, int max_w)
{
    HFONT old, f;
    SIZE sz;
    int len = (int)wcslen(s);

    for (;;) {
        f = CreateFontW(-h, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                        CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Arial");
        old = (HFONT)SelectObject(s_dc, f);
        GetTextExtentPoint32W(s_dc, s, len, &sz);
        if (sz.cx <= max_w || h <= 10)
            break;
        SelectObject(s_dc, old);
        DeleteObject(f);
        h -= 4;
    }
    SetTextColor(s_dc, RGB(255, 255, 255));
    SetTextAlign(s_dc, TA_LEFT | TA_TOP);
    TextOutW(s_dc, cx - sz.cx / 2, cy - sz.cy / 2, s, len);
    SelectObject(s_dc, old);
    DeleteObject(f);
}

/* colour 0xRRGGBB through the mask, over the canvas */
static void paint(uint32_t rgb, float alpha)
{
    float r = (float)((rgb >> 16) & 255) / 255.0f, g = (float)((rgb >> 8) & 255) / 255.0f,
          b = (float)(rgb & 255) / 255.0f;
    int i;
    GdiFlush();
    for (i = 0; i < MS * MS; i++) {
        float m = (float)(s_mask[i] & 255) * (1.0f / 255.0f) * alpha, k = 1.0f - m;
        if (m <= 0.0f)
            continue;
        s_cv[i][0] = r * m + s_cv[i][0] * k;
        s_cv[i][1] = g * m + s_cv[i][1] * k;
        s_cv[i][2] = b * m + s_cv[i][2] * k;
        s_cv[i][3] = m + s_cv[i][3] * k;
    }
}

enum { PB_A, PB_B, PB_X, PB_Y, PB_LB, PB_RB, PB_LT, PB_RT, PB_L3, PB_R3, PB_START, PB_BACK,
       PB_DUP, PB_DDOWN, PB_DLEFT, PB_DRIGHT };

static void disc(uint32_t rim, uint32_t body)
{
    m_clear(); m_ellipse(2, 2, 125, 125); paint(rim, 1.0f);
    m_clear(); m_ellipse(9, 9, 118, 118); paint(body, 1.0f);
}

static void gloss(void)
{
    m_clear(); m_ellipse(24, 13, 104, 62); paint(0xFFFFFF, 0.20f);
}

static void label_on(const wchar_t *s, int h, int max_w, uint32_t col)
{
    m_clear(); m_text(s, 64, 66, h, max_w); paint(col, 1.0f);
}

static void art_xbox(int pb)
{
    static const struct { uint32_t col; const wchar_t *ch; } face[4] = {
        { 0x3E9E34, L"A" }, { 0xC2312A, L"B" }, { 0x2B5CC4, L"X" }, { 0xDDAA1A, L"Y" } };
    POINT p[8];

    switch (pb) {
    case PB_A: case PB_B: case PB_X: case PB_Y:
        disc(0x1B1B1B, face[pb].col);
        gloss();
        label_on(face[pb].ch, 84, 80, 0xFFFFFF);
        break;
    case PB_LB: case PB_RB:
        m_clear(); m_rrect(2, 28, 125, 100, 30); paint(0x14171B, 1.0f);
        m_clear(); m_rrect(8, 34, 119, 94, 25); paint(0x565C66, 1.0f);
        label_on(pb == PB_LB ? L"LB" : L"RB", 56, 92, 0xFFFFFF);
        break;
    case PB_LT: case PB_RT:
        m_clear(); m_rrect(20, 4, 107, 123, 34); paint(0x14171B, 1.0f);
        m_clear(); m_rrect(26, 10, 101, 117, 29); paint(0x565C66, 1.0f);
        label_on(pb == PB_LT ? L"LT" : L"RT", 50, 70, 0xFFFFFF);
        break;
    case PB_L3: case PB_R3:
        disc(0x14171B, 0x3A3F47);
        m_clear(); m_ring(24, 24, 103, 103, 6); paint(0x9AA3B0, 1.0f);
        label_on(pb == PB_L3 ? L"L3" : L"R3", 46, 54, 0xFFFFFF);
        break;
    case PB_START:
        disc(0x14171B, 0x3A3F47);
        m_clear(); m_rrect(34, 38, 94, 47, 4); m_rrect(34, 59, 94, 68, 4); m_rrect(34, 80, 94, 89, 4);
        paint(0xFFFFFF, 1.0f);
        break;
    case PB_BACK:
        disc(0x14171B, 0x3A3F47);
        m_clear(); m_box(32, 46, 76, 86, 8); paint(0xFFFFFF, 1.0f);
        m_clear(); m_box(50, 36, 94, 76, 8); paint(0xFFFFFF, 1.0f);
        (void)p;
        break;
    default:
        break;
    }
}

static void art_ps(int pb)
{
    POINT p[3];

    switch (pb) {
    case PB_A: case PB_B: case PB_X: case PB_Y:
        disc(0x0E1013, 0x2A2E36);
        gloss();
        m_clear();
        if (pb == PB_A) {                             /* cross */
            m_line(42, 42, 86, 86, 12); m_line(86, 42, 42, 86, 12);
            paint(0x7FB2F0, 1.0f);
        } else if (pb == PB_B) {                      /* circle */
            m_ring(37, 37, 90, 90, 12);
            paint(0xF0675F, 1.0f);
        } else if (pb == PB_X) {                      /* square */
            m_box(39, 39, 88, 88, 12);
            paint(0xE98AC9, 1.0f);
        } else {                                      /* triangle */
            p[0].x = 64; p[0].y = 34; p[1].x = 96; p[1].y = 88; p[2].x = 32; p[2].y = 88;
            m_polyline(p, 3, 11);
            paint(0x55D6A3, 1.0f);
        }
        break;
    case PB_LB: case PB_RB:
        m_clear(); m_rrect(2, 28, 125, 100, 30); paint(0x0E1013, 1.0f);
        m_clear(); m_rrect(8, 34, 119, 94, 25); paint(0x4A505A, 1.0f);
        label_on(pb == PB_LB ? L"L1" : L"R1", 56, 92, 0xFFFFFF);
        break;
    case PB_LT: case PB_RT:
        m_clear(); m_rrect(20, 4, 107, 123, 34); paint(0x0E1013, 1.0f);
        m_clear(); m_rrect(26, 10, 101, 117, 29); paint(0x4A505A, 1.0f);
        label_on(pb == PB_LT ? L"L2" : L"R2", 50, 70, 0xFFFFFF);
        break;
    case PB_L3: case PB_R3:
        disc(0x0E1013, 0x2A2E36);
        m_clear(); m_ring(24, 24, 103, 103, 6); paint(0x9AA3B0, 1.0f);
        label_on(pb == PB_L3 ? L"L3" : L"R3", 46, 54, 0xFFFFFF);
        break;
    case PB_START:                                    /* Options */
        m_clear(); m_rrect(8, 24, 119, 103, 32); paint(0x0E1013, 1.0f);
        m_clear(); m_rrect(14, 30, 113, 97, 27); paint(0x3A3F47, 1.0f);
        m_clear(); m_rrect(34, 42, 94, 50, 4); m_rrect(34, 60, 94, 68, 4); m_rrect(34, 78, 94, 86, 4);
        paint(0xFFFFFF, 1.0f);
        break;
    case PB_BACK:                                     /* Share / Create */
        m_clear(); m_rrect(8, 24, 119, 103, 32); paint(0x0E1013, 1.0f);
        m_clear(); m_rrect(14, 30, 113, 97, 27); paint(0x3A3F47, 1.0f);
        label_on(L"SHARE", 24, 84, 0xFFFFFF);
        break;
    default:
        break;
    }
}

static void art_dpad(int pb, int style)
{
    uint32_t rim = style ? 0x0E1013 : 0x14171B, body = style ? 0x3A3F47 : 0x4A505A;
    m_clear(); m_rrect(42, 2, 85, 125, 12); m_rrect(2, 42, 125, 85, 12); paint(rim, 1.0f);
    m_clear(); m_rrect(48, 8, 79, 119, 8); m_rrect(8, 48, 119, 79, 8); paint(body, 1.0f);
    m_clear();
    if (pb == PB_DUP)         m_rrect(48, 8, 79, 52, 8);
    else if (pb == PB_DDOWN)  m_rrect(48, 75, 79, 119, 8);
    else if (pb == PB_DLEFT)  m_rrect(8, 48, 52, 79, 8);
    else                      m_rrect(75, 48, 119, 79, 8);
    paint(0xFFFFFF, 1.0f);
}

static void art_pad(int style, int pb)
{
    if (pb >= PB_DUP)
        art_dpad(pb, style);
    else if (style)
        art_ps(pb);
    else
        art_xbox(pb);
}

/* a mouse button: the body, the pressed part in colour */
static void art_mouse(char which)
{
    m_clear(); m_rrect(30, 2, 97, 125, 32); paint(0x15181C, 1.0f);
    m_clear(); m_rrect(35, 7, 92, 120, 28); paint(0xE8E8E8, 1.0f);
    m_clear();
    if (which == 'L')      { m_clip(0, 0, 63, 62); m_rrect(35, 7, 92, 120, 28); }
    else if (which == 'R') { m_clip(65, 0, MS, 62); m_rrect(35, 7, 92, 120, 28); }
    else if (which == 'M') { m_rrect(57, 14, 70, 48, 6); }
    else                   { m_rrect(35, 40, 49, 70, 6); }
    paint(0xE0463C, 1.0f);
    m_clear(); m_line(63, 8, 63, 62, 3); m_line(36, 62, 91, 62, 3); paint(0x6A6A6A, 1.0f);
    if (which == '4' || which == '5') {
        wchar_t s[2] = { (wchar_t)which, 0 };
        m_clear(); m_text(s, 64, 92, 30, 30); paint(0x333333, 1.0f);
    }
}

static void art_key(const char *key)
{
    wchar_t w[IC_KEYLEN];
    size_t i, n = strlen(key);

    if (key[0] == '\x01') {
        art_mouse(key[1]);
        return;
    }
    if (n >= IC_KEYLEN)
        n = IC_KEYLEN - 1;
    for (i = 0; i < n; i++)
        w[i] = (unsigned char)key[i];
    w[n] = 0;
    if (!strcmp(key, "\x18"))      { w[0] = 0x2191; w[1] = 0; }        /* arrows */
    else if (!strcmp(key, "\x19")) { w[0] = 0x2193; w[1] = 0; }
    else if (!strcmp(key, "\x1b")) { w[0] = 0x2190; w[1] = 0; }
    else if (!strcmp(key, "\x1a")) { w[0] = 0x2192; w[1] = 0; }
    m_clear(); m_rrect(2, 16, 125, 124, 22); paint(0x6C6C6C, 1.0f);       /* the key's side */
    m_clear(); m_rrect(2, 4, 125, 108, 22); paint(0x151515, 1.0f);
    m_clear(); m_rrect(7, 9, 120, 103, 18); paint(0xF1F1F1, 1.0f);
    m_clear(); m_text(w, 64, 56, 66, 108); paint(0x1B1B1B, 1.0f);
}

/* ---- the button sheets: mods\recomp\buttons\<style>.png ---------------------------------------------------
 * 2048 x 256 = 16 x 2 cells of 128 x 128 in the game's own controller_buttons layout (the game's 512 x 64 sheet at 4x):
 * row 0: Y X A B, two triggers, two bumpers, D-pad up left down right, L3 R3, stick pictures; row 1: Back Start, stick
 * pictures. Styles 0 Xbox, 1 Xbox 360, 2 PS2/PS3, 3 PS4, 4 PS5 (files xbox, xbox360, ps2, ps4, ps5). A missing file
 * leaves that style to the drawn art below. */
#define SHEET_STYLES 5
#define SH_W 2048
#define SH_H 256
static const char *const k_sheet_file[SHEET_STYLES] = { "xbox", "xbox360", "ps2", "ps4", "ps5" };
static uint32_t *s_sheet[SHEET_STYLES];
static signed char s_sheet_st[SHEET_STYLES];     /* 0 not tried, 1 loaded, -1 missing or the wrong size */

static const uint32_t *sheet_get(int style)
{
    const char *d, *e;
    char path[MAX_PATH + 32];
    uint32_t w = 0, h = 0, *px;

    if (style < 0 || style >= SHEET_STYLES)
        return NULL;
    if (s_sheet_st[style])
        return s_sheet_st[style] > 0 ? s_sheet[style] : NULL;
    s_sheet_st[style] = -1;
    e = getenv("RECOMP_MODS");
    d = getenv("RECOMP_MODS_DIR");
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\buttons\\%s.png", d && d[0] ? d : "mods", k_sheet_file[style]);
    px = tm_load_picture(path, &w, &h);
    if (px && w == SH_W && h == SH_H) {
        s_sheet[style] = px;
        s_sheet_st[style] = 1;
        fprintf(stderr, "  [ICONS] button sheet %s loaded\n", path);
        fflush(stderr);
        return px;
    }
    if (px) {
        fprintf(stderr, "  [ICONS] button sheet %s is %ux%u, not %dx%d: not used\n", path, w, h, SH_W, SH_H);
        free(px);
    }
    return NULL;
}

/* the cell of a physical pad button (PB_ order) in a style's sheet */
static int sheet_cell(int style, int pb, int *row, int *col)
{
    static const signed char face[4] = { 2, 3, 1, 0 };           /* A B X Y */
    *row = 0;
    if (pb >= PB_A && pb <= PB_Y)
        *col = face[pb];
    else switch (pb) {
    case PB_LB: *col = style == 0 ? 7 : style == 2 ? 4 : 6; break;   /* Xbox: the Black button; PS2: L1 */
    case PB_RB: *col = style == 0 ? 6 : style == 2 ? 5 : 7; break;   /* Xbox: the White button; PS2: R1 */
    case PB_LT: *col = style == 2 ? 6 : 4; break;
    case PB_RT: *col = style == 2 ? 7 : 5; break;
    case PB_L3: *col = 12; break;
    case PB_R3: *col = 13; break;
    case PB_DUP: *col = 8; break;
    case PB_DLEFT: *col = 9; break;
    case PB_DDOWN: *col = 10; break;
    case PB_DRIGHT: *col = 11; break;
    case PB_START: *row = 1; *col = 1; break;
    case PB_BACK: *row = 1; *col = 0; break;
    default: return 0;
    }
    return 1;
}

static void sheet_copy_cell(const uint32_t *sh, int row, int col, uint32_t *dst, uint32_t stride)
{
    int y;
    for (y = 0; y < MS; y++)
        memcpy(dst + (size_t)y * stride, sh + (size_t)(row * MS + y) * SH_W + (size_t)col * MS, MS * sizeof(uint32_t));
}

/* ---- the master per control, cached per view ---------------------------------------------------- */

static uint32_t s_master[IC_COUNT][MS * MS];
static uint32_t s_master_ser[IC_COUNT];
static int s_master_keep[IC_COUNT];      /* 1: the game's own art for this view */
static IconView s_cur;                   /* the view the masters are drawn for */
static uint32_t s_cur_ser;

/* the control's picture straight from a sheet (style sheet, else the Xbox sheet): 1 when done */
static int master_from_sheet(int ic, int style, int pb)
{
    const uint32_t *sh = sheet_get(style);
    int row, col;

    if (!sh || pb < 0 || !sheet_cell(style, pb, &row, &col))
        return 0;
    sheet_copy_cell(sh, row, col, s_master[ic], MS);
    return 1;
}

static void master_for(int ic)
{
    int pb = -1, i;

    memset(s_cv, 0, sizeof s_cv);
    s_master_keep[ic] = 0;
    if (s_cur.device) {
        pb = s_cur.pad[ic];
        if (pb >= 0 && pb < IC_COUNT && master_from_sheet(ic, s_cur.style, pb))
            return;
        if (pb == ic && !s_cur.style) {
            s_master_keep[ic] = 1;                    /* the game's Xbox art is already right */
            return;
        }
        if (pb < 0 || pb >= IC_COUNT) {
            if (master_from_sheet(ic, 0, ic))
                return;                               /* no pad button for it: the Xbox sheet's own picture */
            s_master_keep[ic] = 1;
            return;
        }
        art_pad(s_cur.style >= 2, pb);                /* no sheet for this style: the drawn Xbox or PlayStation art */
    } else {
        if (!s_cur.key[ic][0]) {                      /* no key does this here: the game's own art stays */
            if (master_from_sheet(ic, 0, ic))
                return;
            s_master_keep[ic] = 1;
            return;
        }
        art_key(s_cur.key[ic]);
    }
    for (i = 0; i < MS * MS; i++) {
        float a = s_cv[i][3];
        uint32_t A = (uint32_t)(a * 255.0f + 0.5f), R = 0, G = 0, B = 0;
        if (a > 0.0f) {
            R = (uint32_t)(s_cv[i][0] / a * 255.0f + 0.5f);
            G = (uint32_t)(s_cv[i][1] / a * 255.0f + 0.5f);
            B = (uint32_t)(s_cv[i][2] / a * 255.0f + 0.5f);
            if (R > 255) R = 255;
            if (G > 255) G = 255;
            if (B > 255) B = 255;
        }
        s_master[ic][i] = (A << 24) | (R << 16) | (G << 8) | B;
    }
}

/* The Action button's picture for the device the player is using now (keyboard key, Xbox or PlayStation button), 128 x 128 straight
 * ARGB, for our own prompts (crate_prompt.inl). Returns the view's serial (it changes when the device or the binding does), 0 = none. */
uint32_t icon_swap_action_icon(uint32_t *out)
{
    uint32_t ser;
    if (!gdi_init())
        return 0;
    ic_lock();
    ser = s_serial;
    if (ser != s_cur_ser) {
        s_cur = s_view;
        s_cur_ser = ser;
    }
    if (s_master_ser[0] != ser) {
        master_for(0);
        s_master_ser[0] = ser;
    }
    if (s_master_keep[0] && !master_from_sheet(0, 0, 0))
        ser = 0;                                     /* no sheet and the game's own art: nothing to copy */
    else
        memcpy(out, s_master[0], sizeof s_master[0]);
    ic_unlock();
    return ser;
}

static int fill_cell(int ic, uint32_t *dst, uint32_t stride, uint32_t w, uint32_t h)
{
    uint32_t x, y;
    uint32_t ser;

    if (ic < 0 || ic >= IC_COUNT || !gdi_init())
        return 0;
    ic_lock();
    ser = s_serial;
    if (ser != s_cur_ser) {
        s_cur = s_view;
        s_cur_ser = ser;
    }
    if (s_master_ser[ic] != ser) {
        master_for(ic);
        s_master_ser[ic] = ser;
    }
    if (s_master_keep[ic]) {
        ic_unlock();
        return 0;
    }
    for (y = 0; y < h; y++) {
        float fy0 = (float)y * MS / (float)h, fy1 = (float)(y + 1) * MS / (float)h;
        for (x = 0; x < w; x++) {
            float fx0 = (float)x * MS / (float)w, fx1 = (float)(x + 1) * MS / (float)w;
            float sr = 0, sg = 0, sb = 0, sa = 0, wsum = 0;
            int iy, ix;
            for (iy = (int)fy0; iy < (int)(fy1 + 0.999f) && iy < MS; iy++) {
                float wy = (float)(iy + 1 < fy1 ? iy + 1 : fy1) - (float)(iy > fy0 ? iy : fy0);
                for (ix = (int)fx0; ix < (int)(fx1 + 0.999f) && ix < MS; ix++) {
                    float wx = (float)(ix + 1 < fx1 ? ix + 1 : fx1) - (float)(ix > fx0 ? ix : fx0);
                    uint32_t p = s_master[ic][iy * MS + ix];
                    float a = (float)(p >> 24) * (1.0f / 255.0f), wt = wx * wy;
                    if (wt <= 0.0f)
                        continue;
                    sr += (float)((p >> 16) & 255) * a * wt;
                    sg += (float)((p >> 8) & 255) * a * wt;
                    sb += (float)(p & 255) * a * wt;
                    sa += a * wt;
                    wsum += wt;
                }
            }
            if (wsum <= 0.0f || sa <= 0.0f) {
                dst[y * stride + x] = 0;
            } else {
                uint32_t A = (uint32_t)(sa / wsum * 255.0f + 0.5f);
                uint32_t R = (uint32_t)(sr / sa + 0.5f), G = (uint32_t)(sg / sa + 0.5f),
                         B = (uint32_t)(sb / sa + 0.5f);
                if (R > 255) R = 255;
                if (G > 255) G = 255;
                if (B > 255) B = 255;
                if (A > 255) A = 255;
                dst[y * stride + x] = (A << 24) | (R << 16) | (G << 8) | B;
            }
        }
    }
    ic_unlock();
    return 1;
}

int icon_swap_fill(int ic, uint32_t *dst, uint32_t w, uint32_t h)
{
    return fill_cell(ic, dst, w, w, h);
}

/* The in-mission prompt sheet (512 x 64 at the top level, 32 x 32 cells): the cells of the game's
 * controls are drawn again, the others (stick arrows) stay as they are in `dst`. */
static const signed char k_sheet_cell[2][16] = {
    { 3, 2, 0, 1, 6, 7, 5, 4, 12, 14, 13, 15, 8, 9, -1, -1 },      /* row 0: Y X A B L R White Black D-pad up left down right L3 R3 */
    { 11, 10, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 }   /* row 1: Back Start */
};

int icon_swap_fill_sheet(uint32_t *dst, uint32_t w, uint32_t h)
{
    uint32_t row, col, cw = w / 16, ch = h / 2;
    if (!cw || !ch)
        return 0;
    for (row = 0; row < 2; row++)
        for (col = 0; col < 16; col++) {
            int ic = k_sheet_cell[row][col];
            if (ic >= 0)
                fill_cell(ic, dst + row * ch * w + col * cw, w, cw, ch);
        }
    return 1;
}

/* 0 or the sheet id (100) when this is the game's prompt sheet */
int icon_swap_match_sheet(uint32_t w, uint32_t h, uint32_t fmt, uint64_t hash)
{
    return hash == 0xD5E66A646EF4891Bull || (w == 512 && h == 64 && fmt == 0x0B) ? 100 : 0;
}

/* The sharp path: with the Xbox sheet in mods\recomp\buttons the icons are made at 128 px per cell (the prompt sheet 2048 x 256,
 * a glyph 128 x 128) instead of the game's 32 px, so the executor lays the texture out at that size (icon_swap_hires_size)
 * and fills level 0 from here. */
int icon_swap_hires_ok(void)
{
    return sheet_get(0) != NULL;
}

int icon_swap_hires_size(int code, uint32_t *w, uint32_t *h)
{
    if (!icon_swap_hires_ok())
        return 0;
    if (code == 100) {
        *w = SH_W;
        *h = SH_H;
    } else {
        *w = MS;
        *h = MS;
    }
    return 1;
}

/* the Xbox sheet's picture of control `ic` when the redraw has nothing (or GDI is not up) */
static void hires_plain_cell(int ic, uint32_t *dst, uint32_t stride)
{
    const uint32_t *sh = sheet_get(0);
    int row, col, y;

    if (sh && sheet_cell(0, ic, &row, &col))
        sheet_copy_cell(sh, row, col, dst, stride);
    else
        for (y = 0; y < MS; y++)
            memset(dst + (size_t)y * stride, 0, MS * sizeof(uint32_t));
}

int icon_swap_fill_hires(int code, uint32_t *dst, uint32_t w, uint32_t h)
{
    if (code == 100) {
        const uint32_t *sh;
        int style, row, col;
        uint32_t ser;

        if (w != SH_W || h != SH_H)
            return 0;
        ic_lock();
        ser = s_serial;
        if (ser != s_cur_ser) {
            s_cur = s_view;
            s_cur_ser = ser;
        }
        style = s_cur.device ? s_cur.style : 0;
        ic_unlock();
        sh = sheet_get(style);
        if (!sh)
            sh = sheet_get(0);
        if (!sh)
            return 0;
        memcpy(dst, sh, (size_t)SH_W * SH_H * sizeof(uint32_t));     /* the stick pictures and whatever is not redrawn */
        for (row = 0; row < 2; row++)
            for (col = 0; col < 16; col++) {
                int ic = k_sheet_cell[row][col];
                uint32_t *cell = dst + (size_t)row * MS * SH_W + (size_t)col * MS;
                if (ic >= 0 && !fill_cell(ic, cell, SH_W, MS, MS))
                    hires_plain_cell(ic, cell, SH_W);
            }
        return 1;
    }
    if (w != MS || h != MS || code < 1)
        return 0;
    if (!fill_cell(code - 1, dst, MS, MS, MS))
        hires_plain_cell(code - 1, dst, MS);
    return 1;
}

/* ---- the texture dump and the texture mods ------------------------------------------------------ */

static uint32_t s_crc_tab[256];

static uint32_t png_crc(uint32_t crc, const uint8_t *p, size_t n)
{
    if (!s_crc_tab[1]) {
        uint32_t i, k, c;
        for (i = 0; i < 256; i++) {
            c = i;
            for (k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            s_crc_tab[i] = c;
        }
    }
    crc = ~crc;
    while (n--)
        crc = s_crc_tab[(crc ^ *p++) & 255] ^ (crc >> 8);
    return ~crc;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static void png_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t b[4];
    uint32_t crc;
    put_be32(b, n);
    fwrite(b, 1, 4, f);
    fwrite(type, 1, 4, f);
    if (n)
        fwrite(data, 1, n, f);
    crc = png_crc(0, (const uint8_t *)type, 4);
    if (n) {
        /* crc over type+data: continue from the type's crc */
        uint32_t c = ~crc;
        const uint8_t *p = data;
        size_t m = n;
        while (m--)
            c = s_crc_tab[(c ^ *p++) & 255] ^ (c >> 8);
        crc = ~c;
    }
    put_be32(b, crc);
    fwrite(b, 1, 4, f);
}

/* A straight-alpha 0xAARRGGBB image as an uncompressed (stored-block) RGBA PNG: big, but every tool reads it. */
static int png_write(const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    FILE *f = fopen(path, "wb");
    uint8_t ihdr[13];
    size_t rowb = (size_t)w * 4 + 1, raw = rowb * h, pos = 0, y;
    uint8_t *z, *r;
    uint32_t a = 1, b = 0, i;
    size_t zn, nblk = (raw + 65534) / 65535;

    if (!f)
        return 0;
    r = (uint8_t *)malloc(raw);
    zn = 2 + raw + nblk * 5 + 4;
    z = (uint8_t *)malloc(zn);
    if (!r || !z) {
        free(r); free(z); fclose(f);
        return 0;
    }
    for (y = 0; y < h; y++) {
        uint8_t *row = r + y * rowb;
        row[0] = 0;
        for (i = 0; i < w; i++) {
            uint32_t p = argb[y * w + i];
            row[1 + i * 4] = (uint8_t)(p >> 16);
            row[2 + i * 4] = (uint8_t)(p >> 8);
            row[3 + i * 4] = (uint8_t)p;
            row[4 + i * 4] = (uint8_t)(p >> 24);
        }
    }
    z[pos++] = 0x78; z[pos++] = 0x01;
    for (y = 0; y < raw; y += 65535) {
        size_t n = raw - y < 65535 ? raw - y : 65535;
        z[pos++] = (y + n >= raw) ? 1 : 0;
        z[pos++] = (uint8_t)(n & 255); z[pos++] = (uint8_t)(n >> 8);
        z[pos++] = (uint8_t)(~n & 255); z[pos++] = (uint8_t)((~n >> 8) & 255);
        memcpy(z + pos, r + y, n);
        pos += n;
    }
    for (y = 0; y < raw; y++) {
        a = (a + r[y]) % 65521u;
        b = (b + a) % 65521u;
    }
    put_be32(z + pos, (b << 16) | a);
    pos += 4;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    put_be32(ihdr, w); put_be32(ihdr + 4, h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    png_chunk(f, "IHDR", ihdr, 13);
    png_chunk(f, "IDAT", z, (uint32_t)pos);
    png_chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(r);
    free(z);
    return 1;
}

/* DDS, uncompressed A8R8G8B8, the top row first: the layout every DDS editor opens. */
static void dds_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int dds_write(const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    uint8_t hd[128];
    uint32_t y;
    FILE *f;

    memset(hd, 0, sizeof hd);
    memcpy(hd, "DDS ", 4);
    dds_u32(hd + 4, 124);
    dds_u32(hd + 8, 0x100Fu);                       /* caps, height, width, pitch, pixel format */
    dds_u32(hd + 12, h);
    dds_u32(hd + 16, w);
    dds_u32(hd + 20, w * 4);
    dds_u32(hd + 76, 32);
    dds_u32(hd + 80, 0x41u);                        /* RGB + alpha */
    dds_u32(hd + 88, 32);
    dds_u32(hd + 92, 0x00FF0000u);
    dds_u32(hd + 96, 0x0000FF00u);
    dds_u32(hd + 100, 0x000000FFu);
    dds_u32(hd + 104, 0xFF000000u);
    dds_u32(hd + 108, 0x1000u);                     /* DDSCAPS_TEXTURE */
    f = fopen(path, "wb");
    if (!f)
        return 0;
    fwrite(hd, 1, sizeof hd, f);
    for (y = 0; y < h; y++)
        fwrite(argb + (size_t)y * w, 4, w, f);
    fclose(f);
    return 1;
}

/* THE DUMP (rebuilt 2026-12-08). The old dump filed a texture under "the last level_a.str the game opened" the moment the
 * game decoded it: loading screens, menus and HUD landed in whatever level was opened last, textures still cached from the
 * previous level never reached the new level's folder, and the shared HUD/menu art was copied into every level.
 * Now the files themselves decide. Each level's own files (level_a.str + loading.viv; textures are SHPX blobs inside) are read
 * straight from disk when the level opens, and EVERY texture in them is written to "<code> - <real name>" (so a folder is
 * exactly that level's textures: complete, nothing from another level). The art shared by all levels (front-end viv, loading
 * screens) goes to one "_Shared" folder. What the game draws that no game file contains (made while playing) is the only thing
 * the draw hook still writes, to "_Runtime". File names are unchanged (<hash>_<W>x<H>_f<fmt>.png: the DXT hash is the game's
 * own hash of the raw bytes, a P8 name is the decoded-pixel hash), so mods\textures packs made from old dumps still match.
 * Switched on by RECOMP_TEX_DUMP (Recomp Settings > Dump textures); RECOMP_TEX_DUMP_FMT=dds writes .dds. */
volatile uint32_t g_movie_last_tick;                 /* set by the game's movie callbacks (mygame recomp_manual.c) */

static int s_dump_state = -1;                        /* -1 not read, 0 off, 1 on */
static int s_dump_dds;
static char s_dump_dir[MAX_PATH];
static HANDLE s_tad_ready;                           /* set when the index of the game files (below) is sorted and complete */

static int dump_init(void)
{
    if (s_dump_state < 0) {
        const char *e = getenv("RECOMP_TEX_DUMP");
        const char *fm = getenv("RECOMP_TEX_DUMP_FMT");
        s_dump_dds = fm && !_stricmp(fm, "dds");
        if (e && *e && *e != '0') {
            snprintf(s_dump_dir, sizeof s_dump_dir, "%s", strlen(e) > 1 ? e : "tex_dump");
            CreateDirectoryA(s_dump_dir, NULL);
            fprintf(stderr, "  [TEXMOD] dumping textures to %s (one folder per level, name = hash_WxH_fmt.png)\n", s_dump_dir);
            fflush(stderr);
            s_tad_ready = CreateEventA(NULL, TRUE, FALSE, NULL);   /* set by the index thread (icon_swap_dump_path) */
            s_dump_state = 1;
        } else
            s_dump_state = 0;
    }
    return s_dump_state;
}

static int dump_out(const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    return s_dump_dds ? dds_write(path, argb, w, h) : png_write(path, argb, w, h);
}

/* game.xml's real mission names (the folder names are code + name; the codes stay first so the folders sort by mission). */
typedef struct { const char *code, *name; } TadLevel;
static const TadLevel s_tad_levels[] = {
    { "1_1", "Operation Chariot" }, { "1_2", "Raid on St. Nazaire" }, { "1_4", "Lights Out in the Port City" },
    { "1_5", "Escape at Dawn" }, { "1_8", "Operation Blindfold" }, { "1_9", "Operation V2 Silence" },
    { "1_11", "Road to Stalingrad" }, { "1_15", "Climbing Mamayev Hill" }, { "1_21", "Mission to Rocherath" },
    { "1_22", "Farmhouse Liberation" }, { "1_24", "Operation Virus House" }, { "1_99", "Shell (main menu)" },
    { "2_51", "Up in Flame (MP)" }, { "2_52", "Close and Personal (MP)" }, { "2_53", "Meet me in Bastogne (MP)" },
    { "2_54", "Crash Landing (MP)" }, { "2_55", "Crossing the Styx (MP)" }, { "2_56", "Epiphany (MP)" },
    { "2_57", "Wind of Despair (MP)" }, { "2_58", "Outskirt Skirmish (MP)" }, { "2_59", "Volga Song (MP)" },
    { "2_60", "Silent Prayer (MP)" }, { "2_61", "Winter's Harvest (MP)" }, { "2_62", "Sniper's Square (MP)" },
    { "2_63", "The Under Dogs (MP)" }, { "2_64", "History Repeats (MP)" }, { "2_66", "Blind Date (MP)" },
};

static void tad_level_dir(const char *code, char *out, size_t n)
{
    size_t i;
    for (i = 0; i < sizeof s_tad_levels / sizeof s_tad_levels[0]; i++)
        if (!_stricmp(s_tad_levels[i].code, code)) {
            snprintf(out, n, "%s\\%s - %s", s_dump_dir, s_tad_levels[i].code, s_tad_levels[i].name);
            return;
        }
    snprintf(out, n, "%s\\%s", s_dump_dir, code);   /* a level this table does not know keeps its code */
}

/* the game's own hash of raw texture bytes (nv2a_pb_exec.c texdec_hash_bytes, kept identical: it names the files) */
static uint64_t tad_hash_bytes(uint64_t h, const uint8_t *p, size_t n)
{
    uint64_t l0 = h, l1 = h ^ 0x9E3779B97F4A7C15ull, l2 = h ^ 0xC2B2AE3D27D4EB4Full, l3 = h ^ 0x165667B19E3779F9ull;
    size_t i;
    for (i = 0; i + 32 <= n; i += 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, p + i, 8);
        memcpy(&w1, p + i + 8, 8);
        memcpy(&w2, p + i + 16, 8);
        memcpy(&w3, p + i + 24, 8);
        l0 = (l0 ^ w0) * 0x100000001B3ull; l0 ^= l0 >> 29;
        l1 = (l1 ^ w1) * 0x100000001B3ull; l1 ^= l1 >> 29;
        l2 = (l2 ^ w2) * 0x100000001B3ull; l2 ^= l2 >> 29;
        l3 = (l3 ^ w3) * 0x100000001B3ull; l3 ^= l3 >> 29;
    }
    h = ((l0 * 31 + l1) * 31 + l2) * 31 + l3;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

/* one texture of an SHPX blob: image code 0x7b = P8 (Morton order, palette in a linked 0x2a chunk), 0x60 = DXT1, 0x61 = DXT3 */
typedef struct { uint32_t code, w, h; const uint8_t *raw; const uint8_t *pal; uint32_t paln; } TadImg;
typedef void (*TadSink)(void *ud, const TadImg *im);

static void tad_scan_buf(const uint8_t *d, size_t len, TadSink sink, void *ud)
{
    size_t i = 0;
    while (i + 16 <= len) {
        const uint8_t *s = (const uint8_t *)memchr(d + i, 'S', len - 15 - i);
        uint32_t size, count, k;
        if (!s)
            break;
        i = (size_t)(s - d);
        if (i + 16 > len)
            break;
        if (memcmp(s, "SHPX", 4)) {
            i++;
            continue;
        }
        memcpy(&size, s + 4, 4);
        memcpy(&count, s + 8, 4);
        if (count == 0 || count > 4096 || size < 16 + 8 * count || size > len - i) {
            i += 4;
            continue;
        }
        for (k = 0; k < count; k++) {
            uint32_t off;
            const uint8_t *o;
            TadImg im;
            uint32_t dist, nbytes;
            memcpy(&off, s + 16 + 8 * k + 4, 4);
            if (off < 16 + 8 * count || (size_t)off + 16 > size)
                continue;
            o = s + off;
            im.code = o[0];
            dist = (uint32_t)o[1] | ((uint32_t)o[2] << 8) | ((uint32_t)o[3] << 16);
            im.w = (uint32_t)o[4] | ((uint32_t)o[5] << 8);
            im.h = (uint32_t)o[6] | ((uint32_t)o[7] << 8);
            im.pal = NULL;
            im.paln = 0;
            if (im.w == 0 || im.h == 0 || im.w > 4096 || im.h > 4096)
                continue;
            im.raw = o + 16;
            if (im.code == 0x7b) {
                const uint8_t *c;
                int step;
                if ((im.w & (im.w - 1)) || (im.h & (im.h - 1)))
                    continue;
                nbytes = im.w * im.h;
                if ((size_t)(im.raw - d) + nbytes > len)
                    continue;
                c = o + dist;
                for (step = 0; step < 64 && (size_t)(c - d) + 16 <= len; step++) {
                    uint32_t nd = (uint32_t)c[1] | ((uint32_t)c[2] << 8) | ((uint32_t)c[3] << 16);
                    if (c[0] == 0x2a) {
                        uint32_t pc = (uint32_t)c[4] | ((uint32_t)c[5] << 8);
                        if (pc && pc <= 256 && (size_t)(c - d) + 16 + (size_t)pc * 4 <= len) {
                            im.pal = c + 16;
                            im.paln = pc;
                        }
                        break;
                    }
                    if (!nd)
                        break;
                    c += nd;
                }
                if (!im.pal)
                    continue;
            } else if (im.code == 0x7d) {                /* A8R8G8B8, Morton order (the game's format 0x06) */
                if ((im.w & (im.w - 1)) || (im.h & (im.h - 1)))
                    continue;
                nbytes = im.w * im.h * 4;
                if ((size_t)(im.raw - d) + nbytes > len)
                    continue;
            } else if (im.code == 0x60 || im.code == 0x61) {
                nbytes = ((im.w + 3) / 4) * ((im.h + 3) / 4) * (im.code == 0x60 ? 8u : 16u);
                if ((size_t)(im.raw - d) + nbytes > len)
                    continue;
            } else
                continue;
            sink(ud, &im);
        }
        i += size;
    }
}

/* the texture's decoded pixels (malloc; NULL = none) and its dump name: hash and the game's format code */
static uint32_t *tad_decode(const TadImg *im, uint64_t *key, uint32_t *fmt, int want_pixels)
{
    uint32_t w = im->w, h = im->h, x, y;
    uint32_t *px = NULL;

    if (im->code == 0x7b || im->code == 0x7d) {      /* P8 (the name hash is the hash of the decoded pixels, texdec_pixel_hash) or A8R8G8B8 (raw hash) */
        uint32_t *xs = (uint32_t *)malloc(sizeof(uint32_t) * (w + h));
        uint32_t *ys = xs + w, dim[2], s, d, n = im->paln;
        uint64_t hh;
        px = (uint32_t *)malloc((size_t)w * h * 4);
        if (!xs || !px) {
            free(xs); free(px);
            return NULL;
        }
        for (x = 0; x < w; x++) {                    /* Xbox swizzle: x and y bits interleaved, bits beyond a dimension left out */
            uint32_t r = 0;
            d = 1;
            for (s = 1; s < (w > h ? w : h); s <<= 1) {
                if (s < w) {
                    if (x & s) r |= d;
                    d <<= 1;
                }
                if (s < h)
                    d <<= 1;
            }
            xs[x] = r;
        }
        for (y = 0; y < h; y++) {
            uint32_t r = 0;
            d = 1;
            for (s = 1; s < (w > h ? w : h); s <<= 1) {
                if (s < w)
                    d <<= 1;
                if (s < h) {
                    if (y & s) r |= d;
                    d <<= 1;
                }
            }
            ys[y] = r;
        }
        if (im->code == 0x7d) {
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                    memcpy(&px[(size_t)y * w + x], im->raw + (size_t)(xs[x] | ys[y]) * 4, 4);
            free(xs);
            *key = tad_hash_bytes(0xCBF29CE484222325ull, im->raw, (size_t)w * h * 4);
            *fmt = 0x06;
            if (!want_pixels) {
                free(px);
                return NULL;
            }
            return px;
        }
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                uint32_t idx = im->raw[xs[x] | ys[y]], c = 0;
                if (idx < n)
                    memcpy(&c, im->pal + (size_t)idx * 4, 4);
                else
                    memcpy(&c, im->pal, 4);
                px[(size_t)y * w + x] = c;
            }
        free(xs);
        hh = tad_hash_bytes(0x50384D4F44494E58ull, (const uint8_t *)px, (size_t)w * h * 4);
        dim[0] = w;
        dim[1] = h;
        *key = tad_hash_bytes(hh, (const uint8_t *)dim, 8);
        *fmt = 0x0B;
        if (!want_pixels) {
            free(px);
            return NULL;
        }
        return px;
    }
    {                                                /* DXT1 / DXT3: the name hash is the raw bytes' hash, the texture has no mips here */
        uint32_t bb = im->code == 0x60 ? 8u : 16u, bpr = (w + 3) / 4, bx, by, i, blk[16];
        *fmt = im->code == 0x60 ? 0x0Cu : 0x0Eu;
        *key = tad_hash_bytes(0xCBF29CE484222325ull, im->raw, (size_t)bpr * ((h + 3) / 4) * bb);
        if (!want_pixels)
            return NULL;
        px = (uint32_t *)malloc((size_t)w * h * 4);
        if (!px)
            return NULL;
        for (by = 0; by < h; by += 4)
            for (bx = 0; bx < w; bx += 4) {
                if (!d3d8_dxt_decode_block(im->raw + ((size_t)(by >> 2) * bpr + (bx >> 2)) * bb, *fmt, blk)) {
                    free(px);
                    return NULL;
                }
                for (i = 0; i < 16; i++) {
                    uint32_t pxx = bx + (i & 3), pyy = by + (i >> 2);
                    if (pxx < w && pyy < h)
                        px[(size_t)pyy * w + pxx] = blk[i];
                }
            }
        return px;
    }
}

static uint8_t *tad_read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = NULL;
    long sz;
    *n = 0;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (sz = ftell(f)) > 16 && sz < 400L * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0) {
        b = (uint8_t *)malloc((size_t)sz);
        if (b && fread(b, 1, (size_t)sz, f) == (size_t)sz)
            *n = (size_t)sz;
        else {
            free(b);
            b = NULL;
        }
    }
    fclose(f);
    return b;
}

/* ---- the index of every texture in the game's files (the draw hook asks it: "is this one in a game file?") ---- */
static char s_tad_root[MAX_PATH];                    /* ...\DATA */
static volatile LONG s_tad_root_set, s_tad_root_busy, s_tad_idx_started;
static uint64_t *s_tad_keys;
static size_t s_tad_nkeys, s_tad_cap;

static void tad_sink_index(void *ud, const TadImg *im)
{
    uint64_t key;
    uint32_t fmt;
    uint32_t *px = tad_decode(im, &key, &fmt, 0);
    (void)ud;
    free(px);
    if (s_tad_nkeys == s_tad_cap) {
        uint64_t *p = (uint64_t *)realloc(s_tad_keys, (s_tad_cap ? s_tad_cap * 2 : 4096) * sizeof *p);
        if (!p)
            return;
        s_tad_keys = p;
        s_tad_cap = s_tad_cap ? s_tad_cap * 2 : 4096;
    }
    s_tad_keys[s_tad_nkeys++] = key;
}

typedef struct { char dir[MAX_PATH]; int written, had; } TadOut;

static void tad_sink_write(void *ud, const TadImg *im)
{
    TadOut *o = (TadOut *)ud;
    uint64_t key;
    uint32_t fmt, *px;
    char path[MAX_PATH + 64];
    if (im->code != 0x7b) {                          /* DXT: the name needs no decode, so a file already there costs nothing */
        px = tad_decode(im, &key, &fmt, 0);
        snprintf(path, sizeof path, "%s\\%016llx_%ux%u_f%02x.%s", o->dir, (unsigned long long)key, im->w, im->h, fmt,
                 s_dump_dds ? "dds" : "png");
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
            o->had++;
            return;
        }
        px = tad_decode(im, &key, &fmt, 1);
    } else {
        px = tad_decode(im, &key, &fmt, 1);
        snprintf(path, sizeof path, "%s\\%016llx_%ux%u_f%02x.%s", o->dir, (unsigned long long)key, im->w, im->h, fmt,
                 s_dump_dds ? "dds" : "png");
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
            free(px);
            o->had++;
            return;
        }
    }
    if (px && dump_out(path, px, im->w, im->h))
        o->written++;
    free(px);
}

static void tad_scan_file(const char *path, TadSink sink, void *ud)
{
    size_t n;
    uint8_t *b = tad_read_file(path, &n);
    if (!b)
        return;
    tad_scan_buf(b, n, sink, ud);
    free(b);
}

/* every file of a folder with one of two extensions (the shared art: *.xsh / *.viv) */
static void tad_scan_folder(const char *dir, TadSink sink, void *ud)
{
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH + 8], p[MAX_PATH + 64];
    HANDLE h;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        const char *dot = strrchr(fd.cFileName, '.');
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !dot)
            continue;
        if (_stricmp(dot, ".xsh") && _stricmp(dot, ".viv"))
            continue;
        snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
        tad_scan_file(p, sink, ud);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* a level folder's two texture files */
static void tad_scan_level(const char *levdir, TadSink sink, void *ud)
{
    char p[MAX_PATH + 32];
    snprintf(p, sizeof p, "%s\\level_a.str", levdir);
    tad_scan_file(p, sink, ud);
    snprintf(p, sizeof p, "%s\\loading.viv", levdir);
    tad_scan_file(p, sink, ud);
}

static void tad_scan_shared(TadSink sink, void *ud)
{
    char p[MAX_PATH + 32];
    snprintf(p, sizeof p, "%s\\SHARED\\UI\\FE", s_tad_root);
    tad_scan_folder(p, sink, ud);
    snprintf(p, sizeof p, "%s\\LOADING", s_tad_root);
    tad_scan_folder(p, sink, ud);
}

/* calls cb(levdir, code) for every <DATA>\<episode>\<code>\level_a.str */
static void tad_each_level(void (*cb)(const char *levdir, const char *code, void *ud), void *ud)
{
    WIN32_FIND_DATAA e1, e2;
    char pat[MAX_PATH + 8], ep[MAX_PATH + 16], lv[MAX_PATH + 32], f[MAX_PATH + 48];
    HANDLE h1, h2;
    snprintf(pat, sizeof pat, "%s\\*", s_tad_root);
    h1 = FindFirstFileA(pat, &e1);
    if (h1 == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!(e1.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || e1.cFileName[0] == '.')
            continue;
        snprintf(ep, sizeof ep, "%s\\%s", s_tad_root, e1.cFileName);
        snprintf(pat, sizeof pat, "%s\\*", ep);
        h2 = FindFirstFileA(pat, &e2);
        if (h2 == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(e2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || e2.cFileName[0] == '.')
                continue;
            snprintf(lv, sizeof lv, "%s\\%s", ep, e2.cFileName);
            snprintf(f, sizeof f, "%s\\level_a.str", lv);
            if (GetFileAttributesA(f) != INVALID_FILE_ATTRIBUTES)
                cb(lv, e2.cFileName, ud);
        } while (FindNextFileA(h2, &e2));
        FindClose(h2);
    } while (FindNextFileA(h1, &e1));
    FindClose(h1);
}

static int tad_cmp64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void tad_index_level(const char *levdir, const char *code, void *ud)
{
    (void)code;
    tad_scan_level(levdir, tad_sink_index, ud);
}

static DWORD WINAPI tad_index_thread(LPVOID unused)
{
    size_t i, m = 0;
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    tad_each_level(tad_index_level, NULL);
    tad_scan_shared(tad_sink_index, NULL);
    if (s_tad_nkeys) {
        qsort(s_tad_keys, s_tad_nkeys, sizeof *s_tad_keys, tad_cmp64);
        for (i = 0; i < s_tad_nkeys; i++)
            if (!m || s_tad_keys[m - 1] != s_tad_keys[i])
                s_tad_keys[m++] = s_tad_keys[i];
        s_tad_nkeys = m;
    }
    fprintf(stderr, "  [TEXMOD] dump index: %u distinct textures in the game files\n", (unsigned)s_tad_nkeys);
    fflush(stderr);
    SetEvent(s_tad_ready);
    return 0;
}

static int tad_known(uint64_t key)
{
    size_t lo = 0, hi;
    if (!s_tad_idx_started)
        return 0;
    WaitForSingleObject(s_tad_ready, 120000);
    hi = s_tad_nkeys;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (s_tad_keys[mid] < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < s_tad_nkeys && s_tad_keys[lo] == key;
}

/* ---- the level / shared extraction (worker threads, once per level and once for the shared art per run) ---- */
static volatile LONG s_tad_shared_done;
static char s_tad_done[64][32];
static volatile LONG s_tad_ndone;

static DWORD WINAPI tad_level_thread(LPVOID arg)
{
    char *levdir = (char *)arg, code[32];
    const char *b = strrchr(levdir, '\\');
    TadOut o;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    snprintf(code, sizeof code, "%s", b ? b + 1 : levdir);
    tad_level_dir(code, o.dir, sizeof o.dir);
    CreateDirectoryA(o.dir, NULL);
    o.written = o.had = 0;
    tad_scan_level(levdir, tad_sink_write, &o);
    fprintf(stderr, "  [TEXMOD] dump %s: %d new, %d already there\n", o.dir, o.written, o.had);
    fflush(stderr);
    if (!InterlockedCompareExchange(&s_tad_shared_done, 1, 0)) {
        snprintf(o.dir, sizeof o.dir, "%s\\_Shared (HUD, menus, loading screens)", s_dump_dir);
        CreateDirectoryA(o.dir, NULL);
        o.written = o.had = 0;
        tad_scan_shared(tad_sink_write, &o);
        fprintf(stderr, "  [TEXMOD] dump %s: %d new, %d already there\n", o.dir, o.written, o.had);
        fflush(stderr);
    }
    free(levdir);
    return 0;
}

/* "Extract all textures" (Recomp Settings): every level and the shared art in one go, no need to play each mission. Same writer
 * as the per-level extraction, so a level already written is only checked, not written again. */
static volatile LONG s_all_state, s_all_done, s_all_total, s_all_written;   /* state: 0 idle, 1 running, 2 finished */

static void tad_count_cb(const char *levdir, const char *code, void *ud)
{
    (void)levdir; (void)code; (void)ud;
    s_all_total++;
}

static void tad_all_cb(const char *levdir, const char *code, void *ud)
{
    TadOut o;
    (void)ud;
    tad_level_dir(code, o.dir, sizeof o.dir);
    CreateDirectoryA(o.dir, NULL);
    o.written = o.had = 0;
    tad_scan_level(levdir, tad_sink_write, &o);
    fprintf(stderr, "  [TEXMOD] extract %s: %d new, %d already there\n", o.dir, o.written, o.had);
    s_all_written += o.written;
    s_all_done++;
}

static DWORD WINAPI tad_all_thread(LPVOID unused)
{
    TadOut o;
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    tad_each_level(tad_count_cb, NULL);
    s_all_total++;                                   /* the shared art counts as one more step */
    tad_each_level(tad_all_cb, NULL);
    snprintf(o.dir, sizeof o.dir, "%s\\_Shared (HUD, menus, loading screens)", s_dump_dir);
    CreateDirectoryA(o.dir, NULL);
    o.written = o.had = 0;
    tad_scan_shared(tad_sink_write, &o);
    fprintf(stderr, "  [TEXMOD] extract %s: %d new, %d already there\n", o.dir, o.written, o.had);
    s_all_written += o.written;
    s_all_done++;
    fprintf(stderr, "  [TEXMOD] extract all: %ld steps, %ld new files\n", (long)s_all_done, (long)s_all_written);
    fflush(stderr);
    s_all_state = 2;
    return 0;
}

/* 0 = could not start (the data folder is not known yet, or it is already running), 1 = started */
int icon_swap_dump_all(int as_dds)
{
    HANDLE t;
    if (!s_tad_root_set || InterlockedCompareExchange(&s_all_state, 1, 0) == 1)
        return 0;
    if (!s_dump_dir[0]) {
        snprintf(s_dump_dir, sizeof s_dump_dir, "tex_dump");
        CreateDirectoryA(s_dump_dir, NULL);
    }
    s_dump_dds = as_dds;
    s_all_done = s_all_total = s_all_written = 0;
    s_all_state = 1;
    t = CreateThread(NULL, 0, tad_all_thread, NULL, 0, NULL);
    if (!t) {
        s_all_state = 0;
        return 0;
    }
    CloseHandle(t);
    return 1;
}

/* 0 idle, 1 running, 2 finished; steps done / total (levels + the shared art), new files written */
int icon_swap_dump_all_status(int *done, int *total, int *written)
{
    if (done) *done = (int)s_all_done;
    if (total) *total = (int)s_all_total;
    if (written) *written = (int)s_all_written;
    return (int)s_all_state;
}

/* kernel_file.c: every file the game opens. The first path under ...\DATA\ names the game's data folder (always noted: the
 * "Extract all textures" row needs it); with the dump on, the index of what the game files hold is built from it and a
 * level_a.str starts that level's extraction. */
void icon_swap_dump_path(const wchar_t *p)
{
    const wchar_t *d, *ls;
    int on;
    if (!p)
        return;
    on = dump_init();
    if (s_tad_root_set && !on)
        return;
    for (d = p; *d; d++)
        if ((d[0] == L'\\' || d[0] == L'/') && !_wcsnicmp(d + 1, L"DATA", 4) && (d[5] == L'\\' || d[5] == L'/'))
            break;
    if (!*d)
        return;
    if (!s_tad_root_set && !InterlockedCompareExchange(&s_tad_root_busy, 1, 0)) {
        int rn = WideCharToMultiByte(CP_ACP, 0, p, (int)(d + 5 - p), s_tad_root, MAX_PATH - 1, NULL, NULL);
        if (rn <= 0) {
            s_tad_root_busy = 0;
            return;
        }
        s_tad_root[rn] = 0;
        InterlockedExchange(&s_tad_root_set, 1);
    }
    if (!on || !s_tad_root_set)
        return;
    if (!InterlockedCompareExchange(&s_tad_idx_started, 1, 0)) {
        HANDLE t = CreateThread(NULL, 0, tad_index_thread, NULL, 0, NULL);
        if (t)
            CloseHandle(t);
        else
            SetEvent(s_tad_ready);
    }
    ls = wcsstr(d, L"level_a.str");
    if (ls && ls > d + 6 && (ls[-1] == L'\\' || ls[-1] == L'/')) {
        char lev[MAX_PATH], code[32];
        int n = WideCharToMultiByte(CP_ACP, 0, p, (int)(ls - 1 - p), lev, MAX_PATH - 1, NULL, NULL), i;
        const char *b;
        LONG slot;
        if (n <= 0)
            return;
        lev[n] = 0;
        b = strrchr(lev, '\\');
        snprintf(code, sizeof code, "%s", b ? b + 1 : lev);
        for (i = 0; i < (int)s_tad_ndone; i++)
            if (!_stricmp(s_tad_done[i], code))
                return;                              /* this level is already written (or being written) this run */
        slot = InterlockedIncrement(&s_tad_ndone) - 1;
        if (slot >= 64)
            return;
        snprintf(s_tad_done[slot], sizeof s_tad_done[slot], "%s", code);
        {
            char *arg = _strdup(lev);
            HANDLE t = arg ? CreateThread(NULL, 0, tad_level_thread, arg, 0, NULL) : NULL;
            if (t)
                CloseHandle(t);
            else
                free(arg);
        }
    }
}

/* the air strike capture tool (nv2a_pb_exec.c texcap): one picture to one path, whatever its size */
int icon_swap_save_png(const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    return argb && w && h && png_write(path, argb, w, h);
}

/* Draw hook (executor thread): a texture the game uploads that NO game file contains (made while playing, e.g. generated
 * pictures) goes to "_Runtime". Everything that is in a game file is written by the extraction above, in its own level folder. */
void icon_swap_dump(const uint32_t *argb, uint32_t w, uint32_t h, uint32_t fmt, uint64_t hash)
{
    static uint64_t seen[4096];
    static int count, made_dir;
    uint32_t k;
    char path[MAX_PATH + 64];

    if (!dump_init() || !argb || w < 8 || h < 8 || w > 1024 || h > 1024 || count >= 2000)
        return;
    if (g_movie_last_tick && GetTickCount() - g_movie_last_tick < 1500u)
        return;                                      /* a movie is playing: its frames are not textures */
    if (tad_known(hash))
        return;                                      /* in a game file: its level's extraction has it */
    k = (uint32_t)(hash ^ (hash >> 32) ^ (w * 31u + h)) & 4095u;
    while (seen[k]) {                                /* only unknown hashes get here; count < 2000 keeps the table under half full */
        if (seen[k] == (hash | 1ull))
            return;
        k = (k + 1) & 4095u;
    }
    seen[k] = hash | 1ull;
    count++;
    snprintf(path, sizeof path, "%s\\_Runtime (not in any game file)", s_dump_dir);
    if (!made_dir) {
        CreateDirectoryA(path, NULL);
        made_dir = 1;
    }
    snprintf(path, sizeof path, "%s\\_Runtime (not in any game file)\\%016llx_%ux%u_f%02x.%s", s_dump_dir,
             (unsigned long long)hash, w, h, fmt, s_dump_dds ? "dds" : "png");
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
        return;
    dump_out(path, argb, w, h);
}

/* ---- texture mods: mods\textures\<hash16>*.png replaces the texture with that hash --------------- */

typedef struct { uint64_t hash; char path[MAX_PATH]; } ModTex;
static ModTex *s_mt;
static int s_mt_n, s_mt_cap, s_mt_init;

/* MATERIAL MAPS live next to the replacement pictures, told apart by a suffix on the name: <hash16>[_anything]_<h|n|r|e|m>.<ext>
 * (h height, n normal, r rough, e emissive, m metallic; the whole word, _normal, _rough ..., works too). The same walk reads both:
 * texmod_scan_dir(dir, 0) takes the plain pictures and skips the maps, texmod_scan_dir(dir, 1) takes only the maps. */
typedef struct { uint64_t hash; int kind; char path[MAX_PATH]; } PbrFile;
static PbrFile *s_pf;
static int s_pf_n, s_pf_cap, s_pf_init;
static const char *const k_pbr_kind[5] = { "height", "normal", "rough", "emissive", "metallic" };

/* the kind (0..4) a file name asks for with its last "_token", or -1 for a plain picture; the name starts with 16 hex digits */
static int pbr_suffix_kind(const char *n, const char *dot)
{
    const char *us = NULL, *p;
    size_t len;
    int k;
    for (p = n + 16; p < dot; p++)
        if (*p == '_')
            us = p;
    if (!us)
        return -1;
    len = (size_t)(dot - us - 1);
    if (len == 1) {
        char c = us[1] | 0x20;                       /* lower case */
        return c == 'h' ? 0 : c == 'n' ? 1 : c == 'r' ? 2 : c == 'e' ? 3 : c == 'm' ? 4 : -1;
    }
    for (k = 0; k < 5; k++)
        if (len == strlen(k_pbr_kind[k]) && !_strnicmp(us + 1, k_pbr_kind[k], len))
            return k;
    return -1;
}

static void texmod_scan_dir(const char *dir, int maps)
{
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH + 8];
    HANDLE h;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        const char *n = fd.cFileName, *dot = strrchr(n, '.');
        uint64_t hv = 0;
        int i, ok = 1, found = -1, mk;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n[0] != '.') {
            char subd[MAX_PATH + 16];                /* per-level folders (mods\textures\1_2\...) are scanned too */
            snprintf(subd, sizeof subd, "%s\\%s", dir, n);
            texmod_scan_dir(subd, maps);
            continue;
        }
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !dot)
            continue;
        if (_stricmp(dot, ".png") && _stricmp(dot, ".tga") && _stricmp(dot, ".bmp") && _stricmp(dot, ".jpg")
            && _stricmp(dot, ".dds"))
            continue;
        for (i = 0; i < 16 && ok; i++) {
            char c = n[i];
            if (c >= '0' && c <= '9') hv = hv * 16 + (uint64_t)(c - '0');
            else if (c >= 'a' && c <= 'f') hv = hv * 16 + (uint64_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') hv = hv * 16 + (uint64_t)(c - 'A' + 10);
            else ok = 0;
        }
        if (!ok)
            continue;
        mk = pbr_suffix_kind(n, dot);
        if (maps != (mk >= 0))
            continue;                                /* the plain walk never takes a map as a picture, the map walk takes nothing else */
        if (maps) {
            for (i = 0; i < s_pf_n; i++)
                if (s_pf[i].hash == hv && s_pf[i].kind == mk)
                    found = i;
            if (found < 0) {
                if (s_pf_n == s_pf_cap) {
                    PbrFile *p = (PbrFile *)realloc(s_pf, (size_t)(s_pf_cap ? s_pf_cap * 2 : 64) * sizeof *p);
                    if (!p)
                        break;
                    s_pf = p;
                    s_pf_cap = s_pf_cap ? s_pf_cap * 2 : 64;
                }
                found = s_pf_n++;
            }
            s_pf[found].hash = hv;                   /* the same rule as the pictures: a later folder replaces an earlier one */
            s_pf[found].kind = mk;
            snprintf(s_pf[found].path, MAX_PATH, "%s\\%s", dir, n);
            continue;
        }
        for (i = 0; i < s_mt_n; i++)
            if (s_mt[i].hash == hv)
                found = i;
        if (found < 0) {
            if (s_mt_n == s_mt_cap) {
                ModTex *p = (ModTex *)realloc(s_mt, (size_t)(s_mt_cap ? s_mt_cap * 2 : 256) * sizeof *p);
                if (!p)
                    break;
                s_mt = p;
                s_mt_cap = s_mt_cap ? s_mt_cap * 2 : 256;
            }
            found = s_mt_n++;
        }
        s_mt[found].hash = hv;                       /* a later folder replaces an earlier one */
        snprintf(s_mt[found].path, MAX_PATH, "%s\\%s", dir, n);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* mods\textures, then every pack mods\<pack>\textures by name; maps = 0 reads the pictures, 1 the material maps */
static void mods_scan_all(const char *root, int maps)
{
    char sub[MAX_PATH + 16], pat[MAX_PATH + 8];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(sub, sizeof sub, "%s\\recomp\\trees", root);
    texmod_scan_dir(sub, maps);                      /* our trees (mods\recomp\trees\<level folder>); first, so a player's own pictures win */
    snprintf(sub, sizeof sub, "%s\\recomp\\textures", root);
    texmod_scan_dir(sub, maps);                      /* the port's own pictures and height maps; mods\textures is left to the player, whose files win */
    snprintf(sub, sizeof sub, "%s\\textures", root);
    texmod_scan_dir(sub, maps);                      /* mods\textures */
    snprintf(pat, sizeof pat, "%s\\*", root);
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.' &&
                _stricmp(fd.cFileName, "recomp")) {  /* recomp was read above; as a pack it would beat the player's pictures */
                snprintf(sub, sizeof sub, "%s\\%s\\textures", root, fd.cFileName);
                texmod_scan_dir(sub, maps);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
}

static void tma_preload_from_file(const char *root);   /* below: the async picture loader */

static void texmod_init(void)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char root[MAX_PATH];

    s_mt_init = 1;
    if (e && e[0] == '0')
        return;
    snprintf(root, sizeof root, "%s", d && d[0] ? d : "mods");
    mods_scan_all(root, 0);
    if (s_mt_n) {
        fprintf(stderr, "  [TEXMOD] %d replacement texture(s) found under %s\n", s_mt_n, root);
        fflush(stderr);
        tma_preload_from_file(root);
    }
}

typedef struct { UINT w, h; INT stride; INT fmt; void *scan0; UINT_PTR reserved; } tm_bitmapdata;
typedef struct { INT x, y, w, h; } tm_rect;
typedef struct { UINT32 version; void *callback; BOOL no_thread; BOOL no_codecs; } tm_startup;

/* DDS read from the file itself, first. Windows' own DDS codec (WIC) reads DXT1/DXT3/DXT5 but refuses uncompressed
 * files and BC4-BC7 (checked on this machine with real files), so: uncompressed 24/32-bit RGB(A) with masks, and
 * DXT1/DXT3/DXT5 (BC1-BC3), BC4, BC5, BC7, with the old or the DX10 header, first level only. Returns malloc'ed
 * 0xAARRGGBB, or NULL for any other format (BC6H: tm_load_picture then tries WIC). */
static uint32_t dds_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* a channel of `width` bits (1..32) taken to 8 bits */
static uint32_t dds_chan8(uint32_t v, uint32_t width)
{
    uint32_t maxv;
    if (width >= 8)
        return v >> (width - 8);
    maxv = (1u << width) - 1u;
    return (v * 255u + maxv / 2u) / maxv;
}

#define DDS_BC4 0x104u                  /* block codes beyond the DXT ones (0x0C/0x0E/0x0F) that d3d8_dxt_decode_block knows */
#define DDS_BC5 0x105u
#define DDS_BC7 0x107u

static uint32_t *tm_dds_native(const char *path, uint32_t *out_w, uint32_t *out_h)
{
    FILE *f;
    uint8_t *file = NULL;
    uint32_t *px = NULL;
    long size;
    uint32_t w, h, pf_flags, fourcc, bits = 0, bpp, off, fmt = 0, bb, bw, bh, bx, by, x, y, i, k;
    uint32_t m[4] = { 0, 0, 0, 0 }, shift[4] = { 0, 0, 0, 0 }, width[4] = { 0, 0, 0, 0 }, c[4];

    f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 128 || size > 64L * 1024 * 1024
        || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    file = (uint8_t *)malloc((size_t)size);
    if (!file || fread(file, 1, (size_t)size, f) != (size_t)size) {
        free(file);
        fclose(f);
        return NULL;
    }
    fclose(f);

    if (memcmp(file, "DDS ", 4) != 0 || dds_get32(file + 4) != 124 || dds_get32(file + 76) != 32)
        goto fail;
    h = dds_get32(file + 12);
    w = dds_get32(file + 16);
    if (w < 1 || h < 1 || w > 4096 || h > 4096)
        goto fail;
    pf_flags = dds_get32(file + 80);
    fourcc = dds_get32(file + 84);
    bits = dds_get32(file + 88);
    m[0] = dds_get32(file + 92);
    m[1] = dds_get32(file + 96);
    m[2] = dds_get32(file + 100);
    m[3] = dds_get32(file + 104);
    off = 128;
    if (pf_flags & 0x4u) {                                          /* a FourCC */
        if (fourcc == 0x30315844u) {                                /* 'DX10': the format is in the next 20 bytes */
            uint32_t dxgi;
            if (size < 148)
                goto fail;
            dxgi = dds_get32(file + 128);
            off = 148;
            switch (dxgi) {
            case 71: case 72: fmt = 0x0C; break;                    /* BC1 */
            case 74: case 75: fmt = 0x0E; break;                    /* BC2 */
            case 77: case 78: fmt = 0x0F; break;                    /* BC3 */
            case 79: case 80: fmt = DDS_BC4; break;                 /* BC4 (unorm) */
            case 82: case 83: fmt = DDS_BC5; break;                 /* BC5 (unorm) */
            case 97: case 98: case 99: fmt = DDS_BC7; break;        /* BC7 (typeless, unorm, sRGB) */
            case 87: case 88: case 91: case 93:                     /* B8G8R8A8 / B8G8R8X8 */
                bits = 32;
                m[0] = 0x00FF0000u; m[1] = 0x0000FF00u; m[2] = 0x000000FFu;
                m[3] = (dxgi == 88 || dxgi == 93) ? 0u : 0xFF000000u;
                break;
            case 28: case 29:                                       /* R8G8B8A8 */
                bits = 32;
                m[0] = 0x000000FFu; m[1] = 0x0000FF00u; m[2] = 0x00FF0000u; m[3] = 0xFF000000u;
                break;
            default:
                goto fail;                                          /* BC6H and the rest */
            }
        } else if (fourcc == 0x31545844u) {                         /* 'DXT1' */
            fmt = 0x0C;
        } else if (fourcc == 0x32545844u || fourcc == 0x33545844u) {    /* 'DXT2', 'DXT3' */
            fmt = 0x0E;
        } else if (fourcc == 0x34545844u || fourcc == 0x35545844u) {    /* 'DXT4', 'DXT5' */
            fmt = 0x0F;
        } else if (fourcc == 0x31495441u || fourcc == 0x55344342u) {    /* 'ATI1', 'BC4U' */
            fmt = DDS_BC4;
        } else if (fourcc == 0x32495441u || fourcc == 0x55354342u) {    /* 'ATI2', 'BC5U' */
            fmt = DDS_BC5;
        } else {
            goto fail;                                              /* the rest */
        }
    } else if (!(pf_flags & 0x40u)) {
        goto fail;                                                  /* no FourCC and not RGB */
    }

    if (fmt) {
        bb = (fmt == 0x0C || fmt == DDS_BC4) ? 8u : 16u;
        bw = (w + 3u) / 4u;
        bh = (h + 3u) / 4u;
        if ((uint64_t)off + (uint64_t)bw * bh * bb > (uint64_t)size)
            goto fail;
        px = (uint32_t *)malloc((size_t)w * h * 4u);
        if (!px)
            goto fail;
        for (by = 0; by < bh; by++)
            for (bx = 0; bx < bw; bx++) {
                uint32_t blk[16];
                const uint8_t *src = file + off + ((size_t)by * bw + bx) * bb;
                if (fmt == DDS_BC7) {
                    bcdec_bc7(src, blk, 16);                        /* RGBA bytes -> 0xAABBGGRR, swap R and B below */
                    for (i = 0; i < 16; i++)
                        blk[i] = (blk[i] & 0xFF00FF00u) | ((blk[i] & 0xFFu) << 16) | ((blk[i] >> 16) & 0xFFu);
                } else if (fmt == DDS_BC4) {
                    uint8_t r[16];
                    bcdec_bc4(src, r, 4);
                    for (i = 0; i < 16; i++)
                        blk[i] = 0xFF000000u | ((uint32_t)r[i] * 0x010101u);
                } else if (fmt == DDS_BC5) {
                    uint8_t rg[32];
                    bcdec_bc5(src, rg, 8);
                    for (i = 0; i < 16; i++) {                      /* normal map: blue = the z that makes a unit vector */
                        float nx = rg[i * 2] / 127.5f - 1.0f, ny = rg[i * 2 + 1] / 127.5f - 1.0f;
                        float nz2 = 1.0f - nx * nx - ny * ny, nz = nz2 > 0.0f ? sqrtf(nz2) : 0.0f;
                        blk[i] = 0xFF000000u | ((uint32_t)rg[i * 2] << 16) | ((uint32_t)rg[i * 2 + 1] << 8)
                                 | (uint32_t)(nz * 127.5f + 127.5f);
                    }
                } else {
                    d3d8_dxt_decode_block(src, fmt, blk);
                }
                for (i = 0; i < 16; i++) {
                    x = bx * 4u + (i & 3u);
                    y = by * 4u + (i >> 2);
                    if (x < w && y < h)
                        px[(size_t)y * w + x] = blk[i];
                }
            }
    } else {
        if (bits != 32 && bits != 24)
            goto fail;
        bpp = bits / 8u;
        if ((uint64_t)off + (uint64_t)w * h * bpp > (uint64_t)size)
            goto fail;
        for (k = 0; k < 4; k++) {
            if (!m[k])
                continue;
            while (!((m[k] >> shift[k]) & 1u))
                shift[k]++;
            for (i = m[k]; i; i &= i - 1u)
                width[k]++;
        }
        px = (uint32_t *)malloc((size_t)w * h * 4u);
        if (!px)
            goto fail;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                const uint8_t *q = file + off + ((size_t)y * w + x) * bpp;
                uint32_t v = 0;
                for (k = 0; k < bpp; k++)
                    v |= (uint32_t)q[k] << (8 * k);
                for (k = 0; k < 4; k++)                             /* masks in R, G, B, A order */
                    c[k] = m[k] ? dds_chan8((v & m[k]) >> shift[k], width[k]) : (k == 3 ? 255u : 0u);
                px[(size_t)y * w + x] = (c[3] << 24) | (c[0] << 16) | (c[1] << 8) | c[2];
            }
    }
    free(file);
    *out_w = w;
    *out_h = h;
    return px;

fail:
    free(file);
    free(px);
    return NULL;
}

/* DDS through WIC: the fallback after tm_dds_native (BC4-BC7 on Windows builds that read them). The first picture,
 * straight-alpha BGRA. The GUIDs are the public ones; a wrong one only makes the picture fail to load. */
static __declspec(thread) int tm_com;

/* A spin lock for the one-time library set-up of the picture loaders (executor thread and texmod workers). */
static volatile LONG s_tm_spin;
static void tm_lock(void)   { while (InterlockedCompareExchange(&s_tm_spin, 1, 0)) Sleep(0); }
static void tm_unlock(void) { InterlockedExchange(&s_tm_spin, 0); }

static uint32_t *tm_load_dds(const char *path, uint32_t *out_w, uint32_t *out_h)
{
    typedef HRESULT (WINAPI *init_fn)(LPVOID, DWORD);
    typedef HRESULT (WINAPI *create_fn)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);
    static HMODULE ole;
    static init_fn co_init;
    static create_fn co_create;
    static const GUID clsid_wic = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
    static const GUID iid_wic = { 0xec5ec8a9, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 } };
    static const GUID fmt_bgra = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f } };
    WCHAR wide[MAX_PATH], full[MAX_PATH];
    IWICImagingFactory *fac = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    UINT w = 0, h = 0;
    uint32_t *px = NULL;

    tm_lock();                                       /* the texmod workers load pictures too */
    if (!ole) {
        HMODULE m = LoadLibraryExA("ole32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (m) {
            co_init = (init_fn)GetProcAddress(m, "CoInitializeEx");
            co_create = (create_fn)GetProcAddress(m, "CoCreateInstance");
            ole = m;
        }
    }
    tm_unlock();
    if (!ole)
        return NULL;
    if (!co_init || !co_create)
        return NULL;
    if (!tm_com) {
        co_init(NULL, 0);                            /* COINIT_MULTITHREADED */
        tm_com = 1;
    }
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH)
        || !GetFullPathNameW(wide, MAX_PATH, full, NULL))
        return NULL;
    if (FAILED(co_create(&clsid_wic, NULL, CLSCTX_INPROC_SERVER, &iid_wic, (void **)&fac)) || !fac)
        return NULL;
    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(fac, full, NULL, GENERIC_READ,
                                                               WICDecodeMetadataCacheOnDemand, &dec))
        && SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &frame))
        && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(fac, &conv))
        && SUCCEEDED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &fmt_bgra,
                                                    WICBitmapDitherTypeNone, NULL, 0.0,
                                                    WICBitmapPaletteTypeCustom))
        && SUCCEEDED(IWICFormatConverter_GetSize(conv, &w, &h))
        && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
        px = (uint32_t *)malloc((size_t)w * h * 4);
        if (px && FAILED(IWICFormatConverter_CopyPixels(conv, NULL, w * 4, w * h * 4, (BYTE *)px))) {
            free(px);
            px = NULL;
        }
    }
    if (conv)
        IUnknown_Release(conv);
    if (frame)
        IUnknown_Release(frame);
    if (dec)
        IUnknown_Release(dec);
    IUnknown_Release(fac);
    if (px) {
        *out_w = w;
        *out_h = h;
    }
    return px;
}

/* DAMAGE DIRECTION style: the HUD sheet (hash eb0d3f9abd2b0110) with the damage-direction cell redrawn from the picture the player chose
 * (mods\recomp\screenfx\hit\*.png, game_hitstyle_path). tm_load_picture answers the pseudo path "@hudhit" with that composed sheet. */
#define HUDHIT_HASH 0xEB0D3F9ABD2B0110ULL
extern int game_hitstyle_opacity_get(void);
extern const char *game_hitstyle_path(void);                      /* mygame hit_style.c: NULL = the game's own arcs */
static uint32_t *hudhit_compose(uint32_t *ow, uint32_t *oh);
/* straight-alpha 0xAARRGGBB, malloc'ed, or NULL; any format GDI+ reads, DDS through WIC */
static uint32_t *tm_load_picture(const char *path, uint32_t *out_w, uint32_t *out_h)
{
    if (path && !strcmp(path, "@hudhit"))
        return hudhit_compose(out_w, out_h);
    typedef int (WINAPI *startup_fn)(ULONG_PTR *, const tm_startup *, void *);
    typedef int (WINAPI *fromfile_fn)(const WCHAR *, void **);
    typedef int (WINAPI *dim_fn)(void *, UINT *);
    typedef int (WINAPI *lock_fn)(void *, const tm_rect *, UINT, INT, tm_bitmapdata *);
    typedef int (WINAPI *unlock_fn)(void *, tm_bitmapdata *);
    typedef int (WINAPI *dispose_fn)(void *);
    static ULONG_PTR token;
    static HMODULE gp;
    static startup_fn startup;
    static fromfile_fn fromfile;
    static dim_fn get_w, get_h;
    static lock_fn lock;
    static unlock_fn unlock;
    static dispose_fn dispose;
    WCHAR wide[MAX_PATH], full[MAX_PATH];
    tm_startup su;
    void *bmp = NULL;
    UINT w = 0, h = 0, y;
    tm_rect rc;
    tm_bitmapdata bd;
    uint32_t *px = NULL;
    const char *dot = strrchr(path, '.');

    if (dot && !_stricmp(dot, ".dds")) {
        uint32_t *dx = tm_dds_native(path, out_w, out_h);
        return dx ? dx : tm_load_dds(path, out_w, out_h);
    }
    tm_lock();                                       /* set-up once, whichever thread comes first */
    if (!gp) {
        HMODULE m = LoadLibraryExA("gdiplus.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (m) {
            startup  = (startup_fn)GetProcAddress(m, "GdiplusStartup");
            fromfile = (fromfile_fn)GetProcAddress(m, "GdipCreateBitmapFromFile");
            get_w    = (dim_fn)GetProcAddress(m, "GdipGetImageWidth");
            get_h    = (dim_fn)GetProcAddress(m, "GdipGetImageHeight");
            lock     = (lock_fn)GetProcAddress(m, "GdipBitmapLockBits");
            unlock   = (unlock_fn)GetProcAddress(m, "GdipBitmapUnlockBits");
            dispose  = (dispose_fn)GetProcAddress(m, "GdipDisposeImage");
            gp = m;
        }
    }
    if (gp && startup && !token) {
        memset(&su, 0, sizeof su);
        su.version = 1;
        if (startup(&token, &su, NULL) != 0)
            token = 0;
    }
    tm_unlock();
    if (!token || !fromfile || !get_w || !get_h || !lock || !unlock || !dispose)
        return NULL;
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH)
        || !GetFullPathNameW(wide, MAX_PATH, full, NULL))
        return NULL;
    if (fromfile(full, &bmp) != 0 || !bmp)
        return NULL;
    get_w(bmp, &w);
    get_h(bmp, &h);
    if (w > 0 && h > 0 && w <= 8192 && h <= 8192) {
        rc.x = 0; rc.y = 0; rc.w = (INT)w; rc.h = (INT)h;
        memset(&bd, 0, sizeof bd);
        /* ImageLockModeRead, PixelFormat32bppARGB (not premultiplied) */
        if (lock(bmp, &rc, 1u, 0x0026200A, &bd) == 0) {
            px = (uint32_t *)malloc((size_t)w * h * sizeof(uint32_t));
            if (px)
                for (y = 0; y < h; y++)
                    memcpy(px + (size_t)y * w, (const BYTE *)bd.scan0 + (ptrdiff_t)y * bd.stride,
                           (size_t)w * sizeof(uint32_t));
            unlock(bmp, &bd);
        }
    }
    dispose(bmp);
    *out_w = w;
    *out_h = h;
    return px;
}

static uint32_t *hudhit_compose(uint32_t *ow, uint32_t *oh)
{
    const char *base = NULL, *sty = game_hitstyle_path();
    uint32_t bw = 0, bh = 0, sw = 0, sh = 0, *bp, *sp;
    int i, x, y, cx0, cy0, cx1, cy1, cw, ch, dx0, dy0, dw, dh, opa;
    float k;
    if (!sty)
        return NULL;
    for (i = s_mt_n - 1; i >= 0; i--)
        if (s_mt[i].hash == HUDHIT_HASH) {
            base = s_mt[i].path;
            break;
        }
    if (!base)
        return NULL;
    bp = tm_load_picture(base, &bw, &bh);
    if (!bp || !bw || !bh) {
        free(bp);
        return NULL;
    }
    *ow = bw;
    *oh = bh;
    k = (float)bw / 256.0f;                                      /* the HUD sheet is 256 px in the game's data, hudart2.xml: hit_indicator 173,76 - 256,133 */
    cx0 = (int)(173.0f * k); cy0 = (int)(76.0f * k); cx1 = (int)(256.0f * k); cy1 = (int)(133.0f * k);
    if (cx1 > (int)bw) cx1 = (int)bw;
    if (cy1 > (int)bh) cy1 = (int)bh;
    cw = cx1 - cx0;
    ch = cy1 - cy0;
    opa = game_hitstyle_opacity_get();
    sp = sty[0] ? tm_load_picture(sty, &sw, &sh) : NULL;
    if (!sty[0] || !sp || !sw || !sh) {                          /* Original (or unreadable): the game's own arcs. hud2.xml now draws them opaque, so their own 50 % is baked in */
        free(sp);
        if (sty[0])
            fprintf(stderr, "[HITSTYLE] %s could not be read: the game's own arcs stay\n", sty);
        for (y = cy0; y < cy1; y++)
            for (x = cx0; x < cx1; x++) {
                uint32_t c = bp[(size_t)y * bw + x];
                uint32_t a = (uint32_t)((float)(c >> 24) * 0.5f * (float)opa / 100.0f + 0.5f);
                bp[(size_t)y * bw + x] = (a << 24) | (c & 0x00FFFFFFu);
            }
        return bp;
    }
    for (y = cy0; y < cy1; y++)
        for (x = cx0; x < cx1; x++)
            bp[(size_t)y * bw + x] = 0;
    dw = (int)((float)cw * 0.96f);
    dh = (int)((float)dw * (float)sh / (float)sw);
    if (dh > (int)((float)ch * 0.96f)) {
        dh = (int)((float)ch * 0.96f);
        dw = (int)((float)dh * (float)sw / (float)sh);
    }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    dx0 = cx0 + (cw - dw) / 2;
    dy0 = cy0 + (ch - dh) / 2;
    for (y = 0; y < dh; y++) {
        int sy0 = (int)((float)y * (float)sh / (float)dh), sy1 = (int)((float)(y + 1) * (float)sh / (float)dh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > (int)sh) sy1 = (int)sh;
        for (x = 0; x < dw; x++) {
            int sx0 = (int)((float)x * (float)sw / (float)dw), sx1 = (int)((float)(x + 1) * (float)sw / (float)dw), xx, yy;
            float a = 0.0f, r = 0.0f, g = 0.0f, b = 0.0f, n;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sx1 > (int)sw) sx1 = (int)sw;
            for (yy = sy0; yy < sy1; yy++)
                for (xx = sx0; xx < sx1; xx++) {
                    uint32_t c = sp[(size_t)yy * sw + xx];
                    float ca = (float)(c >> 24);
                    a += ca;
                    r += (float)((c >> 16) & 255u) * ca;
                    g += (float)((c >> 8) & 255u) * ca;
                    b += (float)(c & 255u) * ca;
                }
            n = (float)((sy1 - sy0) * (sx1 - sx0));
            if (a > 0.5f) {
                uint32_t pa = (uint32_t)(a / n * (float)opa / 100.0f + 0.5f);
                bp[(size_t)(dy0 + y) * bw + (size_t)(dx0 + x)] = (pa << 24) | ((uint32_t)(r / a + 0.5f) << 16) | ((uint32_t)(g / a + 0.5f) << 8) | (uint32_t)(b / a + 0.5f);
            }
        }
    }
    free(sp);
    {
        static int said;
        if (!said++)
            fprintf(stderr, "[HITSTYLE] damage direction picture %s put into the HUD sheet (%ux%u, cell %dx%d)\n", sty, bw, bh, cw, ch);
    }
    return bp;
}

uint32_t *texmod_load(uint64_t hash, uint32_t *w, uint32_t *h)
{
    int i;
    uint32_t *px;
    if (!s_mt_init)
        texmod_init();
    for (i = s_mt_n - 1; i >= 0; i--)
        if (s_mt[i].hash == hash) {
            static int logged;
            px = tm_load_picture(hash == HUDHIT_HASH && game_hitstyle_path() ? "@hudhit" : s_mt[i].path, w, h);
            if (logged < 80) {
                logged++;
                fprintf(stderr, "  [TEXMOD] %016llx <- %s (%s)\n", (unsigned long long)hash, s_mt[i].path,
                        px ? "ok" : "could not be read");
                fflush(stderr);
            }
            return px;
        }
    return NULL;
}

/* The first-person weapon's packed material map. It is deliberately not in the hash-scanned folder: a file named
 * <hash>_pbr.png there would be picked up as an albedo replacement. RECOMP_WPN_MAT names the file (default below). */
uint32_t *weaponmat_load(const char *file, uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    uint32_t *px;
    if (e && e[0] == '0')
        return NULL;
    if (!file || !*file)
        file = "thompson_pbr.png";
    if (strchr(file, '\\') || strchr(file, '/') || strstr(file, ".."))
        return NULL;                                    /* one file name inside the pack, no paths */
    snprintf(path, sizeof path, "%s\\recomp\\weaponmat\\%s", d && d[0] ? d : "mods", file);
    px = tm_load_picture(path, w, h);
    fprintf(stderr, "[WPNMAT] %s: %s\n", path, px ? "loaded" : "not found (neutral material used)");
    fflush(stderr);
    return px;
}

/* MATERIAL MAPS (PBR): <hash16>_h / _n / _r / _e / _m .png (height, normal, rough, emissive, metallic) anywhere under mods\textures (any
 * subfolder, e.g. one per level) or a pack's textures folder, named like the texture they belong to (the hash of the game's texture or of
 * its decoded pixels). texmod_scan_dir tells them from replacement pictures by that suffix (see pbr_suffix_kind). pbrmap_scan lists the
 * hashes of one kind, pbrmap_load reads one (straight 0xAARRGGBB, malloc'ed, or NULL; the callers pick the channels they need). */
/* One walk of mods\textures (and the packs) at the first call builds the whole index, so loading a map afterwards is a table lookup. */
static void pbrmap_index(void)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char root[MAX_PATH];
    if (s_pf_init)
        return;
    s_pf_init = 1;
    if (e && e[0] == '0')
        return;
    snprintf(root, sizeof root, "%s", d && d[0] ? d : "mods");
    mods_scan_all(root, 1);
}

int pbrmap_scan(int kind, uint64_t *hashes, int max)
{
    int n = 0, i;
    if (kind < 0 || kind > 4)
        return 0;
    pbrmap_index();
    for (i = 0; i < s_pf_n && n < max; i++)
        if (s_pf[i].kind == kind)
            hashes[n++] = s_pf[i].hash;              /* the index holds one entry per (hash, kind) */
    return n;
}

#include "stalingrad_tree.h"
uint32_t *pbrmap_load(int kind, uint64_t hash, uint32_t *w, uint32_t *h)
{
    uint32_t *px = NULL;
    const char *path = "(no file)";
    int i;
    if (kind < 0 || kind > 4)
        return NULL;
    pbrmap_index();
    for (i = 0; i < s_pf_n; i++)
        if (s_pf[i].hash == hash && s_pf[i].kind == kind) {
            path = s_pf[i].path;
            px = tm_load_picture(path, w, h);
            /* Pack the tree's bend weights into unused normal alpha before mip generation. */
            if (px && kind == 1 && stalingrad_tree_has_wind(hash)) {
                char file[MAX_PATH];
                uint32_t mw = 0, mh = 0, *mask = NULL;
                const char *sep = strrchr(path, '\\');
                if (!sep) sep = strrchr(path, '/');
                if (sep && sep - path + 12 < MAX_PATH) {
                    snprintf(file, sizeof file, "%.*swind.png", (int)(sep-path+1), path);
                    mask = tm_load_picture(file, &mw, &mh);
                }
                int ok = mask && mw == *w && mh == *h;
                for (size_t j = 0; j < (size_t)*w * *h; ++j)
                    px[j] = (px[j] & 0xffffffu) | (ok ? mask[j] << 24 : 0u);
                fprintf(stderr, "[Tree] wind mask %s\n", ok ? "loaded" : "missing");
                free(mask);
            }
            break;
        }
    fprintf(stderr, "[PBR] %s map %s: %s\n", k_pbr_kind[kind], path, px ? "loaded" : "could not be read");
    fflush(stderr);
    return px;
}

uint32_t *tree_png_load(const char *path, uint32_t *w, uint32_t *h) { return tm_load_picture(path, w, h); }   /* tree_tune.inl */

/* tree_tune.inl: one tree's replacement picture and its normal map (alpha = wind bend), found next to each other */
int tree_pictures(uint64_t hash, uint32_t **px, uint32_t *w, uint32_t *h, uint32_t **nx, uint32_t *nw, uint32_t *nh)
{
    char path[MAX_PATH], pat[MAX_PATH], name[20];
    WIN32_FIND_DATAA fd;
    HANDLE f;
    int i, dir = 0;
    *px = *nx = NULL;
    pbrmap_index();
    for (i = 0; i < s_pf_n; i++)
        if (s_pf[i].hash == hash && s_pf[i].kind == 1) {
            const char *a = strrchr(s_pf[i].path, '\\'), *b = strrchr(s_pf[i].path, '/');
            const char *sep = a > b ? a : b;
            if (sep)
                dir = (int)(sep - s_pf[i].path) + 1;
            break;
        }
    if (!dir)
        return 0;
    snprintf(name, sizeof name, "%016llx", (unsigned long long)hash);
    snprintf(pat, sizeof pat, "%.*s%s*.png", dir, s_pf[i].path, name);
    f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (strstr(fd.cFileName, "_n.") || strstr(fd.cFileName, "_h."))
            continue;
        snprintf(path, sizeof path, "%.*s%s", dir, s_pf[i].path, fd.cFileName);
        *px = tm_load_picture(path, w, h);
    } while (!*px && FindNextFileA(f, &fd));
    FindClose(f);
    if (*px)
        *nx = pbrmap_load(1, hash, nw, nh);
    if (!*px || !*nx) {
        free(*px);
        free(*nx);
        *px = *nx = NULL;
        return 0;
    }
    return 1;
}

/* SKY PICTURES: <mods>\sky\<name>.png (moon, clouds, stars). Straight 0xAARRGGBB, malloc'ed, or NULL. */
uint32_t *sky_load(const char *name, uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    uint32_t *px;
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\sky\\%s", d && d[0] ? d : "mods", name);
    px = tm_load_picture(path, w, h);
    fprintf(stderr, "[SKY] picture %s: %s\n", path, px ? "loaded" : "not found (that layer is not drawn)");
    fflush(stderr);
    return px;
}

/* SKY PLANES (mygame planes.c, nv2a_gpu.c planes_init): <mods>\recomp\planes\<name> (atlas.bin: plane pictures, fx.bin: explosion flip-books), raw
 * premultiplied RGBA8 with exactly `bytes` bytes, malloc'ed, or NULL. */
unsigned char *planes_bin_load(const char *name, size_t bytes)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    unsigned char *b;
    FILE *f;
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\planes\\%s", d && d[0] ? d : "mods", name);
    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "[PLANES] %s: not found (no sky planes)\n", path);
        return NULL;
    }
    b = (unsigned char *)malloc(bytes);
    if (b && fread(b, 1, bytes, f) != bytes) {
        fprintf(stderr, "[PLANES] %s: the file is shorter than %u bytes\n", path, (unsigned)bytes);
        free(b);
        b = NULL;
    }
    fclose(f);
    if (b)
        fprintf(stderr, "[PLANES] %s: loaded\n", path);
    return b;
}

/* The blood stain atlas (blood_stain.c): <mods>\blood\atlas.png, straight alpha 0xAARRGGBB, malloc'ed, or NULL. */
uint32_t *stain_atlas_load(uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    uint32_t *px;
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\blood\\atlas3.png", d && d[0] ? d : "mods");   /* 2048x3072: atlas2 + the 12 impacts (tools\\make_blood_atlas3.py) */   /* 2048x2048 (2026-12-17: + chunk stains + new wall pictures); atlas.png is the old 2048x1024 */
    px = tm_load_picture(path, w, h);
    if (!px) {
        snprintf(path, sizeof path, "%s\\recomp\\blood\\atlas.png", d && d[0] ? d : "mods");
        px = tm_load_picture(path, w, h);
    }
    fprintf(stderr, "[STAIN] atlas %s: %s\n", path, px ? "loaded" : "not found (the small drawn splat is used)");
    return px;
}

/* HEAL ANIMATION (mygame heal_anim.c): the sprite sheet of the morphine / bandage animation, mods\recomp\heal\heal_atlas.png (tools\heal\make_heal.py). */
uint32_t *heal_atlas_load(uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    uint32_t *px;
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\heal\\heal_atlas.png", d && d[0] ? d : "mods");
    px = tm_load_picture(path, w, h);
    fprintf(stderr, "[HEAL] atlas %s: %s\n", path, px ? "loaded" : "NOT FOUND (the heal animation is off)");
    return px;
}

/* WEAPON ICON (mygame weapon_icon.c): the grid of gun pictures, mods\recomp\hud\weapon_icons.png (tools\hud\make_weapon_icons.py). Straight ARGB, malloc'ed, or NULL. */
uint32_t *wpn_atlas_load(uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    uint32_t *px;
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\hud\\weapon_icons.png", d && d[0] ? d : "mods");
    px = tm_load_picture(path, w, h);
    fprintf(stderr, "[WPNICON] atlas %s: %s\n", path, px ? "loaded" : "NOT FOUND (the game's own icon stays)");
    return px;
}

/* HEAL ANIMATION: the syringe's picture (a dirty side view), mods\recomp\heal\syringe.png (nv2a_pb_exec.c, hh_syr_tex_get; tools\heal\make_syringe.py). */
uint32_t *heal_syringe_load(uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\heal\\syringe.png", d && d[0] ? d : "mods");
    return tm_load_picture(path, w, h);
}

/* HEAL ANIMATION: the bandage's gauze picture, mods\recomp\heal\bandage.png (nv2a_pb_exec.c, hh_bnd_tex_get; tools\heal\make_bandage.py). */
uint32_t *heal_bandage_load(uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\heal\\bandage.png", d && d[0] ? d : "mods");
    return tm_load_picture(path, w, h);
}

/* RADIO PROP: the handie-talkie's picture, mods\recomp\radio\sc536.png (nv2a_radio.inc; tools\radio\make_radio.py, the player may repaint it). */
uint32_t *radio_tex_load(uint32_t *w, uint32_t *h)
{
    const char *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\recomp\\radio\\sc536.png", d && d[0] ? d : "mods");
    return tm_load_picture(path, w, h);
}

/* DISMEMBERMENT: the neck stump's picture, mods\recomp\decap\flesh.png (nv2a_pb_exec.c, dc_flesh_get). */
uint32_t *decap_flesh_load(uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\decap\\flesh.png", d && d[0] ? d : "mods");
    return tm_load_picture(path, w, h);
}

/* DISMEMBERMENT: the limb stumps' pictures, mods\\recomp\\decap\\arm.png (which 1) and leg.png (which 2) (nv2a_pb_exec.c, dc_tex_limb). */
uint32_t *decap_flesh_load_n(int which, uint32_t *w, uint32_t *h)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH];
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\decap\\%s", d && d[0] ? d : "mods", which == 1 ? "arm.png" : "leg.png");
    return tm_load_picture(path, w, h);
}

/* Blood style "Cloud": the blood spray sprite (hash 4b5d093417bcbfdd) comes from <mods>\blood\cloud.png while the style is on.
 * Both lookups below (texmod_has for the executor's check, texmod_path for the async loader) answer for it. */
static const char *cloud_override(uint64_t hash)
{
    static char path[MAX_PATH];
    extern int game_blood_style_get(void);
    const char *e, *d;
    if (hash != 0x4b5d093417bcbfddULL || game_blood_style_get() != 1)
        return NULL;
    e = getenv("RECOMP_MODS");
    d = getenv("RECOMP_MODS_DIR");
    if (e && e[0] == '0')
        return NULL;
    snprintf(path, sizeof path, "%s\\recomp\\blood\\cloud.png", d && d[0] ? d : "mods");
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? path : NULL;
}

/* 1 when a picture for this hash was found by the scan (the file is not opened). */
int texmod_has(uint64_t hash)
{
    int i;
    if (!s_mt_init)
        texmod_init();
    if (cloud_override(hash))
        return 1;
    for (i = s_mt_n - 1; i >= 0; i--)
        if (s_mt[i].hash == hash)
            return 1;
    return 0;
}

/* ---- texmod pictures loaded off the executor thread ---------------------------------------------------------------
 * A 2048 or 4096 px AI-upscaled picture takes tens to hundreds of milliseconds to read, convert and mip down, and the
 * executor thread did that the first time a texture was drawn: one stutter per texture, dozens in a row at a level's
 * start. Now worker threads do it (read + full mip chain, in the layout of the decoded-texture slots), and the executor
 * only asks: the game's own pixels are drawn until the picture is ready, then the slot takes the buffer as it is.
 * Hashes that were asked for in earlier runs are listed in <mods>\texmod_used.txt and loaded in advance at start-up
 * (up to TMA_PRELOAD_BYTES of ready pictures waiting), so most are ready before the first draw. */
#define TMA_MAX_LEVELS 12                            /* TEXDEC_MAX_LEVELS in nv2a_pb_exec.c */
#define TMA_CAP 4096
static uint64_t s_tma_preload_bytes = 1ull << 30;   /* set in tma_start: 2 GB (1 GB on 8 GB machines), RECOMP_TEXMOD_PRELOAD_MB */
enum { TMA_FREE, TMA_QUEUED, TMA_LOADING, TMA_READY, TMA_FAILED };
typedef struct { uint64_t hash; int state; int prefetch; uint32_t *buf; uint32_t w, h, total; } TmaJob;
static TmaJob s_tma[TMA_CAP];
static int s_tma_n, s_tma_started;
static uint64_t s_tma_ready_bytes;
static CRITICAL_SECTION s_tma_cs;
static HANDLE s_tma_sem;
static char s_used_path[MAX_PATH];
static uint64_t *s_used;
static int s_used_n, s_used_cap;

static const char *texmod_path(uint64_t hash)
{
    int i;
    const char *cp = cloud_override(hash);
    if (cp)
        return cp;
    for (i = s_mt_n - 1; i >= 0; i--)
        if (s_mt[i].hash == hash)
            return (hash == HUDHIT_HASH && game_hitstyle_path()) ? "@hudhit" : s_mt[i].path;
    return NULL;
}

/* s_tma_cs held */
static int tma_used_has(uint64_t h)
{
    int i;
    for (i = 0; i < s_used_n; i++)
        if (s_used[i] == h)
            return 1;
    return 0;
}

/* The picture, with its mip chain made, in one malloc'ed block laid out as the slots want it. */
static uint32_t *tma_build(const char *path, uint32_t *ow, uint32_t *oh, uint32_t *ototal)
{
    uint32_t rw = 0, rh = 0, *pic, *buf, lo[TMA_MAX_LEVELS], lw[TMA_MAX_LEVELS], lh[TMA_MAX_LEVELS];
    uint32_t n = 0, w, h, lv;
    size_t total = 0;

    pic = tm_load_picture(path, &rw, &rh);
    if (!pic || !rw || !rh) {
        free(pic);
        return NULL;
    }
    w = rw;
    h = rh;
    for (;;) {
        lw[n] = w; lh[n] = h; lo[n] = (uint32_t)total;
        total += (size_t)w * h;
        n++;
        if ((w <= 1 && h <= 1) || n >= TMA_MAX_LEVELS)
            break;
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    buf = (uint32_t *)realloc(pic, total * 4);
    if (!buf) {
        free(pic);
        return NULL;
    }
    for (lv = 1; lv < n; lv++)
        texmod_downsample(buf + lo[lv - 1], lw[lv - 1], lh[lv - 1], buf + lo[lv]);
    *ow = rw;
    *oh = rh;
    *ototal = (uint32_t)total;
    return buf;
}

static DWORD WINAPI tma_worker(LPVOID arg)
{
    (void)arg;
    for (;;) {
        int i, pick = -1;
        uint64_t hash = 0;
        const char *path;
        char pcopy[MAX_PATH];
        uint32_t *buf, w = 0, h = 0, total = 0;
        int prefetch = 0, pass, record = 0;

        WaitForSingleObject(s_tma_sem, INFINITE);
        EnterCriticalSection(&s_tma_cs);
        for (pass = 0; pass < 2 && pick < 0; pass++) {        /* asked-for pictures first, then the preload */
            if (pass == 1 && s_tma_ready_bytes >= s_tma_preload_bytes)
                break;
            for (i = 0; i < s_tma_n; i++)
                if (s_tma[i].state == TMA_QUEUED && (pass == 1) == (s_tma[i].prefetch != 0)) {
                    pick = i;
                    break;
                }
        }
        if (pick >= 0) {
            s_tma[pick].state = TMA_LOADING;
            hash = s_tma[pick].hash;
            prefetch = s_tma[pick].prefetch;
        }
        LeaveCriticalSection(&s_tma_cs);
        if (pick < 0)
            continue;
        path = texmod_path(hash);
        pcopy[0] = 0;
        if (path)
            snprintf(pcopy, sizeof pcopy, "%s", path);
        buf = pcopy[0] ? tma_build(pcopy, &w, &h, &total) : NULL;
        EnterCriticalSection(&s_tma_cs);
        s_tma[pick].buf = buf;
        s_tma[pick].w = w;
        s_tma[pick].h = h;
        s_tma[pick].total = total;
        s_tma[pick].state = buf ? TMA_READY : TMA_FAILED;
        if (buf)
            s_tma_ready_bytes += (uint64_t)total * 4;
        if (!prefetch && s_used_path[0] && !tma_used_has(hash)) {   /* remember it for the next run's preload */
            if (s_used_n == s_used_cap) {
                uint64_t *p = (uint64_t *)realloc(s_used, (size_t)(s_used_cap ? s_used_cap * 2 : 1024) * sizeof *p);
                if (p) {
                    s_used = p;
                    s_used_cap = s_used_cap ? s_used_cap * 2 : 1024;
                }
            }
            if (s_used_n < s_used_cap) {
                s_used[s_used_n++] = hash;
                record = 1;
            }
        }
        LeaveCriticalSection(&s_tma_cs);
        if (record) {                                /* the disk write is outside the lock the executor takes */
            FILE *f = fopen(s_used_path, "a");
            if (f) {
                fprintf(f, "%016llx\n", (unsigned long long)hash);
                fclose(f);
            }
        }
        if (!buf) {
            static volatile LONG logged;
            if (InterlockedIncrement(&logged) <= 80) {
                fprintf(stderr, "  [TEXMOD] %016llx could not be read\n", (unsigned long long)hash);
                fflush(stderr);
            }
        }
    }
    return 0;
}

static void tma_start(void)
{
    int i, nw;
    SYSTEM_INFO si;
    tm_lock();
    if (!s_tma_started) {
        MEMORYSTATUSEX ms;
        const char *pe = getenv("RECOMP_TEXMOD_PRELOAD_MB");
        memset(&ms, 0, sizeof ms);
        ms.dwLength = sizeof ms;
        s_tma_preload_bytes = (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys <= (9ull << 30)) ? (1ull << 30) : (2ull << 30);
        if (pe && *pe)
            s_tma_preload_bytes = (uint64_t)atoi(pe) << 20;
        InitializeCriticalSection(&s_tma_cs);
        s_tma_sem = CreateSemaphoreA(NULL, 0, 1 << 20, NULL);
        GetSystemInfo(&si);
        nw = si.dwNumberOfProcessors >= 8 ? 3 : 2;
        for (i = 0; i < nw; i++) {
            HANDLE th = CreateThread(NULL, 0, tma_worker, NULL, 0, NULL);
            if (th) {
                SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL);
                CloseHandle(th);
            }
        }
        s_tma_started = 1;
    }
    tm_unlock();
}

/* s_tma_cs held; a slot for a new job (or NULL) */
static TmaJob *tma_new(uint64_t hash, int prefetch)
{
    int i;
    for (i = 0; i < s_tma_n; i++)
        if (s_tma[i].state == TMA_FREE)
            break;
    if (i == s_tma_n) {
        if (s_tma_n >= TMA_CAP)
            return NULL;
        s_tma_n++;
    }
    memset(&s_tma[i], 0, sizeof s_tma[i]);
    s_tma[i].hash = hash;
    s_tma[i].state = TMA_QUEUED;
    s_tma[i].prefetch = prefetch;
    ReleaseSemaphore(s_tma_sem, 1, NULL);
    return &s_tma[i];
}

/* After the scan: queue the pictures earlier runs asked for. */
static void tma_preload_from_file(const char *root)
{
    FILE *f;
    unsigned long long v;
    snprintf(s_used_path, sizeof s_used_path, "%s\\texmod_used.txt", root);
    f = fopen(s_used_path, "r");
    tma_start();
    EnterCriticalSection(&s_tma_cs);
    if (f) {
        int queued = 0;
        while (fscanf(f, "%llx", &v) == 1) {
            if (s_used_n == s_used_cap) {
                uint64_t *p = (uint64_t *)realloc(s_used, (size_t)(s_used_cap ? s_used_cap * 2 : 1024) * sizeof *p);
                if (!p)
                    break;
                s_used = p;
                s_used_cap = s_used_cap ? s_used_cap * 2 : 1024;
            }
            if (tma_used_has(v))
                continue;
            s_used[s_used_n++] = v;
            if (texmod_path(v) && tma_new(v, 1))
                queued++;
        }
        fclose(f);
        if (queued) {
            fprintf(stderr, "  [TEXMOD] preloading %d picture(s) used in earlier runs\n", queued);
            fflush(stderr);
        }
    }
    LeaveCriticalSection(&s_tma_cs);
}

/* The executor's side. 0 = no picture for this hash. 1 = on its way (draw the game's pixels for now, ask again
 * later). 2 = ready: *buf is a malloc'ed block of every level (level 0 = *w x *h, then halves down to 1 x 1, at most
 * TMA_MAX_LEVELS), *total texels, the caller's to free. 3 = could not be read. A ready picture over max_bytes stays
 * for a later call (the caller spreads GPU uploads over frames). */
int texmod_async_take(uint64_t hash, uint64_t max_bytes, uint32_t **buf, uint32_t *w, uint32_t *h, uint32_t *total)
{
    int i, r = 1;
    if (!s_mt_init)
        texmod_init();
    if (!texmod_path(hash))
        return 0;
    if (!s_tma_started)
        tma_start();
    EnterCriticalSection(&s_tma_cs);
    for (i = 0; i < s_tma_n; i++)
        if (s_tma[i].state != TMA_FREE && s_tma[i].hash == hash)
            break;
    if (i == s_tma_n) {
        if (!tma_new(hash, 0))
            r = 3;                                   /* the table is full: the game's pixels stay */
    } else if (s_tma[i].state == TMA_FAILED) {
        s_tma[i].state = TMA_FREE;
        r = 3;
    } else if (s_tma[i].state == TMA_READY) {
        if ((uint64_t)s_tma[i].total * 4 <= max_bytes) {
            *buf = s_tma[i].buf;
            *w = s_tma[i].w;
            *h = s_tma[i].h;
            *total = s_tma[i].total;
            s_tma_ready_bytes -= (uint64_t)s_tma[i].total * 4;
            s_tma[i].buf = NULL;
            s_tma[i].state = TMA_FREE;
            ReleaseSemaphore(s_tma_sem, 1, NULL);    /* room for the preload to go on */
            r = 2;
        }
    } else {
        if (s_tma[i].state == TMA_QUEUED && s_tma[i].prefetch)
            ReleaseSemaphore(s_tma_sem, 1, NULL);    /* the preload's wake-ups may all be spent: wake a worker for it */
        s_tma[i].prefetch = 0;                       /* wanted now: the preload limit no longer holds it back */
    }
    LeaveCriticalSection(&s_tma_cs);
    return r;
}

/* One mip down: 2 x 2 average, alpha-weighted. dst is max(sw/2,1) x max(sh/2,1). */
void texmod_downsample(const uint32_t *src, uint32_t sw, uint32_t sh, uint32_t *dst)
{
    uint32_t dw = sw > 1 ? sw / 2 : 1, dh = sh > 1 ? sh / 2 : 1, x, y;
    for (y = 0; y < dh; y++)
        for (x = 0; x < dw; x++) {
            float a = 0, r = 0, g = 0, b = 0;
            int i, j;
            for (j = 0; j < 2; j++)
                for (i = 0; i < 2; i++) {
                    uint32_t sx = x * 2 + i < sw ? x * 2 + i : sw - 1, sy = y * 2 + j < sh ? y * 2 + j : sh - 1;
                    uint32_t p = src[sy * sw + sx];
                    float pa = (float)(p >> 24);
                    a += pa;
                    r += (float)((p >> 16) & 255) * pa;
                    g += (float)((p >> 8) & 255) * pa;
                    b += (float)(p & 255) * pa;
                }
            if (a <= 0.0f) {
                dst[y * dw + x] = 0;
            } else {
                uint32_t A = (uint32_t)(a / 4.0f + 0.5f), R = (uint32_t)(r / a + 0.5f),
                         G = (uint32_t)(g / a + 0.5f), B = (uint32_t)(b / a + 0.5f);
                dst[y * dw + x] = (A << 24) | (R << 16) | (G << 8) | B;
            }
        }
}

#else /* !_WIN32: nothing to redraw */

void icon_swap_publish(const IconView *v) { (void)v; }
uint32_t icon_swap_serial(void) { return 0; }
int icon_swap_match(uint32_t w, uint32_t h, uint32_t b, const uint8_t *l, uint32_t n, uint64_t *x)
{ (void)w; (void)h; (void)b; (void)l; (void)n; (void)x; return 0; }
int icon_swap_fill(int ic, uint32_t *d, uint32_t w, uint32_t h)
{ (void)ic; (void)d; (void)w; (void)h; return 0; }
void icon_swap_dump(const uint32_t *a, uint32_t w, uint32_t h, uint32_t f, uint64_t x)
{ (void)a; (void)w; (void)h; (void)f; (void)x; }
int icon_swap_save_png(const char *p, const uint32_t *a, uint32_t w, uint32_t h) { (void)p; (void)a; (void)w; (void)h; return 0; }
void icon_swap_dump_path(const wchar_t *p) { (void)p; }
int icon_swap_dump_all(int as_dds) { (void)as_dds; return 0; }
int icon_swap_dump_all_status(int *d, int *t, int *w) { (void)d; (void)t; (void)w; return 0; }
int icon_swap_fill_sheet(uint32_t *d, uint32_t w, uint32_t h) { (void)d; (void)w; (void)h; return 0; }
int icon_swap_match_sheet(uint32_t w, uint32_t h, uint32_t f, uint64_t x) { (void)w; (void)h; (void)f; (void)x; return 0; }
uint32_t *texmod_load(uint64_t hash, uint32_t *w, uint32_t *h) { (void)hash; (void)w; (void)h; return 0; }
uint32_t *stain_atlas_load(uint32_t *w, uint32_t *h) { (void)w; (void)h; return 0; }
uint32_t *heal_atlas_load(uint32_t *w, uint32_t *h) { (void)w; (void)h; return 0; }
uint32_t *wpn_atlas_load(uint32_t *w, uint32_t *h) { (void)w; (void)h; return 0; }
uint32_t *decap_flesh_load(uint32_t *w, uint32_t *h) { (void)w; (void)h; return 0; }
uint32_t *decap_flesh_load_n(int which, uint32_t *w, uint32_t *h) { (void)which; (void)w; (void)h; return 0; }
uint32_t *heal_syringe_load(uint32_t *w, uint32_t *h) { (void)w; (void)h; return 0; }
uint32_t *heal_bandage_load(uint32_t *w, uint32_t *h) { (void)w; (void)h; return 0; }
uint32_t *radio_tex_load(uint32_t *w, uint32_t *h) { (void)w; (void)h; return 0; }
uint32_t *weaponmat_load(const char *file, uint32_t *w, uint32_t *h) { (void)file; (void)w; (void)h; return 0; }
int pbrmap_scan(int kind, uint64_t *hashes, int max) { (void)kind; (void)hashes; (void)max; return 0; }
uint32_t *pbrmap_load(int kind, uint64_t hash, uint32_t *w, uint32_t *h) { (void)kind; (void)hash; (void)w; (void)h; return 0; }
int icon_swap_hires_ok(void) { return 0; }
int icon_swap_hires_size(int c, uint32_t *w, uint32_t *h) { (void)c; (void)w; (void)h; return 0; }
int icon_swap_fill_hires(int c, uint32_t *d, uint32_t w, uint32_t h) { (void)c; (void)d; (void)w; (void)h; return 0; }
int texmod_has(uint64_t hash) { (void)hash; return 0; }
int texmod_async_take(uint64_t hash, uint64_t m, uint32_t **b, uint32_t *w, uint32_t *h, uint32_t *t)
{ (void)hash; (void)m; (void)b; (void)w; (void)h; (void)t; return 0; }
void texmod_downsample(const uint32_t *s, uint32_t sw, uint32_t sh, uint32_t *d) { (void)s; (void)sw; (void)sh; (void)d; }

#endif
