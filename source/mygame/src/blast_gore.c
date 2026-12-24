/*
 * blast_gore.c -- explosions take enemies apart (compiled as part of game_patches.c, after all it uses).
 *
 * Every explosion (grenades, shells, barrels, the air strike's bombs) goes through sub_00183050; blast_gore() notes the enemies who are
 * alive inside its reach at that moment. Whoever of them is dead shortly after was killed by it, and by how near he stood:
 *   under 45 % of the radius  head, both arms and both legs -- or, with Gibs On, the whole body in pieces (gibs.c)
 *   under 75 %                one or two limbs
 *   farther                   blood only
 * In every case blood bursts out of him and marks the floor and the walls round him (the Blood stains setting; the 3D sprays need a
 * blood style of 3D or Blood mist). The cuts go through the bullet dismemberment's own queue and renderer (ai_tuning.c, nv2a_pb_exec.c)
 * and only with its setting on. Squad mates are never touched. One body is dressed per game frame, so a stick of bombs cannot cost a
 * frame. Log lines [BLASTGORE].
 */
#define BG_WATCH 48
#define BG_CUTS  96

static struct { uint32_t s; float frac, c[3]; DWORD t; } s_bg_w[BG_WATCH];
static struct { uint32_t s; int kind, side; DWORD t; } s_bg_q[BG_CUTS];
static int s_bg_nq;

/* the blast function is about to run at self+0x10 with the radius at +0x30 (our bombs: already widened) */
void blast_gore(uint32_t self)
{
    float c[3], r;
    uint32_t pc;
    DWORD now = GetTickCount();
    int i, k, noted = 0;
    if (!eg_guest_ok(self))
        return;
    for (i = 0; i < 3; i++) c[i] = eg_f(self + 0x10u + 4u * (uint32_t)i);
    r = eg_f(self + 0x30u);
    if (!st_pos_ok(c[0], c[1], c[2]) || !(r > 0.5f && r < 60.0f))
        return;
    if (r > 12.0f) r = 12.0f;
    pc = game_pc_get();
    for (i = 0; i < s_kc_nsol; i++) {
        uint32_t s = s_kc_sol[i];
        float p[3], dx, dy, dz, frac;
        int slot = -1, old = 0;
        if (!eg_guest_ok(s) || MEM32(s) != 0x317008u || !cg_mon_alive(s) || MEM32(s + 0xD8u) == 6u || (pc && (uint32_t)(s - pc) < 0x400u) || !kc_pos(s, p))   /* not squad mates, never the player */
            continue;
        dx = p[0] - c[0]; dy = p[1] - c[1]; dz = p[2] + 0.9f - c[2];
        frac = sqrtf(dx * dx + dy * dy + dz * dz) / r;
        if (frac > 1.0f)
            continue;
        for (k = 0; k < BG_WATCH; k++) {
            if (s_bg_w[k].s == s) { slot = k; old = 1; break; }
            if (slot < 0 && (!s_bg_w[k].s || (int)(now - s_bg_w[k].t) > 2000)) slot = k;
        }
        if (slot < 0)
            continue;
        if (old && (int)(now - s_bg_w[slot].t) < 2000 && s_bg_w[slot].frac <= frac)
            continue;                                   /* a nearer blast already holds him */
        s_bg_w[slot].s = s;
        s_bg_w[slot].frac = frac;
        memcpy(s_bg_w[slot].c, c, sizeof c);
        s_bg_w[slot].t = now;
        noted++;
    }
    {
        static int logged;
        if (noted && logged < 80) {
            logged++;
            fprintf(stderr, "[BLASTGORE] blast at %.1f %.1f %.1f radius %.1f: %d live enemies in reach\n", (double)c[0], (double)c[1], (double)c[2], (double)r, noted);
        }
    }
}

static void bg_cut(uint32_t s, int kind, int side)
{
    if (s_bg_nq >= BG_CUTS)
        return;
    s_bg_q[s_bg_nq].s = s;
    s_bg_q[s_bg_nq].kind = kind;
    s_bg_q[s_bg_nq].side = side;
    s_bg_q[s_bg_nq].t = GetTickCount();
    s_bg_nq++;
}

/* the blood of one man the blast killed */
static void bg_blood(uint32_t s, const float *c, int tier)
{
    static const int jets[3] = { 5, 3, 2 }, floors[3] = { 8, 5, 3 }, walls[3] = { 5, 3, 1 };
    float p[3], chest[3], away[3], l, mult;
    int lv = game_stain_get(), i;
    if (lv <= 0 || !kc_pos(s, p))
        return;
    chest[0] = p[0]; chest[1] = p[1]; chest[2] = p[2] + 1.1f;
    away[0] = chest[0] - c[0]; away[1] = chest[1] - c[1]; away[2] = 0.0f;
    l = sqrtf(away[0] * away[0] + away[1] * away[1]);
    if (l > 0.05f) { away[0] /= l; away[1] /= l; }
    else { away[0] = 1.0f; away[1] = 0.0f; }
    mult = (lv >= 3 ? 1.4f : 1.0f) * s_st_scale * (tier == 0 ? 1.5f : tier == 1 ? 1.2f : 1.0f);
    if (game_blood_style_get() >= 2) {
        extern void blood_puff_jet(const float p[3], const float dir[3], float scale, int n);
        extern void blood_puff_exit(const float p[3], const float dir[3], float scale);
        for (i = 0; i < jets[tier]; i++) {
            float a = i ? st_rand() * 6.2831853f : atan2f(away[1], away[0]), up = i ? 0.15f + 0.8f * st_rand() : 0.45f;
            float d[3] = { cosf(a), sinf(a), up };
            float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            d[0] /= n; d[1] /= n; d[2] /= n;
            blood_puff_jet(chest, d, tier == 0 ? 1.5f : 1.1f, tier == 0 ? 10 : 7);
        }
        blood_puff_exit(chest, away, tier == 0 ? 1.8f : 1.3f);
    }
    if (tier == 0)
        st_floor(p[0], p[1], p[2] + 0.6f, s_st_scale, ST_BLAST);   /* F1 "Blast blood stain" */
    for (i = 0; i < floors[tier]; i++) {                 /* round him, more of it on the side away from the blast */
        float a = st_rand() * 6.2831853f, rr = 0.2f + (tier == 0 ? 2.4f : 1.5f) * st_rand(), push = i & 1 ? 0.8f : 0.0f;
        st_floor(p[0] + cosf(a) * rr + away[0] * push, p[1] + sinf(a) * rr + away[1] * push, p[2] + 1.0f, mult, ST_HIT);
    }
    for (i = 0; i < walls[tier]; i++) {                  /* whatever wall stands within reach */
        float a = atan2f(away[1], away[0]) + (i ? (st_rand() - 0.5f) * 5.0f : 0.0f), z = (st_rand() - 0.45f) * 0.7f;
        float d[3] = { cosf(a), sinf(a), z };
        float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        d[0] /= n; d[1] /= n; d[2] /= n;
        st_wall(chest[0], chest[1], chest[2], d, mult);
    }
}

/* once a game frame, next to the air strike's tick */
static void blast_gore_tick(void)
{
    DWORD now = GetTickCount();
    int i, j;
    gib_tick();                                         /* the flying pieces (gibs.c) */
    for (i = 0; i < BG_WATCH; i++) {
        uint32_t s = s_bg_w[i].s;
        float frac = s_bg_w[i].frac;
        int tier;
        if (!s)
            continue;
        if (!eg_guest_ok(s) || MEM32(s) != 0x317008u || (int)(now - s_bg_w[i].t) > 2000) { s_bg_w[i].s = 0; continue; }
        if (!dcp_dead(s))
            continue;
        s_bg_w[i].s = 0;
        tier = frac < 0.45f ? 0 : frac < 0.75f ? 1 : 2;
        if (!game_decap_get())
            continue;                                   /* the whole effect belongs to the Dismemberment setting */
        {
            if (tier == 0 && game_gibs_get() && gib_body(s, s_bg_w[i].c)) {
                ;                                       /* nothing left to cut off */
            } else if (tier == 0) {
                bg_cut(s, 0, 0);
                bg_cut(s, 1, 0); bg_cut(s, 1, 1);
                bg_cut(s, 2, 0); bg_cut(s, 2, 1);
            } else if (tier == 1) {
                int first = st_rand() < 0.5f ? 1 : 2, side = st_rand() < 0.5f;
                bg_cut(s, first, side);
                if (st_rand() < 0.5f)
                    bg_cut(s, 3 - first, st_rand() < 0.5f);
            }
        }
        {
            LARGE_INTEGER a, b, hz;
            QueryPerformanceFrequency(&hz);
            QueryPerformanceCounter(&a);
            bg_blood(s, s_bg_w[i].c, tier);
            QueryPerformanceCounter(&b);
            fprintf(stderr, "[BLASTGORE] soldier %08X died %.2f of the radius away: tier %d, blood took %.2f ms\n", (unsigned)s, (double)frac, tier,
                    (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)hz.QuadPart);
        }
        break;                                          /* one man a frame */
    }
    /* hand the cuts to the dismemberment's queue (12 places) as it has room. No hit point (NaN): the renderer takes the joint of that
     * kind on the side asked for, or the other one if that one is already off. */
    for (i = j = 0; i < s_bg_nq; i++) {
        if (s_ndcq < 12) {
            union { uint32_t u; float f; } nan_bits;
            nan_bits.u = 0x7FC00000u;
            s_dcq[s_ndcq].victim = s_bg_q[i].s;
            s_dcq[s_ndcq].t = GetTickCount() - 20u;     /* he is dead already: take it at the next poll */
            s_dcq[s_ndcq].kind = s_bg_q[i].kind;
            s_dcq[s_ndcq].hit[0] = nan_bits.f;
            s_dcq[s_ndcq].hit[1] = (float)s_bg_q[i].side;
            s_dcq[s_ndcq].hit[2] = 0.0f;
            s_ndcq++;
        } else if ((int)(now - s_bg_q[i].t) < 2000) {
            s_bg_q[j++] = s_bg_q[i];
        }
    }
    s_bg_nq = j;
}
