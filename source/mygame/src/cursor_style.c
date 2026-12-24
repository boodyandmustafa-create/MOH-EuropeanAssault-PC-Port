/* CURSOR STYLE: the menu mouse pointer. Styles = the PNG files in mods\recomp\cursors\ (file name = style name; transparent background, the tip at the
 * top left). "Original" = the game's rifle round (or menu_cursor.png). The F1 row "Mouse cursor" switches it live (war_cursor.c
 * recomp_war_cursor_choose); the choice is saved as mouse_cursor= and the window starts with it (recomp_war_cursor asks game_cursor_style_path). */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

extern uint32_t *recomp_screenfx_load_picture(const char *path, int *w, int *h);
extern void recomp_war_cursor_choose(const char *path);          /* war_cursor.c */
extern void style_thumb_draw(HDC dc, const RECT *box, int sel, const uint32_t *pic, int pw, int ph);

#define CS_MAX 15
static char s_cs_name[CS_MAX][64];
static int s_cs_n, s_cs_sel, s_cs_scanned;

static const char *cs_dir(void)
{
    static char d[MAX_PATH];
    const char *e = getenv("RECOMP_MODS_DIR");
    snprintf(d, sizeof d, "%s\\recomp\\cursors", e && e[0] ? e : "mods");
    return d;
}

static int cs_cmp(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }

static void cs_scan(void)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    const char *want = getenv("RECOMP_CURSOR_STYLE");
    int i;
    if (s_cs_scanned)
        return;
    s_cs_scanned = 1;
    snprintf(pat, sizeof pat, "%s\\*.png", cs_dir());
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            size_t n = strlen(fd.cFileName);
            if (s_cs_n < CS_MAX && n > 4 && n - 4 < sizeof s_cs_name[0]) {
                memcpy(s_cs_name[s_cs_n], fd.cFileName, n - 4);
                s_cs_name[s_cs_n][n - 4] = 0;
                s_cs_n++;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(s_cs_name, (size_t)s_cs_n, sizeof s_cs_name[0], cs_cmp);
    s_cs_sel = 0;
    fprintf(stderr, "[CURSORSTYLE] %d pictures in %s\n", s_cs_n, cs_dir());
    if (want && *want)
        for (i = 0; i < s_cs_n; i++)
            if (!_stricmp(s_cs_name[i], want))
                s_cs_sel = i + 1;
}

int game_cursorstyle_count(void) { cs_scan(); return 1 + s_cs_n; }
int game_cursorstyle_get(void) { cs_scan(); return s_cs_sel; }

const char *game_cursorstyle_name(int i)
{
    static char r[64];
    cs_scan();
    snprintf(r, sizeof r, "%s", i >= 1 && i <= s_cs_n ? s_cs_name[i - 1] : "Original");
    return r;
}

/* the chosen picture's path, "" / NULL = the original pointer; read by war_cursor.c when the window class is made */
const char *game_cursor_style_path(void)
{
    static char path[MAX_PATH];
    cs_scan();
    if (s_cs_sel < 1 || s_cs_sel > s_cs_n)
        return NULL;
    snprintf(path, sizeof path, "%s\\%s.png", cs_dir(), s_cs_name[s_cs_sel - 1]);
    return path;
}

void game_cursorstyle_set(int i)
{
    cs_scan();
    i = i < 0 ? 0 : i > s_cs_n ? s_cs_n : i;
    if (i == s_cs_sel)
        return;
    s_cs_sel = i;
    fprintf(stderr, "[CURSORSTYLE] chosen %d (%s)\n", i, game_cursorstyle_name(i));
    recomp_war_cursor_choose(game_cursor_style_path());
}

void game_cursorstyle_ini_write(FILE *f) { fprintf(f, "mouse_cursor=%s\n", game_cursorstyle_name(game_cursorstyle_get())); }

void game_cursorstyle_draw(HDC dc, const RECT *box, int sel)
{
    static uint32_t *pic;
    static int pw, ph, pic_sel = -1;
    int st = game_cursorstyle_get();
    if (pic_sel != st) {
        free(pic);
        pic = NULL;
        pic_sel = st;
        if (st >= 1)
            pic = recomp_screenfx_load_picture(game_cursor_style_path(), &pw, &ph);
    }
    style_thumb_draw(dc, box, sel, pic, pw, ph);
}
