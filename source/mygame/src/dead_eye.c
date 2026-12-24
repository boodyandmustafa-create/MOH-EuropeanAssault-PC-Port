/* DEAD EYE (2026-11-28). Included by game_patches.c right after kill_cam.c (it uses that file's kc_* helpers and map_editor.c's ed_*).
 * Design: mygame/docs/superpowers/specs/2026-11-28-dead-eye-design.md, plan: .../plans/2026-11-28-dead-eye.md.
 *
 * Setting "Adrenaline mode" (ini adrenaline_mode, env RECOMP_ADRENALINE_MODE): 0 = the game's adrenaline, 1 = Dead Eye.
 * The adrenaline object is MEM32(0x3E8D08) + 0x13D4: state at +4 (0 empty, 1 full, 2 active), value at +8. Its drain per real second is
 * MEMF(0x376540) (the game's drain is [0x3727C8] * frame time in 59.94 Hz frames * [0x376540], and [0x3727C8] is one frame in seconds).
 *
 * Phases: 0 idle, 1 MARKING (time frozen by game_patch_000137C0 through game_deadeye_frozen(); the pad is emptied except the right
 * stick; every fire press puts a red X where the player looks, as many as the magazine holds; the meter is drained here in real time),
 * 2 VOLLEY (the meter reached 0: time runs again, the pad is empty and the mouse thrown away; the player's yaw / pitch fields are turned to
 * each mark in the order they were placed and the fire button is held until one bullet leaves), 3 RELEASE (the pad stays empty until the
 * player lets the fire button go, so a held trigger does not fire a stray bullet).
 * A mark that was put on a live enemy follows him: it stores the soldier and the point's offset from his feet.
 * RECOMP_DEADEYE_LOG=1 logs the details ([DEADEYE]); the start / volley / end lines are always logged. */
#define DE_MAXM 12

/* v / pf / pt / vok: the enemy's measured speed (metres per real second, x y only) while the volley runs, for the lead; hp0 his health when marked */
/* bok / zf / lrel: the mark sits on the enemy's VISIBLE body (the renderer's skinned vertices, see body_probe in nv2a_pb_exec.c): zf = its height as a
 * fraction of his visible height, lrel = the point's offset from his root (+0x60) as last seen (used when the renderer has no data this frame) */
typedef struct { float p[3]; uint32_t sol; float off[3]; float v[3], pf[3]; double pt; int vok; float hp0; int bok; float zf, lrel[3]; } DeMark;

extern volatile unsigned g_mkb_fmode_shots;
extern void nv2a_gpu_hud_marks(int n, const float *xy);
extern volatile int g_nv_body_probe;
extern int nv2a_body_query(float rx, float ry, float rz, float *out);

/* the visible body of the soldier whose root is feet: b = lowest z, highest z, torso centre x, y (all world), q6 = the query's raw answer */
static int de_body(const float *feet, float *b, float *q6)
{
    float q[6];
    if (!nv2a_body_query(feet[0], feet[1], feet[2], q))
        return 0;
    b[0] = feet[2] + q[0]; b[1] = feet[2] + q[1]; b[2] = feet[0] + q[2]; b[3] = feet[1] + q[3];
    if (q6)
        memcpy(q6, q, sizeof q);
    return 1;
}

static int s_de_mode = -1, s_de_log;
static int s_de_ph;                              /* 0 idle, 1 marking, 2 volley, 3 release */
static double s_de_t0, s_de_last, s_de_vt0, s_de_cam_ms, s_de_rel0;
static uint32_t s_de_prev_st;
static DeMark s_de_m[DE_MAXM];
static int s_de_n;
static volatile int s_de_press;                  /* fire presses seen by the pad filter, taken by the camera hook */
static volatile int s_de_fire;                   /* volley: the pad filter holds the fire button */
static volatile int s_de_fd;                     /* the player's fire button is down (pad filter) */
static volatile int s_de_exit;                   /* the player pressed the adrenaline button again while marking: leave Dead Eye now (pad filter) */
static volatile int s_de_armed;                  /* the adrenaline button has been seen released since Dead Eye began (the press that started it is still down) */
static float s_de_slowf = 0.12f;                /* game time scale during the volley (env RECOMP_DEADEYE_SLOW, percent) */
/* STYLE 1 (default, env RECOMP_DEADEYE_STYLE=0 gives the old one): the marking phase is slow motion (s_de_markf, env RECOMP_DEADEYE_MARKSLOW
 * percent) instead of a frozen world, the meter does not drain while it lasts (s_de_hold is the value it is kept at) and goes to 0 when the
 * volley is over (or at once when he leaves with no marks). The frozen world (frame time x 0.0002) left the game's sound with piles of
 * emitters that never finish (EMUPD "kept" 124 -> 232, RESCUE-SLOT lines right after the unfreeze), and the sound broke again. */
static int s_de_style = 1;
/* a gun that needs game time between shots (bolt action, pump, rocket reload) cannot cycle at 12 % in a few seconds: while one waits for the
 * next shot the time runs at full speed (s_de_force1). s_de_cyc: this volley's gun was seen to be slow, so every wait runs at full speed. */
static volatile int s_de_force1;
static int s_de_cyc;
static int s_de_brt = 1;                        /* volley bullets fly in real time (RECOMP_DEADEYE_BULLETRT=0 turns it off) */
static float s_de_markf = 0.06f, s_de_hold;
static int s_de_play = 1;
static float s_de_eye[3], s_de_fwd[3], s_de_right[3], s_de_up[3], s_de_px = 1.0f, s_de_py = 1.0f;
static int s_de_drawn;
/* volley */
static int s_de_i, s_de_sub;
static double s_de_st;                           /* start of the current step */
static float s_de_a0, s_de_p0, s_de_dur = 0.2f, s_de_psign = 1.0f;
static unsigned s_de_shots0;

/* SOUND: while time is frozen the game's sound breaks (stutter, drop-outs, uneven channels, until the mission restarts), so the whole
 * output is cut for the marking phase and comes back when the meter ends. It uses the APU's global mute (g_audio_muted, apu_core.c:
 * the final period is zeroed and the software mixer is not rendered). RECOMP_DEADEYE_MUTE=0 turns it off, to compare. */
extern volatile int g_audio_muted;
static int s_de_mute = -1, s_de_muted;
static void de_audio(int mute)
{
    if (s_de_mute < 0) {
        const char *e = getenv("RECOMP_DEADEYE_MUTE");
        s_de_mute = !(e && e[0] == '0');
    }
    if (!s_de_mute || (mute && s_de_style))      /* style 1 runs in slow motion: the sound is left alone */
        return;
    if (mute && !s_de_muted) {
        s_de_muted = 1;
        g_audio_muted = 1;
        fprintf(stderr, "[DEADEYE] sound off\n");
    } else if (!mute && s_de_muted) {
        s_de_muted = 0;
        g_audio_muted = 0;
        fprintf(stderr, "[DEADEYE] sound on\n");
    }
}

static void de_cfg(void)
{
    const char *e;
    if (s_de_mode >= 0)
        return;
    e = getenv("RECOMP_ADRENALINE_MODE");
    s_de_mode = e && e[0] == '1';
    e = getenv("RECOMP_DEADEYE_LOG");
    s_de_log = e && e[0] == '1';
    e = getenv("RECOMP_DEADEYE_SLOW");
    if (e && atoi(e) >= 5 && atoi(e) <= 100)
        s_de_slowf = (float)atoi(e) / 100.0f;
    e = getenv("RECOMP_DEADEYE_STYLE");
    if (e && e[0] == '0')
        s_de_style = 0;
    e = getenv("RECOMP_DEADEYE_MARKSLOW");
    if (e && atoi(e) >= 2 && atoi(e) <= 100)
        s_de_markf = (float)atoi(e) / 100.0f;
    e = getenv("RECOMP_DEADEYE_BULLETRT");
    s_de_brt = !(e && e[0] == '0');
}
int  game_deadeye_get(void)         { de_cfg(); return s_de_mode; }
void game_deadeye_set(int on)       { de_cfg(); s_de_mode = on ? 1 : 0; }
int  game_deadeye_active(void)      { return s_de_ph != 0; }
int  game_deadeye_frozen(void)      { return s_de_ph == 1 && !s_de_style; }
int  game_deadeye_volley(void)      { return s_de_ph >= 2; }

/* the game's time scale (read by game_patch_000137C0): slow motion while the volley fires, then back to 1 over 0.4 s while the pad is
 * still released-waiting */
float game_deadeye_scale(void)
{
    if (s_de_ph == 1 && s_de_style)
        return s_de_markf;
    if (s_de_ph == 2)
        return s_de_force1 ? 1.0f : s_de_slowf;
    if (s_de_ph == 3) {
        float u = (float)((kc_now_ms() - s_de_vt0) * 0.001) / 0.4f;
        return kc_lerp(s_de_slowf, 1.0f, kc_smooth(u));
    }
    return 1.0f;
}

static void de_clear_marks_screen(void)
{
    if (s_de_drawn) {
        nv2a_gpu_hud_marks(0, NULL);
        s_de_drawn = 0;
    }
}

static void de_stop(const char *why)
{
    if (s_de_ph) {
        fprintf(stderr, "[DEADEYE] end (%s) after %.2f s, %d mark(s)\n", why, (kc_now_ms() - s_de_t0) * 0.001, s_de_n);
        if (s_de_style) {                               /* the meter is spent whichever way it ended (the game's update then ends the active state) */
            uint32_t pl = MEM32(0x3E8D08);
            if (ed_ptr(pl) && MEM32(pl + 0x13D4u + 4u) == 2u)
                MEMF(pl + 0x13D4u + 8u) = 0.0f;
        }
    }
    s_de_ph = 0;
    s_de_force1 = 0;
    g_nv_body_probe = 0;
    s_de_fire = 0;
    s_de_n = 0;
    s_de_press = 0;
    de_audio(0);
    de_clear_marks_screen();
}
void game_deadeye_abort(void)
{
    s_de_prev_st = 0;
    de_stop("level load");
}

/* rounds in the held magazine (the same words autoswitch_poll reads) */
static unsigned de_clip(void)
{
    uint32_t pc = game_pc_get(), sol, w;
    if (pc < 0x80000000u)
        return 0;
    sol = MEM32(pc + 0x1CCu);
    if (sol < 0x80000000u)
        return 0;
    w = MEM32(sol + 0x1128u);
    if (w < 0x80000000u)
        return 0;
    return MEM32(w + 0x1CCu) >> 16;
}

/* The point the player looks at: the world (one ray, 250 m) or a live enemy in front of it (a capsule march like kc_try). */
static void de_pick(const float *eye, const float *fwd, float *P, uint32_t *sol, float *off)
{
    float st[3], en[3], tw = 250.0f, f, bt, feet[3], top, t;
    uint32_t ob = 0;
    int i, best = -1;
    st[0] = eye[0] + fwd[0] * 0.6f; st[1] = eye[1] + fwd[1] * 0.6f; st[2] = eye[2] + fwd[2] * 0.6f;
    en[0] = eye[0] + fwd[0] * 250.0f; en[1] = eye[1] + fwd[1] * 250.0f; en[2] = eye[2] + fwd[2] * 250.0f;
    f = ed_cast(st, en, 0x4006u, &ob);
    if (f > 0.0005f && f <= 1.0f)
        tw = 0.6f + f * 249.4f;
    bt = tw;
    for (i = 0; i < s_kc_nsol; i++) {
        uint32_t s = s_kc_sol[i];
        if (!kc_enemy_alive(s) || !kc_pos(s, feet))
            continue;
        top = feet[2] + s_kc_h + 0.10f;
        for (t = 0.6f; t < bt; t += 0.25f) {
            float q[3], dz, dxy;
            q[0] = eye[0] + fwd[0] * t; q[1] = eye[1] + fwd[1] * t; q[2] = eye[2] + fwd[2] * t;
            dz = q[2] < feet[2] ? feet[2] - q[2] : q[2] > top ? q[2] - top : 0.0f;
            dxy = sqrtf((q[0] - feet[0]) * (q[0] - feet[0]) + (q[1] - feet[1]) * (q[1] - feet[1]));
            if (dxy * dxy + dz * dz < 0.42f * 0.42f) {
                best = i;
                bt = t;
                break;
            }
        }
    }
    P[0] = eye[0] + fwd[0] * bt; P[1] = eye[1] + fwd[1] * bt; P[2] = eye[2] + fwd[2] * bt;
    *sol = 0;
    off[0] = off[1] = off[2] = 0.0f;
    if (best >= 0 && kc_pos(s_kc_sol[best], feet)) {
        *sol = s_kc_sol[best];
        off[0] = P[0] - feet[0]; off[1] = P[1] - feet[1]; off[2] = P[2] - feet[2];
    }
}

/* where mark m is now (a live enemy: the torso centre of his VISIBLE body now, at the marked fraction of his visible height; with no renderer
 * data this frame his root + the last seen offset; otherwise the point it was placed at). The capsule root (+0x60) is not where the body is
 * while he crouches, leans or strafes, and the mark itself sits on the capsule's front edge, so neither is used for the position. */
static void de_target(DeMark *m, float *out)
{
    float feet[3], b[4];
    int i, known = 0;
    out[0] = m->p[0]; out[1] = m->p[1]; out[2] = m->p[2];
    if (!m->sol)
        return;
    for (i = 0; i < s_kc_nsol; i++)
        if (s_kc_sol[i] == m->sol)
            known = 1;
    if (known && kc_enemy_alive(m->sol) && kc_pos(m->sol, feet)) {
        if (m->bok && de_body(feet, b, NULL) && b[1] - b[0] > 0.4f) {
            m->lrel[0] = b[2] - feet[0]; m->lrel[1] = b[3] - feet[1]; m->lrel[2] = b[0] + m->zf * (b[1] - b[0]) - feet[2];
        }
        out[0] = feet[0] + m->lrel[0]; out[1] = feet[1] + m->lrel[1]; out[2] = feet[2] + m->lrel[2];
    }
}

/* where the red X is drawn: the same point the bullet is aimed at */
static void de_view_pos(DeMark *m, float *out)
{
    de_target(m, out);
}

/* a new mark on enemy sol at world point P: where on his visible body it sits */
static void de_mark_body(DeMark *m)
{
    float feet[3], b[4], q[6];
    m->bok = 0;
    m->zf = 0.0f;
    m->lrel[0] = m->lrel[1] = 0.0f;
    m->lrel[2] = m->off[2];
    if (!m->sol || !kc_pos(m->sol, feet))
        return;
    if (de_body(feet, b, q) && b[1] - b[0] > 0.4f) {
        float h = b[1] - b[0], zf = (m->p[2] - b[0]) / h;
        if (zf < 0.05f) zf = 0.05f;
        if (zf > 0.95f) zf = 0.95f;
        m->zf = zf;
        m->bok = 1;
        m->lrel[0] = b[2] - feet[0]; m->lrel[1] = b[3] - feet[1]; m->lrel[2] = b[0] + zf * h - feet[2];
    }
    {
        static unsigned nb;
        if (nb++ < 40) {
            if (m->bok)
                fprintf(stderr, "[DEADEYE] body of enemy %08X: visible low %.2f high %.2f above his root, torso centre %.2f %.2f off the root, root match %.2f m, %.0f vertices; mark at %.0f%% of his height (marked %.2f above root)\n",
                        (unsigned)m->sol, (double)q[0], (double)q[1], (double)q[2], (double)q[3], (double)q[4], (double)q[5], (double)(m->zf * 100.0f), (double)m->off[2]);
            else
                fprintf(stderr, "[DEADEYE] body of enemy %08X: NO renderer data (he is off screen or too far), root + %.2f is used\n", (unsigned)m->sol, (double)m->off[2]);
        }
    }
}

/* The volley's bullets (proj_fix_main in game_patches.c): while a volley shot is due, the player's bullet leaves along the straight line
 * from the muzzle to the live mark. The hip spread, the kick, the eye-to-muzzle offset and the pitch sign guess all added error before. */
int game_deadeye_aim(float *tg, const float *muzzle, float spd)
{
    DeMark *m;
    float sc = game_deadeye_scale() < 0.05f ? 0.05f : game_deadeye_scale(), sp = spd / 3.0f * 59.94f;    /* the bullet moves speed / 3 metres per 59.94 Hz frame (kill_cam.c) */
    if (s_de_ph != 2 || s_de_sub < 1 || s_de_i < 0 || s_de_i >= s_de_n)
        return 0;
    m = &s_de_m[s_de_i];
    de_target(m, tg);
    if (s_de_brt)
        sp /= sc;                                       /* the bullet runs in real time while the enemy's game time is slowed: it covers more of his time */
    if (m->sol && m->vok && spd > 0.5f && sp > 5.0f) {
        /* LEAD: the bullet needs distance / speed of game time, and the enemy walks on meanwhile (his measured real-time speed over the time scale) */
        float vx = m->v[0] / sc, vy = m->v[1] / sc, lx = 0.0f, ly = 0.0f, ll;
        int k;
        if (fabsf(vx) + fabsf(vy) > 0.3f) {
            for (k = 0; k < 2; k++) {
                float dx = tg[0] + lx - muzzle[0], dy = tg[1] + ly - muzzle[1], dz = tg[2] - muzzle[2], tf = sqrtf(dx * dx + dy * dy + dz * dz) / sp;
                lx = vx * tf;
                ly = vy * tf;
            }
            ll = sqrtf(lx * lx + ly * ly);
            if (ll > 4.0f) {
                lx *= 4.0f / ll;
                ly *= 4.0f / ll;
            }
            tg[0] += lx;
            tg[1] += ly;
            {
                static unsigned nl;
                if (nl++ < 60)
                    fprintf(stderr, "[DEADEYE] lead: enemy %08X speed %.2f %.2f m/s (game time), bullet %.0f m/s, lead %.2f %.2f m\n", (unsigned)m->sol,
                            (double)vx, (double)vy, (double)sp, (double)lx, (double)ly);
            }
        }
    }
    if (m->sol && kc_enemy_alive(m->sol)) {
        /* HEIGHT: the mark can sit just over a head (the first point of a 0.42 m capsule around him). The game's ray test does not return
         * soldiers (the last log said "no height meets him" for every shot), so the height is simply kept inside the body: the hits so far
         * were all at most 1.45 m above his feet. A diagnostic ray from the muzzle to the aim point says whether the world blocks the way. */
        float feet[3];
        if (kc_pos(m->sol, feet)) {
            float dx, dy, dz, len, st[3], en[3], f, was = tg[2];
            uint32_t ob = 0;
            if (!m->bok && tg[2] > feet[2] + 1.45f)         /* no visible-body data: keep inside the body (hits were all <= 1.45 m above the root) */
                tg[2] = feet[2] + 1.45f;
            dx = tg[0] - muzzle[0]; dy = tg[1] - muzzle[1]; dz = tg[2] - muzzle[2];
            len = sqrtf(dx * dx + dy * dy + dz * dz);
            f = -1.0f;
            if (len > 0.8f) {
                st[0] = muzzle[0] + dx / len * 0.3f; st[1] = muzzle[1] + dy / len * 0.3f; st[2] = muzzle[2] + dz / len * 0.3f;
                en[0] = muzzle[0] + dx / len * (len + 0.5f); en[1] = muzzle[1] + dy / len * (len + 0.5f); en[2] = muzzle[2] + dz / len * (len + 0.5f);
                f = ed_cast(st, en, 0x4006u, &ob);
            }
            {
                static unsigned nh;
                if (nh++ < 80)
                    fprintf(stderr, "[DEADEYE] aim: enemy %08X root z %.2f, %s %.2f above root -> %.2f, distance %.1f m, ray: %s (%.2f m, object %08X vt %08X)\n",
                            (unsigned)m->sol, (double)feet[2], m->bok ? "visible body point" : "marked", (double)(was - feet[2]), (double)(tg[2] - feet[2]), (double)len,
                            f < 0.0f ? "clear" : "HIT something", f < 0.0f ? 0.0 : (double)(0.3f + f * (len + 0.2f)), (unsigned)ob,
                            ed_ptr(ob) ? (unsigned)MEM32(ob) : 0u);
            }
        }
    }
    return 1;
}

/* VOLLEY BULLET TRACE: where does a volley bullet really go? For each bullet the game's projectile update (game_proj_tick) is logged for its first
 * ticks: the bullet's position and velocity, and the gap to the mark's body point at that moment. The lead assumed 80 m/s (speed / 3 metres per
 * 59.94 Hz frame) and the log shows whether that holds and on which side of him the bullet passes. */
/* REAL-TIME BULLETS (RECOMP_DEADEYE_BULLETRT, default 1): a volley bullet is stepped with the frame time as if the world were NOT in slow motion
 * (its step argument is divided by the time scale), so it flies at its real speed while the enemies crawl. The lead needed for a runner then
 * almost vanishes. The hooks sit ungated at the entry of sub_00183C90 (a projectile is built: registered here) and sub_00183610 (its update:
 * the step argument at esp + 4 is rewritten) in recomp_0044.c. */
static uint32_t s_de_pobj[16];
static int s_de_pmk[16], s_de_pcnt[16], s_de_pall[16], s_de_pn;
/* The bullet's movement is NOT driven by the step argument that game_deadeye_proj_tick rewrites (the trace showed 0.153 m per step at speed 4 and
 * 0.32 at speed 8, i.e. 1 / 8.3 = the time scale 0.12 too slow against speed / 3 m per frame): the integrator reads the scaled frame time
 * elsewhere. So the muzzle speed itself is multiplied by 1 / time scale when the bullet is made (proj_fix_main). */
float game_deadeye_bullet_boost(void)
{
    float sc;
    if (s_de_ph != 2 || !s_de_brt)
        return 1.0f;
    sc = game_killcam_scale() * game_deadeye_scale();
    return (sc > 0.02f && sc < 0.999f) ? 1.0f / sc : 1.0f;
}
/* Track the first update independently from the spawn request, also in Release. */
static uint32_t snow8_pending[64];
static unsigned snow8_slot(uint32_t self){
    unsigned base=(self>>4)&63u;
    for(unsigned j=0;j<8;j++){
        unsigned slot=(base+j)&63u;
        if(!snow8_pending[slot] || snow8_pending[slot]==self)return slot;
    }
    return base;
}
static unsigned snow8_created,snow8_updated;
void game_deadeye_proj_new(uint32_t self, uint32_t owner)
{
    { extern void game_tp_proj_new(uint32_t self); game_tp_proj_new(self); }       /* THIRD PERSON: the bullet's seen line */
    uint32_t pc = game_pc_get();
    int k;
    unsigned slot=snow8_slot(self);
    if(snow8_pending[slot]==self)snow8_pending[slot]=0;
    if(pc>=0x80000000u && owner>=pc && owner<pc+0x100u){
        snow8_created++;
        snow8_pending[slot]=self;
    }
    if (s_de_ph != 2 || s_de_sub < 1 || s_de_i < 0 || s_de_i >= s_de_n || pc < 0x80000000u || owner < pc || owner >= pc + 0x100u)
        return;
    k = s_de_pn++ & 15;
    s_de_pobj[k] = self;
    s_de_pmk[k] = s_de_i;
    s_de_pcnt[k] = 0;
    s_de_pall[k] = 0;
}
void game_deadeye_proj_tick(uint32_t self, uint32_t esp)
{
    if(self && snow8_created!=snow8_updated)for(unsigned j=0;j<8;j++){
        unsigned slot=((self>>4)+j)&63u;
        if(snow8_pending[slot]==self){
            snow8_pending[slot]=0;snow8_updated++;break;
        }
    }
    int k;
    float tg[3], pos[3], vel[3], vm, d[3], dt, sc;
    uint32_t w;
    if (s_de_ph < 2)
        return;
    for (k = 0; k < 16; k++)
        if (s_de_pobj[k] == self)
            break;
    if (k == 16)
        return;
    de_cfg();
    if (++s_de_pall[k] > 300) {                         /* a pooled object may be reused by something else later */
        s_de_pobj[k] = 0;
        return;
    }
    w = MEM32(esp + 4u);
    memcpy(&dt, &w, 4);
    sc = game_killcam_scale() * game_deadeye_scale();
    if (s_de_brt && sc > 0.02f && sc < 0.999f && dt > 0.0f && dt < 1.0f) {
        float dn = dt / sc;
        memcpy(&w, &dn, 4);
        MEM32(esp + 4u) = w;
        if (s_de_pall[k] <= 2)
            fprintf(stderr, "[DEADEYE] bullet mark %d tick %d: step %.4f -> %.4f (time scale %.2f)\n", s_de_pmk[k] + 1, s_de_pall[k], (double)dt, (double)dn, (double)sc);
        dt = dn;
    }
    if (s_de_pcnt[k] >= 10 || s_de_pmk[k] >= s_de_n)
        return;
    s_de_pcnt[k]++;
    de_target(&s_de_m[s_de_pmk[k]], tg);
    pos[0] = MEMF(self + 0x60u); pos[1] = MEMF(self + 0x64u); pos[2] = MEMF(self + 0x68u);
    vel[0] = MEMF(self + 0x40u); vel[1] = MEMF(self + 0x44u); vel[2] = MEMF(self + 0x48u);
    vm = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    d[0] = tg[0] - pos[0]; d[1] = tg[1] - pos[1]; d[2] = tg[2] - pos[2];
    fprintf(stderr, "[DEADEYE] bullet mark %d tick %d: dt %.4f pos %.2f %.2f %.2f vel %.2f %.2f %.2f (%.2f per tick) | body point now is %.2f %.2f %.2f away (distance %.2f)\n",
            s_de_pmk[k] + 1, s_de_pcnt[k], (double)dt, (double)pos[0], (double)pos[1], (double)pos[2], (double)vel[0], (double)vel[1], (double)vel[2],
            (double)vm, (double)d[0], (double)d[1], (double)d[2], (double)sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
}

/* the enemies' speeds while the volley runs: their feet now against a little earlier, smoothed (once a look update) */
static void de_track(double now)
{
    int i;
    for (i = 0; i < s_de_n; i++) {
        DeMark *m = &s_de_m[i];
        float feet[3];
        if (!m->sol || !kc_enemy_alive(m->sol) || !kc_pos(m->sol, feet)) {
            m->vok = 0;
            m->pt = 0.0;
            continue;
        }
        if (m->pt == 0.0) {
            m->pf[0] = feet[0]; m->pf[1] = feet[1]; m->pf[2] = feet[2];
            m->pt = now;
            m->v[0] = m->v[1] = m->v[2] = 0.0f;
            m->vok = 0;
            continue;
        }
        if (now - m->pt >= 40.0) {
            float k = 1000.0f / (float)(now - m->pt), a = m->vok ? 0.5f : 1.0f;
            m->v[0] = m->v[0] * (1.0f - a) + (feet[0] - m->pf[0]) * k * a;
            m->v[1] = m->v[1] * (1.0f - a) + (feet[1] - m->pf[1]) * k * a;
            m->pf[0] = feet[0]; m->pf[1] = feet[1]; m->pf[2] = feet[2];
            m->pt = now;
            m->vok = 1;
        }
    }
}

/* The game's own adrenaline zoom: sub_001287D0 (its update) calls sub_001145C0(owner, cfg+0x264, cfg+0x268) once the meter falls under
 * cfg+0x270 (flag ad+0x18), and again with the neutral value [0x376198] near the end (flag ad+0x19). That ramps the owner's +0x138 (target
 * +0x440, rate +0x444), a zoom factor the look code reads (sub_00114F53 divides it by [0x376198]). The ramp runs on frame time, so while the
 * world is frozen it hardly moves, and it plays out once time runs again. Leaving early through the setter skips the restore. So the flags
 * are kept set (the zoom never starts) and at the end the value is put back to neutral. */
static void de_zoom_log(uint32_t ad, const char *tag)
{
    uint32_t own = MEM32(ad);
    if (!ed_ptr(own))
        return;
    fprintf(stderr, "[DEADEYE] zoom %s: owner %08X (player %08X) field138 %.3f target %.3f rate %.3f neutral %.3f flags %u %u\n", tag, (unsigned)own,
            (unsigned)MEM32(0x3E8D08), (double)MEMF(own + 0x138u), (double)MEMF(own + 0x440u), (double)MEMF(own + 0x444u), (double)MEMF(0x376198),
            (unsigned)MEM8(ad + 0x18u), (unsigned)MEM8(ad + 0x19u));
}
static void de_zoom_guard(uint32_t ad)
{
    MEM8(ad + 0x18u) = 1;
    MEM8(ad + 0x19u) = 1;
}
static void de_zoom_restore(uint32_t ad)
{
    uint32_t own = MEM32(ad);
    float base = MEMF(0x376198);
    if (!ed_ptr(own) || !(base > 0.05f && base < 20.0f))
        return;
    de_zoom_log(ad, "before restore");
    de_zoom_guard(ad);
    MEMF(own + 0x138u) = base;
    MEMF(own + 0x440u) = base;
    MEMF(own + 0x444u) = 0.0f;
}

/* Called by the pad filter (recomp_manual.c fc_filter) once per pad poll while Dead Eye is on. fire_down = the fire button is held.
 * Returns a mask: 1 = empty the pad but keep the right stick (marking), 2 = empty the whole pad (volley, release), 4 = hold fire. */
int game_deadeye_pad(int fire_down, int adren_down)
{
    static int prev, prev_adren;
    int m = 0;
    s_de_fd = fire_down;
    if (s_de_ph == 1) {
        if (fire_down && !prev)
            s_de_press++;
        if (!adren_down)
            s_de_armed = 1;
        else if (!prev_adren && s_de_armed)
            s_de_exit = 1;                  /* the adrenaline button again: leave Dead Eye (the meter keeps what is left) */
        m = 1;
    } else if (s_de_ph >= 2) {
        m = 2;
        if (s_de_ph == 2 && s_de_fire)
            m |= 4;
    }
    prev = fire_down;
    prev_adren = adren_down;
    return m;
}

/* the game's own state setter sub_00128710(adrenaline object, state), called on the game thread from the look update (like the cheat's
 * rally_fill_run): state 0 ends the active state and its screen effects without touching the meter */
static void de_game_state(uint32_t ad, uint32_t state)
{
    uint32_t sv_eax = eax, sv_ecx = ecx, sv_edx = edx;
    ecx = ad;
    PUSH32(esp, state);
    PUSH32(esp, 0x00128775u); RECOMP_ABI_CALL(0x00128710u, sub_00128710);
    eax = sv_eax; ecx = sv_ecx; edx = sv_edx;
}

/* Once a frame from fc_view (recomp_manual.c): the game's own camera. Places marks on a fire press and shows them. */
void game_deadeye_cam(const float *eye, const float *fwd, const float *right, const float *up, float px, float py, int play, double now)
{
    int i;
    (void)now;
    memcpy(s_de_eye, eye, sizeof s_de_eye);
    memcpy(s_de_fwd, fwd, sizeof s_de_fwd);
    memcpy(s_de_right, right, sizeof s_de_right);
    memcpy(s_de_up, up, sizeof s_de_up);
    s_de_px = px;
    s_de_py = py;
    s_de_play = play;
    s_de_cam_ms = kc_now_ms();
    if (s_de_ph != 1) {
        s_de_press = 0;
        de_clear_marks_screen();
        return;
    }
    while (s_de_press > 0) {
        unsigned clip = de_clip();
        s_de_press--;
        if (s_de_n >= DE_MAXM || (unsigned)s_de_n >= clip) {
            if (s_de_log)
                fprintf(stderr, "[DEADEYE] press ignored: %d mark(s), clip %u\n", s_de_n, clip);
            continue;
        }
        {
            DeMark *m = &s_de_m[s_de_n];
            de_pick(eye, fwd, m->p, &m->sol, m->off);
            de_mark_body(m);
            m->pt = 0.0;
            m->vok = 0;
            m->v[0] = m->v[1] = m->v[2] = 0.0f;
            m->hp0 = m->sol ? ed_f(m->sol + 0x2C60u + 0x9Cu) : 0.0f;
            if (s_de_log)
                fprintf(stderr, "[DEADEYE] mark %d at %.1f %.1f %.1f (enemy %08X, clip %u)\n", s_de_n + 1, (double)m->p[0], (double)m->p[1],
                        (double)m->p[2], (unsigned)m->sol, clip);
            s_de_n++;
        }
    }
    {   /* project the marks: 0..1 over the picture, x right, y down */
        float xy[DE_MAXM * 2];
        int n = 0;
        for (i = 0; i < s_de_n; i++) {
            float d[3], z, x, y, wp[3];
            de_view_pos(&s_de_m[i], wp);
            d[0] = wp[0] - eye[0]; d[1] = wp[1] - eye[1]; d[2] = wp[2] - eye[2];
            z = d[0] * fwd[0] + d[1] * fwd[1] + d[2] * fwd[2];
            if (z <= 0.1f)
                continue;
            x = 0.5f + 0.5f * (d[0] * right[0] + d[1] * right[1] + d[2] * right[2]) / z * px;
            y = 0.5f - 0.5f * (d[0] * up[0] + d[1] * up[1] + d[2] * up[2]) / z * py;
            if (x < -0.05f || x > 1.05f || y < -0.05f || y > 1.05f)
                continue;
            xy[n * 2] = x;
            xy[n * 2 + 1] = y;
            n++;
            if (s_de_log && i == 0 && (g_game_frames % 120u) == 0u)
                fprintf(stderr, "[DEADEYE] mark 1 on screen at %.3f %.3f\n", (double)x, (double)y);
        }
        nv2a_gpu_hud_marks(n, xy);
        s_de_drawn = 1;
    }
}

static void de_begin_turn(uint32_t pc, double now)
{
    float tg[3], dx, dy, dz, hl, ay, ap, d1, d2, d;
    s_de_a0 = MEMF(pc + 0x110u);
    s_de_p0 = MEMF(pc + 0x108u);
    de_target(&s_de_m[s_de_i], tg);
    dx = tg[0] - s_de_eye[0]; dy = tg[1] - s_de_eye[1]; dz = tg[2] - s_de_eye[2];
    hl = sqrtf(dx * dx + dy * dy);
    ay = atan2f(dy, dx) - 1.5707963f;
    ap = atan2f(dz, hl > 0.001f ? hl : 0.001f) * s_de_psign;
    d1 = fabsf(kc_angdiff(s_de_a0, ay));
    d2 = fabsf(ap - s_de_p0);
    d = d1 > d2 ? d1 : d2;
    s_de_dur = d / 5.0f;
    if (s_de_dur < 0.12f) s_de_dur = 0.12f;
    if (s_de_dur > 0.30f) s_de_dur = 0.30f;
    s_de_st = now;
    s_de_sub = 0;
}

/* Once a look update of the player (game_pc_note): the state machine. */
void game_deadeye_poll(uint32_t pc)
{
    uint32_t sol, ad, st;
    double now, dt;
    int stop = 0, early = 0;
    de_cfg();
    if (s_de_mode <= 0 && s_de_ph == 0)
        return;
    if (pc < 0x80000000u)
        return;
    sol = MEM32(0x3E8D08);
    if (!ed_ptr(sol)) {
        s_de_prev_st = 0;
        if (s_de_ph)
            de_stop("player gone");
        return;
    }
    ad = sol + 0x13D4u;
    st = MEM32(ad + 4u);
    now = kc_now_ms();
    if (s_de_ph == 0) {
        int fresh = now - s_de_cam_ms < 250.0;
        if (st == 2 && s_de_prev_st != 2 && s_de_mode > 0 && fresh && s_de_play && MEM8(0x378964) != 1 && !recomp_menu_up()
            && !game_freecam_active() && !game_killcam_active() && !game_split_mode()) {
            float rate = MEMF(0x376540);
            s_de_ph = 1;
            g_nv_body_probe = 1;                        /* the renderer measures the soldiers' visible bodies while Dead Eye runs */
            s_de_n = 0;
            s_de_press = 0;
            s_de_exit = 0;
            s_de_armed = 0;
            s_de_t0 = s_de_last = now;
            de_audio(1);
            fprintf(stderr, "[DEADEYE] start: meter %.1f, drain %.2f per second, clip %u\n", (double)MEMF(ad + 8u), (double)rate, de_clip());
            de_zoom_log(ad, "at start");
            de_zoom_guard(ad);
            s_de_hold = MEMF(ad + 8u);
            if (!(s_de_hold >= 1.0f))
                s_de_hold = 1.0f;
            fprintf(stderr, "[DEADEYE] style %d (%s)\n", s_de_style, s_de_style ? "slow motion, the meter does not drain" : "frozen world, the meter drains");
        }
        s_de_prev_st = st;
        return;
    }
    s_de_prev_st = st;
    if (MEM8(0x378964) == 1 || recomp_menu_up()) {      /* the pause menu: nothing runs, nothing is counted */
        s_de_last = now;
        return;
    }
    if (!s_de_play || game_freecam_active() || game_killcam_active() || game_split_mode() || now - s_de_cam_ms > 1500.0) {
        de_stop("scene / camera lost");
        return;
    }
    dt = (now - s_de_last) * 0.001;
    if (dt < 0.0 || dt > 0.1)
        dt = 0.1;
    s_de_last = now;
    if (s_de_ph == 1) {
        float rate = MEMF(0x376540), v = MEMF(ad + 8u);
        if (!(rate > 0.01f && rate < 1000.0f))
            rate = 5.0f;
        de_zoom_guard(ad);                              /* the game's own low-meter zoom must not start from our drained meter */
        if (s_de_style) {
            if (st == 2)
                MEMF(ad + 8u) = s_de_hold;              /* the game's own drain (slow motion time) is undone: the meter stays full while marking */
            v = s_de_hold;
        } else
            v -= rate * (float)dt;
        if (s_de_exit) {                                /* the adrenaline button pressed again: leave now, the meter keeps what is left */
            s_de_exit = 0;
            early = 1;
        }
        if (early || st != 2 || v <= 0.0f || now - s_de_t0 > (s_de_style ? 90000.0 : 20000.0))
            stop = 1;
        if (!stop) {
            if (!s_de_style)
                MEMF(ad + 8u) = v;
            return;
        }
        if (s_de_style) {
            fprintf(stderr, "[DEADEYE] marking over (%s), %d mark(s)\n", early ? "the button pressed again" : st != 2 ? "the game ended the state" : "time limit", s_de_n);
        } else if (early && v > 0.0f && st == 2) {
            MEMF(ad + 8u) = v;
            de_game_state(ad, 0);                       /* the game's own end of the active state (screen effects), meter untouched */
            fprintf(stderr, "[DEADEYE] left early: meter kept at %.1f, game state now %u\n", (double)v, (unsigned)MEM32(ad + 4u));
        } else if (v < 0.0f || st == 2) {
            MEMF(ad + 8u) = 0.0f;                       /* the game's own update then ends the active state */
        }
        de_zoom_restore(ad);                            /* the zoom factor back to neutral whichever way the state ended */
        if (s_de_n <= 0) {
            de_stop("no marks");
            return;
        }
        {   /* the pitch field's sign against the camera: positive field = looking up? */
            float elev = asinf(s_de_fwd[2] > 1.0f ? 1.0f : s_de_fwd[2] < -1.0f ? -1.0f : s_de_fwd[2]), pf = MEMF(pc + 0x108u);
            if (fabsf(elev) > 0.05f && fabsf(pf) > 0.05f)
                s_de_psign = (elev * pf > 0.0f) ? 1.0f : -1.0f;
            fprintf(stderr, "[DEADEYE] volley: %d mark(s); yaw field %.3f camera yaw %.3f, pitch field %.3f camera elevation %.3f, pitch sign %+.0f\n", s_de_n,
                    (double)MEMF(pc + 0x110u), (double)atan2f(s_de_fwd[1], s_de_fwd[0]), (double)pf, (double)elev, (double)s_de_psign);
        }
        de_clear_marks_screen();
        de_audio(0);                                    /* time runs again: the sound comes back */
        s_de_ph = 2;
        s_de_vt0 = now;
        s_de_i = 0;
        s_de_fire = 0;
        s_de_force1 = 0;
        s_de_cyc = 0;
        de_begin_turn(pc, now);
        return;
    }
    if (s_de_style && st == 2) {                        /* the volley is the end of Dead Eye: the meter is held full until the last bullet, then spent */
        MEMF(ad + 8u) = s_de_ph == 3 ? 0.0f : s_de_hold;
        if (s_de_ph == 3 && now - s_de_vt0 > 1500.0)
            de_game_state(ad, 0);                       /* the game's update did not end the state by itself: end it */
    }
    if (s_de_ph == 3) {                                 /* wait for the player to release the fire button */
        if (s_de_fd)
            s_de_rel0 = 0.0;
        else if (s_de_rel0 == 0.0)
            s_de_rel0 = now;
        if ((s_de_rel0 != 0.0 && now - s_de_rel0 > 150.0) || now - s_de_vt0 > 20000.0) {
            int q;
            de_zoom_log(ad, "at end");
            for (q = 0; q < s_de_n; q++)                /* did the bullets hurt the enemies they were aimed at? */
                if (s_de_m[q].sol)
                    fprintf(stderr, "[DEADEYE] mark %d enemy %08X health %.0f -> %.0f, %s\n", q + 1, (unsigned)s_de_m[q].sol, (double)s_de_m[q].hp0,
                            (double)ed_f(s_de_m[q].sol + 0x2C60u + 0x9Cu), kc_enemy_alive(s_de_m[q].sol) ? "alive" : "dead");
            de_zoom_log(ad, "after health");
            de_stop("done");
        }
        return;
    }
    /* phase 2: the volley */
    if (now - s_de_vt0 > 60000.0) {                     /* slow motion makes each shot take longer */
        de_stop("volley timeout");
        return;
    }
    de_track(now);
    {
        float tg[3], dx, dy, dz, hl, ay, ap, u, e, ca, cp;
        de_target(&s_de_m[s_de_i], tg);
        dx = tg[0] - s_de_eye[0]; dy = tg[1] - s_de_eye[1]; dz = tg[2] - s_de_eye[2];
        hl = sqrtf(dx * dx + dy * dy);
        ay = atan2f(dy, dx) - 1.5707963f;
        ap = atan2f(dz, hl > 0.001f ? hl : 0.001f) * s_de_psign;
        u = s_de_sub == 0 ? (float)((now - s_de_st) * 0.001) / s_de_dur : 1.0f;
        e = kc_smooth(u);
        ca = s_de_a0 + kc_angdiff(s_de_a0, ay) * e;
        cp = kc_lerp(s_de_p0, ap, e);
        MEMF(pc + 0x110u) = ca;
        MEMF(pc + 0x108u) = cp;
        if (s_de_sub == 0) {
            if (u >= 1.0f) {
                s_de_sub = 1;
                s_de_st = now;
                s_de_shots0 = g_mkb_fmode_shots;
                s_de_fire = 1;
            }
        } else if (s_de_sub == 1) {
            double tmo = 6000.0;                        /* a slow gun at full speed (bolt, pump, rocket reload) */
            if (!s_de_force1 && now - s_de_st > 700.0 && g_mkb_fmode_shots == s_de_shots0) {
                s_de_force1 = 1;                        /* an SMG shot comes within ~450 ms of slow motion; this one needs real game time */
                s_de_cyc = 1;
                fprintf(stderr, "[DEADEYE] slow gun: no bullet after 700 ms, the time runs at full speed until it fires\n");
            }
            if (g_mkb_fmode_shots != s_de_shots0 || now - s_de_st > tmo) {
                if (s_de_log || g_mkb_fmode_shots == s_de_shots0)
                    fprintf(stderr, "[DEADEYE] shot %d/%d %s after %.0f ms (aim yaw %.3f pitch %.3f)\n", s_de_i + 1, s_de_n,
                            g_mkb_fmode_shots != s_de_shots0 ? "fired" : "TIMEOUT, no bullet", now - s_de_st, (double)ca, (double)cp);
                s_de_fire = 0;
                s_de_sub = 2;
                s_de_st = now;
                s_de_force1 = 0;
            }
        } else {
            if (now - s_de_st > 100.0) {
                s_de_force1 = s_de_cyc;                 /* a slow gun: its next shot waits at full speed from the start */
                s_de_i++;
                if (s_de_i >= s_de_n) {
                    s_de_ph = 3;
                    s_de_rel0 = 0.0;
                    s_de_vt0 = now;
                } else {
                    de_begin_turn(pc, now);
                }
            }
        }
    }
}
