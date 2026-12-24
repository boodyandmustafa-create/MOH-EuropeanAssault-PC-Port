/* WEIGHT (Recomp Settings "Weight", ini weight, env RECOMP_WEIGHT; 0 Off, 1 Light, 2 Normal, 3 Heavy; default Off):
 * what the player carries slows him down. The more ammo, grenades and medkits he holds the heavier he is: walking and running get slower
 * and the sprint tires him faster; he gets faster again as he shoots, throws and heals.
 *
 * Read from the game (static, pickup handler sub_001188A0): the player soldier (the move update's `this`) keeps its weapon slots at
 * +0x1D0 (first gun), +0x1D4 (second gun) and +0x1D8 (grenades); each slot object has its weapon object at +0x1128 whose word at +0x1CC is
 * clip (high 16 bits) | reserve (low 16 bits). The medkit stock is the int at soldier +0x3BC. The held weapon (soldier +0x1128) is added
 * when it is none of the slots. Smoke grenades are the port's own (smoke.c, s_sm_have). The first runs log the breakdown as [WEIGHT]
 * lines so the slot guesses can be checked against a real run.
 *
 * Weights are in made-up kilograms: a round 0.04, a grenade 0.6, a medkit 0.5, a smoke grenade 0.6; one gun's rounds count up to 240.
 * Nothing slows him under 10 kg (the start loadout of 1_2 weighs 13, so a little slower from the start); from 22 kg on the full effect holds. The factor eases (about 1.5 s) so a pickup is not a jerk.
 * The slow-down is applied by sprint_apply (game_patches.c) to the stick it hands to the move update, after the sprint boost,
 * and not while the slide runs (the slide steers its own speed). */

static int s_wt_mode = -1;
int game_weight_get(void)
{
    if (s_wt_mode < 0) {
        const char *e = getenv("RECOMP_WEIGHT");
        s_wt_mode = e && *e ? atoi(e) : 0;
        if (s_wt_mode < 0 || s_wt_mode > 3)
            s_wt_mode = 0;
    }
    return s_wt_mode;
}
void game_weight_set(int v) { game_weight_get(); s_wt_mode = v < 0 ? 0 : v > 3 ? 3 : v; }

static const float k_wt_slow[4] = { 0.0f, 0.15f, 0.30f, 0.45f };      /* speed lost at full load */
static const float k_wt_tire[4] = { 0.0f, 0.25f, 0.50f, 0.80f };      /* extra stamina drain at full load */
static float s_wt_load;         /* 0..1, eased */
static float s_wt_kg;           /* last weight measured */
static uint32_t s_wt_sol;

static int wt_ptr(uint32_t p) { return p >= 0x80000000u && p < 0x84000000u; }

static float wt_gun_rounds(uint32_t slot)
{
    uint32_t w, am, n;
    if (!wt_ptr(slot))
        return 0.0f;
    w = MEM32(slot + 0x1128u);
    if (!wt_ptr(w))
        return 0.0f;
    am = MEM32(w + 0x1CCu);
    n = (am >> 16) + (am & 0xFFFFu);
    return (float)(n > 240u ? 240u : n);
}

/* the weight (kg) of what the soldier carries; logs the breakdown when it changes by 1 kg */
static float wt_measure(uint32_t sol)
{
    static float last_logged = -100.0f;
    static unsigned nlog;
    uint32_t s1 = MEM32(sol + 0x1D0u), s2 = MEM32(sol + 0x1D4u), s3 = MEM32(sol + 0x1D8u), held = MEM32(sol + 0x1128u);
    float g1 = wt_gun_rounds(s1), g2 = wt_gun_rounds(s2), gh = 0.0f, gr = 0.0f, med, smoke = 0.0f, kg;
    if (wt_ptr(held) && wt_ptr(s1) && wt_ptr(s2) && held != MEM32(s1 + 0x1128u) && held != MEM32(s2 + 0x1128u))
        gh = (float)((MEM32(held + 0x1CCu) >> 16) + (MEM32(held + 0x1CCu) & 0xFFFFu));
    if (gh > 240.0f)
        gh = 240.0f;
    if (wt_ptr(s3) && wt_ptr(MEM32(s3 + 0x1128u))) {
        uint32_t am = MEM32(MEM32(s3 + 0x1128u) + 0x1CCu), n = (am >> 16) + (am & 0xFFFFu);
        gr = (float)(n > 12u ? 12u : n);
    }
    med = (float)MEM32(sol + 0x3BCu);
    if (med > 9.0f)
        med = 9.0f;
    smoke = (float)(s_sm_have > 0 ? (s_sm_have > 6 ? 6 : s_sm_have) : 0);
    kg = 0.04f * (g1 + g2 + gh) + 0.6f * gr + 0.5f * med + 0.6f * smoke;
    if (nlog < 40 && fabsf(kg - last_logged) >= 1.0f) {
        nlog++;
        last_logged = kg;
        fprintf(stderr, "[WEIGHT] %.1f kg: gun1 %.0f (slot %08X) gun2 %.0f (slot %08X) held-extra %.0f, grenades %.0f (slot %08X), medkits %.0f, smoke %.0f\n",
                (double)kg, (double)g1, (unsigned)s1, (double)g2, (unsigned)s2, (double)gh, (double)gr, (unsigned)s3, (double)med, (double)smoke);
    }
    return kg;
}

/* once per move update of the player: the eased load (0..1); returns the speed factor (1 = no change) */
static float weight_speed(uint32_t sol, float dt)
{
    static float poll;
    int m = game_weight_get();
    float target, k;
    if (m <= 0 || !wt_ptr(sol)) {
        s_wt_load = 0.0f;
        return 1.0f;
    }
    poll -= dt;
    if (poll <= 0.0f || sol != s_wt_sol) {
        poll = 0.2f;
        s_wt_sol = sol;
        s_wt_kg = wt_measure(sol);
    }
    target = (s_wt_kg - 10.0f) / 12.0f;
    if (target < 0.0f) target = 0.0f;
    if (target > 1.0f) target = 1.0f;
    k = dt * 1.5f;
    if (k > 1.0f) k = 1.0f;
    s_wt_load += (target - s_wt_load) * k;
    return 1.0f - k_wt_slow[m] * s_wt_load;
}

/* The indicator: a kettlebell that goes green -> yellow -> red with the load, and the weight in kg, right of the stamina bar (screen_fx.c
 * draws it; Customize HUD element 14 "Weight indicator" moves / scales / hides it). Called every move update while the setting is on. */
extern void recomp_screenfx_weight(float x, float y, float h, float load, float kg, float alpha);
extern float recomp_wide_hud_k(void);
static void weight_overlay(void)
{
    float x = 0.375f, y = 0.87f, h = 0.06f, al = 1.0f, hk;
    if (recomp_menu_up() || !hudlay_apply(14, &x, &y, &h, &al))
        return;
    hk = recomp_wide_hud_k();                                   /* ultrawide: the HUD is pulled toward the centre */
    recomp_screenfx_weight(hk > 0.0f ? x * hk : x, y, h, s_wt_load, s_wt_kg, al);
}

/* stamina drain multiplier of the sprint (1 = normal) */
static float weight_drain(void)
{
    int m = game_weight_get();
    return m > 0 ? 1.0f + k_wt_tire[m] * s_wt_load : 1.0f;
}
