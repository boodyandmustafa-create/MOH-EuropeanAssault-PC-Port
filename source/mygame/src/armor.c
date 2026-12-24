/*
 * armor.c -- ARMOR (2026-11-27). Included at the end of game_patches.c (it uses the same helpers as ai_tuning.c / blood_stain.c).
 *
 * What it is: a steel SHIELD on the floor with the shared pickup pulse or a rotating marker.
 * Walking into it fills the ARMOR; the armor is shown as a grey layer over the game's green health ring
 * (nv2a_gpu_hud_ring) and it is used up before any health is lost.
 *
 * Armor is a number of points; the most it can hold is the player's full health (player_health_cap), one pickup gives half of that.
 *
 * Absorbing damage: every change of the player's health goes through sub_00116770 (SetHealth, this = the player object, the new health
 * as the stack argument; AddHealth sub_001144C0 calls it through the vtable, slot +0x50). The hook line in recomp_0032.c (marker ARMOR) calls
 * game_armor_filter(self, esp) at its entry: when the new health is lower than the old one the armor takes the difference first (up to what
 * it holds) and the argument is raised, so the health the game writes - and the death check that reads it - never sees that damage.
 * A polling refund would be a frame too late for a hit that kills.
 *
 * Where pickups come from: a chance when an enemy soldier dies (game_meter_add in ai_tuning.c calls game_armor_enemy_died at the lethal hit;
 * soldier + 0xD8 == 3 is the enemy team, position +0x60 / +0x64 / +0x68). Setting "Armor": Off / Few / Normal / Many = 0 / 25 / 40 / 60 %, and a sure drop after 8 / 5 / 3 kills without one.
 * At most ARP_MAX lie around; one stays ARP_LIFE seconds. Cheats: Give armor fills it at once.
 *
 * Threads: the pickup list is touched by the game thread (spawn, tick, wall test) and the present thread (armor_collect), under one lock.
 * The camera comes from blood_puff.c (blood_puff_cam_get; gun_sway_view feeds it every frame while armor is on).
 * ini: armor=0..3, env RECOMP_ARMOR (default 0 = Off). Log lines start with [ARMOR].
 */

extern void nv2a_gpu_hud_ring(float cx, float cy, float rx, float ry, float fill, float flash);
extern int blood_puff_cam_get(float rot[9], float t[3], float eye[3], float *tanh_, float *tanv);
extern int game_clock_paused(void);                  /* smoke.c: the game clock stands still (pause menu) */
extern int hudhide_ring_hidden(void);                 /* hud_hide.c: the row "HUD: Health ring" is on Hide */
extern float recomp_wide_hud_k(void);

#define ARP_MAX  8
#define ARP_LIFE 30.0f                                /* gameplay seconds */

#include "../../xboxrecomp-0.16.0/src/kernel/pickup_draw.h"
typedef struct { float dz, normal[3]; int ready; } PickupFloor;

/* Probe once on the game thread, outside the item locks. Keep the original
 * elevated anchor for collection and line-of-sight tests. */
static PickupFloor pickup_floor(const float *pos, float lift)
{
    float a[3]={pos[0],pos[1],pos[2]-lift+.32f}, b[3]={pos[0],pos[1],pos[2]-lift-1.6f};
    float hit[3], n[3];
    int ok;
    PickupFloor floor={-lift,{0,0,1},1};
    if (st_ray(a,b,hit,n,&ok) && hit[2]>=b[2] && hit[2]<=a[2]) {
        floor.dz=hit[2]-pos[2];
        if (ok && n[2]>.55f) memcpy(floor.normal,n,sizeof n);
    }
    return floor;
}

static void pickup_transform(ArmorDraw *d, const float *c, const float *rot, float th, float tv,
                             const PickupFloor *floor, float heading)
{
    memcpy(d->centre,c,sizeof d->centre);
    memcpy(d->rot,rot,sizeof d->rot);
    memcpy(d->normal,floor->normal,sizeof d->normal);
    d->heading=heading; d->th=th; d->tv=tv;
}
typedef struct {
    int on;
    PickupFloor floor;
    float p[3];
    float t0;                                         /* same gameplay clock as smoke drops */
    float vis, vis_to;                                /* the wall test: how visible it is now (smoothed) and the last answer 0 / 1 */
    double last_test;
    unsigned serial;
    float seed;
} ArPick;

static int s_ar_mode = -1;                            /* 0 Off, 1 On (the old Few drop rate: 25 %, sure drop after 8 dry kills); -1 = not read yet */
static float s_armor;                                 /* armor points left */
static float s_ar_flash;                              /* 1 -> 0 after a hit or a pickup (the ring shines) */
static uint32_t s_ar_obj;                             /* the player object the armor belongs to */
static ArPick s_arp[ARP_MAX];
static unsigned s_arp_serial;
static SRWLOCK s_arp_lock = SRWLOCK_INIT;
static volatile LONG s_ar_give_req;
static unsigned s_ar_rng = 0x2545F491u;

int game_armor_get(void)
{
    if (s_ar_mode < 0) {
        const char *e = getenv("RECOMP_ARMOR");
        s_ar_mode = e && *e && atoi(e) != 0 ? 1 : 0;   /* Off / On: an old Few / Normal / Many value in the ini or env counts as On */
    }
    return s_ar_mode;
}
void game_armor_set(int m)
{
    game_armor_get();
    s_ar_mode = m != 0 ? 1 : 0;
}
void game_armor_give_request(void) { s_ar_give_req = 1; }
/* Armor wanted (the camera is then fed every frame by gun_sway_view even without Blood style 3D) */
int game_armor_active(void) { return game_armor_get() > 0; }

static float ar_rand(void)
{
    s_ar_rng = s_ar_rng * 1664525u + 1013904223u;
    return (float)(s_ar_rng >> 8) * (1.0f / 16777216.0f);
}

static void ar_clear_pickups(void)
{
    AcquireSRWLockExclusive(&s_arp_lock);
    memset(s_arp, 0, sizeof s_arp);
    ReleaseSRWLockExclusive(&s_arp_lock);
}

/* a new level, a restart, a new player object: no armor and nothing lying around */
void game_armor_reset(const char *why)
{
    if (s_armor > 0.0f)
        fprintf(stderr, "[ARMOR] reset (%s), armor was %.1f\n", why, (double)s_armor);
    s_armor = 0.0f;
    s_ar_flash = 0.0f;
    ar_clear_pickups();
}

/* sub_00116770 entry (marker ARMOR in recomp_0032.c): self = the object (ecx), sp = the guest esp (the new health is at sp + 4) */
void game_armor_filter(uint32_t self, uint32_t sp)
{
    float cur, nh, dmg, ab;
    static int logged;
    if (game_qte_block(self, sp))                      /* MELEE COUNTER (melee_counter.c): the enemy's hit was cancelled */
        return;
    if (self == MEM32(0x3E8D08) && MEMF(sp + 4u) < MEMF(self + 0x3B0) - 0.001f)
        game_hud_wake();                               /* HUD Auto: the player takes damage */
    if (!(s_armor > 0.0f) || game_armor_get() <= 0)
        return;
    if (self != MEM32(0x3E8D08))                       /* the player only */
        return;
    cur = MEMF(self + 0x3B0);
    nh = MEMF(sp + 4u);
    if (!(cur == cur) || !(nh == nh) || !(nh < cur - 0.001f))
        return;
    dmg = cur - nh;
    if (!(dmg < 100000.0f))
        return;
    ab = dmg < s_armor ? dmg : s_armor;
    s_armor -= ab;
    if (s_armor < 0.01f)
        s_armor = 0.0f;
    s_ar_flash = 1.0f;
    MEMF(sp + 4u) = nh + ab;
    if (logged < 30) {
        logged++;
        fprintf(stderr, "[ARMOR] hit %.1f: armor took %.1f (left %.1f), health %.1f -> %.1f\n", (double)dmg, (double)ab, (double)s_armor,
                (double)cur, (double)(nh + ab));
    }
}

static void ar_spawn(const float p[3])
{
    int i, slot = -1;
    float now = s_gt;
    AcquireSRWLockExclusive(&s_arp_lock);
    for (i = 0; i < ARP_MAX; i++) {
        if (!s_arp[i].on) { slot = i; break; }
    }
    if (slot < 0) {                                    /* full: the oldest goes */
        slot = 0;
        for (i = 1; i < ARP_MAX; i++)
            if (s_arp[i].t0 < s_arp[slot].t0)
                slot = i;
    }
    memset(&s_arp[slot], 0, sizeof s_arp[slot]);
    s_arp[slot].on = 1;
    s_arp[slot].p[0] = p[0];
    s_arp[slot].p[1] = p[1];
    s_arp[slot].p[2] = p[2];
    s_arp[slot].t0 = now;
    s_arp[slot].vis = 1.0f;
    s_arp[slot].vis_to = 1.0f;
    s_arp[slot].serial = ++s_arp_serial;
    s_arp[slot].seed = ar_rand() * 6.2831853f;
    s_arp[slot].floor = (PickupFloor){-.85f,{0,0,1},0};
    ReleaseSRWLockExclusive(&s_arp_lock);
}

/* an enemy soldier took a lethal hit (ai_tuning.c game_meter_add): maybe he drops a shield */
void game_armor_enemy_died(uint32_t sol)
{
    static const float k_ch[4] = { 0.0f, 0.25f, 0.40f, 0.60f };
    static const int k_pity[4] = { 0, 8, 5, 3 };        /* this many kills in a row without a drop: the next one drops for sure */
    static int dry;
    uint32_t team = 0;
    float p[3], chance;
    static int logged;
    int mode = game_armor_get();
    if (mode <= 0 || game_freecam_active())
        return;
    if (!dm_rd(sol + 0xD8u, &team) || team != 3u)      /* enemies only */
        return;
    if (!dm_rdf(sol + 0x60u, &p[0]) || !dm_rdf(sol + 0x64u, &p[1]) || !dm_rdf(sol + 0x68u, &p[2]))
        return;
    if (!(fabsf(p[0]) < 100000.0f) || !(fabsf(p[1]) < 100000.0f) || !(fabsf(p[2]) < 100000.0f))
        return;
    chance = k_ch[mode];
    {
        static int seen;
        float roll = ar_rand();
        if (seen < 10) {
            seen++;
            fprintf(stderr, "[ARMOR] enemy %08X died (team %u): roll %.2f vs chance %.2f, %d dry -> %s\n", sol, team, (double)roll, (double)chance,
                    dry, (roll < chance || dry + 1 >= k_pity[mode]) ? "drop" : "no drop");
        }
        if (roll >= chance && ++dry < k_pity[mode])
            return;
        dry = 0;
    }
    p[0] += (ar_rand() - 0.5f) * 0.5f;
    p[1] += (ar_rand() - 0.5f) * 0.5f;
    p[2] += 0.85f;                                     /* line-of-sight anchor */
    ar_spawn(p);
    if (logged < 20) {
        logged++;
        fprintf(stderr, "[ARMOR] enemy %08X died: shield dropped at %.1f %.1f %.1f (chance %.0f%%)\n", sol, (double)p[0], (double)p[1],
                (double)p[2], (double)(chance * 100.0f));
    }
}

/* once per frame from game_pc_note (the player's look-update) */
static void armor_tick(uint32_t pc)
{
    static double last_ms;
    double now = rl_ms();
    float dt, cap, hp, rot[9], t[3], eye[3], th, tv;
    uint32_t sol = MEM32(0x3E8D08);
    int mode = game_armor_get(), i;
    (void)pc;
    dt = last_ms > 0.0 ? (float)((now - last_ms) * 0.001) : 0.0f;
    last_ms = now;
    if (dt < 0.0f || dt > 0.1f)
        dt = 0.1f;
    if (!(sol >= 0x80000000u && sol < 0x84000000u))
        return;
    if (sol != s_ar_obj) {
        s_ar_obj = sol;
        game_armor_reset("new player object");
    }
    {   /* a restart may keep the player object: a jump of the player's position (a respawn) starts a new life */
        float pp[3];
        static float lastp[3];
        static int havep;
        if (eg_player_pos(pp)) {
            if (havep && st_len(pp[0] - lastp[0], pp[1] - lastp[1], pp[2] - lastp[2]) > 15.0f)
                game_armor_reset("respawn");
            lastp[0] = pp[0]; lastp[1] = pp[1]; lastp[2] = pp[2];
            havep = 1;
        }
    }
    hp = MEMF(sol + 0x3B0);
    if (!(hp > 0.0f) || !(hp < 100000.0f)) {           /* dead (or not set up yet): the armor goes with him */
        if (s_armor > 0.0f)
            s_armor = 0.0f;
        return;
    }
    cap = player_health_cap(sol, hp);
    if (mode <= 0) {
        s_armor = 0.0f;
        return;
    }
    if (s_ar_give_req) {                               /* Cheats: Give armor */
        s_ar_give_req = 0;
        s_armor = cap;
        s_ar_flash = 1.0f;
        fprintf(stderr, "[ARMOR] cheat: armor filled to %.1f\n", (double)cap);
    }
    if (s_armor > cap)
        s_armor = cap;
    /* pickups: expire, and take one when the player walks into it */
    if (blood_puff_cam_get(rot, t, eye, &th, &tv) && !game_freecam_active() && !recomp_menu_up()) {
        AcquireSRWLockExclusive(&s_arp_lock);
        for (i = 0; i < ARP_MAX; i++) {
            ArPick *f = &s_arp[i];
            float dx, dy, dz;
            if (!f->on)
                continue;
            if (s_gt - f->t0 >= ARP_LIFE) {
                f->on = 0;
                continue;
            }
            dx = f->p[0] - eye[0];
            dy = f->p[1] - eye[1];
            dz = f->p[2] - eye[2];
            if (dx * dx + dy * dy < 1.35f * 1.35f && fabsf(dz) < 2.4f && f->vis_to > 0.5f && s_armor < cap * 0.999f) {
                s_armor += cap * 0.5f;
                if (s_armor > cap)
                    s_armor = cap;
                s_ar_flash = 1.0f;
                f->on = 0;
                pickup_sound(0);
                fprintf(stderr, "[ARMOR] picked up a shield: armor %.1f of %.1f\n", (double)s_armor, (double)cap);
            }
        }
        ReleaseSRWLockExclusive(&s_arp_lock);
    }
    if (s_ar_flash > 0.0f) {
        s_ar_flash -= dt * 2.4f;
        if (s_ar_flash < 0.0f)
            s_ar_flash = 0.0f;
    }
    /* the grey layer over the health ring; the ring measured on a 1920 x 1080 picture: centre (306, 853), the middle of the band 135.2 x
     * 109.7 px (band 124.7..145.7 wide, 102.2..117.1 high). Fractions of the picture, so any resolution and the 4:3 shape keep it;
     * in an ultrawide picture the game pulls the left HUD toward the left edge and squeezes it in x by the same factor as the bar. */
    if (s_armor > 0.0f && !recomp_menu_up() && MEM8(0x3785A5) != 0 && !hudhide_ring_hidden() && !game_freecam_active() && !game_split_mode()) {
        float hk = recomp_wide_hud_k();
        float k = hk > 0.0f ? hk : 1.0f;
        float ax = 0.15938f, ay = 0.7898f, arx = 0.07042f, ary = 0.10157f;
        if (hudlay_apply(0, &ax, &ay, &arx, NULL)) {            /* Customize HUD: the layer rides on the compass' ring */
            ary *= arx / 0.07042f;
            nv2a_gpu_hud_ring(ax * k, ay, arx * k, ary, s_armor / cap, s_ar_flash);
        }
    }
}

/* the wall test, game thread, once per frame (main view; called next to game_puff_occlusion): the pickup that waited longest gets the
 * game's world ray from the eye to a little before it. A hit = something solid is in front, so it is hidden (and cannot be taken). */
void game_armor_occlusion(void)
{
    PickupFloor floor;
    float rot[9], t[3], eye[3], th, tv, pos[3], d[3], end[3], hp[3], hn[3], l;
    int i, best = -1, nok, hit;
    unsigned serial = 0;
    double now = rl_ms();
    if (game_armor_get() <= 0 || !blood_puff_cam_get(rot, t, eye, &th, &tv))
        return;
    AcquireSRWLockExclusive(&s_arp_lock);
    for (i = 0; i < ARP_MAX; i++) {
        if (s_arp[i].on && (best < 0 || s_arp[i].last_test < s_arp[best].last_test))
            best = i;
    }
    if (best >= 0) {
        memcpy(pos, s_arp[best].p, sizeof pos);
        floor = s_arp[best].floor;
        s_arp[best].last_test = now;
        serial = s_arp[best].serial;
    }
    ReleaseSRWLockExclusive(&s_arp_lock);
    if (best < 0)
        return;
    if (!floor.ready) floor=pickup_floor(pos,.85f);
    d[0] = pos[0] - eye[0]; d[1] = pos[1] - eye[1]; d[2] = pos[2] - eye[2];
    l = st_len(d[0], d[1], d[2]);
    if (!(l == l) || l < 0.6f || l > 2000.0f)
        hit = 0;
    else {
        end[0] = pos[0] - d[0] / l * 0.25f; end[1] = pos[1] - d[1] / l * 0.25f; end[2] = pos[2] - d[2] / l * 0.25f;
        hit = st_ray(eye, end, hp, hn, &nok);
    }
    AcquireSRWLockExclusive(&s_arp_lock);
    if (s_arp[best].on && s_arp[best].serial == serial) {
        s_arp[best].floor=floor;
        s_arp[best].vis_to = hit ? 0.0f : 1.0f;
    }
    ReleaseSRWLockExclusive(&s_arp_lock);
}

/* the present thread: the pickups alive now, projected, far first. aspect = the picture's width / height */
int armor_collect(ArmorDraw *out, int max, float aspect)
{
    float rot[9], t[3], eye[3], th, tv;
    float depth[ARP_MAX];
    int n = 0, i, j;
    double now;
    static double last;
    float vk;
    (void)aspect;
    if (game_armor_get() <= 0 || !blood_puff_cam_get(rot, t, eye, &th, &tv))
        return 0;
    now = rl_ms();
    if (game_clock_paused() || recomp_menu_up())
        return 0;
    {
        double dt = now - last;
        last = now;
        vk = 1.0f - expf(-(float)(dt < 0.0 ? 0.0 : dt > 100.0 ? 100.0 : dt) * 0.001f * 14.0f);
    }
    AcquireSRWLockExclusive(&s_arp_lock);
    for (i = 0; i < ARP_MAX && n < max; i++) {
        ArPick *f = &s_arp[i];
        float age, p[3], c[3], dx, dy, dz, dist, fade, a;
        int ax;
        if (!f->on)
            continue;
        age = s_gt - f->t0;
        if (age >= ARP_LIFE)
            continue;
        f->vis += (f->vis_to - f->vis) * vk;
        if (f->vis < 0.02f)
            continue;                                  /* behind a wall */
        p[0] = f->p[0];
        p[1] = f->p[1];
        p[2] = f->p[2] + f->floor.dz;
        for (ax = 0; ax < 3; ax++)
            c[ax] = p[0] * rot[ax] + p[1] * rot[3 + ax] + p[2] * rot[6 + ax] + t[ax];
        if (c[2] < 0.2f)
            continue;                                  /* behind or inside the camera */
        dx = p[0] - eye[0]; dy = p[1] - eye[1]; dz = p[2] - eye[2];
        dist = sqrtf(dx * dx + dy * dy + dz * dz);
        fade = dist < 38.0f ? 1.0f : (dist > 60.0f ? 0.0f : (60.0f - dist) / 22.0f);
        if (fade <= 0.0f)
            continue;
        {
            float sx = 0.5f + 0.5f * c[0] / (c[2] * th);
            float sy = 0.5f - 0.5f * c[1] / (c[2] * tv);
            if (sx < -0.3f || sx > 1.3f || sy < -0.3f || sy > 1.3f)
                continue;
            a = fade * f->vis * (age < 0.3f ? age / 0.3f : 1.0f) * fminf(1.0f, ARP_LIFE - age);
            if (c[2] < 0.7f)
                a *= (c[2] - 0.2f) / 0.5f;             /* right in front of the eye: thin out */
            out[n].x = sx;
            out[n].y = sy;
            out[n].r = 0.5f * 0.45f / (c[2] * tv);       /* a box 0.45 m to each side, as a fraction of the picture's height */
            out[n].alpha = a > 1.0f ? 1.0f : a;
            out[n].spin = cosf(age * 1.7f + f->seed);
            out[n].phase = age + f->seed;
            out[n].mode = 0.0f;
            pickup_transform(&out[n],c,rot,th,tv,&f->floor,f->seed);
            out[n].ax=out[n].ay=out[n].az=0;
            out[n].dep = c[2];
            depth[n] = c[2];
            n++;
        }
    }
    ReleaseSRWLockExclusive(&s_arp_lock);
    for (i = 1; i < n; i++) {                          /* far first (a few entries: insertion sort) */
        ArmorDraw k = out[i];
        float kd = depth[i];
        for (j = i - 1; j >= 0 && depth[j] < kd; j--) {
            out[j + 1] = out[j];
            depth[j + 1] = depth[j];
        }
        out[j + 1] = k;
        depth[j + 1] = kd;
    }
    return n;
}
