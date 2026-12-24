/* MELEE COUNTER (2026-11-29). Included by game_patches.c after dead_eye.c (it uses kill_cam.c's soldier list and ed_* helpers); no other
 * file includes it.
 *
 * When an enemy next to the player is about to strike him with a melee attack, time slows down and a prompt shows the player's own melee
 * key ("PRESS [LEFT CTRL] TO ENGAGE", the pad button when the pad was used last). A quick time event:
 *  - press melee inside the window -> the player's own melee goes through (the press is not touched) and the enemy's hit is cancelled: the
 *    player's health is not allowed to drop for 2.5 s (game_qte_block, called from the SetHealth hook in armor.c);
 *  - no press -> the window ends, time comes back and the hit lands as it always did.
 *
 * The trigger: the enemy AI's CloseCombat tactic (close_combat_tactic.cpp, vtable 0x3008A0) queues its attack action in sub_000288C0; the hook
 * (marker QTE in recomp_0003.c, right after the action is made) calls game_qte_queued. WHO the attacker is, is not proven: the nearest
 * live enemy soldier to the player decides, and it must be within QTE_DIST metres. Every call is logged ([QTE] lines) so a test shows the
 * arguments, the distance and, when the hit lands, how long after the start it came (SetHealth hook).
 *
 * Phases: 0 idle, 1 prompt (slow motion, the window runs in REAL time), 2 pressed (time returns over 0.7 s), 3 missed / ended (time returns
 * over 0.25 s). The time scale is read by game_patch_000137C0 (game_qte_scale). Never freezes: sound breaks with a frozen frame time
 * (see the Dead Eye notes), slow motion does not.
 * Ini melee_counter, env RECOMP_MELEE_QTE (0/1), RECOMP_MELEE_QTE_MS (window, default 4000), RECOMP_MELEE_QTE_SLOW (percent, default 8),
 * RECOMP_MELEE_QTE_DIST (metres, default 3.2), RECOMP_MELEE_QTE_LOG=1.
 */
#define QTE_ACT_MELEE 11                        /* index of "melee" in the controls list (mkb_input.c k_act) */

extern int mkb_prompt_label(int act, char *out, size_t n);
extern void recomp_screenfx_prompt(const char *pre, const char *key, const char *post, int ms);

static int s_mq_mode = -1;                      /* 0 off, 1 on */
static int s_mq_ph;
static int s_mq_log;
static int s_mq_ms = 4000;
static float s_mq_slow = 0.08f;
static float s_mq_dist = 3.2f;
static double s_mq_t0, s_mq_t1, s_mq_cd, s_mq_block;
static uint32_t s_mq_enemy, s_mq_blk_e;
static volatile int s_mq_press;                 /* the pad filter saw a new melee press */
static int s_mq_prev;                           /* melee down at the last poll of the pad */
static int s_mq_nlog;
static char s_mq_label[24];

static void mq_cfg(void)
{
    const char *e;
    if (s_mq_mode >= 0)
        return;
    s_mq_mode = 0;
    e = getenv("RECOMP_MELEE_QTE");
    if (e && e[0])
        s_mq_mode = e[0] == '1';
    e = getenv("RECOMP_MELEE_QTE_LOG");
    s_mq_log = e && e[0] == '1';
    e = getenv("RECOMP_MELEE_QTE_MS");
    if (e && atoi(e) >= 300 && atoi(e) <= 5000)
        s_mq_ms = atoi(e);
    e = getenv("RECOMP_MELEE_QTE_SLOW");
    if (e && atoi(e) >= 3 && atoi(e) <= 100)
        s_mq_slow = (float)atoi(e) / 100.0f;
    e = getenv("RECOMP_MELEE_QTE_DIST");
    if (e && atof(e) >= 1.0 && atof(e) <= 8.0)
        s_mq_dist = (float)atof(e);
}
int  game_meleeqte_get(void)        { mq_cfg(); return s_mq_mode; }
void game_meleeqte_set(int on)      { mq_cfg(); s_mq_mode = on ? 1 : 0; }
int  game_meleeqte_active(void)     { return s_mq_ph != 0; }

static void mq_log(const char *fmt, ...)
{
    va_list ap;
    if (s_mq_nlog >= 900)
        return;
    s_mq_nlog++;
    va_start(ap, fmt);
    fputs("[QTE] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* the game's time scale: 1 normally */
float game_qte_scale(void)
{
    double now, u;
    if (s_mq_ph == 0)
        return 1.0f;
    now = kc_now_ms();
    if (s_mq_ph == 1) {
        u = (now - s_mq_t0) / 100.0;
        return kc_lerp(1.0f, s_mq_slow, kc_smooth((float)u));
    }
    u = (now - s_mq_t1) / (s_mq_ph == 2 ? 700.0 : 250.0);
    return kc_lerp(s_mq_slow, 1.0f, kc_smooth((float)u));
}

static void mq_end(const char *why, int ph, double now)
{
    if (s_mq_ph == 1 || s_mq_ph == 2)
        mq_log("%s (%.0f ms after the start)", why, now - s_mq_t0);
    recomp_screenfx_prompt(NULL, NULL, NULL, 0);
    if (ph == 0) {
        s_mq_ph = 0;
        s_mq_cd = now + 2500.0;
        return;
    }
    s_mq_ph = ph;
    s_mq_t1 = now;
}

void game_qte_abort(void)
{
    if (s_mq_ph)
        mq_end("aborted", 0, kc_now_ms());
    s_mq_block = 0.0;
}

/* The pad as the game is about to read it (fc_filter): a new press of the melee button (RS click) inside the prompt counts. */
void game_qte_pad(int melee_down)
{
    if (melee_down && !s_mq_prev && s_mq_ph == 1)
        s_mq_press = 1;
    s_mq_prev = melee_down;
}

/* the player's feet: the camera position at +0x90 (the one the screen effects use) lowered 1.5 m; +0x60 is NOT where he stands (the first
 * logs put every soldier 100+ m away while one was hitting him) */
static int mq_ppos(uint32_t pl, float *pp)
{
    pp[0] = ed_f(pl + 0x90u);
    pp[1] = ed_f(pl + 0x94u);
    pp[2] = ed_f(pl + 0x98u) - 1.5f;
    return fabsf(pp[0]) < 100000.0f && fabsf(pp[1]) < 100000.0f && fabsf(pp[2]) < 100000.0f && (fabsf(pp[0]) > 0.001f || fabsf(pp[1]) > 0.001f);
}

/* nearest live enemy to the player: returns him (0 = none), his distance in *d */
static uint32_t mq_nearest(const float *pp, float *d)
{
    uint32_t best = 0;
    float bd = 1e9f, ep[3];
    int i;
    for (i = 0; i < s_kc_nsol; i++) {
        float dx, dy, dz, r;
        if (!kc_enemy_alive(s_kc_sol[i]) || !kc_pos(s_kc_sol[i], ep))
            continue;
        dx = ep[0] - pp[0];
        dy = ep[1] - pp[1];
        dz = ep[2] - pp[2];
        r = sqrtf(dx * dx + dy * dy + dz * dz);
        if (r < bd) {
            bd = r;
            best = s_kc_sol[i];
        }
    }
    *d = bd;
    return best;
}

/* sub_000288C0 (the CloseCombat tactic queueing an action) is NOT the melee: in his last log only 4 calls came, 3 of them before bullet hits, and
 * four melee hits (damage 55, record type 4) came with no call at all. It only logs now (first 20). */
void game_qte_queued(uint32_t a1, uint32_t act)
{
    static int n;
    if (s_mq_mode > 0 && s_mq_log && n < 20) {
        n++;
        mq_log("CloseCombat action queued (not the trigger): arg %08X action %08X", (unsigned)a1, (unsigned)act);
    }
}

static void mq_start(uint32_t enemy, float dist, double now, float hp);

/* The trigger. His melee hits all landed with the enemy standing 2.1 to 2.65 m away (2.24 / 2.25 m most of the time): that is where the AI stops
 * to swing. So: a live enemy within QTE_NEAR metres that is nearly standing still (under QTE_STILL m/s) = he is about to swing. Shooters at
 * that range keep moving or keep farther away; the cooldown stops a stream of prompts. */
#define QTE_NEAR 2.6f
#define QTE_STILL 1.2f
static uint32_t s_mq_pe;
static float s_mq_ppos[3];
static double s_mq_pt;
static void mq_watch(double now)
{
    uint32_t pl = MEM32(0x3E8D08), e;
    float pp[3], ep[3], d, hp, sp, dx, dy;
    double dt;
    if (!ed_ptr(pl) || !mq_ppos(pl, pp))
        return;
    e = mq_nearest(pp, &d);
    if (!e || !kc_pos(e, ep) || d > QTE_NEAR) {
        s_mq_pe = 0;
        return;
    }
    if (e != s_mq_pe) {                                 /* a new nearest enemy: start measuring his speed */
        s_mq_pe = e;
        memcpy(s_mq_ppos, ep, sizeof ep);
        s_mq_pt = now;
        return;
    }
    dt = now - s_mq_pt;
    if (dt < 120.0)
        return;
    dx = ep[0] - s_mq_ppos[0];
    dy = ep[1] - s_mq_ppos[1];
    sp = sqrtf(dx * dx + dy * dy) / (float)(dt * 0.001);
    memcpy(s_mq_ppos, ep, sizeof ep);
    s_mq_pt = now;
    if (sp > QTE_STILL || now < s_mq_cd)
        return;
    hp = MEMF(pl + 0x3B0u);
    if (!(hp > 0.0f) || game_killcam_active() || game_deadeye_active() || game_freecam_active() || game_split_mode() || recomp_menu_up() || MEM8(0x378964) == 1)
        return;
    mq_start(e, d, now, hp);
}

static void mq_start(uint32_t enemy, float dist, double now, float hp)
{
    s_mq_enemy = enemy;
    s_mq_press = 0;
    s_mq_t0 = now;
    s_mq_ph = 1;
    if (!mkb_prompt_label(QTE_ACT_MELEE, s_mq_label, sizeof s_mq_label))
        snprintf(s_mq_label, sizeof s_mq_label, "MELEE");
    mq_log("START: enemy %08X at %.2f m, health %.1f, key '%s', window %d ms, slow %.0f%%", (unsigned)enemy, (double)dist, (double)hp, s_mq_label,
           s_mq_ms, (double)(s_mq_slow * 100.0f));
}

/* Once a look update of the player (game_pc_note): the state machine. */
void game_qte_poll(uint32_t pc)
{
    double now;
    uint32_t pl;
    if (pc < 0x80000000u)
        return;
    mq_cfg();
    if (s_mq_ph == 0) {
        if (s_mq_mode > 0)
            mq_watch(kc_now_ms());
        return;
    }
    now = kc_now_ms();
    pl = MEM32(0x3E8D08);
    if (!ed_ptr(pl) || !(MEMF(pl + 0x3B0u) > 0.0f)) {
        mq_end("player gone / dead", 0, now);
        return;
    }
    if (recomp_menu_up() || MEM8(0x378964) == 1 || game_freecam_active() || game_killcam_active() || game_deadeye_active()) {
        mq_end("menu / camera mode", 0, now);
        return;
    }
    if (s_mq_ph == 1) {
        if (s_mq_press) {
            s_mq_press = 0;
            s_mq_block = now + 8000.0;         /* his melee hits are cancelled while the enemy lives, 8 s at most */
            s_mq_blk_e = s_mq_enemy;
            mq_end("PRESSED: the enemy's hit is cancelled", 2, now);
            return;
        }
        if (!kc_enemy_alive(s_mq_enemy)) {
            mq_end("the enemy died", 3, now);
            return;
        }
        if (now - s_mq_t0 > (double)s_mq_ms) {
            mq_end("missed: window over", 3, now);
            return;
        }
        recomp_screenfx_prompt("PRESS", s_mq_label, "TO ENGAGE", 160);
        return;
    }
    if (now - s_mq_t1 > (s_mq_ph == 2 ? 700.0 : 250.0)) {
        s_mq_ph = 0;
        s_mq_cd = now + 2500.0;
    }
}

/* The SetHealth hook (armor.c game_armor_filter): self = the object, sp = the guest esp (the new health is at sp + 4). Returns 1 when the
 * drop was cancelled. A drop that arrives while the prompt is up (or right after a miss) is logged with its delay. */
int game_qte_block(uint32_t self, uint32_t sp)
{
    float cur, nh;
    double now;
    static int ndrop;
    static float lastd;
    static double lastt;
    if (s_mq_mode <= 0 || self != MEM32(0x3E8D08))
        return 0;
    cur = MEMF(self + 0x3B0u);
    nh = MEMF(sp + 4u);
    if (!(cur == cur) || !(nh == nh) || !(nh < cur - 0.001f))
        return 0;
    now = kc_now_ms();
    if (s_mq_log && ndrop < 40 && (fabsf(cur - nh - lastd) > 0.01f || now - lastt > 2000.0)) {
        lastd = cur - nh;
        lastt = now;       /* every drop of the player's health: who was near, and where the setter was called from (a melee hit has its own caller) */
        float pp[3], d = -1.0f;
        uint32_t e = mq_ppos(self, pp) ? mq_nearest(pp, &d) : 0;
        ndrop++;
        mq_log("health drop %.1f -> %.1f, phase %d, nearest enemy %08X at %.2f m, caller %05X stack %X %X %X %X", (double)cur, (double)nh, s_mq_ph,
               (unsigned)e, (double)d, (unsigned)MEM32(sp), (unsigned)MEM32(sp + 8u), (unsigned)MEM32(sp + 12u), (unsigned)MEM32(sp + 16u), (unsigned)MEM32(sp + 20u));
        {   /* the call chain (code addresses only) and every soldier object in the guest heap within 6 m of the player, listed or not */
            char buf[400];
            int k, o = 0;
            uint32_t a2;
            buf[0] = 0;
            for (k = 0; k < 60 && o < 360; k++) {
                uint32_t v = MEM32(sp + 8u + 4u * (uint32_t)k);
                if (v >= 0x10000u && v < 0x300000u)
                    o += snprintf(buf + o, sizeof buf - (size_t)o, " %X", (unsigned)v);
            }
            mq_log("  player +60 %.1f %.1f %.1f, +90 %.1f %.1f %.1f", (double)ed_f(self + 0x60u), (double)ed_f(self + 0x64u), (double)ed_f(self + 0x68u),
                   (double)ed_f(self + 0x90u), (double)ed_f(self + 0x94u), (double)ed_f(self + 0x98u));
            mq_log("  chain:%s", buf);
            {   /* the damage record the caller passed (a pointer on the stack, sp + 20): its words, and what every heap pointer in it is */
                uint32_t rec = MEM32(sp + 20u);
                int w;
                mq_log("  damage record %08X:", (unsigned)rec);
                if (rec >= 0x10000u && rec < 0x84000000u)
                    for (w = 0; w < 24; w++) {
                        uint32_t v = MEM32(rec + 4u * (uint32_t)w);
                        float f = ed_f(rec + 4u * (uint32_t)w), q[3];
                        if (ed_ptr(v)) {
                            int hp = kc_pos(v, q);
                            mq_log("    +%02X %08X  heap object: vtable %08X, pos %.1f %.1f %.1f (valid %d), dist to player %.2f m", w * 4, (unsigned)v, (unsigned)MEM32(v),
                                   (double)q[0], (double)q[1], (double)q[2], hp,
                                   hp ? (double)sqrtf((q[0] - pp[0]) * (q[0] - pp[0]) + (q[1] - pp[1]) * (q[1] - pp[1]) + (q[2] - pp[2]) * (q[2] - pp[2])) : -1.0);
                        } else
                            mq_log("    +%02X %08X  (float %.3f)", w * 4, (unsigned)v, (double)f);
                    }
            }
            for (a2 = 0x80000000u; a2 < 0x84000000u; a2 += 4u) {
                float sp3[3], dd;
                if (MEM32(a2) != 0x317008u || !kc_pos(a2, sp3))
                    continue;
                dd = sqrtf((sp3[0] - pp[0]) * (sp3[0] - pp[0]) + (sp3[1] - pp[1]) * (sp3[1] - pp[1]) + (sp3[2] - pp[2]) * (sp3[2] - pp[2]));
                if (dd < 6.0f) {
                    int listed = 0;
                    for (k = 0; k < s_kc_nsol; k++)
                        listed |= s_kc_sol[k] == a2;
                    mq_log("  soldier %08X at %.2f m: +D8=%u state88=%u hp %.0f, in my list: %d", (unsigned)a2, (double)dd, (unsigned)MEM32(a2 + 0xD8u),
                           (unsigned)MEM32(a2 + 0x2C60u + 0x88u), (double)ed_f(a2 + 0x2C60u + 0x9Cu), listed);
                }
            }
        }
    }
    if (now < s_mq_block && !kc_enemy_alive(s_mq_blk_e))
        s_mq_block = 0.0;                                /* the enemy is dead: nothing left to cancel */
    if (now < s_mq_block) {
        uint32_t rec = MEM32(sp + 20u);
        int melee = (cur - nh) >= 40.0f || (rec >= 0x10000u && rec < 0x84000000u && MEM32(rec + 0x18u) == 4u);   /* damage record type 4 = melee (bullets are 2) */
        if (!melee)
            return 0;                                    /* a bullet from anyone still hurts */
        MEMF(sp + 4u) = cur;
        mq_log("hit CANCELLED: health %.1f -> %.1f was blocked", (double)cur, (double)nh);
        return 1;
    }
    if (s_mq_ph == 1) {
        mq_log("the hit landed %.0f ms after the start, health %.1f -> %.1f", now - s_mq_t0, (double)cur, (double)nh);
        recomp_screenfx_prompt(NULL, NULL, NULL, 0);
        mq_end("hit landed", 3, now);
    }
    return 0;
}

/* The soldier's meter hook (ai_tuning.c game_meter_add): 1 = this hit on the countered enemy is the player's melee, make it a kill. A hit with a known
 * bullet (a shot) is left alone. Only while the counter is on (8 s after the press, until the enemy dies). */
int game_qte_counter_kill(uint32_t sol, int known_bullet)
{
    if (s_mq_mode <= 0 || known_bullet || s_mq_block <= 0.0 || sol != s_mq_blk_e || kc_now_ms() >= s_mq_block)
        return 0;
    mq_log("COUNTER KILL: the melee hit on enemy %08X is made lethal", (unsigned)sol);
    return 1;
}
