/*
 * hud_diag.c -- HUD layout DIAGNOSTIC, round 2 (2026-12-09). Off unless RECOMP_HUDDIAG=1 (play_huddiag.bat, exe _huddiag).
 *
 * Round 1 found: every HUD element is an object whose vtable slot 2 (+8) is "Draw" (draws itself through slot 10, then walks its
 * children list at +0x14 calling their slot 2); name CRC at +0x54, parent at +0x10, link offset (XML locx/locy) at +0x20/+0x24, final
 * screen position +0x30/+0x34 (640x480 units), size +0x4C/+0x50, extra draw offset +0x74/+0x78 (always 0), visible byte +0x72.
 * Writing +0x74/+0x78 around the draw moves the element (confirmed on the adrenaline bar).
 *
 * Round 2 wraps slot 2 of EVERY HUD class (22 functions) via recomp_lookup_manual and
 *   1. dumps the whole element tree (names from hud2.xml CRCs, parents, positions, sizes),
 *   2. runs automatic tests with a tagged screenshot each: move a whole subtree (parent + children), scale a whole subtree,
 *      move / scale single elements, text and meters, and check whether the layout rewrites +0x30 every frame.
 * All of it goes to play_log_huddiag.txt as [HUDDIAG] lines, a SUMMARY block at the end. Cost when off: one flag test per indirect call.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include "recomp/gen/recomp_funcs.h"

extern int recomp_menu_up(void);
extern volatile LONG g_screenshot_request, g_screenshot_tag;

volatile int g_hud_diag_on;                 /* read by recomp_lookup_manual */

#define HD_MAXHOOK 24

static const uint32_t k_draw_fn[] = {       /* vtable slot 2 of every class whose slot 3 is the HUD base (sub_0015AD80) */
    0x00158040, 0x0015D9C0, 0x0015E2E0, 0x00163930, 0x00163990, 0x00164490, 0x00164FB0, 0x00165370, 0x00167460, 0x001677A0, 0x00168020,
    0x00168490, 0x00169C10, 0x00169DE0, 0x0016B0C0, 0x0016B160, 0x0016B8E0, 0x0016BEE0, 0x0016D850, 0x0016DBC0, 0x0016E050
};
#define HD_NHOOK ((int)(sizeof k_draw_fn / sizeof k_draw_fn[0]))

static void hl(const char *fmt, ...)
{
    va_list ap;
    fputs("[HUDDIAG] ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

static int rd32(uint32_t a, uint32_t *v)
{
    if (a < 0x1000u || a >= 0x90000000u)
        return 0;
    __try { *v = MEM32(a); return 1; } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static int wr32(uint32_t a, uint32_t v)
{
    if (a < 0x1000u || a >= 0x90000000u)
        return 0;
    __try { MEM32(a) = v; return 1; } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static float f_of(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t u_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float ff(uint32_t a) { uint32_t u; return rd32(a, &u) ? f_of(u) : -12345.0f; }
static uint32_t uu(uint32_t a) { uint32_t u; return rd32(a, &u) ? u : 0; }
static int wrf(uint32_t a, float f) { return wr32(a, u_of(f)); }

static uint32_t crc32s(const char *s)
{
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; s++) {
        int k;
        c ^= (unsigned char)*s;
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1u));
    }
    return ~c;
}

/* ---- names from hud2.xml (name="..." of every tag) ---------------------------------------------------------------- */

typedef struct { char name[48]; uint32_t crc; } Nm;
static Nm s_nm[300];
static int s_nnm;

static const char *nm_of(uint32_t crc, char *buf)
{
    int i;
    for (i = 0; i < s_nnm; i++)
        if (s_nm[i].crc == crc)
            return s_nm[i].name;
    snprintf(buf, 16, "crc_%08X", (unsigned)crc);
    return buf;
}

static void xml_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *x, *p;
    if (!f) {
        hl("xml: cannot open %s", path);
        return;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    x = (char *)malloc((size_t)sz + 1);
    if (!x) { fclose(f); return; }
    sz = (long)fread(x, 1, (size_t)sz, f);
    x[sz] = 0;
    fclose(f);
    p = x;
    while ((p = strchr(p, '<')) != NULL) {
        char *e;
        if (!strncmp(p, "<!--", 4)) {
            e = strstr(p + 4, "-->");
            if (!e) break;
            p = e + 3;
            continue;
        }
        e = strchr(p, '>');
        if (!e) break;
        if (strncmp(p, "<link", 5) && p[1] != '/' && p[1] != '?') {
            char *q = p;
            while (q < e && (q = strstr(q, "name=\"")) != NULL && q < e) {
                if (q > p && (q[-1] == ' ' || q[-1] == '\t')) {
                    char nmv[48];
                    char *s = q + 6, *t = strchr(s, '"');
                    if (t && t < e && (size_t)(t - s) < sizeof nmv && s_nnm < 300) {
                        int i, dup = 0;
                        memcpy(nmv, s, (size_t)(t - s));
                        nmv[t - s] = 0;
                        for (i = 0; i < s_nnm; i++)
                            if (!strcmp(s_nm[i].name, nmv))
                                dup = 1;
                        if (!dup) {
                            snprintf(s_nm[s_nnm].name, sizeof s_nm[0].name, "%s", nmv);
                            s_nm[s_nnm].crc = crc32s(nmv);
                            s_nnm++;
                        }
                    }
                    break;
                }
                q += 6;
            }
        }
        p = e + 1;
    }
    free(x);
}

/* ---- the element tree, collected from the draw wrappers ------------------------------------------------------------ */

typedef struct { uint32_t obj, vt, crc, parent; int depth; float sz[2], pos[2], lnk[2]; unsigned vis; } Node;
static Node s_nd[400];
static int s_nn;
static int s_depth;
static int s_dumped;

static void tree_note(uint32_t obj, int depth)
{
    int i;
    Node *n;
    if (s_dumped || s_nn >= 400)
        return;
    for (i = 0; i < s_nn; i++)
        if (s_nd[i].obj == obj)
            return;
    n = &s_nd[s_nn++];
    n->obj = obj;
    n->vt = uu(obj);
    n->crc = uu(obj + 0x54);
    n->parent = uu(obj + 0x10);
    n->depth = depth;
    n->sz[0] = ff(obj + 0x4C); n->sz[1] = ff(obj + 0x50);
    n->pos[0] = ff(obj + 0x30); n->pos[1] = ff(obj + 0x34);
    n->lnk[0] = ff(obj + 0x20); n->lnk[1] = ff(obj + 0x24);
    n->vis = uu(obj + 0x70) & 0xFFFFu;
}

static void tree_dump(void)
{
    int i;
    char b1[16], b2[16];
    s_dumped = 1;
    hl("TREE %d elements drawn (first-seen order, depth = nesting of the draw calls)", s_nn);
    for (i = 0; i < s_nn; i++) {
        Node *n = &s_nd[i];
        const char *pn = "-";
        int j;
        for (j = 0; j < s_nn; j++)
            if (s_nd[j].obj == n->parent) {
                pn = nm_of(s_nd[j].crc, b2);
                break;
            }
        hl("TREE %2d %*s%-18s obj=%08X vt=%08X parent=%-16s pos=(%g,%g) size=(%g,%g) link=(%g,%g) flags=%04X", n->depth, n->depth * 2, "",
           nm_of(n->crc, b1), (unsigned)n->obj, (unsigned)n->vt, pn, n->pos[0], n->pos[1], n->sz[0], n->sz[1], n->lnk[0], n->lnk[1], n->vis);
    }
}

/* ---- tests -------------------------------------------------------------------------------------------------------- */

enum { K_TRANS, K_SCALE, K_ONCE30 };
typedef struct { const char *name; int kind; float a, b; const char *what; } Test;
static const Test k_test[] = {
    { "ammo_dummy",       K_TRANS,  -120, -80, "move the ammo box subtree (parent + children)" },
    { "ammo_dummy",       K_SCALE,  1.5f, 0,   "scale the ammo box subtree x1.5 around its own position" },
    { "compass_dummy",    K_TRANS,  120, -80,  "move the compass subtree" },
    { "compass_dummy",    K_SCALE,  1.5f, 0,   "scale the compass subtree x1.5" },
    { "Ammo",             K_TRANS,  -120, -80, "move the ammo icon alone (+ its children)" },
    { "Ammo",             K_SCALE,  1.5f, 0,   "scale the ammo icon x1.5" },
    { "ammo_count",       K_TRANS,  -120, -80, "TEXT: move the ammo number" },
    { "ammo_count",       K_SCALE,  2.0f, 0,   "TEXT: scale the ammo number x2" },
    { "medkit_count",     K_TRANS,  120, -80,  "TEXT: move the medkit number" },
    { "stance_indicator", K_SCALE,  1.5f, 0,   "scale the stance figure x1.5" },
    { "health_meter_all", K_TRANS,  120, -80,  "move the health ring" },
    { "health_meter_all", K_SCALE,  1.5f, 0,   "scale the health ring x1.5" },
    { "rally_dummy",      K_TRANS,  -120, -80, "move the adrenaline bar subtree" },
    { "Ammo",             K_ONCE30, 50, 0,     "write +0x30 once (+50): does the layout put it back?" },
};
#define HD_NTEST ((int)(sizeof k_test / sizeof k_test[0]))

static int s_walked_done, s_done;
static int s_ti, s_phase, s_active;
static DWORD s_tstart, s_last, s_steady;
static uint32_t s_tcrc;
static int s_in, s_nmem;
static uint32_t s_root;
static float s_org[2];
static struct { int saved; uint32_t v[4]; } s_stk[64];
static float s_once_orig;
static int s_once_state, s_once_n;
static float s_once_v[16];
static char s_sum[16][400];
static long s_hits[HD_MAXHOOK];

static void shot(long tag)
{
    g_screenshot_tag = tag;
    InterlockedExchange(&g_screenshot_request, 1);
}

static void summary(void)
{
    int i;
    hl("SUMMARY ---------------------------------------------------------------------");
    hl("SUMMARY elements in tree=%d", s_nn);
    for (i = 0; i < HD_NHOOK; i++)
        hl("SUMMARY slot-2 hook %08X hits=%ld", (unsigned)k_draw_fn[i], s_hits[i]);
    for (i = 0; i < HD_NTEST; i++)
        hl("SUMMARY test %2d tag=%d  %s  [%s]  %s", i, 710 + i, k_test[i].name, k_test[i].what, s_sum[i]);
    hl("SUMMARY screenshots: 700 = baseline, 710+i = during test i, 799 = after all");
    hl("SUMMARY END");
}

static void t_end_cleanup(void)
{
    const Test *t = &k_test[s_ti];
    if (t->kind == K_ONCE30 && s_once_state) {
        uint32_t i;
        for (i = 0; i < (uint32_t)s_nn; i++)
            if (s_nd[i].crc == s_tcrc) {
                wrf(s_nd[i].obj + 0x30, s_once_orig);
                break;
            }
    }
    s_active = 0;
    s_in = 0;
}

static void t_step(DWORD now)
{
    const Test *t;
    if (s_ti >= HD_NTEST)
        return;
    t = &k_test[s_ti];
    if (s_phase == 0) {
        if (s_ti == 0) {
            shot(700);
            hl("baseline screenshot tag 700");
        }
        s_tcrc = crc32s(t->name);
        s_nmem = 0;
        s_sum[s_ti][0] = 0;
        s_once_state = 0;
        s_once_n = 0;
        hl("test %d START: %s [%s]", s_ti, t->name, t->what);
        s_tstart = now;
        s_phase = 1;
    } else if (s_phase == 1 && now - s_tstart > 700) {
        s_active = 1;
        s_tstart = now;
        s_phase = 2;
        hl("test %d: ON", s_ti);
    } else if (s_phase == 2 && now - s_tstart > 1100) {
        shot(710 + s_ti);
        hl("test %d: screenshot tag %d, subtree members touched=%d", s_ti, 710 + s_ti, s_nmem);
        s_tstart = now;
        s_phase = 3;
    } else if (s_phase == 3 && now - s_tstart > 800) {
        char b[400];
        int i, n = 0;
        t_end_cleanup();
        if (t->kind == K_ONCE30) {
            for (i = 0; i < s_once_n; i++)
                n += snprintf(b + n, sizeof b - (size_t)n, " %g", s_once_v[i]);
            snprintf(s_sum[s_ti], sizeof s_sum[0], "base %g, values on the next draws:%s", s_once_orig, b);
            hl("test %d ONCE: base %g, next draws:%s", s_ti, s_once_orig, b);
        } else {
            snprintf(s_sum[s_ti], sizeof s_sum[0], "%d elements were inside the subtree (see the 'member' lines)", s_nmem);
        }
        hl("test %d END", s_ti);
        s_ti++;
        s_phase = 0;
        s_tstart = now;
        if (s_ti >= HD_NTEST) {
            shot(799);
            s_done = 1;
            hl("all tests done, final screenshot tag 799");
            summary();
        }
    }
}

static void tick(void)
{
    DWORD now = GetTickCount();
    int menu = recomp_menu_up();
    if (menu || s_last == 0 || now - s_last > 1500) {
        if (s_phase) {
            hl("test %d aborted (menu / HUD stopped) -> restarting it", s_ti);
            t_end_cleanup();
            s_phase = 0;
        }
        s_steady = now;
    }
    s_last = now;
    if (menu || s_done)
        return;
    if (!s_walked_done) {
        if (now - s_steady > 4500) {
            s_walked_done = 1;
            xml_load("game\\DATA\\HUD\\shared\\hud2.xml");
            xml_load("game\\DATA\\HUD\\SP\\hud2.xml");
            hl("xml: %d names; scale globals 0x38DC58=%g 0x38DC5C=%g", s_nnm, ff(0x38DC58u), ff(0x38DC5Cu));
            tree_dump();
        }
        return;
    }
    if (now - s_steady < 5500)
        return;
    t_step(now);
}

static void hd_pre(int i, uint32_t self)
{
    int d;
    uint32_t crc;
    s_hits[i]++;
    tick();
    d = s_depth++;
    if (d < 0 || d >= 64)
        return;
    s_stk[d].saved = 0;
    tree_note(self, d);
    if (!s_active || s_ti >= HD_NTEST)
        return;
    crc = uu(self + 0x54);
    {
        const Test *t = &k_test[s_ti];
        if (t->kind == K_ONCE30) {
            if (crc == s_tcrc) {
                if (!s_once_state) {
                    s_once_orig = ff(self + 0x30);
                    wrf(self + 0x30, s_once_orig + t->a);
                    s_once_state = 1;
                } else if (s_once_n < 12) {
                    s_once_v[s_once_n++] = ff(self + 0x30);
                }
            }
            return;
        }
        if (!s_in && crc == s_tcrc) {
            s_in = 1;
            s_root = self;
            s_org[0] = ff(self + 0x30);
            s_org[1] = ff(self + 0x34);
        }
        if (s_in) {
            char b[16];
            if (t->kind == K_TRANS) {
                s_stk[d].v[0] = uu(self + 0x74);
                s_stk[d].v[1] = uu(self + 0x78);
                wrf(self + 0x74, f_of(s_stk[d].v[0]) + t->a);
                wrf(self + 0x78, f_of(s_stk[d].v[1]) + t->b);
            } else {
                float px = ff(self + 0x30), py = ff(self + 0x34);
                s_stk[d].v[0] = u_of(px);
                s_stk[d].v[1] = u_of(py);
                s_stk[d].v[2] = uu(self + 0x4C);
                s_stk[d].v[3] = uu(self + 0x50);
                wrf(self + 0x30, s_org[0] + (px - s_org[0]) * t->a);
                wrf(self + 0x34, s_org[1] + (py - s_org[1]) * t->a);
                wrf(self + 0x4C, f_of(s_stk[d].v[2]) * t->a);
                wrf(self + 0x50, f_of(s_stk[d].v[3]) * t->a);
            }
            s_stk[d].saved = 1;
            if (s_nmem == 0 || s_phase == 2) {
                static uint32_t last_logged;
                if (last_logged != self || s_nmem == 0)
                    hl("member (test %d) depth %d %s obj=%08X pos=(%g,%g) size=(%g,%g)", s_ti, d, nm_of(crc, b), (unsigned)self,
                       ff(self + 0x30), ff(self + 0x34), ff(self + 0x4C), ff(self + 0x50));
                last_logged = self;
            }
            s_nmem++;
        }
    }
}

static void hd_post(uint32_t self)
{
    int d = --s_depth;
    if (d < 0 || d >= 64)
        return;
    if (s_stk[d].saved) {
        if (k_test[s_ti < HD_NTEST ? s_ti : 0].kind == K_TRANS) {
            wr32(self + 0x74, s_stk[d].v[0]);
            wr32(self + 0x78, s_stk[d].v[1]);
        } else {
            wr32(self + 0x30, s_stk[d].v[0]);
            wr32(self + 0x34, s_stk[d].v[1]);
            wr32(self + 0x4C, s_stk[d].v[2]);
            wr32(self + 0x50, s_stk[d].v[3]);
        }
        s_stk[d].saved = 0;
    }
    if (s_in && self == s_root)
        s_in = 0;
}

static recomp_func_t s_ofn[HD_MAXHOOK];

static void hd_wrap(int i)
{
    uint32_t self = g_ecx;
    if (!s_ofn[i])
        s_ofn[i] = recomp_lookup(k_draw_fn[i]);
    hd_pre(i, self);
    g_ecx = self;
    if (s_ofn[i])
        s_ofn[i]();
    hd_post(self);
}

#define HD_STUB(n) static void hd_stub##n(void) { hd_wrap(n); }
HD_STUB(0) HD_STUB(1) HD_STUB(2) HD_STUB(3) HD_STUB(4) HD_STUB(5) HD_STUB(6) HD_STUB(7)
HD_STUB(8) HD_STUB(9) HD_STUB(10) HD_STUB(11) HD_STUB(12) HD_STUB(13) HD_STUB(14) HD_STUB(15)
HD_STUB(16) HD_STUB(17) HD_STUB(18) HD_STUB(19) HD_STUB(20) HD_STUB(21) HD_STUB(22) HD_STUB(23)

static recomp_func_t s_stub[HD_MAXHOOK] = {
    hd_stub0, hd_stub1, hd_stub2, hd_stub3, hd_stub4, hd_stub5, hd_stub6, hd_stub7,
    hd_stub8, hd_stub9, hd_stub10, hd_stub11, hd_stub12, hd_stub13, hd_stub14, hd_stub15,
    hd_stub16, hd_stub17, hd_stub18, hd_stub19, hd_stub20, hd_stub21, hd_stub22, hd_stub23
};

/* called by recomp_lookup_manual on every indirect call while g_hud_diag_on: the wrapper of a HUD draw function, or NULL */
recomp_func_t hud_diag_lookup(uint32_t va)
{
    int i;
    for (i = 0; i < HD_NHOOK; i++)
        if (k_draw_fn[i] == va)
            return s_stub[i];
    return NULL;
}

static void __cdecl hd_ctor(void)
{
    const char *e = getenv("RECOMP_HUDDIAG");
    if (e && *e && *e != '0')
        g_hud_diag_on = 1;
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) static void (__cdecl *hd_ctor_p)(void) = hd_ctor;
