/* CROSSHAIR: the player's aiming mark. One F1 row picks the SYSTEM:
 *   0 Original - the game's own crosshair, untouched (the "Game crosshair" row can still hide it);
 *   1 Game     - the game's own crosshair redrawn in another shape (nv2a_pb_exec.c paints the HUD sheet's arm piece and dot). It keeps the game's
 *                spread with movement and its red over an enemy, but stays at the middle of the screen;
 *   2 Free     - our own overlay (nv2a_gpu.c hud_crosshair_draw): a white picture from mods\recomp\screenfx\crosshair tinted and drawn at the aim point,
 *                which follows the barrel while the view leans. The game's own crosshair is hidden then (without touching the saved Hide setting).
 * game_xhstyle_tick() runs every gameplay frame (game_patches.c sprint_apply). */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

extern uint32_t *recomp_screenfx_load_picture(const char *path, int *w, int *h);
extern void style_thumb_draw(HDC dc, const RECT *box, int sel, const uint32_t *pic, int pw, int ph);
extern void nv2a_gpu_hud_crosshair(float cx, float cy);
extern void texdec_crosshair_style_set(int mode, int shape, int dot, int opacity);     /* nv2a_pb_exec.c */
extern int recomp_menu_up(void);
extern int game_scope_up(void);
extern int game_autolean_crosshair(float *cx, float *cy);                               /* recomp_manual.c: 1 = the view leans, the aim point */

#define XH_MAXS 15
#define XH_NCOL 8
#define XH_NGAME 5
static char s_xh_name[XH_MAXS][64];                              /* Free: the pictures */
static int s_xh_n, s_xh_scanned;
static int s_xh_sys, s_xh_free, s_xh_game, s_xh_size = 100, s_xh_op = 100, s_xh_dot = 1, s_xh_lcol = 0, s_xh_dcol = 0;
static volatile LONG s_xh_version;

static const char *const k_xh_gname[XH_NGAME] = { "Default", "Heroes 2", "Classic", "Pacific Assault", "Triangles" };    /* Game: shape 1..5 */
static const char *const k_xh_sysname[3] = { "Original", "Game", "Free" };
static const char *const k_xh_colname[XH_NCOL] = { "White", "Red", "Green", "Yellow", "Cyan", "Orange", "Pink", "Black" };
static const float k_xh_col[XH_NCOL][3] = {
    { 1.00f, 1.00f, 1.00f }, { 1.00f, 0.15f, 0.12f }, { 0.20f, 1.00f, 0.25f }, { 1.00f, 0.92f, 0.15f },
    { 0.15f, 0.95f, 1.00f }, { 1.00f, 0.55f, 0.10f }, { 1.00f, 0.45f, 0.80f }, { 0.05f, 0.05f, 0.05f } };

static const char *xh_dir(void)
{
    static char d[MAX_PATH];
    const char *e = getenv("RECOMP_MODS_DIR");
    snprintf(d, sizeof d, "%s\\recomp\\screenfx\\crosshair", e && e[0] ? e : "mods");
    return d;
}

static int xh_cmp(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }

static int env_int(const char *name, int def, int lo, int hi)
{
    const char *e = getenv(name);
    int v;
    if (!e || !*e)
        return def;
    v = atoi(e);
    return v < lo ? lo : v > hi ? hi : v;
}

static void xh_apply_game(void)
{
    texdec_crosshair_style_set(s_xh_sys, s_xh_sys == 1 ? s_xh_game + 1 : 0, s_xh_dot, s_xh_op);
}

static void xh_scan(void)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    const char *want = getenv("RECOMP_XH_STYLE"), *gw = getenv("RECOMP_XH_GAME_STYLE");
    int i;
    if (s_xh_scanned)
        return;
    s_xh_scanned = 1;
    snprintf(pat, sizeof pat, "%s\\*.png", xh_dir());
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            size_t n = strlen(fd.cFileName);
            if (s_xh_n < XH_MAXS && n > 4 && n - 4 < sizeof s_xh_name[0]) {
                memcpy(s_xh_name[s_xh_n], fd.cFileName, n - 4);
                s_xh_name[s_xh_n][n - 4] = 0;
                s_xh_n++;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(s_xh_name, (size_t)s_xh_n, sizeof s_xh_name[0], xh_cmp);
    fprintf(stderr, "[XHSTYLE] %d pictures in %s\n", s_xh_n, xh_dir());
    if (want && *want)
        for (i = 0; i < s_xh_n; i++)
            if (!_stricmp(s_xh_name[i], want))
                s_xh_free = i;
    if (gw && *gw)
        for (i = 0; i < XH_NGAME; i++)
            if (!_stricmp(k_xh_gname[i], gw))
                s_xh_game = i;
    s_xh_sys = env_int("RECOMP_XH_SYSTEM", want && *want ? 2 : 0, 0, 2);       /* an old ini with only a style = the Free overlay it was */
    s_xh_size = env_int("RECOMP_XH_SIZE", 100, 50, 800);
    s_xh_op = env_int("RECOMP_XH_OPACITY", 100, 10, 100);
    s_xh_dot = env_int("RECOMP_XH_DOT", 1, 0, 1);
    s_xh_lcol = env_int("RECOMP_XH_COLOR", 0, 0, XH_NCOL - 1);
    s_xh_dcol = env_int("RECOMP_XH_DOT_COLOR", 0, 0, XH_NCOL - 1);
    if (s_xh_n == 0 && s_xh_sys == 2)
        s_xh_sys = 0;
    xh_apply_game();
}

/* ---- the system row ---- */
int game_xhstyle_sys_get(void) { xh_scan(); return s_xh_sys; }
const char *game_xhstyle_sys_name(int i) { return k_xh_sysname[i < 0 ? 0 : i > 2 ? 2 : i]; }
void game_xhstyle_sys_set(int i)
{
    xh_scan();
    i = i < 0 ? 0 : i > 2 ? 2 : i;
    if (i == 2 && s_xh_n == 0)
        i = 0;
    if (i != s_xh_sys) {
        s_xh_sys = i;
        InterlockedIncrement(&s_xh_version);
        xh_apply_game();
        fprintf(stderr, "[XHSTYLE] system %d (%s)\n", i, k_xh_sysname[i]);
    }
}

/* ---- the style row: the Game shapes in system 1, the pictures in system 2 ---- */
int game_xhstyle_count(void) { xh_scan(); return s_xh_sys == 1 ? XH_NGAME : s_xh_n > 0 ? s_xh_n : 1; }
int game_xhstyle_get(void) { xh_scan(); return s_xh_sys == 1 ? s_xh_game : s_xh_free; }

const char *game_xhstyle_name(int i)
{
    static char r[64];
    xh_scan();
    if (s_xh_sys == 1)
        snprintf(r, sizeof r, "%s", k_xh_gname[i < 0 ? 0 : i >= XH_NGAME ? XH_NGAME - 1 : i]);
    else
        snprintf(r, sizeof r, "%s", i >= 0 && i < s_xh_n ? s_xh_name[i] : "-");
    return r;
}

void game_xhstyle_set(int i)
{
    xh_scan();
    if (s_xh_sys == 1) {
        i = i < 0 ? 0 : i >= XH_NGAME ? XH_NGAME - 1 : i;
        if (i != s_xh_game) {
            s_xh_game = i;
            InterlockedIncrement(&s_xh_version);
            xh_apply_game();
        }
    } else {
        i = i < 0 ? 0 : i >= s_xh_n ? (s_xh_n ? s_xh_n - 1 : 0) : i;
        if (i != s_xh_free) {
            s_xh_free = i;
            InterlockedIncrement(&s_xh_version);
        }
    }
}

int game_xhstyle_size_get(void) { xh_scan(); return s_xh_size; }
void game_xhstyle_size_set(int pct) { xh_scan(); s_xh_size = pct < 50 ? 50 : pct > 800 ? 800 : pct; }
int game_xhstyle_opacity_get(void) { xh_scan(); return s_xh_op; }
void game_xhstyle_opacity_set(int pct) { xh_scan(); s_xh_op = pct < 10 ? 10 : pct > 100 ? 100 : pct; xh_apply_game(); }
int game_xhstyle_dot_get(void) { xh_scan(); return s_xh_dot; }
void game_xhstyle_dot_set(int on) { xh_scan(); s_xh_dot = on ? 1 : 0; xh_apply_game(); }
int game_xhstyle_color_count(void) { return XH_NCOL; }
int game_xhstyle_color_get(int dot) { xh_scan(); return dot ? s_xh_dcol : s_xh_lcol; }
void game_xhstyle_color_set(int dot, int i)
{
    xh_scan();
    i = i < 0 ? 0 : i >= XH_NCOL ? XH_NCOL - 1 : i;
    if (dot)
        s_xh_dcol = i;
    else
        s_xh_lcol = i;
}
const char *game_xhstyle_color_name(int i) { return k_xh_colname[i < 0 ? 0 : i >= XH_NCOL ? XH_NCOL - 1 : i]; }

/* ---- read by the present thread (nv2a_gpu.c) ---- */
int game_xhstyle_version(void) { xh_scan(); return (int)s_xh_version; }

uint32_t *game_xhstyle_take(int *w, int *h)
{
    char p[MAX_PATH];
    xh_scan();
    if (s_xh_sys != 2)                          /* only shown while aiming over the shoulder in third person (game_xhstyle_tick) */
        snprintf(p, sizeof p, "%s\\%s.png", xh_dir(), k_xh_gname[s_xh_sys == 1 ? s_xh_game : 0]);
    else if (s_xh_free < 0 || s_xh_free >= s_xh_n)
        return NULL;
    else
        snprintf(p, sizeof p, "%s\\%s.png", xh_dir(), s_xh_name[s_xh_free]);
    return recomp_screenfx_load_picture(p, w, h);
}

/* side = the picture's height as a share of the screen height; dot radius the same way; colours straight RGB + alpha */
void game_xhstyle_params(float *side, float *line_rgba, float *dot_rgba, float *dot_r)
{
    float a = (float)s_xh_op / 100.0f;
    int k;
    *side = 0.052f * (float)s_xh_size / 100.0f;
    *dot_r = 0.0020f * (float)s_xh_size / 100.0f;
    for (k = 0; k < 3; k++) {
        line_rgba[k] = k_xh_col[s_xh_lcol][k];
        dot_rgba[k] = k_xh_col[s_xh_dcol][k];
    }
    line_rgba[3] = a;
    dot_rgba[3] = s_xh_dot ? a : 0.0f;
}

/* every gameplay frame: the free overlay's position (the aim point while the view leans, else the middle) */
void game_xhstyle_tick(void)
{
    float cx = 0.0f, cy = 0.5f;                 /* cx: offset from the middle in screen heights */
    xh_scan();
    extern int game_third_active(void), game_third_shoulder_aim(void), texdec_crosshair_hide_get(void);
    int tp = game_third_active(), sh = tp && game_third_shoulder_aim() && !texdec_crosshair_hide_get();
    extern int game_coop_split_active(void);
    if (game_coop_split_active()) {
        extern void nv2a_gpu_hud_crosshair_split(void);
        if (s_xh_sys == 2 && !recomp_menu_up())
            nv2a_gpu_hud_crosshair_split();
        return;
    }
    if ((s_xh_sys == 2 && (tp || !game_scope_up()) || sh) && !recomp_menu_up()) {
        if (!tp)                                /* third person: every shot goes to the middle */
            game_autolean_crosshair(&cx, &cy);
        nv2a_gpu_hud_crosshair(cx, cy);
    }
}

void game_xhstyle_ini_write(FILE *f)
{
    fprintf(f, "crosshair_system=%d\ncrosshair_style=%s\ncrosshair_game_style=%s\ncrosshair_size=%d\ncrosshair_opacity=%d\ncrosshair_dot=%d\ncrosshair_color=%d\ncrosshair_dot_color=%d\n",
            game_xhstyle_sys_get(), s_xh_free < s_xh_n ? s_xh_name[s_xh_free] : "", k_xh_gname[s_xh_game], s_xh_size, s_xh_op, s_xh_dot, s_xh_lcol, s_xh_dcol);
}

void game_xhstyle_draw(HDC dc, const RECT *box, int sel)
{
    static uint32_t *pic;
    static int pw, ph, pic_sys = -1, pic_sel = -1;
    int st = game_xhstyle_get(), sy = game_xhstyle_sys_get();
    if (pic_sel != st || pic_sys != sy) {
        char p[MAX_PATH];
        const char *nm = sy == 1 ? k_xh_gname[st] : st < s_xh_n ? s_xh_name[st] : NULL;
        free(pic);
        pic = NULL;
        pic_sel = st;
        pic_sys = sy;
        if (nm) {
            snprintf(p, sizeof p, "%s\\%s.png", xh_dir(), nm);
            pic = recomp_screenfx_load_picture(p, &pw, &ph);
        }
    }
    style_thumb_draw(dc, box, sel, pic, pw, ph);
}
