/*
 * hud_layout.c -- "Customize HUD": move and resize every HUD element (Recomp Settings > Customize HUD).
 *
 * How it works (measured with hud_diag.c, 2026-12-09): the game draws its HUD as a tree of objects. vtable slot 2 of every
 * HUD class is "Draw": it draws the element, then calls slot 2 of each child (the children are drawn INSIDE the parent's call).
 * Each object keeps its final screen position at +0x30/+0x34 (640 x 480 layout units), its size at +0x4C/+0x50 and (text only)
 * the font scale at +0x90, and the layout never rewrites them while playing. So around the draw of an element this module
 * writes a moved / scaled copy of those fields, lets the game draw, and puts the originals back: no frame is added, nothing
 * is touched when every element is at its default, and the change is live while the Settings menu is open over the game.
 *
 * A chosen element carries all its children with it (the compass takes its ring, the medkit number, the stance figure...).
 * Several elements nest: the child's own change is applied on top of its parent's. Scaling is about the element's centre.
 *
 * ini: hud_pos_<id>=dx,dy,percent   (dx, dy in layout units, percent 25..300, default 0,0,100)
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp/gen/recomp_funcs.h"

extern volatile long g_wpnicon_on;                /* weapon_icon.c */
extern int game_wpnicon_draw(float px, float py, float sx, float sy, unsigned vis, unsigned alpha);
volatile LONG g_hud_layout_on;               /* 1 while any element is not at its default: read by recomp_lookup_manual */

/* alpha 25..100 (percent), hide = the element is not drawn at all, fix = scale about the screen centre and leave the root itself alone
 * (the damage ring: the game places its children from the root every frame) */
typedef struct { const char *id, *label, *root; uint32_t crc; int dx, dy, pct, alpha, hide, fix; } LayEl;
static LayEl s_el[] = {
    { "compass",   "Compass and health ring", "compass_dummy" },
    { "stance",    "Stance figure",           "stance_indicator" },
    { "medkit",    "Medkit count",            "medkit_count" },
    { "revive",    "Revive icon",             "Revive" },
    { "ammobox",   "Ammo panel (all)",        "ammo_dummy" },
    { "ammo",      "Ammo icon and numbers",   "Ammo" },
    { "grenade",   "Grenade icon and count",  "Grenade" },
    { "rally",     "Adrenaline bar",          "rally_dummy" },
    { "overheat",  "Overheat meter",          "overheat_indicator" },
    { "stopwatch", "Stopwatch",               "stopwatchtimer" },
    { "hitring",   "Damage direction ring",   "hit_indicator", 0, 0, 0, 0, 0, 0, 1 },
    /* our own overlays, drawn by the presenter (no game object: the root name never matches); see hudlay_apply */
    { "stamina",   "Stamina bar (capsule)",   "__ov_stamina" },
    { "firemode",  "Fire mode badge",         "__ov_firemode" },
    { "grentimer", "Grenade countdown",       "__ov_grentimer" },
    { "weight",    "Weight indicator",        "__ov_weight" },
    { "mmground",  "Mounted gun rounds left", "__ov_mmground" },
    { "strike",    "Air strike timer",        "__ov_strike" },
};
/* the element this one is drawn inside (-1 = none): the same tree as the game's, so the editor and the game compose alike */
static const int k_parent[] = { -1, 3, 0, 0, -1, 4, 4, 4, 4, -1, -1, 1, -1, -1, -1, 8, -1 };
/* where the game puts each one (640 x 480 layout units: x, y, width, height), for the HUD editor's picture */
static const float k_def[][4] = {
    { 37, 309, 128, 128 }, { 169, 378.6f, 28, 61 }, { 105, 421.7f, 18, 18 }, { 126, 413, 40, 30 }, { 442, 413, 150, 30 },
    { 501, 413, 91, 30 }, { 442, 413, 59, 30 }, { 446, 386, 149, 21 }, { 502, 414, 90, 29 }, { 288, 98.6f, 64, 64 },
    { 278.5f, 209.5f, 83, 57 },
    { 196.5f, 388.8f, 11, 57.6f }, { 266.5f, 384, 107, 29.8f }, { 597.7f, 198, 27, 36 },
    { 211, 403, 58, 29 },                       /* weight indicator: centre (240, 417.6) = the point weight_overlay passes */
    { 519, 382, 56, 29 },                       /* mounted gun rounds: centre (547, 396.5) = above the overheat icon, what mmg_poll passes */
    { 582, 252, 34, 18 },                       /* air strike timer: centre (599, 261), right side under the grenade countdown */
};
#define LN ((int)(sizeof s_el / sizeof s_el[0]))
static int s_init;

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

static void lay_init(void)
{
    int i;
    if (s_init)
        return;
    s_init = 1;
    for (i = 0; i < LN; i++) {
        s_el[i].crc = crc32s(s_el[i].root);
        s_el[i].pct = 100;
        s_el[i].alpha = 100;
    }
}

static int lay_active(const LayEl *e) { return e->dx || e->dy || e->pct != 100 || e->alpha != 100 || e->hide; }

static volatile LONG s_edit;                 /* 1 while the Customize HUD page is open: every element is forced onto the screen */
static DWORD s_grace_until;                  /* after a change the wrappers stay on for a moment: the health ring caches its vertices */
static uint32_t s_ph;                        /* guest page holding the placeholder strings of the edit mode (0 = none) */
static int s_ph_tried;
static int s_logn;
static uint32_t s_logged[160];

static void lay_flag(void)
{
    int i, any = s_edit ? 1 : 0;
    for (i = 0; i < LN; i++)
        if (lay_active(&s_el[i]))
            any = 1;
    if (!any && s_grace_until && (int)(GetTickCount() - s_grace_until) < 0)
        any = 1;
    InterlockedExchange(&g_hud_layout_on, any);
}

extern volatile LONG g_screenshot_request, g_screenshot_tag;
static DWORD s_shot_at;                      /* edit mode: a screenshot of the game once things have been still for a moment */
static int s_shots;
static void lay_arm_shot(void) { if (s_shots < 8) { s_shot_at = GetTickCount() + 1500u; if (!s_shot_at) s_shot_at = 1; } }

static void lay_touch(void) { s_grace_until = GetTickCount() + 1000u; if (!s_grace_until) s_grace_until = 1; }

/* ---- API for the settings menu ------------------------------------------------------------------------------------ */

int hudlay_count(void)               { lay_init(); return LN; }
const char *hudlay_label(int i)      { lay_init(); return s_el[(unsigned)i < (unsigned)LN ? i : 0].label; }
void hudlay_get(int i, int *dx, int *dy, int *pct)
{
    lay_init();
    if ((unsigned)i >= (unsigned)LN)
        i = 0;
    *dx = s_el[i].dx;
    *dy = s_el[i].dy;
    *pct = s_el[i].pct;
}
void hudlay_set(int i, int dx, int dy, int pct)
{
    lay_init();
    if ((unsigned)i >= (unsigned)LN)
        return;
    s_el[i].dx = dx < -640 ? -640 : dx > 640 ? 640 : dx;
    s_el[i].dy = dy < -480 ? -480 : dy > 480 ? 480 : dy;
    s_el[i].pct = pct < 25 ? 25 : pct > 300 ? 300 : pct;
    lay_touch();
    lay_flag();
    if (s_edit)
        lay_arm_shot();
}
void hudlay_get2(int i, int *alpha, int *hide)
{
    lay_init();
    if ((unsigned)i >= (unsigned)LN)
        i = 0;
    *alpha = s_el[i].alpha;
    *hide = s_el[i].hide;
}
void hudlay_set2(int i, int alpha, int hide)
{
    lay_init();
    if ((unsigned)i >= (unsigned)LN)
        return;
    s_el[i].alpha = alpha < 10 ? 10 : alpha > 100 ? 100 : alpha;
    s_el[i].hide = hide ? 1 : 0;
    lay_touch();
    lay_flag();
}
void hudlay_reset_all(void)
{
    int i;
    lay_init();
    for (i = 0; i < LN; i++) {
        s_el[i].dx = s_el[i].dy = 0;
        s_el[i].pct = 100;
        s_el[i].alpha = 100;
        s_el[i].hide = 0;
    }
    lay_touch();
    lay_flag();
}

/* element i: layout = S * default + (Ox, Oy), with its parents' changes applied first (the same composition as lay_pre) */
void hudlay_affine(int i, float *S, float *Ox, float *Oy)
{
    float s0 = 1.0f, ox = 0.0f, oy = 0.0f, s, cx, cy;
    lay_init();
    if ((unsigned)i >= (unsigned)LN) {
        *S = 1.0f; *Ox = 0.0f; *Oy = 0.0f;
        return;
    }
    if (k_parent[i] >= 0)
        hudlay_affine(k_parent[i], &s0, &ox, &oy);
    s = (float)s_el[i].pct / 100.0f;
    cx = s0 * (k_def[i][0] + k_def[i][2] * 0.5f) + ox;
    cy = s0 * (k_def[i][1] + k_def[i][3] * 0.5f) + oy;
    if (s_el[i].fix) {
        cx = 320.0f;
        cy = 240.0f;
    }
    *Ox = s * ox + (1.0f - s) * cx + (float)s_el[i].dx;
    *Oy = s * oy + (1.0f - s) * cy + (float)s_el[i].dy;
    *S = s * s0;
}

int hudlay_parent(int i) { return (unsigned)i < (unsigned)(sizeof k_parent / sizeof k_parent[0]) ? k_parent[i] : -1; }

/* An overlay of ours that the presenter draws from fractions of the picture: *fx, *fy = a point, *fh = a length (all as the call
 * site would pass them). They are moved and scaled by element i's change. Returns 0 when the element is hidden. alpha: 0..1. */
int hudlay_apply(int i, float *fx, float *fy, float *fh, float *alpha)
{
    float S, Ox, Oy;
    lay_init();
    if ((unsigned)i >= (unsigned)LN)
        return 1;
    if (alpha)
        *alpha = (float)s_el[i].alpha / 100.0f;
    if (s_el[i].hide)
        return 0;
    if (!lay_active(&s_el[i]) && k_parent[i] < 0)
        return 1;
    hudlay_affine(i, &S, &Ox, &Oy);
    if (S == 1.0f && Ox == 0.0f && Oy == 0.0f)
        return 1;
    if (fx) *fx = S * *fx + Ox / 640.0f;
    if (fy) *fy = S * *fy + Oy / 480.0f;
    if (fh) *fh = S * *fh;
    return 1;
}

void hudlay_default(int i, float *x, float *y, float *w, float *h)
{
    if ((unsigned)i >= (unsigned)LN)
        i = 0;
    *x = k_def[i][0]; *y = k_def[i][1]; *w = k_def[i][2]; *h = k_def[i][3];
}
void hudlay_edit_set(int on) { (void)on; }

void hudlay_ini_write(FILE *f)
{
    int i;
    lay_init();
    for (i = 0; i < LN; i++)
        if (lay_active(&s_el[i]))
            fprintf(f, "hud_pos_%s=%d,%d,%d,%d,%d\n", s_el[i].id, s_el[i].dx, s_el[i].dy, s_el[i].pct, s_el[i].alpha, s_el[i].hide);
}

/* one ini line: 1 = taken */
int hudlay_ini_line(const char *line)
{
    int i;
    if (strncmp(line, "hud_pos_", 8))
        return 0;
    lay_init();
    for (i = 0; i < LN; i++) {
        size_t n = strlen(s_el[i].id);
        if (!strncmp(line + 8, s_el[i].id, n) && line[8 + n] == '=') {
            int dx = 0, dy = 0, pct = 100, alpha = 100, hide = 0;
            sscanf(line + 9 + n, "%d,%d,%d,%d,%d", &dx, &dy, &pct, &alpha, &hide);
            hudlay_set(i, dx, dy, pct);
            hudlay_set2(i, alpha, hide);
            return 1;
        }
    }
    return 0;
}

/* ---- layout slots: mods\recomp\hud\layout1.ini .. layout3.ini, the same lines as the ini --------------------------------------- */

static void preset_path(int n, char *p, size_t sz)
{
    const char *e = getenv("RECOMP_MODS_DIR");
    snprintf(p, sz, "%s\\recomp\\hud\\layout%d.ini", e && e[0] ? e : "mods", n + 1);
}
int hudlay_preset_exists(int n)
{
    char p[MAX_PATH];
    preset_path(n, p, sizeof p);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}
int hudlay_preset_save(int n)
{
    char p[MAX_PATH];
    FILE *f;
    int i;
    lay_init();
    preset_path(n, p, sizeof p);
    f = fopen(p, "w");
    if (!f)
        return 0;
    for (i = 0; i < LN; i++)
        fprintf(f, "hud_pos_%s=%d,%d,%d,%d,%d\n", s_el[i].id, s_el[i].dx, s_el[i].dy, s_el[i].pct, s_el[i].alpha, s_el[i].hide);
    fclose(f);
    return 1;
}
int hudlay_preset_load(int n)
{
    char p[MAX_PATH], line[128];
    FILE *f;
    preset_path(n, p, sizeof p);
    f = fopen(p, "r");
    if (!f)
        return 0;
    hudlay_reset_all();
    while (fgets(line, sizeof line, f))
        hudlay_ini_line(line);
    fclose(f);
    return 1;
}

/* ---- the draw wrappers --------------------------------------------------------------------------------------------- */

#define LD_MAX 48
static const uint32_t k_draw_fn[] = {        /* vtable slot 2 (Draw) of every HUD class */
    0x00158040, 0x0015D9C0, 0x0015E2E0, 0x00163930, 0x00163990, 0x00164490, 0x00164FB0, 0x00165370, 0x00167460, 0x001677A0, 0x00168020,
    0x00168490, 0x00169C10, 0x00169DE0, 0x0016B0C0, 0x0016B160, 0x0016B8E0, 0x0016BEE0, 0x0016D850, 0x0016DBC0, 0x0016E050
};
#define LK ((int)(sizeof k_draw_fn / sizeof k_draw_fn[0]))
#define VT_TEXT 0x0031ED34u

#define VT_RING 0x0031FCD4u                  /* meter class: health_meter (the ring), morale_meter, stopwatchmeter */
#define M_POS   1u                           /* +0x30 +0x34 +0x4C +0x50 written */
#define M_FONT  2u                           /* text font scale +0x90 */
#define M_RING  4u                           /* ring radius +0x10C and thickness +0xE20 */
#define M_VIS   8u                           /* visible byte +0x72 */
#define M_ALPHA 16u                          /* alpha byte +0x4B */
#define M_TEXT  32u                          /* text pointer +0x98 */

/* p' = S * p + O; root = the listed element this node sits in (-1 = none); mask = what was written, to put back */
typedef struct { float S, Ox, Oy, am; int root, force; uint32_t mask; uint32_t sv[8]; uint8_t vis, alpha; } Acc;
static Acc s_acc[LD_MAX];
static int s_depth;

static float f_of(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t u_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* returns 1 = this element is hidden: the original draw is skipped (children included) */
static int lay_pre(uint32_t self)
{
    int d = s_depth++;
    Acc *a, *p;
    int skip = 0, own_pos = 1;
    if (d >= LD_MAX)
        return 0;
    a = &s_acc[d];
    p = d ? &s_acc[d - 1] : NULL;
    a->mask = 0;
    a->S = p ? p->S : 1.0f;
    a->Ox = p ? p->Ox : 0.0f;
    a->Oy = p ? p->Oy : 0.0f;
    a->am = p ? p->am : 1.0f;
    a->root = p ? p->root : -1;
    a->force = p ? p->force : 0;
    if (d == 0 && s_shot_at && (int)(GetTickCount() - s_shot_at) >= 0) {
        s_shot_at = 0;
        g_screenshot_tag = 900 + s_shots++;
        InterlockedExchange(&g_screenshot_request, 1);
    }
    if (d == 0 && s_grace_until && (int)(GetTickCount() - s_grace_until) >= 0) {   /* the settle time after a change is over */
        s_grace_until = 0;
        lay_flag();
    }
    if (self < 0x1000u || self >= 0x90000000u)
        return 0;
    __try {
        uint32_t crc = MEM32(self + 0x54), vt = MEM32(self);
        float px = f_of(MEM32(self + 0x30)), py = f_of(MEM32(self + 0x34));
        float sx = f_of(MEM32(self + 0x4C)), sy = f_of(MEM32(self + 0x50));
        int i;
        if (g_wpnicon_on) {                              /* the pickup icon under a gun's prompt: our picture instead (weapon_icon.c) */
            static uint32_t csa_crc;
            if (!csa_crc)
                csa_crc = crc32s("csa_sprite");
            if (crc == csa_crc && (px != 0.0f || py != 0.0f) && game_wpnicon_draw(px, py, sx, sy, MEM8(self + 0x72), MEM8(self + 0x4B)))
                return 1;
        }
        for (i = 0; i < LN; i++)
            if (s_el[i].crc == crc) {
                a->root = i;
                /* the engine builds the HUD twice; the stale copy of an image element sits at (0,0) and must stay hidden */
                a->force = (px != 0.0f || py != 0.0f || vt != 0x0031F448u);
                if (s_el[i].hide) {
                    skip = 1;
                } else if (lay_active(&s_el[i])) {
                    float s = (float)s_el[i].pct / 100.0f;
                    float cx = a->S * (px + sx * 0.5f) + a->Ox, cy = a->S * (py + sy * 0.5f) + a->Oy;   /* centre of the element, as drawn now */
                    if (s_el[i].fix) {                  /* the damage ring: about the middle of the screen, the root stays */
                        cx = 320.0f;
                        cy = 240.0f;
                        own_pos = 0;
                    }
                    a->Ox = s * a->Ox + (1.0f - s) * cx + (float)s_el[i].dx;
                    a->Oy = s * a->Oy + (1.0f - s) * cy + (float)s_el[i].dy;
                    a->S *= s;
                    a->am *= (float)s_el[i].alpha / 100.0f;
                }
                break;
            }
        if (skip)
            return 1;
        if (a->am < 0.999f) {                            /* opacity: the alpha byte of this node times the chosen percent */
            a->alpha = MEM8(self + 0x4B);
            a->mask |= M_ALPHA;
            MEM8(self + 0x4B) = (uint8_t)((float)a->alpha * a->am + 0.5f);
        }
        if (own_pos && (a->S != 1.0f || a->Ox != 0.0f || a->Oy != 0.0f)) {
            a->sv[0] = MEM32(self + 0x30);
            a->sv[1] = MEM32(self + 0x34);
            a->sv[2] = MEM32(self + 0x4C);
            a->sv[3] = MEM32(self + 0x50);
            a->mask |= M_POS;
            MEM32(self + 0x30) = u_of(a->S * px + a->Ox);
            MEM32(self + 0x34) = u_of(a->S * py + a->Oy);
            MEM32(self + 0x4C) = u_of(a->S * sx);
            MEM32(self + 0x50) = u_of(a->S * sy);
            if (vt == VT_TEXT) {
                a->sv[4] = MEM32(self + 0x90);
                a->mask |= M_FONT;
                MEM32(self + 0x90) = u_of(a->S * f_of(a->sv[4]));
            } else if (vt == VT_RING && a->S != 1.0f) {   /* the ring's own radius and thickness */
                a->sv[5] = MEM32(self + 0x10C);
                a->sv[6] = MEM32(self + 0xE20);
                a->mask |= M_RING;
                MEM32(self + 0x10C) = u_of(a->S * f_of(a->sv[5]));
                MEM32(self + 0xE20) = u_of(a->S * f_of(a->sv[6]));
            }
        }
        /* the ring keeps its vertices until the health changes (sub_00162740 compares +0xE10 with +0x100): a value that
         * differs forces it to rebuild at the place and size written above. The rebuild stores +0xE10 itself. */
        if (vt == VT_RING && (a->mask & M_POS || s_grace_until))
            MEM32(self + 0xE10) = u_of(-1234.0f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        a->mask = 0;
        skip = 0;
    }
    return skip;
}

static void lay_post(uint32_t self)
{
    int d = --s_depth;
    uint32_t m;
    if (d < 0 || d >= LD_MAX || !s_acc[d].mask)
        return;
    m = s_acc[d].mask;
    __try {
        if (m & M_POS) {
            MEM32(self + 0x30) = s_acc[d].sv[0];
            MEM32(self + 0x34) = s_acc[d].sv[1];
            MEM32(self + 0x4C) = s_acc[d].sv[2];
            MEM32(self + 0x50) = s_acc[d].sv[3];
        }
        if (m & M_FONT)
            MEM32(self + 0x90) = s_acc[d].sv[4];
        if (m & M_RING) {
            MEM32(self + 0x10C) = s_acc[d].sv[5];
            MEM32(self + 0xE20) = s_acc[d].sv[6];
        }
        if (m & M_VIS)
            MEM8(self + 0x72) = s_acc[d].vis;
        if (m & M_ALPHA)
            MEM8(self + 0x4B) = s_acc[d].alpha;
        if (m & M_TEXT)
            MEM32(self + 0x98) = s_acc[d].sv[7];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    s_acc[d].mask = 0;
}

static recomp_func_t s_ofn[LK];

static void lay_wrap(int i)
{
    uint32_t self = g_ecx;
    if (!s_ofn[i])
        s_ofn[i] = recomp_lookup(k_draw_fn[i]);
    int skip = lay_pre(self);
    g_ecx = self;
    if (skip)
        g_esp += 4;                  /* the original is not run: its `ret` is done here (every HUD Draw is a plain ret) */
    else if (s_ofn[i])
        s_ofn[i]();
    lay_post(self);
}

#define LAY_STUB(n) static void lay_stub##n(void) { lay_wrap(n); }
LAY_STUB(0) LAY_STUB(1) LAY_STUB(2) LAY_STUB(3) LAY_STUB(4) LAY_STUB(5) LAY_STUB(6) LAY_STUB(7)
LAY_STUB(8) LAY_STUB(9) LAY_STUB(10) LAY_STUB(11) LAY_STUB(12) LAY_STUB(13) LAY_STUB(14) LAY_STUB(15)
LAY_STUB(16) LAY_STUB(17) LAY_STUB(18) LAY_STUB(19) LAY_STUB(20)

static recomp_func_t s_stub[LK] = {
    lay_stub0, lay_stub1, lay_stub2, lay_stub3, lay_stub4, lay_stub5, lay_stub6, lay_stub7,
    lay_stub8, lay_stub9, lay_stub10, lay_stub11, lay_stub12, lay_stub13, lay_stub14, lay_stub15,
    lay_stub16, lay_stub17, lay_stub18, lay_stub19, lay_stub20
};

/* recomp_lookup_manual, while g_hud_layout_on: the wrapper of a HUD draw function, or NULL */
recomp_func_t hud_layout_lookup(uint32_t va)
{
    int i;
    if (va < 0x00158000u || va > 0x0016E100u)
        return NULL;
    for (i = 0; i < LK; i++)
        if (k_draw_fn[i] == va)
            return s_stub[i];
    return NULL;
}
