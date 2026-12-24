/* COMBAT MESSAGES (2026-12-11). Included by game_patches.c near the end (it uses MEM32 / MEMF, rl_ms, player_health_cap and the screen-fx prompt).
 *
 * Two plain text plates in the middle of the screen, in the style of the melee counter's prompt. They STAY up until the player deals with them:
 *   "YOU ARE HURT   GET TO COVER"   while the health is under 35% of the full health (back above 45% takes it away: a heal / regen)
 *   "LOW AMMO"                      while the MAGAZINE of the held gun is nearly empty (clip <= a quarter of the magazine, at least 1);
 *                                   the reserve does not matter. "OUT OF AMMO" when the reserve is empty too. Gone when the player presses the
 *                                   reload / action button with rounds in reserve (back after 4 s if the clip is still low), when the clip refills,
 *                                   or when the weapon is changed (the first 700 ms after a change nothing is shown: the new gun's fields and magazine
 *                                   size settle). The game's own auto reload (clip 0 with a reserve, Manual reload off) counts as a reload.
 * The hurt message wins when both are due.
 *
 * ONE setting controls this and the melee counter (its "ENGAGE" prompt and slow motion): Recomp Settings "Combat messages", ini
 * melee_counter (the old key, kept so existing ini files and the launcher keep working), env RECOMP_MELEE_QTE. See melee_counter.c.
 * Nothing is drawn while the melee prompt is up, while the HUD is hidden, or with the Unlimited ammo cheat (for the ammo message).
 */
extern void recomp_screenfx_prompt(const char *pre, const char *key, const char *post, int ms);
extern unsigned game_held_weapon_mag(void);
extern volatile unsigned g_recomp_a_press;

static void combat_msgs_poll(uint32_t pc)
{
    static uint32_t s_w;
    static unsigned s_seen_a, s_prev_clip;
    static int s_hurt, s_ammo_zero;
    static double s_w_since, s_dismiss_until, s_sent;
    extern volatile int g_recomp_hud_hidden;
    uint32_t sol, w, ammo;
    unsigned clip, res, mag;
    float hp, cap;
    double now;
    int ammo_on = 0, a_pressed;

    if (!game_meleeqte_get() || pc < 0x80000000u)
        return;
    now = rl_ms();
    a_pressed = g_recomp_a_press != s_seen_a;
    s_seen_a = g_recomp_a_press;
    sol = MEM32(0x3E8D08);
    if (sol < 0x80000000u || sol >= 0x84000000u)
        return;

    /* health: on below 35%, off above 45% */
    hp = MEMF(sol + 0x3B0);
    cap = player_health_cap(sol, hp);
    if (hp > 0.0f && cap > 1.0f && cap < 100000.0f)
        s_hurt = hp < cap * (s_hurt ? 0.45f : 0.35f);
    else
        s_hurt = 0;

    /* ammo of the held gun (grenades and guns without a magazine size are left out) */
    sol = MEM32(pc + 0x1CC);
    w = sol >= 0x80000000u && sol < 0x84000000u ? MEM32(sol + 0x1128) : 0;
    if (w != s_w) {                                          /* a weapon change: start over, wait for the new gun to settle */
        s_w = w;
        s_w_since = now;
        s_dismiss_until = 0.0;
        s_prev_clip = 0;
    }
    mag = game_held_weapon_mag();
    if (w >= 0x80000000u && w < 0x84000000u && now - s_w_since > 700.0 && mag >= 2u && mag <= 300u && !game_cheat_ammo_get()) {
        ammo = MEM32(w + 0x1CC);
        clip = ammo >> 16;
        res = ammo & 0xFFFFu;
        if (clip > mag) {
            /* not a plausible clip: leave it */
        } else {
            int low = clip * 4u <= mag || clip <= 1u;
            if (clip > s_prev_clip)
                s_dismiss_until = 0.0;                      /* the clip filled: a reload ended */
            s_prev_clip = clip;
            if (a_pressed && low && res > 0)
                s_dismiss_until = now + 4000.0;             /* the player reloads */
            if (low && clip == 0 && res > 0 && !game_manreload_get())
                s_dismiss_until = now + 2500.0;             /* the game reloads by itself */
            s_ammo_zero = clip == 0 && res == 0;
            ammo_on = low && now >= s_dismiss_until;
        }
    }

    if (game_meleeqte_active() || g_recomp_hud_hidden)
        return;
    if ((s_hurt || ammo_on) && now - s_sent >= 100.0) {      /* the overlay is told ten times a second, not every look update */
        s_sent = now;
        if (s_hurt)
            recomp_screenfx_prompt("YOU ARE HURT", "", "GET TO COVER", 300);
        else
            recomp_screenfx_prompt(s_ammo_zero ? "OUT OF AMMO" : "LOW AMMO", "", "", 300);
    }
}
