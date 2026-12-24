/*
 * airstrike.c -- Holt calls in an air strike (compiled as part of game_patches.c, after holt_voice.c).
 *
 * Aim at a place, press the air strike key (V): Holt radios HQ, HQ answers, a fighter-bomber comes from behind him (planes.c) and a stick
 * of bombs walks along its flight path over the mark. One call, ready again after a minute and a half of play; asked too early HQ says no.
 * A small countdown on the right of the screen shows the wait ("Air strike timer"); HQ says when the call is ready again.
 * A level load or a restart gives a fresh call. Under a roof (a room, a bunker, a tunnel) there is no call at all, only a line on screen.
 * The bombs are the game's own grenades (its explosion, sound, damage and AI reaction), dropped from height with their fuse set to the
 * fall time; the blast of each is widened in game_blast_enter (air_strike_blast).
 * TANKS (2026-12-23): a vehicle keeps its damage so far (+0x5BC), the damage that destroys it (tank +0x7A8, wheeled +0x670) and the smallest
 * hit it feels at all (+0x7B0 / +0x678): a grenade is under that, so the bombs did nothing to a tank. One of our blasts that reaches an enemy
 * vehicle now carries enough to destroy it (game_vehicle_hit, at the top of the game's own vehicle TakeDamage sub_001038D0; the game's rule
 * that a side does not hurt its own vehicles still stands). A tank he aims at, or that stands near the mark, becomes the target and the
 * bombs follow it while the plane comes in.
 * Setting "Air strike" (ini air_strike, env RECOMP_AIRSTRIKE), default On. Log lines [AIRSTRIKE].
 */
#define AS_COOLDOWN 90.0f
#define AS_BOMBS    6
#define AS_STEP     12.0f                       /* metres between two bombs along the path (the plane does 230 m/s) */
#define AS_FALL     1.2f                        /* seconds a bomb is in the air */
#define AS_VZ       10.0f                       /* its downward speed at release, m/s */
#define AS_VH       8.0f                        /* carried forward along the flight path */
#define AS_DROP     (AS_VZ * AS_FALL + 5.0f * AS_FALL * AS_FALL)

extern volatile int g_recomp_hud_hidden;                  /* F-key / cutscene: no overlays */
extern volatile unsigned g_mkb_airstrike_press;         /* mkb_input.c */
extern int  mkb_prompt_label(int act, char *out, size_t n);
extern void recomp_screenfx_banner(const char *pre, const char *key, const char *post, int ms);
extern void recomp_screenfx_strike(float x, float y, float h, int secs);   /* screen_fx.c: the small countdown */
extern float recomp_wide_hud_k(void);
extern volatile float g_strike_eta;                     /* planes.c: seconds from the plane's start until it is overhead */
void game_planes_strike(const float *target_rel, float yaw);

static int   s_as_on = -1, s_as_timer = -1;
static float s_as_cool, s_as_t, s_as_last_gt = -1.0f;
static int   s_as_phase;                        /* 0 idle, 1 Holt speaks, 2 HQ speaks / plane coming, 3 bombing */
static int   s_as_denied, s_as_next, s_as_ready_told = 1;
static float s_as_until, s_as_target[3], s_as_yaw, s_as_over;
static float s_as_press;                        /* phase 1: when the radio's button goes down */
static int   s_as_step;                         /* phase 1: 0 before the press, 1 pressed, 2 Holt speaking, 3 released */
static struct { float pos[3]; float drop, hit; int gone; } s_as_bomb[AS_BOMBS];
static float s_as_eye[3], s_as_fwd[3];
static int s_as_dir = -1;                       /* the last of the eight headings the plane came from */
volatile int s_air_spawning;                    /* our own spawn: grenade_cd_spawn keeps out of it */
static struct { uint32_t obj; float p0[3], v0[3], t0; int logged; } s_as_live[AS_BOMBS * 2];

/* ---- the vehicles of the level (their constructors add them: sub_00106E60 tanks, sub_000FF680 wheeled) ---- */
#define AS_NVEH 48
static uint32_t s_veh[AS_NVEH];
static int s_as_our_blast;                      /* the blast running right now is one of our bombs */
static uint32_t s_as_tank;                      /* the vehicle this strike goes for */
static float s_as_tp[3], s_as_tv[2], s_as_tt;   /* its place and speed (sampled every 0.4 s) and when */

static int veh_ok(uint32_t v) { return eg_guest_ok(v) && (MEM32(v) == 0x318230u || MEM32(v) == 0x317828u); }
void game_vehicle_new(uint32_t v)
{
    int i, k = -1;
    for (i = 0; i < AS_NVEH; i++) {
        if (s_veh[i] == v) return;
        if (k < 0 && (!s_veh[i] || !veh_ok(s_veh[i]))) k = i;
    }
    if (k >= 0) s_veh[k] = v;
}
static int veh_team(uint32_t v)                 /* 1 = ours, 2 = the enemy; the interface at +0x290, as the game's own TakeDamage asks it */
{
    int ok = 0;
    uint32_t itf = v + 0x290u, vt = MEM32(itf), t;
    if (vt < 0x2FE000u || vt >= 0x340000u)
        return 0;
    t = coop_call(MEM32(vt + 0x7Cu), itf, 0, 0, 0, 0, &ok);
    return ok ? (int)t : 0;
}
static int veh_alive(uint32_t v) { return veh_ok(v) && !MEM8(v + 0x571u); }      /* +0x571: destroyed */

/* The enemy vehicle he means: the one his line of sight passes through (within 4.5 m of its middle), else the nearest within 20 m of the mark. */
static uint32_t veh_pick(const float *eye, const float *dir, const float *mark)
{
    uint32_t best = 0;
    float bd = 1e9f;
    int i, k;
    for (i = 0; i < AS_NVEH; i++) {
        uint32_t v = s_veh[i];
        float p[3], t = 0.0f, d2 = 0.0f, w;
        if (!v || !veh_alive(v) || veh_team(v) == 1)
            continue;
        for (k = 0; k < 3; k++) p[k] = eg_f(v + 0x60u + 4u * (uint32_t)k);
        p[2] += 1.0f;
        for (k = 0; k < 3; k++) t += (p[k] - eye[k]) * dir[k];
        for (k = 0; k < 3; k++) { float e = eye[k] + dir[k] * t - p[k]; d2 += e * e; }
        if (t > 5.0f && t < 250.0f && d2 < 4.5f * 4.5f)
            w = t;
        else if (mark) {
            float dx = p[0] - mark[0], dy = p[1] - mark[1], d = sqrtf(dx * dx + dy * dy);
            if (d > 20.0f || fabsf(p[2] - mark[2]) > 12.0f) continue;
            w = 1000.0f + d;
        } else
            continue;
        if (w < bd) { bd = w; best = v; }
    }
    return best;
}

/* the target vehicle's place, while the plane comes in */
static void veh_track(void)
{
    float p[3];
    int k;
    if (!s_as_tank)
        return;
    if (!veh_alive(s_as_tank)) { s_as_tank = 0; return; }
    for (k = 0; k < 3; k++) p[k] = eg_f(s_as_tank + 0x60u + 4u * (uint32_t)k);
    if (s_as_tt > 0.0f && s_gt - s_as_tt < 0.4f)
        return;
    if (s_as_tt > 0.0f && s_gt - s_as_tt < 2.0f)
        for (k = 0; k < 2; k++) s_as_tv[k] = (p[k] - s_as_tp[k]) / (s_gt - s_as_tt);
    else
        s_as_tv[0] = s_as_tv[1] = 0.0f;
    memcpy(s_as_tp, p, sizeof p);
    s_as_tt = s_gt;
}
/* move the mark onto it, lead seconds ahead of where it is now (never nearer to him than HQ allows) */
static void veh_aim(float lead)
{
    uint32_t pc = game_pc_get();
    float p[3], dx, dy;
    if (!s_as_tank || !veh_alive(s_as_tank) || !eg_guest_ok(pc))
        return;
    p[0] = eg_f(s_as_tank + 0x60u) + s_as_tv[0] * lead;
    p[1] = eg_f(s_as_tank + 0x64u) + s_as_tv[1] * lead;
    p[2] = eg_f(s_as_tank + 0x68u);
    dx = p[0] - s_as_target[0]; dy = p[1] - s_as_target[1];
    if (dx * dx + dy * dy > 60.0f * 60.0f)
        return;
    dx = p[0] - eg_f(pc + 0x90); dy = p[1] - eg_f(pc + 0x94);
    if (dx * dx + dy * dy < 18.0f * 18.0f)
        return;
    memcpy(s_as_target, p, sizeof p);
}

/* sub_001038D0 (vehicle TakeDamage) begins: hit +0x18 kind (3 = an explosion), +0x30 the damage */
void game_vehicle_hit(uint32_t v, uint32_t hit)
{
    static unsigned nl;
    float mx, mn, d, had;
    uint32_t w, tank;
    if (!eg_guest_ok(hit) || !veh_ok(v))
        return;
    tank = MEM32(v) == 0x318230u;
    mx = eg_f(v + (tank ? 0x7A8u : 0x670u));
    mn = eg_f(v + (tank ? 0x7B0u : 0x678u));
    had = d = eg_f(hit + 0x30u);
    if (s_as_our_blast && MEM32(hit + 0x18u) == 3u && mx > 0.0f && mx < 1000000.0f) {
        d = (mx > mn ? mx : mn) + 1.0f;
        memcpy(&w, &d, 4); MEM32(hit + 0x30u) = w;
        MEM32(v + 0x1FCu) = 0;                          /* the pause after its last hit (1 s: every hit in it is ignored) */
    }
    if (MEM32(hit + 0x18u) == 3u && nl++ < 80)
        fprintf(stderr, "[AIRSTRIKE] explosion on %s %08X (team %d): damage %.0f -> %.0f, had %.0f, destroyed over %.0f, feels nothing under %.0f%s\n",
                tank ? "tank" : "vehicle", (unsigned)v, veh_team(v), (double)had, (double)d, (double)eg_f(v + 0x5BCu), (double)mx, (double)mn,
                s_as_our_blast ? " (our bomb)" : "");
}

int  game_airstrike_get(void)
{
    if (s_as_on < 0) { const char *e = getenv("RECOMP_AIRSTRIKE"); s_as_on = !(e && e[0] == '0'); }
    return s_as_on;
}
void game_airstrike_set(int on) { s_as_on = !!on; }
/* the countdown on the right of the screen (setting "Air strike timer", ini air_strike_timer, default On) */
int  game_airstrike_timer_get(void)
{
    if (s_as_timer < 0) { const char *e = getenv("RECOMP_AIRSTRIKE_TIMER"); s_as_timer = !(e && e[0] == '0'); }
    return s_as_timer;
}
void game_airstrike_timer_set(int on) { s_as_timer = !!on; }

/* shown only while the next call is not ready: nothing on screen once it is. Customize HUD element 16. */
static void as_timer_draw(void)
{
    float hk, x = 599.0f / 640.0f, y = 261.0f / 480.0f, h = 0.024f, al = 1.0f;
    if (s_as_cool <= 0.0f || !game_airstrike_timer_get() || g_recomp_hud_hidden || recomp_menu_up())
        return;
    if (!hudlay_apply(16, &x, &y, &h, &al))
        return;
    hk = recomp_wide_hud_k();
    if (hk > 0.0f)
        x = 1.0f - (1.0f - x) * hk;                     /* ultrawide: the HUD is pulled toward the centre */
    recomp_screenfx_strike(x, y, h, (int)(s_as_cool + 0.99f));
}

/* the camera, once a frame (recomp_manual.c) */
void game_airstrike_view(const float *eye, const float *fwd)
{
    memcpy(s_as_eye, eye, sizeof s_as_eye);
    memcpy(s_as_fwd, fwd, sizeof s_as_fwd);
}

void game_airstrike_eye(float *out) { memcpy(out, s_as_eye, sizeof s_as_eye); }   /* planes_raid.c */

static void as_banner(const char *pre, const char *key, const char *post, int ms)
{
    if (!g_recomp_hud_hidden)
        recomp_screenfx_banner(pre, key, post, ms);
}

/* the game's blast function is about to run at pos: one of our bombs? then make it a bomb's blast */
extern volatile unsigned g_texcap_until, g_texcap_blast_ms;   /* nv2a_pb_exec.c: the texture capture */
volatile unsigned g_as_boom_until;                            /* read by recomp_manual.c (Explosion size) */
void air_strike_blast(uint32_t self)
{
    float x, y, z;
    int i;
    s_as_our_blast = 0;
    if (s_as_phase != 3 || !eg_guest_ok(self))
        return;
    x = eg_f(self + 0x10); y = eg_f(self + 0x14); z = eg_f(self + 0x18);
    {
        uint32_t pc = game_pc_get();
        fprintf(stderr, "[AIRSTRIKE] blast at %.1f %.1f %.1f, player at %.1f %.1f %.1f, t %.2f\n", (double)x, (double)y, (double)z,
                (double)eg_f(pc + 0x90), (double)eg_f(pc + 0x94), (double)eg_f(pc + 0x98), (double)s_as_t);
    }
    for (i = 0; i < AS_BOMBS; i++) {
        float dx = x - s_as_bomb[i].pos[0], dy = y - s_as_bomb[i].pos[1], dz = z - s_as_bomb[i].pos[2];
        if (dx * dx + dy * dy + dz * dz < 36.0f && fabsf(s_as_t - s_as_bomb[i].hit) < 2.0f) {
            float r = eg_f(self + 0x30), d = eg_f(self + 0x34);
            uint32_t w;
            s_as_our_blast = 1;
            if (!g_texcap_blast_ms) g_texcap_blast_ms = GetTickCount();   /* the first burst: the capture splits before / after here */
            if (r > 0.1f && r < 9.0f) { r = 9.0f; memcpy(&w, &r, 4); MEM32(self + 0x30) = w; }
            if (d > 0.0f && d < 100000.0f) { d *= 4.0f; memcpy(&w, &d, 4); MEM32(self + 0x34) = w; }
            return;
        }
    }
}

/* one grenade, placed, pushed and fused by us. Returns 0 if the level has no definition or the pool is full. */
static uint32_t as_spawn(const float *pos, const float *vel, float fuse_s)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi,
             s_ebp = g_ebp, s_sehebp = g_seh_ebp, s_esp = esp, base, posb, dirb, obj = 0, w, owner, pc = game_pc_get();
    RecompXmm s_x[8];
    double s_fps[8];
    int s_fpt = g_fp_top, k, tr, ok;
    float v[8], power = 0.2f, fuse = 5.0f;

    if (!eg_guest_ok(pc) || MEM32(pc + 0x30) != 0x307690u)
        return 0;
    owner = pc + 0x30;                                  /* the player: his bombs, his kills */
    s_x[0] = g_xmm0; s_x[1] = g_xmm1; s_x[2] = g_xmm2; s_x[3] = g_xmm3; s_x[4] = g_xmm4; s_x[5] = g_xmm5; s_x[6] = g_xmm6; s_x[7] = g_xmm7;
    for (k = 0; k < 8; k++)
        s_fps[k] = g_fp_stack[k];
    base = (esp - 0x200u) & ~0xFu;
    posb = base;
    dirb = base + 0x10u;
    v[0] = pos[0]; v[1] = pos[1]; v[2] = pos[2]; v[3] = 0.0f;
    v[4] = 0.0f; v[5] = 0.0f; v[6] = -1.0f; v[7] = 0.0f;
    for (k = 0; k < 4; k++) { memcpy(&w, &v[k], 4); MEM32(posb + 4u * (uint32_t)k) = w; }
    for (k = 0; k < 4; k++) { memcpy(&w, &v[4 + k], 4); MEM32(dirb + 4u * (uint32_t)k) = w; }
    s_air_spawning = 1;
    for (tr = 0; tr < s_gdef_n && !obj; tr++) {
        if (!eg_def_present(s_gdef[tr].h1))
            continue;
        esp = base - 0x40u;
        PUSH32(esp, 0xFFFFFFFFu);
        PUSH32(esp, owner);
        memcpy(&w, &power, 4); PUSH32(esp, w);
        PUSH32(esp, 9u);
        memcpy(&w, &fuse, 4); PUSH32(esp, w);
        PUSH32(esp, dirb);
        PUSH32(esp, posb);
        PUSH32(esp, 0u);
        PUSH32(esp, s_gdef[tr].h2);
        PUSH32(esp, s_gdef[tr].h1);
        PUSH32(esp, 0x0018A000u);
        g_ecx = 0x3C2F40u;
        s_gdef_self = 1;
        RECOMP_ABI_CALL(0x00182050u, sub_00182050);
        s_gdef_self = 0;
        obj = g_eax;
        g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
        g_ebp = s_ebp; g_seh_ebp = s_sehebp;
    }
    s_air_spawning = 0;
    esp = s_esp;
    g_xmm0 = s_x[0]; g_xmm1 = s_x[1]; g_xmm2 = s_x[2]; g_xmm3 = s_x[3]; g_xmm4 = s_x[4]; g_xmm5 = s_x[5]; g_xmm6 = s_x[6]; g_xmm7 = s_x[7];
    for (k = 0; k < 8; k++)
        g_fp_stack[k] = s_fps[k];
    g_fp_top = s_fpt;
    ok = obj && eg_guest_ok(obj) && MEM32(obj) == 0x323B70u;
    if (ok) {
        float t[3], ticks = fuse_s * 60.0f;
        for (k = 0; k < 3; k++) t[k] = vel[k] / 60.0f;
        for (k = 0; k < 3; k++) { memcpy(&w, &t[k], 4); MEM32(obj + 0x100u + 4u * (uint32_t)k) = w; }
        memcpy(&w, &ticks, 4); MEM32(obj + 0xE8u) = w;
        eg_watch_add(obj);                              /* the explosion light */
    }
    return ok ? obj : 0u;
}

static void as_put(uint32_t a, const float *v)
{
    uint32_t w;
    int k;
    for (k = 0; k < 3; k++) { memcpy(&w, &v[k], 4); MEM32(a + 4u * (uint32_t)k) = w; }
}

/* The spawner builds a player's grenade at his hand (his test: the bombs burst where he stood), so each of ours is held on its own
 * path, position (+0x60) and velocity (+0x100), every frame until it goes off. */
static void as_hold(void)
{
    int i;
    for (i = 0; i < AS_BOMBS * 2; i++) {
        uint32_t obj = s_as_live[i].obj;
        float t, pos[3], tick[3];
        if (!obj)
            continue;
        if (!eg_guest_ok(obj) || MEM32(obj) != 0x323B70u || s_as_t - s_as_live[i].t0 > AS_FALL + 1.0f) { s_as_live[i].obj = 0; continue; }
        t = s_as_t - s_as_live[i].t0;
        if (t > AS_FALL) t = AS_FALL;
        if (s_as_live[i].logged < 3) {
            s_as_live[i].logged++;
            fprintf(stderr, "[AIRSTRIKE] charge %d t %.2f: the game has it at %.1f %.1f %.1f, path %.1f %.1f %.1f\n", i, (double)t,
                    (double)eg_f(obj + 0x60), (double)eg_f(obj + 0x64), (double)eg_f(obj + 0x68),
                    (double)(s_as_live[i].p0[0] + s_as_live[i].v0[0] * t), (double)(s_as_live[i].p0[1] + s_as_live[i].v0[1] * t),
                    (double)(s_as_live[i].p0[2] + s_as_live[i].v0[2] * t - 5.0f * t * t));
        }
        pos[0] = s_as_live[i].p0[0] + s_as_live[i].v0[0] * t;
        pos[1] = s_as_live[i].p0[1] + s_as_live[i].v0[1] * t;
        pos[2] = s_as_live[i].p0[2] + s_as_live[i].v0[2] * t - 5.0f * t * t;
        tick[0] = s_as_live[i].v0[0] / 60.0f;
        tick[1] = s_as_live[i].v0[1] / 60.0f;
        tick[2] = (s_as_live[i].v0[2] - 10.0f * t) / 60.0f;
        as_put(obj + 0x60, pos);
        as_put(obj + 0x100, tick);
    }
}

/* the first surface under the sky at (x, y): a bomb bursts on the roof, not through it */
static float as_surface(float x, float y, float z)
{
    float a[3] = { x, y, z + 40.0f }, b[3] = { x, y, z - 15.0f }, f;
    uint32_t ob = 0;
    f = ed_cast(a, b, 0x4006u, &ob);
    if (f < 0.0f || f >= 0.999f || (ed_ptr(ob) && MEM32(ob) == 0x317008u))
        return z;
    return a[2] + (b[2] - a[2]) * f;
}

/* The line of bombs lies along the plane's path, centred on the mark; if a point of it would come within 16 m of him the whole line slides
 * along the path, away from him. */
static void as_plan_bombs(float t_over)
{
    float fx = cosf(s_as_yaw), fy = sinf(s_as_yaw), off = 0.0f;
    uint32_t pc = game_pc_get();
    int i, k;
    if (eg_guest_ok(pc)) {
        float mx = s_as_target[0] - eg_f(pc + 0x90), my = s_as_target[1] - eg_f(pc + 0x94);
        float step = fx * mx + fy * my >= 0.0f ? 2.0f : -2.0f;
        for (k = 0; k < 24; k++) {
            for (i = 0; i < AS_BOMBS; i++) {
                float along = off - 15.0f + AS_STEP * (float)i, dx = mx + fx * along, dy = my + fy * along;
                if (dx * dx + dy * dy < 16.0f * 16.0f) break;
            }
            if (i == AS_BOMBS) break;
            off += step;
        }
    }
    fprintf(stderr, "[AIRSTRIKE] bomb line shifted %.0f m along the path\n", (double)off);
    for (i = 0; i < AS_BOMBS; i++) {
        float along = off - 15.0f + AS_STEP * (float)i + (eg_rand01() - 0.5f) * 2.0f, side = (eg_rand01() - 0.5f) * 3.0f;
        float x = s_as_target[0] + fx * along - fy * side, y = s_as_target[1] + fy * along + fx * side;
        s_as_bomb[i].pos[0] = x;
        s_as_bomb[i].pos[1] = y;
        s_as_bomb[i].pos[2] = as_surface(x, y, s_as_target[2]) + 0.2f;
        s_as_bomb[i].hit = t_over + 0.30f + (AS_STEP / 230.0f) * (float)i;      /* as the plane (230 m/s) goes over them */
        s_as_bomb[i].drop = s_as_bomb[i].hit - AS_FALL;
        s_as_bomb[i].gone = 0;
    }
}

/* a level was loaded or the mission restarted (game_cg_levelload): the call is ready again and nothing of the old level is in the air.
 * (s_gt only ever runs forward, so the tick cannot see this by itself.) */
static void airstrike_levelreset(void)
{
    radio_stop();                                       /* radio_call.c */
    if (s_as_cool > 0.0f || s_as_phase)
        fprintf(stderr, "[AIRSTRIKE] level load / restart: ready again\n");
    s_as_cool = 0.0f; s_as_phase = 0; s_as_denied = 0; s_as_ready_told = 1;
    memset(s_as_live, 0, sizeof s_as_live);
    s_as_tank = 0; s_as_our_blast = 0;
    s_hv_air = NULL;                                    /* holt_voice.c: a request not yet spoken */
}

/* Is he under a roof: a room, a bunker, a tunnel? Something straight over his head and over most of the places round it (one ray up and
 * four steep ones). Walls alone do not count: a trench or a narrow street is open sky. */
static int as_roofed(uint32_t pc)
{
    float eye[3], to[3], up = 0.0f;
    int i, hits = 0, top = 0;
    eye[0] = eg_f(pc + 0x90); eye[1] = eg_f(pc + 0x94); eye[2] = eg_f(pc + 0x98) + 1.2f;
    for (i = 0; i < 5; i++) {
        float a = (float)(i - 1) * 1.5707963f, f;
        uint32_t ob = 0;
        to[0] = eye[0] + (i ? cosf(a) * 10.3f : 0.0f);  /* 20 degrees off straight up, 30 m long */
        to[1] = eye[1] + (i ? sinf(a) * 10.3f : 0.0f);
        to[2] = eye[2] + (i ? 28.2f : 30.0f);
        f = ed_cast(eye, to, 0x4006u, &ob);
        if (f < 0.0f || f >= 0.999f || (ed_ptr(ob) && MEM32(ob) == 0x317008u))
            continue;
        if (!i) { top = 1; up = f * 30.0f; }
        else hits++;
    }
    fprintf(stderr, "[AIRSTRIKE] roof check: overhead %s (%.1f m), %d of 4 around\n", top ? "covered" : "open", (double)up, hits);
    return top && hits >= 3;
}

static void as_call(void)
{
    float f, to[3], dx, dy, len;
    uint32_t ob = 0, pc = game_pc_get();
    int i;

    if (s_as_phase || !eg_guest_ok(pc) || !ed_ptr(MEM32(0x3DEA20u))) {
        fprintf(stderr, "[AIRSTRIKE] key ignored: %s\n", s_as_phase ? "the last call is still on the radio or in the air" : "no player or world yet");
        return;
    }
    len = sqrtf(s_as_fwd[0] * s_as_fwd[0] + s_as_fwd[1] * s_as_fwd[1] + s_as_fwd[2] * s_as_fwd[2]);
    if (!(len > 0.5f && len < 1.5f)) {
        fprintf(stderr, "[AIRSTRIKE] key ignored: no camera direction\n");
        return;
    }
    if (as_roofed(pc)) {                                /* no radio call indoors: the charge is kept */
        as_banner("NO AIR SUPPORT", "", "GET OUTSIDE", 2500);
        return;
    }
    if (s_as_cool > 0.0f) {                             /* asked too early: HQ says no */
        char t[24];
        int left = (int)(s_as_cool + 0.99f);
        snprintf(t, sizeof t, "READY IN %d:%02d", left / 60, left % 60);
        as_banner("AIR SUPPORT", "", t, 4000);
        s_as_denied = 1;
    } else {
        for (i = 0; i < 3; i++) to[i] = s_as_eye[i] + s_as_fwd[i] / len * 250.0f;
        f = ed_cast(s_as_eye, to, 0x4006u, &ob);
        {
            float dir[3], mark[3];
            int hit = f >= 0.0f && f < 0.999f;
            for (i = 0; i < 3; i++) { dir[i] = s_as_fwd[i] / len; mark[i] = s_as_eye[i] + (to[i] - s_as_eye[i]) * f; }
            s_as_tank = veh_pick(s_as_eye, dir, hit ? mark : NULL);
            s_as_tt = 0.0f; s_as_tv[0] = s_as_tv[1] = 0.0f;
            if (!hit && !s_as_tank) {
                as_banner("NO TARGET", "", "AIM AT THE GROUND", 2500);
                return;
            }
            if (s_as_tank)
                for (i = 0; i < 3; i++) s_as_target[i] = eg_f(s_as_tank + 0x60u + 4u * (uint32_t)i);
            else
                memcpy(s_as_target, mark, sizeof mark);
            if (s_as_tank)
                fprintf(stderr, "[AIRSTRIKE] target: %s %08X at %.1f %.1f %.1f (team %d)\n", MEM32(s_as_tank) == 0x318230u ? "tank" : "vehicle",
                        (unsigned)s_as_tank, (double)s_as_target[0], (double)s_as_target[1], (double)s_as_target[2], veh_team(s_as_tank));
        }
        dx = s_as_target[0] - eg_f(pc + 0x90); dy = s_as_target[1] - eg_f(pc + 0x94);
        if (dx * dx + dy * dy < 22.0f * 22.0f) {       /* the nearest charge then falls 18 m from him, twice its reach */
            as_banner("TOO CLOSE", "", "AIM FARTHER", 2500);
            fprintf(stderr, "[AIRSTRIKE] mark too close (%.0f m): HQ refuses, the call is kept\n", (double)sqrtf(dx * dx + dy * dy));
            s_as_denied = 2;                            /* Holt calls, HQ says why not; no plane, no wait */
        } else {
            {                                           /* one of eight headings over the mark, never the same twice running */
                int d = (int)(eg_rand01() * 8.0f) & 7;
                if (d == s_as_dir) d = (d + 1 + (int)(eg_rand01() * 6.0f)) & 7;
                s_as_dir = d;
                s_as_yaw = 0.78539816f * (float)d;
            }
            s_as_denied = 0;
            s_as_cool = AS_COOLDOWN;
            s_as_ready_told = 0;
            fprintf(stderr, "[AIRSTRIKE] player at %.1f %.1f %.1f\n", (double)eg_f(pc + 0x90), (double)eg_f(pc + 0x94), (double)eg_f(pc + 0x98));
            fprintf(stderr, "[AIRSTRIKE] called: mark %.1f %.1f %.1f, %.0f m away\n", (double)s_as_target[0], (double)s_as_target[1],
                    (double)s_as_target[2], (double)sqrtf(dx * dx + dy * dy));
        }
    }
    s_as_phase = 1;
    s_as_t = 0.0f;
    g_texcap_blast_ms = 0;                              /* the capture tool (nv2a_pb_exec.c texcap): a new strike, a new capture */
    g_texcap_until = GetTickCount() + 20000u;
    /* the radio: the button's squelch (when his hand gets there, or at once without the gesture), Holt's line, the release, then HQ */
    s_as_press = radio_begin(pc) ? RC_PRESS : 0.0f;
    s_as_step = 0;
}

/* phase 1 (on the radio): returns 1 when Holt is done and HQ may answer */
static int as_radio_talk(void)
{
    if (s_as_step == 0) {                               /* the thumb on the button */
        if (s_as_t < s_as_press)
            return 0;
        radio_squelch(0.22f);
        s_as_step = 1;
    }
    if (s_as_step == 1) {                               /* Holt speaks */
        if (s_as_t < s_as_press + 0.2f)
            return 0;
        s_as_until = game_holt_air_request();
        radio_talk(s_as_until);
        s_as_t = 0.0f;
        s_as_step = 2;
        return 0;
    }
    if (s_as_step == 2) {                               /* the button is let go */
        if (s_as_t < s_as_until)
            return 0;
        radio_squelch(0.3f);
        s_as_step = 3;
    }
    return s_as_t >= s_as_until + 0.35f;
}

/* once a game frame, from the player update (next to the enemy grenades: spawning is safe there) */
static void airstrike_tick(void)
{
    static unsigned seen;
    float dt = s_gt - s_as_last_gt;
    int i, left = 0, pressed;

    if (dt < 0.0f || s_as_last_gt < 0.0f)               /* first frame */
        dt = 0.0f;
    s_as_last_gt = s_gt;
    if (dt > 0.25f) dt = 0.0f;
    if (s_as_phase > 0)                                 /* keep the capture window open until 14 s after the strike ends */
        g_texcap_until = GetTickCount() + 14000u;
    if (s_as_phase == 3)                                /* the bursts are 8x for as long as bombs fall (+ the particles' life) */
        g_as_boom_until = GetTickCount() + 8000u;
    {
        static int boom_on;
        int on = (int)(g_as_boom_until - GetTickCount()) > 0;
        if (on != boom_on) {                            /* the window opened or closed: rewrite the explosion definitions once */
            extern void game_vfx_refresh(void);
            boom_on = on;
            game_vfx_refresh();
        }
    }
    pressed = g_mkb_airstrike_press != seen;
    seen = g_mkb_airstrike_press;
    if (!game_airstrike_get() || game_split_mode())
        return;
    if (s_as_cool > 0.0f)
        s_as_cool -= dt;
    if (s_as_cool <= 0.0f && !s_as_ready_told && !s_as_phase) {    /* not over a call that is still on the radio */
        char key[24] = "";
        s_as_ready_told = 1;
        if (!recomp_menu_up())
            game_holt_hq(3);                            /* headquarters says so on the radio */
        if (mkb_prompt_label(AS_ACT_INDEX, key, sizeof key))
            as_banner("AIR SUPPORT READY", key, "", 4000);
        else
            as_banner("AIR SUPPORT READY", "", "", 4000);
    }
    if (pressed && !recomp_menu_up())
        as_call();
    as_timer_draw();
    if (!s_as_phase)
        return;
    s_as_t += dt;
    if (s_as_phase < 3 && !s_as_denied)
        veh_track();
    if (s_as_phase == 1) {
        if (!as_radio_talk())
            return;
        s_as_t = 0.0f;
        s_as_until = game_holt_hq(s_as_denied);
        radio_hq(s_as_until);
        s_as_phase = 2;
        if (s_as_denied)
            return;
        as_banner("AIR SUPPORT", "", "INBOUND", 3500);
        veh_aim(4.0f);                                  /* it may have moved while Holt spoke; the plane needs a few seconds more */
        {
            float rel[3];
            for (i = 0; i < 3; i++) rel[i] = s_as_target[i] - s_as_eye[i];
            g_strike_eta = 0.0f;
            game_planes_strike(rel, s_as_yaw);
        }
        s_as_over = 0.0f;
    } else if (s_as_phase == 2) {
        if (s_as_denied) {
            if (s_as_t >= s_as_until) s_as_phase = 0;
            return;
        }
        if (s_as_over == 0.0f) {                        /* the sky stage says when the plane will be overhead */
            float eta = g_strike_eta;
            if (eta > 0.0f) s_as_over = s_as_t + eta;
            else if (s_as_t > 1.0f) s_as_over = 6.0f;   /* no sky plane here: the bombs come all the same */
            else return;
        }
        if (s_as_t < s_as_over - 1.0f)
            return;
        veh_aim(1.45f);                                 /* the bombs burst 1.3 .. 1.6 s from now */
        as_plan_bombs(s_as_over);
        s_as_phase = 3;
    } else {
        float fx = cosf(s_as_yaw), fy = sinf(s_as_yaw);
        for (i = 0; i < AS_BOMBS; i++) {
            if (s_as_bomb[i].gone) continue;
            left++;
            if (s_as_t < s_as_bomb[i].drop) continue;
            {
                float pos[3], vel[3] = { fx * AS_VH, fy * AS_VH, -AS_VZ };
                int n = 0, j;
                for (j = 0; j < 2; j++) {               /* two charges side by side: a fuller burst than one grenade */
                    float side = j ? 0.9f : -0.9f;
                    pos[0] = s_as_bomb[i].pos[0] - fx * AS_VH * AS_FALL - fy * side;
                    pos[1] = s_as_bomb[i].pos[1] - fy * AS_VH * AS_FALL + fx * side;
                    pos[2] = s_as_bomb[i].pos[2] + AS_DROP;
                    {
                        int k = i * 2 + j;
                        uint32_t obj = as_spawn(pos, vel, AS_FALL);
                        s_as_live[k].obj = obj;
                        s_as_live[k].t0 = s_as_t;
                        s_as_live[k].logged = 0;
                        memcpy(s_as_live[k].p0, pos, sizeof pos);
                        memcpy(s_as_live[k].v0, vel, sizeof vel);
                        if (obj) n++;
                    }
                }
                s_as_bomb[i].gone = 1;
                fprintf(stderr, "[AIRSTRIKE] bomb %d released: %d of 2 charges, at %.1f %.1f %.1f\n", i, n, (double)s_as_bomb[i].pos[0],
                        (double)s_as_bomb[i].pos[1], (double)s_as_bomb[i].pos[2]);
            }
        }
        as_hold();
        if (!left && s_as_t > s_as_bomb[AS_BOMBS - 1].hit + 2.0f)
            s_as_phase = 0;
    }
}
