/*
 * weapon_icon.c -- the picture of the gun lying on the ground, shown under the game's "Press [X] to pick up %1" / "swap %1 for %2" prompt.
 *
 * What the game does: a gun on the ground is a trigger (gen/recomp_0019.c sub_0009D040 = the player walked into its range, sub_0009CAA0 = walked
 * out). The prompt text is ONE string with a slot for the name (strings.viv WeaponPickup / WeaponSwap); the icon under it is ONE HUD sprite,
 * csa_sprite (hud2.xml, 64 x 64, linked under csa_richtext) that shows the sheet cell csa_swap_weapon: a pistol with two arrows, the same for every gun.
 *
 * What this does: the player's HUD message handler (gen/recomp_0032.c sub_001188A0, the "pick up %1" case) calls game_wpnicon_msg with the gun's
 * name text, which is mapped to a cell of mods\recomp\hud\weapon_icons.png (tools\hud\make_weapon_icons.py); sub_0009CAA0 (walked out) calls game_wpnicon_leave. While
 * that is set, the HUD draw wrappers of hud_layout.c are on, and when the csa_sprite is drawn they call game_wpnicon_draw: the game's own pistol is
 * skipped and the presenter (nv2a_gpu.c wpnicon_draw) draws the gun's picture at the sprite's place. A gun with no picture (unknown name, no atlas) keeps
 * the game's icon. The prompt text itself is not touched. Nothing runs while no gun prompt is up. RECOMP_WPNICON=0 turns it off.
 */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <ctype.h>

extern void nv2a_gpu_hud_wpnicon(int cell, float cx, float cy, float h, float alpha);
extern int game_guest_string(uint32_t va, char *out, size_t outsz);

volatile long g_wpnicon_on;                   /* read by recomp_lookup_manual: the HUD draw wrappers are wanted */

static int s_wi_cell = -1;                    /* the cell of the gun in range, -1 = none / no picture */
static char s_wi_name[32];
static DWORD s_wi_last;                       /* the last tick the sprite was drawn with our picture */
static int s_wi_disabled = -1;

/* the order of the cells = tools\hud\make_weapon_icons.py */
enum { WC_MP40, WC_THOMPSON, WC_STG, WC_KAR, WC_M1, WC_GEWEHR, WC_BAR, WC_MOSIN, WC_ENFIELD, WC_PPSH, WC_MG42, WC_SHOTGUN, WC_STEN, WC_MP28,
       WC_COLT, WC_WEBLEY, WC_LUGER, WC_STICK, WC_FRAG, WC_BRIT, WC_BAZOOKA, WC_GEWEHR_SC, WC_MOSIN_SC, WC_ENFIELD_SC, WC_M1_SC, WC_N };

static int wi_cell_for(const char *n)
{
    char l[48], c[48];
    int i, j = 0, sc;
    for (i = 0; n[i] && i < 47; i++)
        l[i] = (char)tolower((unsigned char)n[i]);
    l[i] = 0;
    for (i = 0; l[i]; i++)                               /* the same without spaces / dashes: "MP 40", "Kar-98K" */
        if (l[i] != ' ' && l[i] != '-' && l[i] != '_' && l[i] != '.')
            c[j++] = l[i];
    c[j] = 0;
    sc = strstr(c, "scope") || strstr(c, "sniper");
    if (strstr(c, "bazooka") || strstr(c, "panzer"))    return WC_BAZOOKA;
    if (strstr(c, "45auto") || strstr(c, "colt") || strstr(c, "1911") || strstr(c, "pistol")) return WC_COLT;
    if (strstr(c, "mp40"))                              return WC_MP40;
    if (strstr(c, "mp28"))                              return WC_MP28;
    if (strstr(c, "thompson"))                          return WC_THOMPSON;
    if (strstr(c, "sten"))                              return WC_STEN;
    if (!strcmp(c, "stg") || strstr(c, "stg4") || strstr(c, "mp44") || strstr(c, "sturm")) return WC_STG;
    if (strstr(c, "kar"))                               return WC_KAR;
    if (strstr(c, "gewehr") || strstr(c, "g43"))        return sc ? WC_GEWEHR_SC : WC_GEWEHR;
    if (!strcmp(c, "bar") || strstr(c, "browning"))     return WC_BAR;
    if (strstr(c, "mnvp"))                              return WC_MOSIN_SC;
    if (strstr(c, "mn1891") || strstr(c, "mosin") || strstr(c, "nagant")) return sc ? WC_MOSIN_SC : WC_MOSIN;
    if (strstr(c, "enfield"))                           return sc ? WC_ENFIELD_SC : WC_ENFIELD;
    if (strstr(c, "ppsh"))                              return WC_PPSH;
    if (strstr(c, "mg42"))                              return WC_MG42;
    if (strstr(c, "shotgun"))                           return WC_SHOTGUN;
    if (strstr(c, "webley") || strstr(c, "revolver"))   return WC_WEBLEY;
    if (strstr(c, "luger") || strstr(c, "p38") || strstr(c, "p08")) return WC_LUGER;
    if (strstr(c, "stick"))                             return WC_STICK;
    if (strstr(c, "frag"))                              return WC_FRAG;
    if (strstr(c, "brit") || strstr(c, "mills"))        return WC_BRIT;
    if (strstr(c, "garand") || !strncmp(c, "m1", 2))    return sc ? WC_M1_SC : WC_M1;     /* M1Scoped, M1C */
    return -1;
}

static int wi_off(void)
{
    if (s_wi_disabled < 0) {
        const char *e = getenv("RECOMP_WPNICON");
        s_wi_disabled = e && e[0] == '0';
    }
    return s_wi_disabled;
}

/* gen/recomp_0032.c sub_001188A0 (the player's HUD message handler), the "pick up %1" case: name = the guest pointer of the gun's name
 * that is about to be put into the prompt text (the same string the game prints, e.g. "MP40 SMG"). Called each time the message is built. */
void game_wpnicon_msg(uint32_t name)
{
    static unsigned logs;
    static char last[48];
    extern ptrdiff_t g_xbox_mem_offset;
    char txt[48];
    int ok, cell;
    if (wi_off())
        return;
    ok = game_guest_string(name, txt, sizeof txt);
    if (!ok) {                                          /* 16-bit text? */
        const uint8_t *m = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
        int i;
        if (name >= 0x10000u && name < 0x84000000u && m[name] && !m[name + 1] && m[name + 2]) {
            for (i = 0; i < 46 && m[name + 2 * (uint32_t)i] && !m[name + 2 * (uint32_t)i + 1]; i++)
                txt[i] = (char)m[name + 2 * (uint32_t)i];
            txt[i] = 0;
            ok = i > 0;
        }
    }
    cell = ok ? wi_cell_for(txt) : -1;
    if (logs < 80u && (!ok || strcmp(last, txt))) {
        logs++;
        fprintf(stderr, "[WPNICON] prompt: name ptr %08X text '%s' -> cell %d\n", (unsigned)name, ok ? txt : "(not text)", cell);
    }
    snprintf(last, sizeof last, "%s", ok ? txt : "");
    s_wi_cell = cell;
    snprintf(s_wi_name, sizeof s_wi_name, "%s", ok ? txt : "");
    s_wi_last = GetTickCount() | 1u;
    if (cell >= 0)
        InterlockedExchange(&g_wpnicon_on, 1);
}

/* sub_0009CAA0: the player walked out of range */
void game_wpnicon_leave(void)
{
    if (s_wi_cell < 0 && !g_wpnicon_on)
        return;
    s_wi_cell = -1;
    s_wi_last = 0;
    InterlockedExchange(&g_wpnicon_on, 0);
    nv2a_gpu_hud_wpnicon(-1, 0, 0, 0, 0);
}

/* hud_layout.c lay_pre, for csa_sprite when it is about to be drawn: (px, py, sx, sy) = its place and size in 640 x 480 layout units.
 * Returns 1 = skip the game's draw (our picture is submitted instead). */
int game_wpnicon_draw(float px, float py, float sx, float sy, unsigned vis, unsigned alpha)
{
    DWORD now = GetTickCount();
    float cx, cy, h;
    static unsigned vlogs;
    static unsigned last_va = 0xFFFFFFFFu;
    if (s_wi_cell < 0)
        return 0;
    if (((vis & 0xFFu) << 8 | (alpha & 0xFFu)) != last_va && vlogs++ < 60u)       /* the game hides the prompt through one of these: log the changes */
        fprintf(stderr, "[WPNICON] sprite visible byte %u alpha byte %u\n", vis & 0xFFu, alpha & 0xFFu);
    last_va = (vis & 0xFFu) << 8 | (alpha & 0xFFu);
    if (!(vis & 0xFFu) || !(alpha & 0xFFu))               /* the prompt is hidden (the game still calls the draw): show nothing of ours */
        return 0;
    if (s_wi_last && (int)(now - s_wi_last) > 600) {       /* the sprite was gone for a while: the prompt was over (no walk-out event came) */
        s_wi_cell = -1;
        s_wi_last = 0;
        InterlockedExchange(&g_wpnicon_on, 0);
        return 0;
    }
    if (sx < 4.0f || sy < 4.0f)
        return 0;
    cx = (px + sx * 0.5f) / 640.0f;
    cy = (py + sy * 0.5f) / 480.0f;
    h = sy / 480.0f * 0.80f;                               /* the gun is wide: a little lower than the sprite's square */
    nv2a_gpu_hud_wpnicon(s_wi_cell, cx, cy, h, (float)(alpha & 0xFFu) / 255.0f);
    {
        static unsigned logs;
        static int last_cell = -2;
        if (last_cell != s_wi_cell && logs++ < 40u)
            fprintf(stderr, "[WPNICON] drawing '%s' (cell %d) at %.1f,%.1f size %.1fx%.1f\n", s_wi_name, s_wi_cell, px, py, sx, sy);
        last_cell = s_wi_cell;
    }
    s_wi_last = now ? now : 1;
    return 1;
}
