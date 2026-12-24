/* THE MIDDLE OF THE WINDOW OF MAP CELLS (2026-12-23). The game draws the 5x5 cells (25 m each) round a point 37.5 m ahead of the player
 * (see comp_keep.c). Which cell that point is in was asked again every tick, so when it lay on the line between two cells, the
 * smallest movement (breathing, the camera's sway) moved the whole window one cell there and back, every one or two frames. Until 2026-12-22
 * a cell took most of a second to come back; since the cells stay loaded they come and go in the same frame, so a row of buildings and
 * fences 50 m away flickered (1_24: 114 times in one session).
 *
 * Now the window moves on only when the point is more than CC_KEEP cells (4 m) past the line. It is still 5x5 cells, so it costs the
 * same. RECOMP_CELLCENTER=0 = as before. */
#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include <windows.h>
#include <stdlib.h>

#define CC_KEEP 0.16f

static int s_cc_x, s_cc_y;               /* the window's middle cell */

/* f = the point in cells, c = its cell (the game cuts the fraction off, so cell 0 reaches from -1 to 1 and cell -1 from -2 to -1) */
static int cc_keep(float f, int c, int last)
{
    float lo = (float)(last > 0 ? last : last - 1), hi = (float)(last < 0 ? last : last + 1);
    return last != c && f > lo - CC_KEEP && f < hi + CC_KEEP ? last : c;
}

/* sub_0010B440: pos = the point, *x / *y = its cell as the game worked it out. Only for the window that is asked for every tick (flags 0xE);
 * after a pause of half a second (a level load, a restart) it starts afresh. */
void game_comp_center(uint32_t mgr, uint32_t pos, uint32_t flags, uint32_t *x, uint32_t *y)
{
    static int on = -1;
    static uint32_t lm;
    static DWORD lt;
    DWORD now;
    float size;
    if (on < 0) {
        const char *e = getenv("RECOMP_CELLCENTER");
        on = !(e && e[0] == '0');
    }
    if (!on || flags != 0xEu)
        return;
    size = MEMF(mgr + 0xC4u);
    if (!(size > 1.0f))
        return;
    now = GetTickCount();
    if (lm == mgr && now - lt < 500u) {
        *x = (uint32_t)cc_keep((MEMF(pos) - MEMF(mgr + 0xD0u)) / size, (int)*x, s_cc_x);
        *y = (uint32_t)cc_keep((MEMF(pos + 4u) - MEMF(mgr + 0xD4u)) / size, (int)*y, s_cc_y);
    }
    lm = mgr;
    lt = now;
    s_cc_x = (int)*x;
    s_cc_y = (int)*y;
}
