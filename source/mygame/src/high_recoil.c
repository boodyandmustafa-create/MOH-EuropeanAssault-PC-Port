/* HIGH RECOIL + WEAPON MOUNTING (compiled as part of game_patches.c, after heal_anim.c; ed_cast comes from map_editor.c, the camera from dead_eye.c).
 *
 * HIGH RECOIL (Recomp Settings "Weapon recoil": Original / Medium / High / Extreme, ini weapon_recoil, env RECOMP_RECOIL):
 *   Two parts, both only while the setting is not Original:
 *   1. The game's own camera kick (CameraKick, +0x13C of every weapon definition) is multiplied x1.25 / x1.6 / x2.2 (recomp_manual.c wd_apply).
 *   2. Every bullet the player fires (s_player_shots, counted in proj_fix_main) pushes the aim UP and a little to a random side:
 *        climb   (65 %)  fast rise (40 ms), then it stays: it only goes back by itself slowly (0.9 s up / 0.6 s sideways), and whatever the
 *                        player pulls back with the mouse is taken off it, so the automatic return never over-corrects his own pull-down;
 *        bounce  (35 %)  fast rise, back in 0.1 s (the game's own kick feel).
 *      The size depends on the weapon (game_held_weapon_recoil_mul: pistol < SMG < rifle / BAR / MG42 < shotgun) and on the zoom (a narrower view =
 *      a smaller angle for the same shake on screen). Snipers keep their own kick (game_sfx.c SNIPER RECOIL). The impulse comes per BULLET and the
 *      return runs on the clock (QueryPerformanceCounter), so the feel is the same at 30 and at 120 fps. The result is added to the look update's
 *      input exactly like the sways (aim_inject_yaw / aim_inject_pitch), so the next bullet goes where the view went.
 *   Super Accuracy (zero spread + steady recoil) zeroes the game's kick, so the two exclude each other: choosing one switches the other off.
 *   Mounting does NOT change the recoil in any way.
 *
 * WEAPON MOUNTING (row "Weapon mounting" Off / On, ini weapon_mount, env RECOMP_MOUNT; key "Mount weapon" in Controls, default T):
 *   Nothing happens by itself. Two kinds of cover get a floating label "MOUNT [T]":
 *     TOP   a crate, a low wall, a window sill: a ray at waist height hits within 1.1 m, a ray at chest height goes at least 0.5 m farther, and a ray
 *           from above finds the top of it. The key walks him up to it (through the game's own move update, so collision stops him flush), crouches
 *           him when the top is below his crouched eye (so only head and gun show over it) and roots him there.
 *     CORNER the end of a wall (auto lean's 9-ray edge detector; it is driven from here when the auto lean row is Off). The key walks him to the wall
 *           next to the edge, and the head leans (up to 0.26 rad, bypassing the auto lean row) towards the side the detector chose.
 *   Rooted = like the game's MG42 emplacement: the move sticks are zeroed, the view can swing +-46 degrees round the direction it had and +-23 degrees
 *   up / down, and the gun sways and bobs less. The key again, a jump, a step away (the stick held for 0.3 s), a weapon change, a stance change or a
 *   menu lets go (key / step away also stands him up again after a crouch). Rays every 50 ms (top) or 3 a frame (corner, only when standing nearly
 *   still with a gun): no cost when nothing is near. [MOUNT] pressed / walk start / crouch / rooted lines are always on (a few per mount).
 */
extern volatile int g_mkb_aim_held;
extern volatile unsigned g_mkb_mount_press;                 /* mkb_input.c: presses of the mount key / pad button */
extern int   game_scope_up(void);
extern float game_view_fov_deg(void);
extern float game_held_weapon_recoil_mul(void);
extern int   game_held_weapon_sniper(void);
extern unsigned game_held_weapon_obj(void);
extern int   game_super_accuracy_get(void);
extern void  game_super_accuracy_set(int on);
extern void  game_wd_refresh(void);                         /* recomp_manual.c: write the weapon definitions again (CameraKick factor) */
extern int   game_gunsway_get(void);
extern int   mkb_prompt_label(int act, char *out, size_t n);
extern int   game_autolean_get(void);                       /* recomp_manual.c: auto lean level 0..3 */
extern void  recomp_screenfx_firemode(int mode, int ms);
extern void  recomp_screenfx_prompt_at_clear(void);
extern void  recomp_screenfx_prompt_at(const char *pre, const char *key, const char *post, int ms, float x, float y);

#define MT_ACT        17                                    /* "Mount weapon" in the controls list (mkb_input.c k_act) */
#define MT_YAW_LIMIT  0.80f                                 /* radians the view may turn either way from where it was when mounted */
#define MT_PIT_LIMIT  0.40f                                 /* radians it may go up / down */

static int s_hr_lvl = -1, s_mt_on = -1, s_mt_log;
static float s_mt_amt;                 /* 0..1, smoothed: 1 while mounted (the gun sway / bob scale uses it) */

static int s_mt_mounted, s_mt_cand, s_mt_prompt_up, s_mt_exit_req, s_mt_stance0;
static uint32_t s_mt_pc0;
static unsigned s_mt_w0, s_mt_press_seen;
static float s_mt_anchor[3];           /* the top of the ledge the label points at */
static float s_mt_p0[3];               /* where the player stood when he mounted */
static float s_mt_yaw0, s_mt_pit0;     /* the view when he mounted */
static float s_mt_leave;               /* seconds the stick has been held against the root */
static unsigned long long s_mt_cand_t, s_mt_top_t;
/* the mount in steps: 1 walk to the cover (through the game's own move update, so collision stops him flush), 2 crouch + settle, 3 rooted */
static int s_mt_phase, s_mt_kind, s_mt_cand_kind, s_mt_init, s_mt_want_crouch, s_mt_want_stand, s_mt_crouched, s_mt_stand_req, s_mt_lean_side, s_mt_cand_lean;
static float s_mt_walk_d, s_mt_walk_prog, s_mt_wd[2], s_mt_cand_a, s_mt_cand_d, s_mt_scan_dl, s_mt_scan_top, s_mt_lean_cur;
static float s_mt_eye_crouch = 1.05f, s_mt_eye_stand = 1.65f;
static const char *s_mt_walk_why = "";
typedef struct { unsigned long long t; float anc[3], a, d; int lean; } MtCand;     /* the last flat top / wall corner seen (t = 0: none) */
static MtCand s_mt_ct, s_mt_cc;
static int s_mt_pick;
static float s_mt_raise_tgt, s_mt_raise_cur;                /* the camera rises over the cover instead of the soldier standing up (metres) */
#define MT_LEAN_MAX 0.26f                                   /* radians the head leans round a corner while mounted there */
static struct { int ok, gun, stance, scans; float f[3], pos[3], yaw; } s_mt_dbg;     /* the last frame's state, printed when the key is pressed */

static void hr_cfg(void)
{
    const char *e;
    if (s_hr_lvl >= 0)
        return;
    e = getenv("RECOMP_RECOIL");
    s_hr_lvl = e && e[0] ? atoi(e) : 0;
    s_hr_lvl = s_hr_lvl < 0 ? 0 : s_hr_lvl > 3 ? 3 : s_hr_lvl;
    e = getenv("RECOMP_MOUNT");
    s_mt_on = !(e && e[0] == '0');
    e = getenv("RECOMP_MOUNT_LOG");
    s_mt_log = e && e[0] == '1';
}
int  game_recoil_get(void)          { hr_cfg(); return s_hr_lvl; }
void game_recoil_set(int v)         { hr_cfg(); s_hr_lvl = v < 0 ? 0 : v > 3 ? 3 : v; }
int  game_mount_get(void)           { hr_cfg(); return s_mt_on; }
void game_mount_set(int on)         { hr_cfg(); s_mt_on = on ? 1 : 0; }
float game_mount_amount(void)       { return s_mt_amt; }
int   game_mount_active(void)       { return s_mt_mounted; }              /* radio_call.c: both hands are on a mounted gun */
int   game_mount_walking(void)     { return s_mt_mounted && s_mt_phase == 1; }
float game_mount_raise(void)        { return s_mt_raise_cur; }         /* metres the camera is lifted over the cover (cam_bob_view) */
float game_mount_lean_ang(void)     { return s_mt_lean_cur; }          /* radians, + = right: recomp_manual.c cam_bob_view adds it to the auto lean's */

/* ---- mounting ---- */
static float mt_wrap(float a)
{
    while (a > 3.14159265f)
        a -= 6.2831853f;
    while (a < -3.14159265f)
        a += 6.2831853f;
    return a;
}

static void mt_unmount(const char *why)
{
    if (s_mt_mounted) {
        fprintf(stderr, "[MOUNT] released (%s) after phase %d\n", why, s_mt_phase);
        if (s_mt_crouched && (!strcmp(why, "key") || !strcmp(why, "stepped away")))
            s_mt_stand_req = 1;                             /* he crouched for the cover: stand him up again on the way out */
    }
    s_mt_crouched = 0;
    s_mt_mounted = 0;
    s_mt_phase = 0;
    s_mt_init = 0;
    s_mt_exit_req = 0;
    s_mt_leave = 0.0f;
}

/* a world point on the screen, 0..1 over the picture (the camera comes from dead_eye.c, cached every frame by the view update) */
static int mt_project(const float *wp, float *sx, float *sy)
{
    float d[3], z, x, y;
    if (kc_now_ms() - s_de_cam_ms > 250.0)
        return 0;
    d[0] = wp[0] - s_de_eye[0]; d[1] = wp[1] - s_de_eye[1]; d[2] = wp[2] - s_de_eye[2];
    z = d[0] * s_de_fwd[0] + d[1] * s_de_fwd[1] + d[2] * s_de_fwd[2];
    if (z <= 0.25f)
        return 0;
    x = 0.5f + 0.5f * (d[0] * s_de_right[0] + d[1] * s_de_right[1] + d[2] * s_de_right[2]) / z * s_de_px;
    y = 0.5f - 0.5f * (d[0] * s_de_up[0] + d[1] * s_de_up[1] + d[2] * s_de_up[2]) / z * s_de_py;
    /* a ledge at arm's length is low on the picture, often under its bottom edge: the label is kept inside the picture (its stem still points down at it) */
    *sx = x < 0.12f ? 0.12f : x > 0.88f ? 0.88f : x;
    *sy = y < 0.15f ? 0.15f : y > 0.80f ? 0.80f : y;
    return 1;
}

static int now_cam_fresh(void)
{
    return kc_now_ms() - s_de_cam_ms < 250.0;
}

/* the ledge scan: fills s_mt_anchor and returns 1 when there is a ledge in front to rest the gun on */
#define MT_RAY 1.4f                                         /* how far the horizontal rays reach (metres) */
static int mt_scan(uint32_t pc, float x, float y, float z, int stance)
{
    float yaw = ed_f(pc + 0x110) + 1.5707963f, hi = 1.75f;       /* the chest ray runs above the cover he could still shoot over (up to his standing eye), crouched or not */
    float lows[2] = { stance == 2 ? 0.55f : 0.35f, stance == 2 ? 0.85f : 0.55f };       /* two heights: a low crate and a waist-high wall */
    float cs = cosf(yaw), sn = sinf(yaw), from[3], to[3], f, fh, ft, dl = 9.0f, dh, ex, ey, top;
    uint32_t ob = 0, ob2 = 0, ob3 = 0;
    int i, why = 0;
    static unsigned nlog, nscan;
    for (i = 0; i < 2; i++) {
        from[0] = x; from[1] = y; from[2] = z + lows[i];
        to[0] = x + cs * MT_RAY; to[1] = y + sn * MT_RAY; to[2] = z + lows[i];
        f = ed_cast(from, to, 0x4006u, &ob);
        s_mt_dbg.f[i] = f;
        if (f < 0.0f || f >= 0.999f || (ed_ptr(ob) && MEM32(ob) == 0x317008u))
            continue;                                       /* nothing there, or a soldier */
        if (f * MT_RAY < dl)
            dl = f * MT_RAY;
    }
    if (dl > 5.0f)
        return 0;                                           /* nothing in front at those heights */
    from[0] = x; from[1] = y; from[2] = z + hi;
    to[0] = x + cs * MT_RAY; to[1] = y + sn * MT_RAY; to[2] = z + hi;
    fh = ed_cast(from, to, 0x4006u, &ob2);
    s_mt_dbg.f[2] = fh;
    if (fh < 0.0f || fh >= 0.999f || (ed_ptr(ob2) && MEM32(ob2) == 0x317008u))
        fh = 1.0f;
    dh = fh * MT_RAY;
    ex = x + cs * (dl + 0.06f);                             /* just over the edge of it, and down from chest height to find its top */
    ey = y + sn * (dl + 0.06f);
    top = 0.0f;
    if (!(dl < 1.1f))
        why = 1;                                            /* too far to rest a gun on */
    else if (dh - dl < 0.5f)
        why = 2;                                            /* a high wall: the chest ray stops too */
    else {
        from[0] = ex; from[1] = ey; from[2] = z + hi;
        to[0] = ex; to[1] = ey; to[2] = z + 0.15f;
        ft = ed_cast(from, to, 0x4006u, &ob3);
        if (ft < 0.0f || ft >= 0.999f || (ed_ptr(ob3) && MEM32(ob3) == 0x317008u))
            why = 3;                                        /* no top found: a fence or a rail, nothing to rest on */
        else {
            top = z + hi - ft * (hi - 0.15f);
            if (top < z + 0.30f)
                why = 4;                                    /* a kerb: lower than a gun can rest on */
            else if (top > z + s_mt_eye_stand - 0.10f)
                why = 5;                                    /* higher than his standing eye: no shooting over it (a corner may still do) */
        }
    }
    if (nlog < 60u && (why == 0 || (++nscan % 8u) == 0)) {  /* a first look at what the rays see (always on, a few lines) */
        nlog++;
        fprintf(stderr, "[MOUNT] scan: low hit %.2f chest %.2f top %.2f (stance %d) -> %s\n", (double)dl, (double)dh, (double)(top > 0.0f ? top - z : 0.0f), stance,
                why == 0 ? "LEDGE" : why == 1 ? "too far" : why == 2 ? "wall too high" : why == 3 ? "no top" : why == 4 ? "too low" : "too tall");
    }
    if (why)
        return 0;
    s_mt_anchor[0] = ex; s_mt_anchor[1] = ey; s_mt_anchor[2] = top;
    s_mt_scan_dl = dl;
    s_mt_scan_top = top;
    return 1;
}

/* once a frame (cam_bob_view, the main view) */
void game_mount_tick(void)
{
    static LARGE_INTEGER freq, last;
    static float px, py, speed;
    static unsigned long long pt, cast_t, pr_t;
    LARGE_INTEGER now;
    unsigned long long ms = GetTickCount64();
    uint32_t pc = game_pc_get(), sol;
    double dt;
    int ok, stance = 2, press;
    unsigned w;
    float x = 0.0f, y = 0.0f, z = 0.0f, tgt = 0.0f;

    hr_cfg();
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart : 0.0;
    last = now;
    if (dt > 0.1)
        dt = 0.1;
    press = g_mkb_mount_press != s_mt_press_seen;
    s_mt_press_seen = g_mkb_mount_press;
    if (press) {
        static unsigned npress;
        if (npress < 30u) {                                 /* what the key found (always on, first presses only) */
            npress++;
            fprintf(stderr, "[MOUNT] key pressed: enabled %d, menu %d, ledge %d, mounted %d, speed %.2f, held weapon %08X; last frame: ok %d gun %d stance %d scans %d"
                    " rays %.3f %.3f %.3f pos %.2f %.2f %.2f yaw %.2f\n", s_mt_on, recomp_menu_up(), s_mt_cand, s_mt_mounted, (double)speed,
                    game_held_weapon_obj(), s_mt_dbg.ok, s_mt_dbg.gun, s_mt_dbg.stance, s_mt_dbg.scans, (double)s_mt_dbg.f[0], (double)s_mt_dbg.f[1],
                    (double)s_mt_dbg.f[2], (double)s_mt_dbg.pos[0], (double)s_mt_dbg.pos[1], (double)s_mt_dbg.pos[2], (double)s_mt_dbg.yaw);
        }
    }
    ok =s_mt_on && !recomp_menu_up() && ed_ptr(pc) && ed_ptr(MEM32(0x3DEA20u)) && !game_freecam_active() && !game_killcam_active() &&
         !game_split_mode() && !s_de_ph;
    if (ok) {
        x = ed_f(pc + 0x90); y = ed_f(pc + 0x94); z = ed_f(pc + 0x98);
        if (x != x || y != y || z != z)
            ok = 0;
    }
    if (!ok) {
        mt_unmount("not available");
        s_mt_cand = 0;
    } else {
        if (!pt || ms - pt >= 100ull) {                     /* speed along the ground over the last 100+ ms */
            if (pt && ms - pt < 1000ull) {
                float dx = x - px, dy = y - py;
                speed = sqrtf(dx * dx + dy * dy) / (float)((double)(ms - pt) * 0.001);
                if (speed > 15.0f)
                    speed = 0.0f;                           /* respawn / teleport */
            } else
                speed = 0.0f;
            px = x; py = y; pt = ms;
        }
        sol = s_player;                                     /* the soldier of the move update (pc+0x1CC read as a prone one every time in the log) */
        if (ed_ptr(sol)) {
            stance = (int)MEM32(sol + 0x3F8);               /* 0 prone, 1 crouch, 2 stand */
            if (stance < 0 || stance > 2)
                stance = 2;
        }
        w = game_held_weapon_obj();
        if (s_mt_mounted || s_mt_raise_cur > 0.002f || fabsf(s_mt_lean_cur) > 0.01f) {
            /* the camera is moved by the mount (raise / lean): the eye heights are not learnt from it */
        } else if (stance == 1 && speed < 0.3f && now_cam_fresh()) {   /* the eye height when crouched, learnt (the mount crouches only behind cover below it) */
            float e = s_de_eye[2] - z;
            if (e > 0.6f && e < 1.4f)
                s_mt_eye_crouch += (e - s_mt_eye_crouch) * 0.05f;
        } else if (stance == 2 && speed < 0.3f && now_cam_fresh()) {
            float e = s_de_eye[2] - z;
            if (e > 1.2f && e < 2.2f)
                s_mt_eye_stand += (e - s_mt_eye_stand) * 0.05f;
        }
        if (s_mt_mounted && s_mt_phase == 3 && s_mt_init) {     /* the walk-in and the crouch are over: this is the spot he is rooted on */
            s_mt_init = 0;
            s_mt_stance0 = stance;
            s_mt_p0[0] = x; s_mt_p0[1] = y; s_mt_p0[2] = z;
            s_mt_yaw0 = ed_f(pc + 0x110);
            s_mt_pit0 = ed_f(pc + 0x108);
            if (s_mt_kind == 1 && stance == 1) {                /* the eye comes up to 12 cm over the top's edge, never higher (head and gun only), at most 0.7 m */
                float r = (s_mt_anchor[2] - z) + 0.12f - s_mt_eye_crouch;
                s_mt_raise_tgt = r < 0.0f ? 0.0f : r > 0.7f ? 0.7f : r;
            } else {
                s_mt_raise_tgt = 0.0f;
            }
            fprintf(stderr, "[MOUNT] rooted: raise %.2f; kind %s, walked %.2f of %.2f (%s), stance %d, ledge top %.2f above feet, eye stand %.2f crouch %.2f, lean %d, at %.2f %.2f %.2f\n",
                    (double)s_mt_raise_tgt,
                    s_mt_kind == 2 ? "corner" : "top", (double)s_mt_walk_prog, (double)s_mt_walk_d, s_mt_walk_why, stance,
                    (double)(s_mt_kind == 1 ? s_mt_anchor[2] - s_mt_p0[2] : 0.0f), (double)s_mt_eye_stand, (double)s_mt_eye_crouch, s_mt_lean_side,
                    (double)x, (double)y, (double)z);
        }
        if (s_mt_mounted) {
            float dx = x - s_mt_p0[0], dy = y - s_mt_p0[1], dyaw, dpit, yaw, pit;
            const char *why = NULL;
            if (pc != s_mt_pc0)
                why = "new player";
            else if (!w || w != s_mt_w0)
                why = "weapon changed";
            else if (press)
                why = "key";
            else if (z > s_mt_p0[2] + 0.30f || z < s_mt_p0[2] - 0.60f)
                why = "jumped / fell";
            else if (s_mt_phase < 3)
                why = NULL;                                     /* walking in / crouching: the stance and the position are meant to change */
            else if (stance != s_mt_stance0)
                why = "stance changed";
            else if (dx * dx + dy * dy > 0.36f)
                why = "pushed away";
            else if (s_mt_exit_req)
                why = "stepped away";
            if (why) {
                mt_unmount(why);
            } else if (s_mt_phase < 3) {
                tgt = 1.0f;                                     /* no arc limits yet: they start where the walk-in ends */
            } else {
                tgt = 1.0f;
                yaw = ed_f(pc + 0x110);
                pit = ed_f(pc + 0x108);
                dyaw = mt_wrap(yaw - s_mt_yaw0);
                dpit = pit - s_mt_pit0;
                if (dyaw > MT_YAW_LIMIT)
                    MEMF(pc + 0x110) = mt_wrap(s_mt_yaw0 + MT_YAW_LIMIT);
                else if (dyaw < -MT_YAW_LIMIT)
                    MEMF(pc + 0x110) = mt_wrap(s_mt_yaw0 - MT_YAW_LIMIT);
                if (dpit > MT_PIT_LIMIT)
                    MEMF(pc + 0x108) = s_mt_pit0 + MT_PIT_LIMIT;
                else if (dpit < -MT_PIT_LIMIT)
                    MEMF(pc + 0x108) = s_mt_pit0 - MT_PIT_LIMIT;
            }
        } else {
            int gun = w && (game_held_weapon_recoil_mul() > 0.0f || game_held_weapon_sniper());
            s_mt_dbg.ok = ok;
            s_mt_dbg.gun = gun;
            s_mt_dbg.stance = stance;
            s_mt_dbg.pos[0] = x; s_mt_dbg.pos[1] = y; s_mt_dbg.pos[2] = z;
            s_mt_dbg.yaw = ed_f(pc + 0x110);
            if (gun && stance != 0 && speed < 1.2f) {
                if (ms - cast_t >= 50ull) {
                    cast_t = ms;
                    s_mt_dbg.scans++;
                    if (mt_scan(pc, x, y, z, stance)) {     /* a flat top in front: walk up to it, crouch, rest the gun on it */
                        s_mt_ct.t = ms;
                        s_mt_ct.anc[0] = s_mt_anchor[0]; s_mt_ct.anc[1] = s_mt_anchor[1]; s_mt_ct.anc[2] = s_mt_anchor[2];
                        s_mt_ct.a = 0.0f;
                        s_mt_ct.d = s_mt_scan_dl - 0.30f;
                        s_mt_ct.lean = 0;
                    }
                }
                if (speed < 0.8f) {                         /* a wall CORNER too (auto lean's edge detector, a 9 ray fan, 3 rays a frame), whether or not a top is seen */
                    if (game_autolean_get() <= 0 && dt > 0.0)
                        game_autolean_target(speed, NULL, NULL);    /* auto lean is off: nobody else feeds the detector */
                    if (s_al_side != 0 && ms - s_al_e_t < 250ull && s_al_e_nr < 1.3f) {
                        float yawf = ed_f(pc + 0x110) + 1.5707963f, mid = (float)(s_al_e_near + s_al_e_open) * 0.5f;
                        /* a wall nearly straight ahead: walk flush up to it (then lean to the open side). A wall off to the side: walk towards the END of it
                         * (between the wall's ray and the open one), not into its face */
                        float a = (fabsf(mid - 4.0f) < 1.0f ? (float)(s_al_e_near - 4) : mid - 4.0f) * 0.3926991f;
                        s_mt_cc.t = ms;
                        s_mt_cc.a = a;
                        s_mt_cc.d = s_al_e_nr - 0.40f;
                        s_mt_cc.lean = s_al_side;
                        s_mt_cc.anc[0] = x + cosf(yawf + a) * s_al_e_nr;    /* the edge itself, at head height */
                        s_mt_cc.anc[1] = y + sinf(yawf + a) * s_al_e_nr;
                        s_mt_cc.anc[2] = z + 1.25f;
                    }
                }
            } else {
                s_mt_ct.t = s_mt_cc.t = 0;
            }
            {   /* which one the label (and the key) takes: the one nearer the middle of the screen = what he is looking at (a little stickiness against flicker) */
                int topok = s_mt_ct.t && ms - s_mt_ct.t <= 250ull, cornok = s_mt_cc.t && ms - s_mt_cc.t <= 250ull, pick = 0;
                if (topok && cornok) {
                    float tx, ty, cx, cy, dtp = 9.0f, dco = 9.0f, wq[3];
                    wq[0] = s_mt_ct.anc[0]; wq[1] = s_mt_ct.anc[1]; wq[2] = s_mt_ct.anc[2] + 0.04f;
                    if (mt_project(wq, &tx, &ty))
                        dtp = hypotf(tx - 0.5f, ty - 0.5f);
                    wq[0] = s_mt_cc.anc[0]; wq[1] = s_mt_cc.anc[1]; wq[2] = s_mt_cc.anc[2] + 0.04f;
                    if (mt_project(wq, &cx, &cy))
                        dco = hypotf(cx - 0.5f, cy - 0.5f);
                    pick = s_mt_pick == 2 ? (dco < dtp + 0.06f ? 2 : 1) : (dtp < dco + 0.06f ? 1 : 2);
                } else {
                    pick = topok ? 1 : cornok ? 2 : 0;
                }
                s_mt_pick = pick;
                s_mt_cand = pick != 0;
                if (pick) {
                    const MtCand *c = pick == 1 ? &s_mt_ct : &s_mt_cc;
                    s_mt_cand_kind = pick;
                    s_mt_cand_t = ms;
                    s_mt_cand_a = c->a;
                    s_mt_cand_d = c->d;
                    s_mt_cand_lean = c->lean;
                    s_mt_anchor[0] = c->anc[0]; s_mt_anchor[1] = c->anc[1]; s_mt_anchor[2] = c->anc[2];
                }
            }
            if (s_mt_cand && press) {                       /* the key: mount the gun on that cover */
                float yawf = ed_f(pc + 0x110) + 1.5707963f;
                s_mt_mounted = 1;
                s_mt_phase = 1;
                s_mt_kind = s_mt_cand_kind;
                s_mt_exit_req = 0;
                s_mt_leave = 0.0f;
                s_mt_pc0 = pc;
                s_mt_w0 = w;
                s_mt_stance0 = stance;
                s_mt_p0[0] = x; s_mt_p0[1] = y; s_mt_p0[2] = z;
                s_mt_yaw0 = ed_f(pc + 0x110);
                s_mt_pit0 = ed_f(pc + 0x108);
                s_mt_walk_d = s_mt_cand_d < 0.0f ? 0.0f : s_mt_cand_d > 1.2f ? 1.2f : s_mt_cand_d;
                s_mt_walk_prog = 0.0f;
                s_mt_wd[0] = cosf(yawf + s_mt_cand_a);
                s_mt_wd[1] = sinf(yawf + s_mt_cand_a);
                s_mt_lean_side = s_mt_cand_lean;
                /* behind a top he always crouches (the body stays hidden); cover higher than the crouched eye lifts the CAMERA (and the shots) up to the top's
                 * edge afterwards (s_mt_raise_tgt, set when rooted), he never stands up */
                s_mt_want_crouch = s_mt_kind == 1 && stance == 2;
                s_mt_want_stand = 0;
                s_mt_raise_tgt = 0.0f;
                s_mt_crouched = 0;
                s_mt_init = 0;
                s_mt_walk_why = "none";
                s_mt_cand = 0;
                tgt = 1.0f;
                recomp_screenfx_firemode(4, 1400);          /* the badge: MOUNTED */
                fprintf(stderr, "[MOUNT] pressed: kind %s, walk %.2f m (a %.0f deg), want crouch %d stand %d (top %.2f, eye stand %.2f crouch %.2f), lean %d, stance %d, aim bit %u, edge rays near %d open %d dist %.2f\n",
                        s_mt_kind == 2 ? "corner" : "top", (double)s_mt_walk_d, (double)(s_mt_cand_a * 57.29578f), s_mt_want_crouch, s_mt_want_stand,
                        (double)(s_mt_anchor[2] - z), (double)s_mt_eye_stand, (double)s_mt_eye_crouch, s_mt_lean_side, stance,
                        ed_ptr(s_player) ? (unsigned)((MEM32(s_player + 0x1C0) >> 18) & 1u) : 9u, s_al_e_near, s_al_e_open, (double)s_al_e_nr);
            }
        }
    }
    {   /* the floating label: on the ledge, only while one is there and the gun is not mounted yet (about 30 times a second: every call wakes the overlay) */
        float sx, sy, wp[3];
        int show = 0;
        if (ok && s_mt_cand && !s_mt_mounted && !game_scope_up()) {
            wp[0] = s_mt_anchor[0]; wp[1] = s_mt_anchor[1]; wp[2] = s_mt_anchor[2] + 0.04f;
            show = mt_project(wp, &sx, &sy);
        }
        if (show) {
            if (ms - pr_t >= 33ull) {
                char key[24];
                pr_t = ms;
                if (!mkb_prompt_label(MT_ACT, key, sizeof key) || !key[0])
                    snprintf(key, sizeof key, "T");
                recomp_screenfx_prompt_at("MOUNT", key, "", 160, sx, sy);
                s_mt_prompt_up = 1;
            }
        } else if (s_mt_prompt_up) {
            s_mt_prompt_up = 0;
            recomp_screenfx_prompt_at_clear();
        }
    }
    {   /* the forced lean round a corner: towards the open side while he is mounted there (cam_bob_view adds it to the auto lean's angle) */
        float lt = s_mt_mounted ? (float)s_mt_lean_side * MT_LEAN_MAX : 0.0f;
        s_mt_lean_cur += (lt - s_mt_lean_cur) * (1.0f - expf((float)(-dt / (fabsf(lt) > fabsf(s_mt_lean_cur) ? 0.14 : 0.20))));
        if (lt == 0.0f && fabsf(s_mt_lean_cur) < 0.002f)
            s_mt_lean_cur = 0.0f;
    }
    {   /* the rise over the cover: eases up once rooted, back down at once when he lets go */
        float rt = s_mt_mounted && s_mt_phase == 3 ? s_mt_raise_tgt : 0.0f;
        s_mt_raise_cur += (rt - s_mt_raise_cur) * (1.0f - expf((float)(-dt / (rt > s_mt_raise_cur ? 0.18 : 0.12))));
        if (rt == 0.0f && s_mt_raise_cur < 0.002f)
            s_mt_raise_cur = 0.0f;
    }
    s_mt_amt += (tgt - s_mt_amt) * (1.0f - expf((float)(-dt / (tgt > s_mt_amt ? 0.12 : 0.20))));
    if (fabsf(s_mt_amt - tgt) < 0.002f)
        s_mt_amt = tgt;
}

/* From the move update (sprint_apply_core, the stick values are at esp+4 forward and esp+8 sideways): while mounted the body does not walk.
 * The stick held against it for 0.3 s means "I want to leave": the mount lets go (next frame) and the walk goes through. */
void game_mount_root(void)
{
    static LARGE_INTEGER freq, last;
    static float ppx, ppy, prev1, prev2, prev_prog, kv, w_t, w_sx, w_sy, settle, axis_sign = 1.0f;
    static int w_init, w_calls, w_stall, w_neg, settled_started, nlog;
    LARGE_INTEGER now;
    uint32_t sol = ecx, pc = game_pc_get();
    float dt, px = MEMF(sol + 0x90), py = MEMF(sol + 0x94);
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0.0f;
    last = now;
    if (dt > 0.1f || dt < 0.0f)
        dt = 0.0f;
    if (!s_mt_mounted) {
        s_mt_leave = 0.0f;
        w_init = 0;
        settled_started = 0;
        if (s_mt_stand_req) {                               /* let go after crouching for the cover: stand up again */
            int ok = 0;
            s_mt_stand_req = 0;
            if (MEM32(sol + 0x3F8) == 1u)
                sprint_set_stance(sol, 2u, &ok);
            fprintf(stderr, "[MOUNT] stand up after the mount: stance now %u (call returned %d)\n", (unsigned)MEM32(sol + 0x3F8), ok);
        }
        return;
    }
    if (s_mt_phase == 1 && ed_ptr(pc)) {
        /* WALK IN: the game's own move update does the walking (its collision stops him flush against the cover, no position is written). The two sticks
         * are the game's axes: arg1 x the row at +0x70 (forward), arg2 x the row at +0x60 (sideways). The world direction to go was fixed at the press. */
        float yawf = ed_f(pc + 0x110) + 1.5707963f, F[2] = { cosf(yawf), sinf(yawf) }, R[2] = { sinf(yawf), -cosf(yawf) }, A1[2], A2[2];
        float l1 = hypotf(MEMF(sol + 0x70), MEMF(sol + 0x74)), l2 = hypotf(MEMF(sol + 0x60), MEMF(sol + 0x64)), prog, rem, s1, s2, m;
        const char *why = NULL;
        if (l1 > 0.5f && l1 < 1.5f) { A1[0] = MEMF(sol + 0x70) / l1; A1[1] = MEMF(sol + 0x74) / l1; } else { A1[0] = F[0]; A1[1] = F[1]; }
        if (l2 > 0.5f && l2 < 1.5f) { A2[0] = MEMF(sol + 0x60) / l2; A2[1] = MEMF(sol + 0x64) / l2; } else { A2[0] = R[0]; A2[1] = R[1]; }
        if (!w_init) {
            w_init = 1; w_calls = 0; w_stall = 0; w_neg = 0; w_t = 0.0f; prev1 = prev2 = 0.0f; prev_prog = 0.0f; kv = 0.0f; axis_sign = 1.0f;
            w_sx = px; w_sy = py;
            if (s_mt_want_stand && MEM32(sol + 0x3F8) == 1u) {
                int ok = 0;
                sprint_set_stance(sol, 2u, &ok);
                fprintf(stderr, "[MOUNT] stand asked (cover above the crouched eye): stance now %u (call returned %d)\n", (unsigned)MEM32(sol + 0x3F8), ok);
            }
            if (nlog < 12u) {
                nlog++;
                fprintf(stderr, "[MOUNT] walk start: rows fwd(+70) %.2f %.2f |%.2f| side(+60) %.2f %.2f |%.2f|, yaw axes F %.2f %.2f R %.2f %.2f, goal %.2f m dir %.2f %.2f, stance %u\n",
                        (double)MEMF(sol + 0x70), (double)MEMF(sol + 0x74), (double)l1, (double)MEMF(sol + 0x60), (double)MEMF(sol + 0x64), (double)l2,
                        (double)F[0], (double)F[1], (double)R[0], (double)R[1], (double)s_mt_walk_d, (double)s_mt_wd[0], (double)s_mt_wd[1],
                        (unsigned)MEM32(sol + 0x3F8));
            }
        } else {
            float dx = px - ppx, dy = py - ppy, dm = sqrtf(dx * dx + dy * dy), pm = hypotf(prev1, prev2);
            if (dt > 0.0005f && pm > 0.2f && dm > 0.001f) {
                float e0 = prev1 * A1[0] + prev2 * A2[0], e1 = prev1 * A1[1] + prev2 * A2[1], al = dx * e0 + dy * e1, v = dm / (pm * dt);
                kv = kv > 0.0f ? kv + (v - kv) * 0.4f : v;
                if (dm > 0.003f && al * axis_sign < -0.5f * dm * pm) {      /* moving AGAINST the sticks' axes three times: the axes' sign is the other one */
                    if (++w_neg >= 3) {
                        axis_sign = -axis_sign;
                        w_neg = 0;
                        fprintf(stderr, "[MOUNT] walk: the move axes run the other way, sign flipped\n");
                    }
                } else if (al * axis_sign > 0.0f) {
                    w_neg = 0;
                }
            }
        }
        prog = (px - w_sx) * s_mt_wd[0] + (py - w_sy) * s_mt_wd[1];
        s_mt_walk_prog = prog;
        rem = s_mt_walk_d - prog;
        w_t += dt;
        if (w_calls >= 3 && hypotf(prev1, prev2) > 0.25f && prog - prev_prog < 0.0015f)
            w_stall++;
        else if (prog - prev_prog >= 0.0015f)
            w_stall = 0;
        if (rem < 0.03f)
            why = "reached";
        else if (w_stall >= 4)
            why = "flush (stopped by the cover)";
        else if (w_t > 1.4f)
            why = "timeout";
        if (why) {
            s_mt_walk_why = why;
            MEMF(esp + 4) = 0.0f;
            MEMF(esp + 8) = 0.0f;
            s_mt_phase = 2;
            settled_started = 0;
            settle = 0.0f;
            w_init = 0;
            return;
        }
        s1 = (s_mt_wd[0] * A1[0] + s_mt_wd[1] * A1[1]) * axis_sign;
        s2 = (s_mt_wd[0] * A2[0] + s_mt_wd[1] * A2[1]) * axis_sign;
        m = (kv > 0.0f && dt > 0.0005f) ? 0.5f * rem / (kv * dt) : 1.0f;        /* brakes when the rest is only a call or two away */
        m = m < 0.35f ? 0.35f : m > 1.0f ? 1.0f : m;
        s1 *= m; s2 *= m;
        MEMF(esp + 4) = s1;
        MEMF(esp + 8) = s2;
        prev1 = s1; prev2 = s2; prev_prog = prog; ppx = px; ppy = py;
        w_calls++;
        return;
    }
    if (s_mt_phase == 1)
        s_mt_phase = 2;
    if (s_mt_phase == 2) {                                  /* CROUCH behind low cover, then root */
        MEMF(esp + 4) = 0.0f;
        MEMF(esp + 8) = 0.0f;
        if (!settled_started) {
            settled_started = 1;
            settle = 0.0f;
            if (s_mt_want_crouch && MEM32(sol + 0x3F8) == 2u) {
                int ok = 0;
                sprint_set_stance(sol, 1u, &ok);
                s_mt_crouched = MEM32(sol + 0x3F8) == 1u;
                fprintf(stderr, "[MOUNT] crouch asked: stance now %u (call returned %d)\n", (unsigned)MEM32(sol + 0x3F8), ok);
            }
        }
        settle += dt;
        if (settle >= (s_mt_crouched ? 0.30f : 0.05f)) {
            s_mt_phase = 3;
            s_mt_init = 1;
            settled_started = 0;
        }
        return;
    }
    if (fabsf(MEMF(esp + 4)) > 0.35f || fabsf(MEMF(esp + 8)) > 0.35f) {
        s_mt_leave += dt;
        if (s_mt_leave > 0.30f)
            s_mt_exit_req = 1;
    } else {
        s_mt_leave = 0.0f;
    }
    if (s_mt_exit_req)
        return;
    MEMF(esp + 4) = 0.0f;
    MEMF(esp + 8) = 0.0f;
}

/* ---- high recoil ---- */
void game_hirecoil_take(float mdyaw, float mdpitch, float *dyaw, float *dpitch)
{
    static const float lvl_amp[4] = { 0.0f, 0.0042f, 0.0072f, 0.0125f };    /* radians of kick per bullet at weapon factor 1 (0.24 / 0.41 / 0.72 degrees) */
    static LARGE_INTEGER freq, last;
    static unsigned seen;
    static int init, lvl_seen = -1;
    static uint32_t last_pc;
    static float pend_c, pend_b, held_c, held_b, pendy_c, pendy_b, heldy_c, heldy_b;
    LARGE_INTEGER now;
    double dt;
    float out_p = 0.0f, out_y = 0.0f, k, a, r, d;
    unsigned shots = s_player_shots;
    uint32_t pc = game_pc_get();

    *dyaw = 0.0f;
    *dpitch = 0.0f;
    hr_cfg();
    if (s_hr_lvl != lvl_seen) {                             /* the setting changed (menu, ini at start): Super Accuracy excluded, the game's own kick rescaled */
        lvl_seen = s_hr_lvl;
        if (s_hr_lvl > 0 && game_super_accuracy_get()) {
            game_super_accuracy_set(0);
            fprintf(stderr, "[RECOIL] Super Accuracy switched off: it zeroes the kick this setting scales\n");
        }
        game_wd_refresh();
    }
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart : 0.0;
    last = now;
    if (dt > 0.1)
        dt = 0.1;
    if (!init) {
        init = 1;
        seen = shots;
    }
    if (pc != last_pc) {                                    /* a new level / respawn: nothing carried over */
        last_pc = pc;
        pend_c = pend_b = held_c = held_b = pendy_c = pendy_b = heldy_c = heldy_b = 0.0f;
        seen = shots;
    }
    if (shots != seen) {
        int n = (int)(shots - seen);
        seen = shots;
        if (s_hr_lvl > 0 && n > 0 && !game_deadeye_volley() && !game_killcam_active() && !game_split_mode()) {
            float wm = game_held_weapon_recoil_mul(), fv, sg;
            if (wm > 0.0f) {
                if (wm >= 1.9f)
                    n = 1;                                  /* shotgun: the pellets are one shot */
                else if (n > 3)
                    n = 3;
                fv = game_view_fov_deg() / 70.0f;
                fv = fv < 0.45f ? 0.45f : fv > 1.0f ? 1.0f : fv;
                a = lvl_amp[s_hr_lvl] * wm * (float)n * fv;
                pend_c += a * 0.65f;
                pend_b += a * 0.35f;
                sg = ((rand() & 1) ? 1.0f : -1.0f) * a * 0.30f * (0.5f + 0.5f * (float)(rand() & 255) / 255.0f);
                pendy_c += sg * 0.65f;
                pendy_b += sg * 0.35f;
                if (pend_c + held_c > 0.35f)                /* at most about 20 degrees of climb */
                    pend_c = held_c < 0.35f ? 0.35f - held_c : 0.0f;
                {
                    static int logged;
                    if (logged < 8) {
                        logged++;
                        fprintf(stderr, "[RECOIL] shot x%d: kick %.2f deg up (level %d, weapon x%.2f, fov %.1f)\n", n,
                                (double)(a * 57.2958f), s_hr_lvl, (double)wm, (double)game_view_fov_deg());
                    }
                }
            }
        }
    }
    if (pend_c == 0.0f && pend_b == 0.0f && held_c == 0.0f && held_b == 0.0f && pendy_c == 0.0f && pendy_b == 0.0f && heldy_c == 0.0f && heldy_b == 0.0f)
        return;
    /* what the player pulls back with the mouse is taken off the climb (so the return never over-corrects) */
    if (held_c > 0.0f && mdpitch < 0.0f) {
        d = -mdpitch;
        held_c -= d < held_c ? d : held_c;
    }
    if (heldy_c > 0.0f && mdyaw < 0.0f) {
        d = -mdyaw;
        heldy_c -= d < heldy_c ? d : heldy_c;
    } else if (heldy_c < 0.0f && mdyaw > 0.0f) {
        d = mdyaw;
        heldy_c += d < -heldy_c ? d : -heldy_c;
    }
    k = 1.0f - expf((float)(-dt / 0.04));                   /* the view chases the kick fast ... */
    a = pend_c * k;  pend_c -= a;  held_c += a;  out_p += a;
    a = pend_b * k;  pend_b -= a;  held_b += a;  out_p += a;
    a = pendy_c * k; pendy_c -= a; heldy_c += a; out_y += a;
    a = pendy_b * k; pendy_b -= a; heldy_b += a; out_y += a;
    r = held_c * (1.0f - expf((float)(-dt / 0.90)));        /* ... and gives some of it back */
    held_c -= r;  out_p -= r;
    r = held_b * (1.0f - expf((float)(-dt / 0.10)));
    held_b -= r;  out_p -= r;
    r = heldy_c * (1.0f - expf((float)(-dt / 0.60)));
    heldy_c -= r; out_y -= r;
    r = heldy_b * (1.0f - expf((float)(-dt / 0.10)));
    heldy_b -= r; out_y -= r;
    if (fabsf(pend_c) < 1e-6f && fabsf(held_c) < 1e-6f) { pend_c = 0.0f; held_c = 0.0f; }
    if (fabsf(pend_b) < 1e-6f && fabsf(held_b) < 1e-6f) { pend_b = 0.0f; held_b = 0.0f; }
    if (fabsf(pendy_c) < 1e-6f && fabsf(heldy_c) < 1e-6f) { pendy_c = 0.0f; heldy_c = 0.0f; }
    if (fabsf(pendy_b) < 1e-6f && fabsf(heldy_b) < 1e-6f) { pendy_b = 0.0f; heldy_b = 0.0f; }
    *dpitch = out_p;
    *dyaw = out_y;
}
