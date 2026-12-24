/* WEAPONS OF OTHER LEVELS ON THE GROUND (2026-12-23). sub_00037CD0 makes every pickup. When its caller asks for a physics body it takes the
 * size of the body from the ground mesh of the weapon's model. A weapon brought in from another level has no such mesh here (that is why our own
 * meshes are drawn, gibs.c m9_ground_tick): the size came out as +-FLT_MAX, the body's place as NaN, and the weapon was nowhere. 1_24's own
 * ground weapons ask for physics, 1_2's do not, so it worked in one level and not in the other.
 *
 * Now a body is made only from a mesh with a sane size; without one the weapon lies still where it was put, which is what the game itself
 * does with the gun the player leaves behind (its call from 0x120314). RECOMP_GROUNDSTILL=0 = as before. */
#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static int gw_ptr(uint32_t p) { return p >= 0x80000000u && p < 0x83FFFF00u; }

/* 1 = the model of this pickup has a ground mesh the game can draw and measure (the same two parts sub_0014DDC0 reads) */
int game_ground_mesh(uint32_t obj)
{
    uint32_t w, m, part;
    int i, k, n = 0;
    if (!gw_ptr(obj) || !gw_ptr(w = MEM32(obj + 0xCCu)) || !gw_ptr(m = MEM32(w + 0x10u)))
        return 0;
    for (i = 0; i < 2; i++) {
        part = MEM32(m + 0x24u + 4u * (uint32_t)i);
        if (!part)
            continue;
        if (!gw_ptr(part))
            return 0;
        for (k = 0; k < 3; k++) {
            float lo = MEMF(part + 0x6Cu + 4u * (uint32_t)k), hi = MEMF(part + 0x7Cu + 4u * (uint32_t)k), c = MEMF(part + 0x8Cu + 4u * (uint32_t)k);
            if (!(lo > -50.0f && hi < 50.0f && hi > lo && c > -50.0f && c < 50.0f))     /* (false for NaN too) */
                return 0;
        }
        n++;
    }
    return n > 0;
}

/* In sub_00037CD0, where it decides about the body. want = the caller's answer; returns the one to use. */
uint32_t game_ground_physics(uint32_t obj, uint32_t kind, uint32_t caller, uint32_t want)
{
    static int on = -1, lines;
    int mesh = game_ground_mesh(obj);
    uint32_t use;
    if (on < 0) {
        const char *e = getenv("RECOMP_GROUNDSTILL");
        on = !(e && e[0] == '0');
    }
    use = on && !mesh ? 0u : want;
    if ((caller == 0x0018A000u || caller == 0x00120314u || use != want) && lines < 400) {       /* placed with the editor, or left by the player */
        lines++;
        fprintf(stderr, "[GWEAPON] kind %08X from %X: mesh %d, physics asked %u used %u, at %.2f %.2f %.2f\n", (unsigned)kind, (unsigned)caller, mesh,
                (unsigned)(want & 0xFFu), (unsigned)(use & 0xFFu), (double)MEMF(obj + 0x60u), (double)MEMF(obj + 0x64u), (double)MEMF(obj + 0x68u));
    }
    return use;
}
