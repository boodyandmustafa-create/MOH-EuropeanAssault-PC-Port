/* offline check of tp_action.h (no game): biggest jump of any joint between two frames, and the feet while he turns.
 * cl /nologo /O2 test_actions.c  (run in mygame) */
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
static double T = 100.0;
static double gh_now(void) { return T; }
volatile int g_tp_wtype, g_tp_aimpose;
#include "../../../xboxrecomp-0.16.0/src/kernel/tp_action.h"
static float hold[144], rows[228];
static float run(double secs, int stance, float v, const char *what)
{
    static float pu[132], pl[108];
    static int have;
    float worst = 0, t[144], r[228];
    double wt = 0, t0 = T;
    for (; T < t0 + secs; T += 1.0 / 120) {
        float m = 0; int i;
        tpa_tick(T, stance, v);
        memcpy(t, hold, sizeof t); memcpy(r, rows, sizeof r);
        tpa_upper(t, T); tpa_legs(r, T);
        for (i = 0; i < 132; i++) if (have && fabsf(t[12 + i] - pu[i]) > m) m = fabsf(t[12 + i] - pu[i]);
        memcpy(pu, t + 12, sizeof pu);
        memcpy(pl, r + 132, 96 * 4);
        have = 1;
        if (m > worst) { worst = m; wt = T - t0; }
        for (i = 0; i < 132; i++) if (!(fabsf(t[12 + i]) < 10)) { printf("BAD VALUE\n"); exit(1); }
    }
    printf("%-34s worst step %.3f at %.2f s, up %d legs %d low %.2f\n", what, worst, wt, tpa_up.kind, tpa_lg.kind, tpa_low);
    return worst;
}
int main(void)
{
    int i, a;
    TpaSlot s = { 0 };
    tpa_load();
    if (tpa_n <= 0) return 1;
    /* Split-screen actors may fire and reload at the same time. */
    for (tp_slot = 0; tp_slot < 2; tp_slot++) tpa_tick(T, 0, 0);
    nv2a_tp_player_action(0, TPA_FIRE, 0, 0, 1);
    nv2a_tp_player_action(1, TPA_RELOAD, 1.8f, 0, 1);
    for (tp_slot = 1; tp_slot >= 0; --tp_slot) {
        tpa_tick(T + 0.01, 0, 0);
        if (tpa_up.kind != (tp_slot ? TPA_RELOAD : TPA_FIRE)) return 2;
    }
    tp_slot = 0;
    printf("Independent fire/reload passed\n");
    T += 1.0;
    for (g_tp_wtype = 0; g_tp_wtype < 4; g_tp_wtype++) for (i = 0; i < 14; i++) {
        printf("type %d kind %2d:", g_tp_wtype, i);
        for (a = 0; a < 6; a++) printf(" %3d", tpa_pick(i, g_tp_wtype, a % 3, a / 3));
        printf("\n");
    }
    g_tp_wtype = 0;
    s.clip = tpa_pick(TPA_FIRE, 0, 0, 0); s.dur = 1; s.t0 = T; s.p1 = 1;
    {   float f[TPA_FR], pel[3];                         /* a hold like the fire clip's first frame */
        tpa_sample(&s, T, f);
        for (a = 0; a < 3; a++) pel[a] = f[a * 4 + 2] * 0.96f + f[a * 4 + 3];
        memcpy(hold + 12, f + 12, 480); memcpy(hold + 132, f + 19 * 12, 48);
        for (i = 1; i < 12; i++) for (a = 0; a < 3; a++) hold[i * 12 + a * 4 + 3] -= pel[a];
        memcpy(rows, f, 19 * 48);
    }
    run(1, 0, 0, "still");
    nv2a_tp_action(TPA_FIRE, 0, 0, 1); run(1, 0, 0, "one shot");
    for (i = 0; i < 10; i++) { nv2a_tp_action(TPA_FIRE, 0, 0, 1); run(0.1, 0, 0, "automatic"); }
    run(0.6, 0, 0, "after");
    nv2a_tp_action(TPA_RELOAD, 1.8f, 0, 1); run(0.7, 0, 0, "reload"); nv2a_tp_action(TPA_HIT, 0, 0, 1); run(0.5, 0, 2, "hit in it (ignored)"); run(1, 0, 0, "reload end");
    nv2a_tp_action(TPA_RELOAD, 1.8f, 0, 1); run(0.7, 0, 0, "reload"); nv2a_tp_action(TPA_LOWER, 0, 0, 1); run(0.3, 0, 0, "lower cancels it"); nv2a_tp_action(TPA_RAISE, 0, 0, 1); run(0.6, 0, 0, "raise");
    nv2a_tp_action(TPA_MELEE, 0, 0, 1); run(1.5, 0, 0, "melee");
    nv2a_tp_action(TPA_HIT, 0, 0, 1); run(1.2, 0, 0, "hit");
    nv2a_tp_action(TPA_THROW, 0, 0, 1); run(2, 0, 0, "throw");
    nv2a_tp_action(TPA_JUMP, 0, 0, 1); run(1, 0, 3, "jump");
    run(1, 1, 0, "crouch"); run(1.5, 2, 0, "prone"); run(1.5, 0, 0, "stand up"); run(1, 1, 3, "crouch walking");
    run(1, 0, 0, "stand");
    {   float leg = 0, yaw = 0, lo = 0, hi = 0; int steps = 0; unsigned sq = tpa_lg.seq;
        tpa_turn(0, &leg, 1, 0, 0.0083f);
        for (i = 0; i < 480; i++) { T += 1 / 120.0; tpa_tick(T, 0, 0); if (i < 240) yaw += 2.0f / 120; tpa_turn(yaw, &leg, 1, 0, 1 / 120.0f);
            if (leg < lo) lo = leg; if (leg > hi) hi = leg; if (tpa_lg.seq != sq) { sq = tpa_lg.seq; steps += tpa_lg.kind >= 0; } }
        printf("turn left 4 rad in 2 s: legs lag %.2f..%.2f, %d steps, left over %.2f\n", lo, hi, steps, leg); }
    return 0;
}
