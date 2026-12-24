/* FRIENDLY FIRE (Recomp Settings row "Friendly fire", ini friendly_fire, env RECOMP_FRIENDLY_FIRE=1; default off).
 *
 * What the game does: a bullet is a physics body; when it touches a body the contact handler (bullet vtable slot +0x44,
 * sub_001835B0) calls that body's OnHit (soldier vtable slot +0x18, sub_000FB7C0) with (bullet, contact record). The physics
 * filter never lets the player's bullets touch squad mates (team code 6) and never lets squad mates' bullets touch the player,
 * so those hits are not made at all (measured with the FFPROBE builds, 2026-12-02: squad bullets reach enemies, enemy bullets
 * reach squad mates, the player's bullets never reach a team 6 soldier).
 *
 * What this does: when the option is on, every bullet tick (hook line in sub_00183610, marker FRIENDLY-FIRE) looks at the
 * bullet's segment (previous step +0x1C0 to the position +0x60, the same segment OnHit tests itself) and
 *   - the player's bullet against every living squad mate (the constructor registry s_kc_sol of kill_cam.c),
 *   - a squad mate's bullet against the player (position +0x90 of the player object, MEM32(0x3E8D08)),
 * with a vertical capsule. A close pass calls the victim's own OnHit through its vtable with a copy of a real contact record
 * (taken from an enemy hit, game_ff_rec_note), so damage, blood, hit sounds and the hit marker all follow the game's normal
 * path (and Low damage / Squad mates rows / armor still apply). One hit per bullet and victim.
 * The first events in each direction are logged as [FRIENDLYFIRE]. */

extern void texdec_dontshoot_hide_set(int on);     /* nv2a_pb_exec.c: the game's red "do not shoot" sign over a friend */
static int s_ff = -1;
int game_ff_get(void)
{
    if (s_ff < 0) {
        const char *e = getenv("RECOMP_FRIENDLY_FIRE");
        s_ff = e && e[0] == '1';
        texdec_dontshoot_hide_set(s_ff);
    }
    return s_ff;
}
void game_ff_set(int on) { game_ff_get(); s_ff = on ? 1 : 0; texdec_dontshoot_hide_set(s_ff); }

/* Preserve the native intersection result for manually dispatched hits. */
static uint32_t s_ff_force_victim;
static int s_ff_confirmed;
int game_ff_force(uint32_t victim, uint32_t sp)
{
    (void)victim; (void)sp;
    return 0;
}

static uint32_t s_ff_rec_sol[16], s_ff_rec_pl[16];
static int s_ff_has_sol, s_ff_has_pl;

/* sub_001835B0 entry (bullet slot +0x44): keep one real contact record per kind of victim */
void game_ff_rec_note(uint32_t bullet, uint32_t rec, uint32_t ret)
{
    uint32_t other, pl;
    int i;
    (void)ret;
    if (!game_ff_get() || (s_ff_has_sol && s_ff_has_pl) || !ed_ptr(rec))
        return;
    other = MEM32(rec);
    if (other == bullet)
        other = MEM32(rec + 4u);
    if (!ed_ptr(other))
        return;
    pl = MEM32(0x3E8D08);
    if (other == pl && !s_ff_has_pl) {
        for (i = 0; i < 16; i++)
            s_ff_rec_pl[i] = MEM32(rec + 4u * (uint32_t)i);
        s_ff_has_pl = 1;
    } else if (MEM32(other) == 0x317008u && MEM32(other + 0xD8u) == 3u && !s_ff_has_sol) {
        for (i = 0; i < 16; i++)
            s_ff_rec_sol[i] = MEM32(rec + 4u * (uint32_t)i);
        s_ff_has_sol = 1;
    }
}

/* shortest distance between the segment a-b and the vertical segment (cx, cy, z0..z1) */
static float ff_dist(const float *a, const float *b, float cx, float cy, float z0, float z1)
{
    float u[3], v[3], w[3], A, B, C, D, E, den, s, t, best = 1e30f;
    int it;
    u[0] = b[0] - a[0]; u[1] = b[1] - a[1]; u[2] = b[2] - a[2];
    v[0] = 0.0f; v[1] = 0.0f; v[2] = z1 - z0;
    w[0] = a[0] - cx; w[1] = a[1] - cy; w[2] = a[2] - z0;
    A = u[0] * u[0] + u[1] * u[1] + u[2] * u[2];
    B = u[2] * v[2];
    C = v[2] * v[2];
    D = u[0] * w[0] + u[1] * w[1] + u[2] * w[2];
    E = v[2] * w[2];
    den = A * C - B * B;
    s = den > 1e-6f ? (B * E - C * D) / den : 0.0f;
    if (s < 0.0f) s = 0.0f; else if (s > 1.0f) s = 1.0f;
    for (it = 0; it < 2; it++) {
        float p[3], q[3], d[3], dd;
        t = C > 1e-6f ? (E + B * s) / C : 0.0f;
        if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;
        s = A > 1e-6f ? (B * t - D) / A : 0.0f;
        if (s < 0.0f) s = 0.0f; else if (s > 1.0f) s = 1.0f;
        p[0] = a[0] + u[0] * s; p[1] = a[1] + u[1] * s; p[2] = a[2] + u[2] * s;
        q[0] = cx; q[1] = cy; q[2] = z0 + v[2] * t;
        d[0] = p[0] - q[0]; d[1] = p[1] - q[1]; d[2] = p[2] - q[2];
        dd = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dd < best) best = dd;
    }
    return best;
}

/* the victim's own OnHit (vtable slot +0x18) with (bullet, contact record) */
static unsigned s_ff_why;       /* 1 = no function for the vtable slot, 0xC... = the exception code of the failed call */
/* a guest function by address: this = ecx, then up to two stack arguments (a0 pushed first-argument-first) */
static int ff_call_va(uint32_t va, uint32_t ecx_, int nargs, uint32_t a0, uint32_t a1)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi, s_ebp = g_ebp, s_esp = esp;
    recomp_func_t f = recomp_lookup(va);
    int ok = 0;
    if (!f)
        return 0;
    g_ecx = ecx_;
    if (nargs > 1)
        PUSH32(esp, a1);
    if (nargs > 0)
        PUSH32(esp, a0);
    PUSH32(esp, 0x000FFF00u);
    __try {
        f();
        ok = 1;
    } __except (s_ff_why = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        ok = 0;
    }
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; esp = s_esp;
    return ok;
}

/* the damage of this bullet by its ballistics row (row = bullet + 0x174, +8 = base damage), times the Squad mates factor of a friend shooter */
static float ff_bullet_damage(uint32_t bullet)
{
    uint32_t row = MEM32(bullet + 0x174u);
    float d = 25.0f;
    extern float game_friend_dmg(uint32_t proj);
    if (ed_ptr(row)) {
        float b = ed_f(row + 8u);
        if (b > 0.5f && b < 5000.0f)
            d = b;
    }
    return d * game_friend_dmg(bullet);
}

/* a squad mate takes the hit: his health meter (soldier + 0x2C60) gets the negative delta through the game's own add function
 * sub_00016BE0 (meter, delta, soldier), so Low damage, pain sounds and the death state follow the normal rules */
static int ff_hurt_soldier(uint32_t s, float dmg)
{
    float d = -dmg;
    uint32_t w;
    memcpy(&w, &d, 4);
    return ff_call_va(0x00016BE0u, s + 0x2C60u, 2, w, s);
}

/* the player takes the hit: the game's SetHealth sub_00116770 (this = player, new health), so armor still absorbs */
static int ff_hurt_player(uint32_t pl, float dmg)
{
    float cur = ed_f(pl + 0x3B0u), nh;
    uint32_t w;
    if (!(cur == cur) || cur <= 0.0f)
        return 0;
    nh = cur - dmg;
    if (nh < 0.0f) nh = 0.0f;
    memcpy(&w, &nh, 4);
    return ff_call_va(0x00116770u, pl, 1, w, 0);
}

static int ff_call_onhit(uint32_t victim, uint32_t bullet, const uint32_t *src, int has)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi, s_ebp = g_ebp, s_esp = esp;
    uint32_t tgt, rec;
    recomp_func_t f;
    int i, ok = 0;
    if (!ed_ptr(victim) || MEM32(victim) < 0x10000u || MEM32(victim) >= 0x04000000u)
        return 0;
    tgt = MEM32(MEM32(victim) + 0x18u);
    f = recomp_lookup(tgt);
    if (!f) {
        s_ff_why = 1;
        return 0;
    }
    esp -= 0x40u;
    rec = esp;
    for (i = 0; i < 16; i++)
        MEM32(rec + 4u * (uint32_t)i) = has ? src[i] : 0u;
    MEM32(rec) = victim;
    MEM32(rec + 4u) = bullet;
    g_ecx = victim;
    PUSH32(esp, rec);
    PUSH32(esp, bullet);
    PUSH32(esp, 0x000FFF00u);
    __try {
        f();
        ok = 1;
    } __except (s_ff_why = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        ok = 0;
    }
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; esp = s_esp;
    return ok;
}

/* blood where a squad mate was hit (the game's own blood block does not run for a hit made by hand): the 3D puffs and stains of
 * blood_stain.c (Blood style Cloud / 3D) */
extern void game_stain_hit(uint32_t sol, float hx, float hy, float hz);
static int ff_after_hit(uint32_t victim, int is_player, float before, float after, int how)
{
    if (!is_player) {
        game_stain_hit(victim, ed_f(victim + 0x60u), ed_f(victim + 0x64u), ed_f(victim + 0x68u) + 1.2f);
    }
    return how;
}

/* OnHit first (blood, hit sound, the game's own damage) with the bullet's segment set to this tick's step; when it left the health
 * alone (its own ray test said no) the damage is applied directly. Returns 1 when OnHit did it, 2 when the direct damage did, 0 = nothing. */
static int ff_hit(uint32_t victim, int is_player, uint32_t bullet, const float *a, const uint32_t *rec, int has)
{
    uint32_t keep[3], i, w;
    float before = is_player ? ed_f(victim + 0x3B0u) : ed_f(victim + 0x2C60u + 0x9Cu), after;
    for (i = 0; i < 3; i++) {
        keep[i] = MEM32(bullet + 0x1C0u + 4u * i);
        memcpy(&w, &a[i], 4);
        MEM32(bullet + 0x1C0u + 4u * i) = w;
    }
    if (!is_player)
        s_ff_force_victim = victim;
    s_ff_confirmed = 0;
    ff_call_onhit(victim, bullet, rec, has);
    s_ff_force_victim = 0;
    for (i = 0; i < 3; i++)
        MEM32(bullet + 0x1C0u + 4u * i) = keep[i];
    if (!is_player && !s_ff_confirmed) return 0;
    after = is_player ? ed_f(victim + 0x3B0u) : ed_f(victim + 0x2C60u + 0x9Cu);
    if (after < before - 0.001f)
        return ff_after_hit(victim, is_player, before, after, 1);
    if (is_player ? ff_hurt_player(victim, ff_bullet_damage(bullet)) : ff_hurt_soldier(victim, ff_bullet_damage(bullet))) {
        after = is_player ? ed_f(victim + 0x3B0u) : ed_f(victim + 0x2C60u + 0x9Cu);
        return ff_after_hit(victim, is_player, before, after, 2);
    }
    return 0;
}

static struct { uint32_t bullet, victim, frame; } s_ff_done[48];
static int s_ff_done_n;
static int ff_done(uint32_t bullet, uint32_t victim, int record)
{
    int i;
    for (i = 0; i < 48; i++)
        if (s_ff_done[i].bullet == bullet && s_ff_done[i].victim == victim && g_game_frames - s_ff_done[i].frame < 240u)
            return 1;
    if (!record) return 0;
    s_ff_done[s_ff_done_n % 48].bullet = bullet;
    s_ff_done[s_ff_done_n % 48].victim = victim;
    s_ff_done[s_ff_done_n % 48].frame = g_game_frames;
    s_ff_done_n++;
    return 0;
}

/* sub_00183610 entry (bullet tick), self = the bullet */
void game_ff_tick(uint32_t self)
{
    uint32_t owner, pc, pl;
    float a[3], b[3];
    static int n_to_ally, n_to_player;
    if (!game_ff_get() || !ed_ptr(self))
        return;
    owner = MEM32(self + 0x180u);
    if (!ed_ptr(owner))
        return;
    pc = game_pc_get();
    pl = MEM32(0x3E8D08);
    if (pc < 0x80000000u && pl < 0x80000000u)
        return;
    b[0] = ed_f(self + 0x60u);  b[1] = ed_f(self + 0x64u);  b[2] = ed_f(self + 0x68u);
    a[0] = b[0]; a[1] = b[1]; a[2] = b[2];
    {   /* the step this bullet made since its last tick (its own +0x1C0 is the spawn point, not the last step) */
        static struct { uint32_t o, f; float p[3]; } tr[48];
        static int tn;
        int i, k = -1;
        for (i = 0; i < 48; i++)
            if (tr[i].o == self) { k = i; break; }
        if (k < 0) { k = tn++ % 48; tr[k].o = self; tr[k].f = 0; }
        if (tr[k].f && g_game_frames - tr[k].f < 6u) {
            a[0] = tr[k].p[0]; a[1] = tr[k].p[1]; a[2] = tr[k].p[2];
        }
        tr[k].p[0] = b[0]; tr[k].p[1] = b[1]; tr[k].p[2] = b[2];
        tr[k].f = g_game_frames ? g_game_frames : 1u;
    }
    if (fabsf(b[0]) > 100000.0f || fabsf(b[1]) > 100000.0f || fabsf(b[2]) > 100000.0f)
        return;
    if ((uint32_t)(owner - pc) < 0x400u) {                                         /* the player's bullet -> squad mates */
        int i;
        for (i = 0; i < s_kc_nsol; i++) {
            uint32_t s = s_kc_sol[i];
            float feet[3], h;
            if (!ed_ptr(s) || MEM32(s) != 0x317008u || MEM32(s + 0xD8u) != 6u || MEM32(s + 0x2C60u + 0x88u) == 3u)
                continue;
            h = ed_f(s + 0x2C60u + 0x9Cu);
            if (!(h > 0.0f && h < 100000.0f) || !kc_pos(s, feet))
                continue;
            if (ff_dist(a, b, feet[0], feet[1], feet[2], feet[2] + 1.75f) > 0.45f || ff_done(self, s, 0))
                continue;
            {
                int ok = ff_hit(s, 0, self, a, s_ff_rec_sol, s_ff_has_sol);
                if (ok) ff_done(self, s, 1);
                if (n_to_ally++ < 12)
                    fprintf(stderr, "[FRIENDLYFIRE] player bullet %08X -> squad mate %08X: %s (%X), health %g -> %g (record %s)\n", (unsigned)self,
                            (unsigned)s, ok == 1 ? "OnHit did it" : ok == 2 ? "direct damage (OnHit left the health alone)" : "NOTHING happened", s_ff_why, (double)h, (double)ed_f(s + 0x2C60u + 0x9Cu), s_ff_has_sol ? "from an enemy hit" : "empty");
            }
        }
    } else if (MEM32(owner) == 0x317008u && MEM32(owner + 0xD8u) == 6u && ed_ptr(pl)) {      /* a squad mate's bullet -> the player */
        float p[3], hp;
        p[0] = ed_f(pl + 0x90u); p[1] = ed_f(pl + 0x94u); p[2] = ed_f(pl + 0x98u);
        if (fabsf(p[0]) < 0.001f && fabsf(p[1]) < 0.001f)
            return;
        if (ff_dist(a, b, p[0], p[1], p[2] - 1.5f, p[2] + 0.2f) > 0.4f || ff_done(self, pl, 1))
            return;
        hp = ed_f(pl + 0x3B0u);
        {
            int ok = ff_hit(pl, 1, self, a, s_ff_rec_pl, s_ff_has_pl);
            if (n_to_player++ < 12)
                fprintf(stderr, "[FRIENDLYFIRE] squad mate %08X bullet %08X -> player %08X: %s (%X), health %g -> %g (record %s)\n", (unsigned)owner,
                        (unsigned)self, (unsigned)pl, ok == 1 ? "OnHit did it" : ok == 2 ? "direct damage (OnHit left the health alone)" : "NOTHING happened", s_ff_why, (double)hp, (double)ed_f(pl + 0x3B0u), s_ff_has_pl ? "from an enemy hit" : "empty");
        }
    }
}
