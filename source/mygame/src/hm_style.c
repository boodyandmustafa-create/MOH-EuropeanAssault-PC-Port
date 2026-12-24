/* HIT MARKER STYLE: the picture drawn at the centre when the player's shot hits (kind 1) or kills (kind 2). "Original" = the drawn X.
 * Styles = PNG files in mods\recomp\screenfx\hitmark\: <Name>.png is the hit picture, <Name> kill.png the kill picture (the hit one is used when it is
 * missing). nv2a_gpu.c (hud_mark_draw) asks game_hmstyle_version / _take / _opacity / _size every time a marker shows. */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

extern uint32_t *recomp_screenfx_load_picture(const char *path, int *w, int *h);
extern void style_thumb_draw(HDC dc, const RECT *box, int sel, const uint32_t *pic, int pw, int ph);

#define HM_MAXS 15
static char s_hm_name[HM_MAXS][64];
static int s_hm_n, s_hm_sel, s_hm_scanned, s_hm_op = 100;
static volatile LONG s_hm_version;

static const char *hm_dir(void)
{
    static char d[MAX_PATH];
    const char *e = getenv("RECOMP_MODS_DIR");
    snprintf(d, sizeof d, "%s\\recomp\\screenfx\\hitmark", e && e[0] ? e : "mods");
    return d;
}

static int hm_cmp(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }

static void hm_scan(void)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    const char *want = getenv("RECOMP_HM_STYLE"), *op = getenv("RECOMP_HM_OPACITY");
    int i;
    if (s_hm_scanned)
        return;
    s_hm_scanned = 1;
    snprintf(pat, sizeof pat, "%s\\*.png", hm_dir());
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            size_t n = strlen(fd.cFileName);
            if (s_hm_n < HM_MAXS && n > 4 && n - 4 < sizeof s_hm_name[0]
                && !(n > 9 && !_stricmp(fd.cFileName + n - 9, " kill.png"))) {
                memcpy(s_hm_name[s_hm_n], fd.cFileName, n - 4);
                s_hm_name[s_hm_n][n - 4] = 0;
                s_hm_n++;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(s_hm_name, (size_t)s_hm_n, sizeof s_hm_name[0], hm_cmp);
    s_hm_sel = 0;
    fprintf(stderr, "[HMSTYLE] %d pictures in %s\n", s_hm_n, hm_dir());
    if (want && *want)
        for (i = 0; i < s_hm_n; i++)
            if (!_stricmp(s_hm_name[i], want))
                s_hm_sel = i + 1;
    if (op && atoi(op) >= 10)
        s_hm_op = atoi(op) > 100 ? 100 : atoi(op);
}

int game_hmstyle_count(void) { hm_scan(); return 1 + s_hm_n; }
int game_hmstyle_get(void) { hm_scan(); return s_hm_sel; }

const char *game_hmstyle_name(int i)
{
    static char r[64];
    hm_scan();
    snprintf(r, sizeof r, "%s", i >= 1 && i <= s_hm_n ? s_hm_name[i - 1] : "Original");
    return r;
}

void game_hmstyle_set(int i)
{
    hm_scan();
    i = i < 0 ? 0 : i > s_hm_n ? s_hm_n : i;
    if (i != s_hm_sel) {
        s_hm_sel = i;
        InterlockedIncrement(&s_hm_version);
        fprintf(stderr, "[HMSTYLE] chosen %d (%s)\n", i, game_hmstyle_name(i));
    }
}

int game_hmstyle_opacity_get(void) { hm_scan(); return s_hm_op; }

void game_hmstyle_opacity_set(int pct)
{
    hm_scan();
    s_hm_op = pct < 10 ? 10 : pct > 100 ? 100 : pct;
}

/* ---- read by the present thread (nv2a_gpu.c) ---- */
int game_hmstyle_version(void) { hm_scan(); return (int)s_hm_version; }
float game_hmstyle_opacity(void) { hm_scan(); return (float)s_hm_op / 100.0f; }
float game_hmstyle_size(void) { return 0.085f; }

static uint32_t *hm_load(int sel, int kind, int *w, int *h)
{
    char p[MAX_PATH];
    uint32_t *px = NULL;
    if (sel < 1 || sel > s_hm_n)
        return NULL;
    if (kind == 2) {
        snprintf(p, sizeof p, "%s\\%s kill.png", hm_dir(), s_hm_name[sel - 1]);
        px = recomp_screenfx_load_picture(p, w, h);
    }
    if (!px) {
        snprintf(p, sizeof p, "%s\\%s.png", hm_dir(), s_hm_name[sel - 1]);
        px = recomp_screenfx_load_picture(p, w, h);
    }
    return px;
}

uint32_t *game_hmstyle_take(int kind, int *w, int *h)
{
    hm_scan();
    return hm_load(s_hm_sel, kind, w, h);
}

void game_hmstyle_ini_write(FILE *f)
{
    fprintf(f, "hit_marker_style=%s\nhit_marker_opacity=%d\n", game_hmstyle_name(game_hmstyle_get()), game_hmstyle_opacity_get());
}

void game_hmstyle_draw(HDC dc, const RECT *box, int sel)
{
    static uint32_t *pic;
    static int pw, ph, pic_sel = -1;
    int st = game_hmstyle_get();
    if (pic_sel != st) {
        free(pic);
        pic = hm_load(st, 1, &pw, &ph);
        pic_sel = st;
    }
    style_thumb_draw(dc, box, sel, pic, pw, ph);
}
