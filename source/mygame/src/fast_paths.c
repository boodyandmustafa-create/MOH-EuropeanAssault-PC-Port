/* The game's busiest small loops written by hand. Each writes the same bytes to the same places as the translated function it stands in
 * front of (tools_dbg/fast_paths_test.py compares them), it only does so without the push, pop and copy of every step.
 * RECOMP_FASTPATH=0 leaves the translated functions in charge. */
#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include <stdlib.h>
#include <emmintrin.h>

#define U(a) (*(volatile uint32_t *)((uintptr_t)(uint32_t)(a) + mo))
#define CP(a) ((const void *)((uintptr_t)(uint32_t)(a) + mo))
#define WP(a) ((void *)((uintptr_t)(uint32_t)(a) + mo))

static int s_fast = -1;
static int fast_on(void)
{
    if (s_fast < 0) {
        const char *e = getenv("RECOMP_FASTPATH");
        s_fast = !(e && e[0] == '0');
    }
    return s_fast;
}

/* sub_001D0EA0: one vertex into the draw list at ecx (cursor +A0, vertices so far +A8): position (3 floats), colour, uv; ret 12.
 * 0 = the list is new or full, the translated function does it. */
int game_fast_vertex(void)
{
    const ptrdiff_t mo = g_xbox_mem_offset;
    const uint32_t sp = g_esp, dl = g_ecx, n = U(dl + 0xA8);
    uint32_t out, uv;
    if (!n || n + 1u > U(0x37EDC0) || !fast_on())
        return 0;
    out = U(dl + 0xA0);
    uv = U(sp + 12);
    _mm_storeu_si128((__m128i *)WP(out), _mm_loadu_si128((const __m128i *)CP(U(sp + 4))));
    U(out + 12) = U(U(sp + 8));
    U(out + 16) = U(uv);
    U(out + 20) = U(uv + 4);
    U(dl + 0xA0) = out + 24u;
    U(dl + 0xA8) = n + 1u;
    g_eax = n + 1u;                     /* the registers as the translated function leaves them */
    g_ecx = out + 24u;
    g_edx = 4;
    g_esp = sp + 16u;
    return 1;
}

void sub_001D0A30(void); void sub_001D0AC0(void); void sub_001D0DB0(void); void sub_001D09B0(void); void sub_001D0EA0(void);

/* sub_000AA990: every quad of every sprite list of an object, as two triangles (6 vertices of 24 bytes). */
int game_fast_quads(void)
{
    static const struct { uint8_t p, u, v; } T[6] = { { 0, 12, 13 }, { 3, 14, 13 }, { 6, 12, 15 }, { 3, 14, 13 }, { 6, 12, 15 }, { 9, 14, 15 } };
    static const uint32_t UVG[4] = { 0x373530, 0x373540, 0x373550, 0x373560 };
    static const uint8_t TG[6] = { 0, 1, 2, 1, 2, 3 };
    const ptrdiff_t mo = g_xbox_mem_offset;
    const uint32_t sp = g_esp, keep_ebx = g_ebx, keep_esi = g_esi, keep_edi = g_edi;
    uint32_t eb, en, dl;
    if (!fast_on())
        return 0;
    eb = U(U(sp + 8));
    dl = eb + 0x130;
    g_esp = sp - 0xD8;                  /* the translated function's own frame, so what it calls runs at the same place */
    for (en = U(eb + 0x124); en != U(eb + 0x128); en += 0x34) {
        uint32_t nd;
        if (!U(en + 0x2C))
            continue;
        g_ebx = en; g_edi = dl;
        g_esp -= 8; U(g_esp + 4) = U(en + 0x30); U(g_esp) = 0x000AA9DCu; g_ecx = dl; sub_001D0AC0();
        g_esp -= 8; U(g_esp + 4) = 5;            U(g_esp) = 0x000AA9E5u; g_ecx = dl; sub_001D0DB0();
        for (nd = U(en + 0x24); nd; nd = U(nd + 0x40)) {
            const uint32_t *q = (const uint32_t *)CP(nd);
            uint32_t n, out, col = U(0x373570), max = U(0x37EDC0);
            int i;
            U(0x373530) = q[12]; U(0x373534) = q[13];     /* the corners' uv, left where the game leaves them */
            U(0x373540) = q[14]; U(0x373544) = q[13];
            U(0x373550) = q[12]; U(0x373554) = q[15];
            U(0x373560) = q[14]; U(0x373564) = q[15];
            n = U(dl + 0xA8);
            if (n && n + 6u <= max) {
                uint32_t *o;
                out = U(dl + 0xA0);
                o = (uint32_t *)WP(out);
                for (i = 0; i < 6; i++, o += 6) {
                    const uint32_t *p = q + T[i].p;
                    _mm_storel_epi64((__m128i *)o, _mm_loadl_epi64((const __m128i *)p));
                    o[2] = p[2];
                    o[3] = col;
                    o[4] = q[T[i].u];
                    o[5] = q[T[i].v];
                }
                U(dl + 0xA0) = out + 144u;
                U(dl + 0xA8) = n + 6u;
                continue;
            }
            for (i = 0; i < 6; i++) {             /* the list is new or nearly full: one at a time, the game's way */
                uint32_t v = sp - 0x40;           /* a place in the frame for the position */
                U(v) = q[T[i].p]; U(v + 4) = q[T[i].p + 1]; U(v + 8) = q[T[i].p + 2]; U(v + 12) = U(0x2FE99C);
                g_esi = nd;
                g_esp -= 16; U(g_esp) = 0x000AAAF6u; U(g_esp + 4) = v; U(g_esp + 8) = 0x373570u; U(g_esp + 12) = UVG[TG[i]];
                g_ecx = dl;
                sub_001D0EA0();
            }
        }
        g_esp -= 4; U(g_esp) = 0x000AAD0Au; g_ecx = dl; sub_001D09B0();
        RECOMP_BACK_EDGE(0x000AAD19u);
    }
    g_ebx = keep_ebx; g_esi = keep_esi; g_edi = keep_edi;
    g_esp = sp - 0xD4; U(g_esp) = 0x000AAD2Cu; g_ecx = dl; sub_001D0A30();
    g_esp = sp + 4;
    return 1;
}
