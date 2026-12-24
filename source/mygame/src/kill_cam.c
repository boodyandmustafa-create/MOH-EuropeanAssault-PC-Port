/* KILL CAM (2026-11-28). Included by game_patches.c right after map_editor.c (it uses that file's ed_* helpers); no other file includes it.
 *
 * When the player kills an enemy (the red X of the hit marker shows), the camera leaves the player, flies next to the enemy, time slows
 * down, he falls, and the camera flies back (Sniper Elite / RDR2 style). It starts ONLY from a confirmed kill: an earlier version that
 * predicted the kill from the bullet line ("Before the hit") was removed, it started for shots that did not kill.
 *
 * How it works (all of it is ours, the game is only asked for numbers):
 *  - Every soldier constructor (game_ctor_trace) adds the soldier to s_kc_sol; the soldier destructor (game_lod_undead) removes it.
 *  - game_hitmark_poll (ai_tuning.c) calls game_kc_confirmed on the frame the red X shows for one of the player's kills.
 *  - Once per frame (fc_view, recomp_manual.c, the first view-update call) game_kc_frame takes it (kc_conf_process): the mode, the minimum
 *    distance KC_MIND, the chance and the team of the victim (read when the shot hit) decide, then the camera pose (eye, yaw, pitch) is handed
 *    back to fc_view, which writes it the same way the free camera does. The time scale s_kc_scale is read by game_patch_000137C0 (it
 *    multiplies the frame time the game uses). 1 = flight (the camera moves beside the enemy, 0.35 s), 2 = he is dead, watch the fall,
 *    3 = fly back.
 *  - The camera may not enter a wall: kc_collide casts a world ray (ed_cast, mask 0x4006) from the pivot to the camera and pulls it in. Objects
 *    without collision in the game (some props, ground details) let the camera through.
 *  - Ends at once on: a menu, a cut scene, the free camera, a level load (game_kc_abort), split screen.
 * Mode (ini kill_cam, env RECOMP_KILLCAM): 0 Off, 1 Long shots (rifles and snipers, 25 m or more), 2 Every kill (any gun, 5 m or more).
 * Env RECOMP_KILLCAM_SLOW (percent, default 100) scales the slow-motion factors (lower = slower). RECOMP_KILLCAM_LOG=1 -> [KILLCAM] lines.
 */
#define KC_NSOL 160
#define KC_MIND 5.0f                            /* metres: an enemy closer than this gets no camera */

extern int recomp_menu_up(void);
static int game_split_mode(void);

typedef struct { float p[3], d[3], spd, dmg, range; int heavy; } KcShot;

static struct { uint32_t victim; int heavy, enemy; double t; } s_kc_conf;    /* a confirmed kill waiting for the next camera frame */
static float s_kc_allow = 1e9f;                 /* how far from the pivot the camera may be (wall pull-in, smoothed) */
static int s_kc_chance = 100;                 /* percent of the kills that get the camera (10..100) */
static float s_kc_tf, s_kc_gt, s_kc_h0;         /* guest seconds the bullet needs from the start / guest seconds passed / his health at the start */
static int s_kc_mode = -1;                      /* 0 off, 1 long shots, 2 every kill */
static float s_kc_slowmul = 1.0f;
static int s_kc_log;
static uint32_t s_kc_sol[KC_NSOL];
static int s_kc_nsol;

static int s_kc_ph;                             /* 0 idle, 1 flight, 2 death, 3 flying back */
static uint32_t s_kc_tgt;
static double s_kc_t0, s_kc_tkill, s_kc_tret, s_kc_last, s_kc_cd;
static float s_kc_c0[5];                        /* the game's own camera: eye 3, yaw, pitch (kept while idle; the start pose) */
static float s_kc_pl0[3];                       /* the player's feet when it began */
static float s_kc_a[3], s_kc_s[3];              /* horizontal: toward the shooter, and sideways */
static float s_kc_phi0, s_kc_sign = 1.0f, s_kc_rfrac = 1.0f;
static float s_kc_look[3];
static float s_kc_cur[5];                       /* the pose handed out last */
static float s_kc_sf, s_kc_sd = 0.35f;          /* time scale during the flight / the fall */
static float s_kc_sret;                         /* time scale when the flight back began */
static float s_kc_flight_real;                  /* seconds of real time the bullet needs at the flight scale */
static float s_kc_h = 1.6f;                     /* the eye's height above the feet, from the player */
float s_kc_scale = 1.0f;                        /* read by game_patch_000137C0 */

#define KC_RAD 0.38f                            /* the enemy's body radius for the line test */
#define KC_T_IN 0.35f                          /* seconds to fly to the enemy */
#define KC_T_DEATH 2.2f                         /* seconds watched after the kill */
#define KC_T_OUT 0.45f                          /* seconds to fly back */
#define KC_R0 3.4f                              /* metres from the enemy */
#define KC_U0 0.35f                             /* metres above the chest */

static double kc_now_ms(void)
{
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    return 1000.0 * (double)q.QuadPart / (double)f.QuadPart;
}

static void kc_cfg(void)
{
    const char *e;
    if (s_kc_mode >= 0)
        return;
    e = getenv("RECOMP_KILLCAM");
    s_kc_mode = e && e[0] ? atoi(e) : 2;
    if (s_kc_mode < 0 || s_kc_mode > 2)
        s_kc_mode = 2;
    e = getenv("RECOMP_KILLCAM_CHANCE");
    if (e && e[0])
        s_kc_chance = atoi(e) < 10 ? 10 : atoi(e) > 100 ? 100 : atoi(e);
    e = getenv("RECOMP_KILLCAM_SLOW");
    if (e && atoi(e) >= 20 && atoi(e) <= 300)
        s_kc_slowmul = (float)atoi(e) / 100.0f;
    e = getenv("RECOMP_KILLCAM_LOG");
    s_kc_log = e && e[0] == '1';
}
int  game_killcam_get(void)         { kc_cfg(); return s_kc_mode; }
void game_killcam_set(int m)        { kc_cfg(); s_kc_mode = m < 0 ? 0 : m > 2 ? 2 : m; }
int  game_killcamchance_get(void)   { kc_cfg(); return s_kc_chance; }
void game_killcamchance_set(int v)  { kc_cfg(); s_kc_chance = v < 10 ? 10 : v > 100 ? 100 : v; }
int  game_killcam_active(void)      { return s_kc_ph != 0; }
float game_killcam_scale(void)
{
    if (s_kc_ph && kc_now_ms() - s_kc_last > 1500.0) {  /* no camera frame for 1.5 s (the view is gone): never leave the game slow and the pad blocked */
        s_kc_ph = 0;
        s_kc_scale = 1.0f;
        s_kc_tgt = 0;
        s_kc_cd = kc_now_ms();
        if (s_kc_log)
            fprintf(stderr, "[KILLCAM] END (stalled)\n");
    }
    return s_kc_ph ? s_kc_scale : 1.0f;
}

/* ---------- the soldiers ---------- */
static void kc_note_soldier(uint32_t self)
{
    int i;
    if (!ed_ptr(self))
        return;
    for (i = 0; i < s_kc_nsol; i++)
        if (s_kc_sol[i] == self)
            return;
    if (s_kc_nsol < KC_NSOL) {
        s_kc_sol[s_kc_nsol++] = self;
        return;
    }
    {                                           /* full ("Keep corpses" Unlimited: the kept bodies stay in here): a dead one makes room */
        extern int game_lod_is_dead(uint32_t obj);
        for (i = 0; i < s_kc_nsol; i++)
            if (game_lod_is_dead(s_kc_sol[i])) {
                s_kc_sol[i] = self;
                return;
            }
    }
    s_kc_sol[g_game_frames % KC_NSOL] = self;
}
static void kc_soldier_gone(uint32_t obj)
{
    int i;
    for (i = 0; i < s_kc_nsol; i++)
        if (s_kc_sol[i] == obj) {
            s_kc_sol[i] = s_kc_sol[--s_kc_nsol];
            break;
        }
    if (obj == s_kc_tgt && s_kc_ph == 1)        /* it was deleted: treat as dead */
        s_kc_tkill = -1.0;
}
static int kc_enemy_alive(uint32_t s)
{
    float h;
    if (!ed_ptr(s) || MEM32(s) != 0x317008u || MEM32(s + 0xD8u) != 3u)
        return 0;
    if (MEM32(s + 0x2C60u + 0x88u) == 3u)
        return 0;
    h = ed_f(s + 0x2C60u + 0x9Cu);
    return h > 0.0f && h < 100000.0f;
}
static int kc_pos(uint32_t s, float *p)
{
    p[0] = ed_f(s + 0x60u);
    p[1] = ed_f(s + 0x64u);
    p[2] = ed_f(s + 0x68u);
    return fabsf(p[0]) < 100000.0f && fabsf(p[1]) < 100000.0f && fabsf(p[2]) < 100000.0f && (fabsf(p[0]) > 0.001f || fabsf(p[1]) > 0.001f);
}

static float kc_smooth(float x) { x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; return x * x * (3.0f - 2.0f * x); }
static float kc_lerp(float a, float b, float t) { return a + (b - a) * t; }
static float kc_angdiff(float a, float b)       /* b - a, wrapped to -pi..pi */
{
    float d = b - a;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    return d;
}

/* the point on the enemy the camera watches: the chest */
static void kc_chest(const float *feet, float *t)
{
    t[0] = feet[0];
    t[1] = feet[1];
    t[2] = feet[2] + s_kc_h * 0.70f;
}

static void kc_begin(uint32_t sol, const KcShot *sh, float tf, float hit_t, int head, double now)
{
    float feet[3], t[3], c[3], best = -1.0f, sf;
    int sg;
    uint32_t pl = MEM32(0x3E8D08);
    float ah, as_;
    if (!kc_pos(sol, feet))
        return;
    kc_chest(feet, t);
    s_kc_tgt = sol;
    if (tf < 0.05f)
        tf = 0.05f;                             /* tf = guest seconds the bullet still needs (it moves speed / 3 metres per 59.94 Hz frame) */
    s_kc_tf = tf;
    s_kc_gt = 0.0f;
    s_kc_h0 = ed_f(sol + 0x2C60u + 0x9Cu);
    sf = tf / 1.5f;                             /* aim at about 1.5 s of real time in the air */
    sf = (sf < 0.10f ? 0.10f : sf > 0.35f ? 0.35f : sf) * s_kc_slowmul;
    s_kc_sf = sf;
    s_kc_sd = 0.35f * s_kc_slowmul > 1.0f ? 1.0f : 0.35f * s_kc_slowmul;
    s_kc_flight_real = tf / sf;
    if (ed_ptr(pl))
        kc_pos(pl, s_kc_pl0);
    /* horizontal frame round the enemy: a = toward the shooter */
    ah = sqrtf((sh->p[0] - feet[0]) * (sh->p[0] - feet[0]) + (sh->p[1] - feet[1]) * (sh->p[1] - feet[1]));
    if (ah < 0.01f) {
        s_kc_a[0] = -sh->d[0]; s_kc_a[1] = -sh->d[1];
        as_ = sqrtf(s_kc_a[0] * s_kc_a[0] + s_kc_a[1] * s_kc_a[1]);
        if (as_ < 0.001f) { s_kc_a[0] = 1.0f; s_kc_a[1] = 0.0f; as_ = 1.0f; }
        s_kc_a[0] /= as_; s_kc_a[1] /= as_;
    } else {
        s_kc_a[0] = (sh->p[0] - feet[0]) / ah;
        s_kc_a[1] = (sh->p[1] - feet[1]) / ah;
    }
    s_kc_a[2] = 0.0f;
    s_kc_s[0] = -s_kc_a[1]; s_kc_s[1] = s_kc_a[0]; s_kc_s[2] = 0.0f;
    s_kc_phi0 = 0.6f;                           /* 35 degrees off the shooter's line: sees the face and the bullet coming */
    s_kc_rfrac = 1.0f;
    for (sg = -1; sg <= 1; sg += 2) {           /* the side with more free room */
        float f, ph = s_kc_phi0;
        uint32_t ob = 0;
        c[0] = t[0] + KC_R0 * (cosf(ph) * s_kc_a[0] + (float)sg * sinf(ph) * s_kc_s[0]);
        c[1] = t[1] + KC_R0 * (cosf(ph) * s_kc_a[1] + (float)sg * sinf(ph) * s_kc_s[1]);
        c[2] = t[2] + KC_U0;
        f = ed_cast(t, c, 0x4006u, &ob);
        if (f < 0.0f || (ed_ptr(ob) && MEM32(ob) == 0x317008u))
            f = 1.0f;
        if (f > best) {
            best = f;
            s_kc_sign = (float)sg;
        }
    }
    s_kc_rfrac = best >= 0.97f ? 1.0f : (best * 0.85f < 0.30f ? 0.30f : best * 0.85f);
    memcpy(s_kc_look, t, sizeof t);
    memcpy(s_kc_cur, s_kc_c0, sizeof s_kc_cur);
    s_kc_ph = 1;
    s_kc_allow = 1e9f;
    s_kc_t0 = now;
    s_kc_last = now;
    s_kc_tkill = 0.0;
    s_kc_scale = 1.0f;
    if (s_kc_log)
        fprintf(stderr, "[KILLCAM] BEGIN soldier %08X dist %.1f %s flight %.2f s (real %.2f s at scale %.2f) side %+.0f room %.2f\n", (unsigned)sol, (double)hit_t,
                head ? "head" : "body", (double)tf, (double)s_kc_flight_real, (double)sf, (double)s_kc_sign, (double)s_kc_rfrac);
}

/* CONFIRMED KILL: game_hitmark_poll (ai_tuning.c) calls this on the frame the red X is shown for one of the player's kills. Only the
 * victim is noted here; the next camera frame (game_kc_frame) starts the camera, which flies to the enemy while he falls, in slow motion. */
void game_kc_confirmed(uint32_t victim, int heavy, int enemy)
{
    static int said;
    kc_cfg();
    if (s_kc_mode <= 0 || s_kc_ph != 0) {
        if (said++ < 8)
            fprintf(stderr, "[KILLCAM] red X for %08X ignored: mode %d, camera %s\n", (unsigned)victim, s_kc_mode, s_kc_ph ? "already running" : "idle");
        return;
    }
    s_kc_conf.victim = victim;
    s_kc_conf.heavy = heavy;
    s_kc_conf.enemy = enemy;
    s_kc_conf.t = kc_now_ms();
}

static void kc_conf_process(double now)
{
    uint32_t v = s_kc_conf.victim;
    float feet[3], d[3], dist, dn;
    KcShot fake;
    static int said;
    const char *why = NULL;
    if (!v)
        return;
    s_kc_conf.victim = 0;
    if (!s_kc_conf.enemy)
        why = "he was not an enemy (team) when the shot hit";
    else if (now - s_kc_conf.t > 400.0)
        why = "too late (the camera frame came after 400 ms)";
    else if (now < s_kc_cd)
        why = "cool-down";
    else if (!ed_ptr(v) || MEM32(v) != 0x317008u)
        why = "the object is not a soldier any more";
    else if (!kc_pos(v, feet))
        why = "no position";
    if (why) {
        if (said++ < 30)
            fprintf(stderr, "[KILLCAM] confirmed kill %08X rejected: %s\n", (unsigned)v, why);
        return;
    }
    d[0] = feet[0] - s_kc_c0[0]; d[1] = feet[1] - s_kc_c0[1]; d[2] = feet[2] + s_kc_h * 0.7f - s_kc_c0[2];
    dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (s_kc_mode == 1 && !s_kc_conf.heavy)
        why = "Long shots mode: not a rifle / sniper";
    else if (dist < (s_kc_mode == 1 ? 25.0f : KC_MIND))
        why = s_kc_mode == 1 ? "Long shots mode: closer than 25 m" : "closer than 5 m";
    else if (s_kc_chance < 100 && (float)(rand() % 100) >= (float)s_kc_chance)
        why = "the chance setting said no";
    if (why) {
        if (said++ < 30)
            fprintf(stderr, "[KILLCAM] confirmed kill %08X at %.1f m rejected: %s\n", (unsigned)v, (double)dist, why);
        return;
    }
    if (said++ < 30)
        fprintf(stderr, "[KILLCAM] confirmed kill %08X at %.1f m accepted\n", (unsigned)v, (double)dist);
    memset(&fake, 0, sizeof fake);
    dn = dist > 0.01f ? dist : 1.0f;
    fake.p[0] = s_kc_c0[0]; fake.p[1] = s_kc_c0[1]; fake.p[2] = s_kc_c0[2];
    fake.d[0] = d[0] / dn; fake.d[1] = d[1] / dn; fake.d[2] = d[2] / dn;
    fake.spd = 8.0f;
    kc_begin(v, &fake, 0.05f, dist, 0, now);
    if (s_kc_ph == 1) {                         /* he is dead already: straight to the fall, in deep slow motion that eases up */
        s_kc_ph = 2;
        s_kc_tkill = now;
        s_kc_sf = 0.15f * s_kc_slowmul > 1.0f ? 1.0f : 0.15f * s_kc_slowmul;
        s_kc_sd = 0.40f * s_kc_slowmul > 1.0f ? 1.0f : 0.40f * s_kc_slowmul;
        s_kc_scale = s_kc_sf;
        if (s_kc_log)
            fprintf(stderr, "[KILLCAM] confirmed kill (red X): soldier %08X at %.1f m -> camera\n", (unsigned)v, (double)dist);
    }
}

static void kc_end(const char *why, double now)
{
    if (s_kc_log)
        fprintf(stderr, "[KILLCAM] END (%s) after %.2f s\n", why, (now - s_kc_t0) * 0.001);
    s_kc_ph = 0;
    s_kc_scale = 1.0f;
    s_kc_tgt = 0;
    s_kc_cd = now;                             /* no rest between two cameras: the next kill gets one at once */
}
void game_kc_abort(void)
{
    if (s_kc_ph)
        kc_end("level load", kc_now_ms());
    s_kc_conf.victim = 0;
    s_kc_nsol = 0;
    memset(s_kc_sol, 0, sizeof s_kc_sol);
}

/* The camera may not go through a wall: a ray from the pivot (the enemy's chest, or the player's own eye on the way back) to the wanted camera
 * place. When the world is in the way the camera is pulled in along that ray to 0.35 m before the wall. The pull-in is smoothed (quick in, slow
 * out), and the orbit goes on turning meanwhile, so the camera slides along the wall instead of popping. */
static void kc_collide(const float *pv, float *pos, float dt)
{
    float d[3], dist, st[3], en[3], f, want;
    uint32_t ob = 0;
    int i, blocked;
    for (i = 0; i < 3; i++)
        d[i] = pos[i] - pv[i];
    dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist < 0.7f)
        return;
    if (dist > 7.0f) {                          /* far from the pivot: the long straight flight between the player and the enemy had a clear line */
        s_kc_allow = 1e9f;
        return;
    }
    for (i = 0; i < 3; i++) {
        d[i] /= dist;
        st[i] = pv[i] + d[i] * 0.3f;
        en[i] = pv[i] + d[i] * (dist + 0.35f);
    }
    f = ed_cast(st, en, 0x4006u, &ob);
    blocked = f >= 0.0f && f > 0.001f && f < 0.97f && !(ed_ptr(ob) && MEM32(ob) == 0x317008u);
    want = blocked ? 0.3f + f * (dist + 0.05f) - 0.35f : dist + 3.0f;
    if (want < 0.6f)
        want = 0.6f;
    if (s_kc_allow > 1e8f)
        s_kc_allow = want;
    else
        s_kc_allow += (want - s_kc_allow) * (1.0f - expf((want < s_kc_allow ? -30.0f : -4.0f) * dt));
    if (s_kc_allow < dist)
        for (i = 0; i < 3; i++)
            pos[i] = pv[i] + d[i] * s_kc_allow;
}

/* The camera pose for the kill cam. Once per frame from fc_view, the first view-update call. cam = the game's own camera (valid while the kill
 * cam is idle: eye 3, yaw, pitch). Returns 1 and the pose to use (out: eye 3, yaw, pitch), or 0 to leave the game's camera alone. */
int game_kc_frame(const float *cam, int play, double now_unused, float *out)
{
    float dt, tr, e;
    double now = kc_now_ms();                   /* one clock for everything here */
    kc_cfg();
    (void)now_unused;
    if (s_kc_ph == 0) {
        memcpy(s_kc_c0, cam, sizeof s_kc_c0);
        {   /* the eye's height above the feet, measured from the player (crouching changes it a little) */
            uint32_t pl = MEM32(0x3E8D08);
            float fp[3];
            if (ed_ptr(pl) && kc_pos(pl, fp)) {
                float h = cam[2] - fp[2];
                if (h > 1.0f && h < 2.4f)
                    s_kc_h = h;
            }
        }
        if (s_kc_mode <= 0 || !play || game_freecam_active() || game_split_mode() || recomp_menu_up() || MEM8(0x378964) == 1) {
            s_kc_conf.victim = 0;
            return 0;
        }
        kc_conf_process(now);
        if (s_kc_ph == 0)
            return 0;
        /* started this frame: fall through with t = 0 */
    }
    dt = (float)((now - s_kc_last) * 0.001);
    if (dt < 0.0f || dt > 0.1f)
        dt = 0.1f;
    s_kc_last = now;
    if (!play || game_freecam_active() || game_split_mode() || MEM8(0x378964) == 1 || recomp_menu_up()) {
        kc_end("menu / scene / free camera", now);
        return 0;
    }
    /* the enemy's body: live while it still has a position */
    {
        float feet[3], t[3], k;
        if (kc_pos(s_kc_tgt, feet)) {
            kc_chest(feet, t);
            k = 1.0f - expf(-9.0f * dt);
            s_kc_look[0] += (t[0] - s_kc_look[0]) * k;
            s_kc_look[1] += (t[1] - s_kc_look[1]) * k;
            s_kc_look[2] += (t[2] - s_kc_look[2]) * k;
        }
    }
    tr = (float)((now - s_kc_t0) * 0.001);
    if (s_kc_ph == 1) {
        if (s_kc_tkill < 0.0 || !kc_enemy_alive(s_kc_tgt)) {    /* dead (or gone): watch him fall */
            s_kc_ph = 2;
            s_kc_tkill = now;
            if (s_kc_log)
                fprintf(stderr, "[KILLCAM] kill seen %.2f s after the start\n", (double)tr);
        } else {
            float hn = ed_f(s_kc_tgt + 0x2C60u + 0x9Cu);
            int hurt = hn < s_kc_h0 - 0.01f;                    /* hit and still alive */
            if ((hurt && tr > KC_T_IN) || (s_kc_gt > s_kc_tf * 1.3f + 0.2f && tr > KC_T_IN + 0.3f) || tr > 6.0f) {
                s_kc_ph = 3;                                    /* the bullet did not kill him: back to the player at once */
                s_kc_tret = now;
                s_kc_sret = s_kc_scale;
                if (s_kc_log)
                    fprintf(stderr, "[KILLCAM] no kill (%s) after %.2f s real, %.2f s game: going back\n", hurt ? "hit, he lives" : "the bullet passed", (double)tr,
                            (double)s_kc_gt);
            }
        }
    }
    if (s_kc_ph == 1)
        s_kc_gt += dt * s_kc_scale;                             /* the game's own seconds since the start */
    if (s_kc_ph == 2 && (now - s_kc_tkill) * 0.001 > KC_T_DEATH) {
        s_kc_ph = 3;
        s_kc_tret = now;
        s_kc_sret = s_kc_scale;
    }
    /* the time scale */
    if (s_kc_ph == 1)
        s_kc_scale = kc_lerp(1.0f, s_kc_sf, kc_smooth(tr / 0.08f));
    else if (s_kc_ph == 2)
        s_kc_scale = kc_lerp(s_kc_sf, s_kc_sd, kc_smooth((float)((now - s_kc_tkill) * 0.001) / 0.3f));
    /* the camera */
    if (s_kc_ph == 3) {
        float u = (float)((now - s_kc_tret) * 0.001) / KC_T_OUT, e2 = kc_smooth(u), goal[5];
        float pn[3];
        int i;
        uint32_t pl = MEM32(0x3E8D08);
        memcpy(goal, s_kc_c0, sizeof goal);     /* where the player's own camera was: moved by what the player walked meanwhile */
        if (ed_ptr(pl) && kc_pos(pl, pn))
            for (i = 0; i < 3; i++)
                goal[i] += pn[i] - s_kc_pl0[i];
        if (u >= 1.0f) {
            kc_end("done", now);
            return 0;
        }
        s_kc_scale = kc_lerp(s_kc_sret, 1.0f, e2);
        out[0] = kc_lerp(s_kc_cur[0], goal[0], e2);
        out[1] = kc_lerp(s_kc_cur[1], goal[1], e2);
        out[2] = kc_lerp(s_kc_cur[2], goal[2], e2);
        out[3] = s_kc_cur[3] + kc_angdiff(s_kc_cur[3], goal[3]) * e2;
        out[4] = kc_lerp(s_kc_cur[4], goal[4], e2);
        {
            static double last_ret;
            if (s_kc_tret != last_ret) {        /* a new flight back: the pivot is now the player's eye */
                last_ret = s_kc_tret;
                s_kc_allow = 1e9f;
            }
        }
        kc_collide(goal, out, dt);
        return 1;
    }
    {
        float phi, r, c[3], dx, dy, dz, hl, ytgt, ptgt;
        phi = s_kc_phi0 + 0.14f * tr;           /* a slow turn round the enemy: 8 degrees a second */
        r = KC_R0 * s_kc_rfrac * (1.0f - 0.2f * (tr > 2.5f ? 1.0f : tr / 2.5f));
        c[0] = s_kc_look[0] + r * (cosf(phi) * s_kc_a[0] + s_kc_sign * sinf(phi) * s_kc_s[0]);
        c[1] = s_kc_look[1] + r * (cosf(phi) * s_kc_a[1] + s_kc_sign * sinf(phi) * s_kc_s[1]);
        c[2] = s_kc_look[2] + KC_U0 * s_kc_rfrac;
        e = kc_smooth(tr / KC_T_IN);
        out[0] = kc_lerp(s_kc_c0[0], c[0], e);
        out[1] = kc_lerp(s_kc_c0[1], c[1], e);
        out[2] = kc_lerp(s_kc_c0[2], c[2], e);
        kc_collide(s_kc_look, out, dt);
        dx = s_kc_look[0] - out[0]; dy = s_kc_look[1] - out[1]; dz = s_kc_look[2] - out[2];
        hl = sqrtf(dx * dx + dy * dy);
        ytgt = atan2f(dy, dx);
        ptgt = atan2f(dz, hl > 0.001f ? hl : 0.001f);
        out[3] = s_kc_c0[3] + kc_angdiff(s_kc_c0[3], ytgt) * e;
        out[4] = kc_lerp(s_kc_c0[4], ptgt, e);
        memcpy(s_kc_cur, out, sizeof s_kc_cur);
        return 1;
    }
}
