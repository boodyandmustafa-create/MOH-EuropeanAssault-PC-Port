/* CO-OP CAMPAIGN RESEARCH (2026-12-05). Included by game_patches.c right after melee_counter.c. Off unless RECOMP_COOP=1 (2 = no split-screen manager).
 *
 * What the game does (read from the recompiled player factory sub_000817F0):
 *  - session struct = MEM32(0x3888C0); byte +0x1ED0 = number of players, byte +0x1ED4 bit 4 = multiplayer mode (both written by the
 *    cfg reader sub_0007B870, which only reads the section for level type 3).
 *  - multiplayer: for i < count: mem = sub_00155010(tag 0x3079F4, 0x1580, 0x400); obj = sub_00121760(mem) (MP player class, vtable 0x319950);
 *    sub_000847E0(obj, i) (makes the controller object and binds pad i, calls sub_001141F0); sub_00131400(obj + 0x30) registers it in the
 *    global player array (0x3E8D08 + n * 4, count at 0x3E8D54). After the loop, count > 1 -> sub_00159310 = the split-screen manager (0x35C4
 *    object, global 0x51D660).
 *  - single player: one Player (sub_00081FA0, vtable 0x3077E0, size 0x1530) + its own camera object (0x3A80), so P1 is the SP class.
 * The experiment: when the single-player factory is done, make player 2 the way the multiplayer loop does it (index 1 = game port 1; with
 * RECOMP_SPLIT_PADS=1 that is XInput pad 0) and, unless RECOMP_COOP=2, the split-screen manager. Everything is logged ([COOP] lines).
 * The new player has no spawn point: for the first seconds its position (+0x90, 3 floats) is set beside player 1 (RECOMP_COOP_TP=0 stops that). */

static int s_coop_mode = -1;
static uint32_t s_coop_p2;
static DWORD s_coop_t0;

static int coop_mode(void)
{
    if (s_coop_mode < 0) {
        const char *e = getenv("RECOMP_COOP");
        s_coop_mode = (e && *e >= '1' && *e <= '2') ? *e - '0' : 0;
    }
    return s_coop_mode;
}

/* a guest function by address: this = ecx, up to three stack arguments (a0 is the first argument); returns eax, *ok = 0 when it threw */
static uint32_t coop_call(uint32_t va, uint32_t ecx_, int nargs, uint32_t a0, uint32_t a1, uint32_t a2, int *ok)
{
    uint32_t s_eax = g_eax, s_ecx = g_ecx, s_edx = g_edx, s_ebx = g_ebx, s_esi = g_esi, s_edi = g_edi, s_ebp = g_ebp, s_esp = esp;
    uint32_t r = 0;
    recomp_func_t f = recomp_lookup(va);
    *ok = 0;
    if (!f)
        return 0;
    g_ecx = ecx_;
    if (nargs > 2) PUSH32(esp, a2);
    if (nargs > 1) PUSH32(esp, a1);
    if (nargs > 0) PUSH32(esp, a0);
    PUSH32(esp, 0x000FFF00u);
    __try {
        f();
        r = g_eax;
        *ok = 1;
    } __except (fprintf(stderr, "[COOP] exception %08lX in guest %08X\n", (unsigned long)GetExceptionCode(), (unsigned)va), EXCEPTION_EXECUTE_HANDLER) {
        *ok = 0;
    }
    g_eax = s_eax; g_ecx = s_ecx; g_edx = s_edx; g_ebx = s_ebx; g_esi = s_esi; g_edi = s_edi;
    g_ebp = s_ebp; esp = s_esp;
    return r;
}

static int s_coop_flagged;
static uint32_t s_coop_cam2;        /* player 2's camera object (what the multiplayer loop finds as: node = players[1]; r = vcall [node+0x30] +0x7C; cam = vcall [r] +0xA8) */
static int s_coop_swap;             /* F8: the single-player draw uses player 2's camera instead of player 1's */
static int s_coop_split = -1;       /* split screen on (RECOMP_COOP_SPLIT=1 at start, F8 toggles); -1 = env not read yet */
#define COOP_G_MAX 4096             /* "the player" globals watch (coop_globals_scan) */
static uint32_t s_cg_addr[COOP_G_MAX];
static uint8_t s_cg_kind[COOP_G_MAX];
static uint32_t s_cg_hit[COOP_G_MAX];
static int s_cg_n;
static uint32_t s_cg_p1v[5], s_cg_p2v[5];
static DWORD s_coop_lvl_t;          /* when the level file opened */
static int s_coop_viewdump;         /* the [VIEWS] dump of this level has been written */

static int coop_ptr(uint32_t p)
{
    return p >= 0x10000u && p < 0x90000000u;
}

static void coop_popup_dump(const char *tag, uint32_t cam);
static int coop_vt_ok(uint32_t o);

/* the camera of a player the way the multiplayer draw loop finds it; 0 when any step fails */
static uint32_t coop_find_cam(uint32_t player)
{
    int ok;
    uint32_t itf = player + 0x30u, r, cam;
    if (!coop_ptr(player) || !coop_ptr(MEM32(itf)))
        return 0;
    r = coop_call(MEM32(MEM32(itf) + 0x7Cu), itf, 0, 0, 0, 0, &ok);
    if (!ok || !coop_ptr(r) || !coop_ptr(MEM32(r)))
        return 0;
    cam = coop_call(MEM32(MEM32(r) + 0xA8u), r, 0, 0, 0, 0, &ok);
    return ok && coop_ptr(cam) ? cam : 0;
}

/* the single-player draw block asks which camera to draw (gen/recomp_0014.c loc_00080CEB, marker COOP) */
uint32_t game_coop_cam(uint32_t cam1)
{
    return s_coop_swap && s_coop_cam2 && s_coop_split <= 0 ? s_coop_cam2 : cam1;
}

/* SPLIT SCREEN (RECOMP_COOP_SPLIT=1, F8 toggles): the single-player 3D block of sub_00080B40 (hook at loc_00080D0F, marker COOP) is replaced by
 * the multiplayer loop's per-view sequence, once per player: viewport entry 1 (top half) for player 1, entry 2 (bottom half) for player 2.
 * The camera's +0x39E8 is its viewport index; the projection (sub_0018B780) picks the aspect from it, so player 1's camera gets 1 while the
 * split is on (player 2's setup already gave his camera 2). Skipped from the MP loop: sub_00121BA0 (MP player class only, draws the other
 * players' bodies) and sub_000C3940 (per-player screen effect). Returns 1 when it drew (the caller jumps to loc_00080D9C = HUD block). */
static int s_coop_split_dead;

static int coop_split_on(void)
{
    if (s_coop_split < 0) {
        const char *e = getenv("RECOMP_COOP_SPLIT");
        s_coop_split = e && *e == '1';
    }
    return s_coop_split && !s_coop_split_dead;
}

/* [COOP-FOV] the projection numbers each camera draws with (tan half angles +0xB8/+0xBC, full angles +0xC0/+0xC4, matrix +0x110 m00/m11):
 * the first 3 split frames, then every 10 s. Player 1's top view looked narrower than player 2's; this says which side is off. */
static void coop_fov_view_log(uint32_t cam, uint32_t view)
{
    static unsigned n;
    static DWORD next;
    DWORD now = GetTickCount();
    if (n >= 6u && (int)(now - next) < 0)
        return;
    if (n >= 6u && view == 1u)
        next = now + 10000u;
    n++;
    fprintf(stderr, "[COOP-FOV] draw view %u cam %08X vp %u player %u: tan h %.4f v %.4f (aspect %.3f) full %.2f/%.2f deg, m00 %.4f m11 %.4f\n",
            (unsigned)view, (unsigned)cam, (unsigned)MEM32(cam + 0x39E8u), (unsigned)MEM8(cam + 0x39ECu),
            (double)MEMF(cam + 0xB8u), (double)MEMF(cam + 0xBCu),
            MEMF(cam + 0xBCu) != 0.0f ? (double)(MEMF(cam + 0xB8u) / MEMF(cam + 0xBCu)) : 0.0,
            (double)MEMF(cam + 0xC0u) * 57.29578, (double)MEMF(cam + 0xC4u) * 57.29578,
            (double)MEMF(cam + 0x110u), (double)MEMF(cam + 0x124u));
}

/* recomp_manual.c sub_0018B480_enter while the split is on: who sets which camera's view angle (caller = the function that called
 * sub_0018B780, or sub_0018B480's own caller), logged when a camera/caller pair is new or its angle moved, at most 120 lines */
void game_coop_fov_call(uint32_t cam, uint32_t ret, uint32_t caller, float h, float v)
{
    static struct { uint32_t cam, caller; float h, v; } seen[16];
    static int nseen;
    static unsigned lines;
    int k;
    if (lines >= 120u)
        return;
    for (k = 0; k < nseen && !(seen[k].cam == cam && seen[k].caller == caller); k++) ;
    if (k < nseen && fabsf(seen[k].h - h) < 0.01f && fabsf(seen[k].v - v) < 0.01f)
        return;
    if (k == nseen) {
        if (nseen >= 16)
            return;
        nseen++;
    }
    seen[k].cam = cam; seen[k].caller = caller; seen[k].h = h; seen[k].v = v;
    lines++;
    fprintf(stderr, "[COOP-FOV] set cam %08X vp %u player %u by %08X (ret %08X): h %.4f v %.4f rad, tan %.4f/%.4f aspect %.3f (cam1 %08X cam2 %08X)\n",
            (unsigned)cam, (unsigned)MEM32(cam + 0x39E8u), (unsigned)MEM8(cam + 0x39ECu), (unsigned)caller, (unsigned)ret,
            (double)h, (double)v, tan((double)h), tan((double)v), tan((double)v) != 0.0 ? tan((double)h) / tan((double)v) : 0.0,
            (unsigned)MEM32(0x3E8CF8), (unsigned)s_coop_cam2);
}

#include "coop_stream.h"

/* sub_0010B790: merge before the first eviction decision. Reuse the game's
 * P1 list and its allocation. Never touch the manager's pool or unload queue. */
void game_coop_stream_cells(uint32_t mgr, uint32_t vec)
{
    if (!s_coop_p2 || !coop_split_on() || !coop_ptr(s_coop_cam2) || (MEM8(mgr + 0x17C) & 1)) return;
    uint32_t base = MEM32(vec), end = MEM32(vec+4), limit = MEM32(vec+8);
    uint32_t grid = MEM32(mgr+0xE0), w = MEM32(mgr+0xC8), h = MEM32(mgr+0xCC);
    float size = MEMF(mgr+0xC4), ox = MEMF(mgr+0xD0), oy = MEMF(mgr+0xD4);
    if (!coop_ptr(base) || limit-base != COOP_CELL_CAP*8u || end-base > limit-base ||
        ((end-base)&7u) || !coop_ptr(grid) || !w || !h || !(size > 0.0f)) return;

    uint32_t players[2] = { MEM32(0x3E8D08), s_coop_p2 };
    uint32_t cameras[2] = { MEM32(0x3E8CF8), s_coop_cam2 };
    CoopCell cells[2][COOP_CELL_CAP], merged[COOP_CELL_CAP];
    CoopStreamView views[2];
    int count[2] = { (int)((end-base)/8u), 0 };
    float inv = 1.0f / size;
    for (int p = 0; p < 2; ++p) {
        if (!coop_ptr(players[p]) || !coop_ptr(cameras[p])) return;
        views[p].x = (MEMF(players[p]+0x90)-ox)*inv;
        views[p].y = (MEMF(players[p]+0x94)-oy)*inv;
        views[p].fx = MEMF(cameras[p]+0x40);
        views[p].fy = MEMF(cameras[p]+0x44);
    }

    /* Match sub_0010BAA0's forward offset and sub_0010B440's truncation. */
    extern float game_stream_t(float, float, uint32_t);
    float scale = MEMF(s_coop_cam2+0xC0) * MEMF(0x316360);
    if (MEM8(MEM32(0x3888C0)+0x203D))
        scale = MEMF(s_coop_cam2+0xC0) / (MEMF(0x3DE8E4)*MEMF(0x2FF084)*MEMF(0x2FF504));
    float max_t = size * MEMF(0x2FF504);
    float t = game_stream_t(fminf(max_t, fmaxf(0.0f, size * MEMF(0x300474) * (1.0f-scale))), max_t, mgr);
    float cx = (MEMF(s_coop_p2+0x90) + t*views[1].fx - ox)*inv;
    float cy = (MEMF(s_coop_p2+0x94) + t*views[1].fy - oy)*inv;
    if (!(cx >= -3 && cx <= w+3.0f && cy >= -3 && cy <= h+3.0f)) return;
    for (int ring = 0; ring <= 2; ++ring)
        for (int dy = -ring; dy <= ring; ++dy)
            for (int dx = -ring; dx <= ring; ++dx) {
                if (abs(dx) < ring && abs(dy) < ring) continue;
                int x = (int)cx + dx, y = (int)cy + dy;
                if ((uint32_t)x >= w || (uint32_t)y >= h || !MEM32(grid+4u*(y*w+x))) continue;
                cells[1][count[1]++] = (CoopCell){x,y};
            }
    if (!count[1]) return;
    for (int i = 0; i < count[0]; ++i) {
        cells[0][i].x = (int)MEM32(base+8*i);
        cells[0][i].y = (int)MEM32(base+8*i+4);
    }
    int n = coop_merge_cells(merged, cells, count, views);
    for (int i = 0; i < n; ++i) {
        MEM32(base+8*i) = merged[i].x;
        MEM32(base+8*i+4) = merged[i].y;
    }
    MEM32(vec+4) = base + 8u*n;
    static DWORD last;
    DWORD now = GetTickCount();
    if (now-last >= 1000u) {
        fprintf(stderr, "[COOP-STREAM] P1 %d P2 %d selected %d/25 lower centre %d,%d\n",
                count[0], count[1], n, (int)cx, (int)cy);
        last = now;
    }
}

static int coop_draw_view(uint32_t cam, uint32_t view, uint32_t dt)
{
    uint32_t ctx = MEM32(0x3C3580), scene;
    int ok;
    coop_fov_view_log(cam, view);
    coop_call(0x00012800u, ctx, 1, 0x3C2FD0u + MEM32(cam + 0x39E8u) * 0x70u, 0, 0, &ok);
    if (!ok) return 0;
    coop_call(0x00081C80u, cam, 2, 0x389FD0u, MEM32(0x3C3580), 0, &ok);
    if (!ok) return 0;
    coop_call(0x0018B2E0u, cam, 0, 0, 0, 0, &ok);
    if (!ok) return 0;
    scene = MEM32(0x3C2F14);
    coop_call(0x0018D5B0u, scene, 1, cam, 0, 0, &ok);
    if (!ok) return 0;
    coop_call(0x0018D5E0u, scene, 1, MEM32(0x3C3580), 0, 0, &ok);
    if (!ok) return 0;
    coop_call(MEM32(MEM32(scene) + 4u), scene, 1, 1u, 0, 0, &ok);
    if (!ok) return 0;
    coop_call(0x0018EC40u, 0x378A90u, 1, dt, 0, 0, &ok);
    if (!ok) return 0;
    MEM32(0x3C5FEC) = view;
    coop_call(0x00130FA0u, 0, 2, MEM32(0x3C2F14), 0x378A90u, 0, &ok);
    if (!ok) return 0;
    scene = MEM32(0x3C2F14);
    coop_call(MEM32(MEM32(scene) + 8u), scene, 0, 0, 0, 0, &ok);
    return ok;
}

int game_coop_split(uint32_t cam1, uint32_t dt)
{
    static int logged;
    uint32_t cam2 = s_coop_cam2;
    int ok, good;
    if (!s_coop_p2 || !coop_ptr(cam2) || !coop_ptr(cam1) || cam1 == cam2) {
        if (coop_ptr(cam1) && MEM32(cam1 + 0x39E8u) == 1u && cam1 != cam2)
            MEM32(cam1 + 0x39E8u) = 0;
        return 0;
    }
    if (!coop_split_on()) {
        if (MEM32(cam1 + 0x39E8u) == 1u)
            MEM32(cam1 + 0x39E8u) = 0;      /* full screen again */
        return 0;
    }
    MEM32(cam1 + 0x39E8u) = 1;
    MEM32(cam2 + 0x39E8u) = 2;
    /* Player 1 FIRST: the object activation/draw-distance test (sub_0012FCA0 / sub_00130010, inside sub_00130FA0) runs once per frame,
     * in the first view drawn (round 13 log: activation camera = player 1; round 14 with player 2 first: player 2). Then player 2, and
     * the scene camera ([0x3C2F14]+0xE4, set by sub_0018D5B0) is put back to player 1's, because game logic finds "the player" through
     * it (scene camera -> byte +0x39EC = player index -> sub_001305A0, e.g. sub_000F4570). */
    good = coop_draw_view(cam1, 0, dt) && coop_draw_view(cam2, 1, dt);
    if (good)
        coop_call(0x0018D5B0u, MEM32(0x3C2F14), 1, cam1, 0, 0, &ok);
    MEM32(0x3C5FEC) = 0;
    coop_call(0x0012F2C0u, 0, 0, 0, 0, 0, &ok);
    if (!good || !ok) {
        s_coop_split_dead = 1;
        MEM32(cam1 + 0x39E8u) = 0;
        fprintf(stderr, "[COOP] split draw failed: split screen switched off for this run\n");
    } else if (!logged) {
        logged = 1;
        fprintf(stderr, "[COOP] split draw: player 1 camera %08X top (entry 1), player 2 camera %08X bottom (entry 2)\n", (unsigned)cam1, (unsigned)cam2);
        coop_popup_dump("first split frame (player 1)", cam1);
        coop_popup_dump("first split frame (player 2)", cam2);
    }
    return 1;
}

/* SPLIT HUD (round 18). The single-player HUD block (sub_00080B40 loc_00080F20, marker COOP) draws the HUD object at camera+0x424 into
 * viewport entry 0. While the split is on, both cameras' HUD objects are drawn that same way (sub_00012800(entry 0), [0x389FD0 holder]
 * sub_0018D5E0(ctx), holder->vt+4(0), when [0x388876] == 0x40 sub_001593D0(hud, dt), sub_001590B0(hud, dt), holder->vt+8), each behind
 * a stream marker the GPU executor reads (game_gpu_marker, nv2a_pb_exec.c g_nv_coop_hud): 0x57504C14 = player 1's HUD (top half),
 * 0x57504C16 = player 2's (bottom half), 0x57504C18 = end. The executor squeezes the HUD batches to half size into that half (x keeps
 * the edge anchoring of the ultrawide HUD). Why not the viewport: the HUD is laid out in 640x480 pixels, a half viewport only cuts it,
 * and the entry's scale fields change nothing (rounds 12-16). A HUD whose marker could not be written is not drawn (it would cover
 * the whole screen). The pause menu ([0x3C250D] != 0) keeps the game's own path. RECOMP_COOP_HUD=0: the game's own (player 1 only). */
static int s_coop_hud_dead;
static int s_coop_hud_on = -1;
int game_gpu_marker(uint32_t value);    /* recomp_manual.c */

/* The campaign count is one, so the second camera skips the FOV callbacks that
 * normally delimit first-person gun geometry. Tag just that pass for P2 without
 * changing either camera. 0x12 = weapon begin, bit 5 = second actor. */
int game_coop_split_active(void);
void game_coop_weapon_boundary(uint32_t player, int begin)
{
    static int open;
    if (player != 1u)
        return;
    if (begin) {
        open = game_coop_split_active() && game_gpu_marker(0x57504C32u);
    } else if (open) {
        game_gpu_marker(0x57504C10u);
        open = 0;
    }
}

int game_coop_hud(uint32_t cam1, uint32_t dt)
{
    static int logged;
    static unsigned lost;
    uint32_t cams[2], v, h, ctx, cur;
    int ok = 1;
    if (s_coop_hud_on < 0) {
        const char *e = getenv("RECOMP_COOP_HUD");
        s_coop_hud_on = !(e && *e == '0');
    }
    if (!s_coop_hud_on || s_coop_hud_dead || !coop_split_on() || !s_coop_p2 || !coop_ptr(s_coop_cam2) || !coop_ptr(cam1)
        || cam1 == s_coop_cam2 || MEM8(0x3C250D) != 0)
        return 0;
    cams[0] = cam1;
    cams[1] = s_coop_cam2;
    cur = MEM32(0x51D65C);
    for (v = 0; v < 2u && ok; v++) {
        uint32_t cam = cams[v];
        /* [0x51D65C] = "the current HUD": the HUD elements make and free their parts in it (sub_0016BFA0 and 60-odd element methods read it).
         * The game sets it to the updating player's HUD (sub_0011C530), so in single player the HUD always ticks with itself as current. With two
         * players it is player 2's while player 1's HUD ticks here (round 19 crash: player 1's pick-up pop-up had a dead part). Each HUD now
         * ticks with itself as current; the old value comes back after. */
        MEM32(0x51D65C) = cam + 0x424u;
        if (!game_gpu_marker(v == 0 ? 0x57504C14u : 0x57504C16u)) {
            if (++lost <= 20u)
                fprintf(stderr, "[COOP-HUD] no room for player %u's HUD marker: his HUD skipped this frame (%u)\n", (unsigned)v + 1u, lost);
            continue;
        }
        ctx = MEM32(0x3C3580);
        coop_call(0x00012800u, ctx, 1, 0x3C2FD0u, 0, 0, &ok);
        if (!ok) break;
        h = coop_call(0x000133F0u, 0x389FD0u, 0, 0, 0, 0, &ok);
        if (!ok || !coop_ptr(h)) { ok = 0; break; }
        coop_call(0x0018D5E0u, h, 1, MEM32(0x3C3580), 0, 0, &ok);
        if (!ok) break;
        h = coop_call(0x000133F0u, 0x389FD0u, 0, 0, 0, 0, &ok);
        if (!ok || !coop_ptr(h)) { ok = 0; break; }
        coop_call(MEM32(MEM32(h) + 4u), h, 1, 0, 0, 0, &ok);
        if (!ok) break;
        if (MEM16(0x388876) == 0x40u)
            coop_call(0x001593D0u, cam + 0x424u, 1, dt, 0, 0, &ok);
        if (ok)
            coop_call(0x001590B0u, cam + 0x424u, 1, dt, 0, 0, &ok);
        h = coop_call(0x000133F0u, 0x389FD0u, 0, 0, 0, 0, &ok);
        if (ok && coop_ptr(h))
            coop_call(MEM32(MEM32(h) + 8u), h, 0, 0, 0, 0, &ok);
    }
    MEM32(0x51D65C) = cur;
    game_gpu_marker(0x57504C18u);
    {   /* [COOP-POPUP] heartbeat: both pick-up pop-ups every 10 s while they are fine, and at once when one turns bad */
        static DWORD next;
        static int was_bad[2];
        DWORD now = GetTickCount();
        for (v = 0; v < 2u; v++) {
            uint32_t p = MEM32(cams[v] + 0x39DCu);
            int bad = coop_ptr(p) && (!coop_vt_ok(p) || (MEM32(p + 0x94u) && !coop_vt_ok(MEM32(p + 0x94u)))
                                      || (MEM32(p + 0x98u) && !coop_vt_ok(MEM32(p + 0x98u))));
            if (bad != was_bad[v] || (int)(now - next) >= 0)
                coop_popup_dump(bad ? (v ? "player 2 BAD now" : "player 1 BAD now") : (v ? "heartbeat player 2" : "heartbeat player 1"), cams[v]);
            was_bad[v] = bad;
        }
        if ((int)(now - next) >= 0)
            next = now + 10000u;
    }
    if (!logged) {
        logged = 1;
        fprintf(stderr, "[COOP-HUD] split HUD: player 1 %08X top, player 2 %08X bottom (+35A8 %08X / %08X)\n", (unsigned)(cam1 + 0x424u),
                (unsigned)(s_coop_cam2 + 0x424u), (unsigned)MEM32(cam1 + 0x424u + 0x35A8u), (unsigned)MEM32(s_coop_cam2 + 0x424u + 0x35A8u));
    }
    if (!ok) {
        s_coop_hud_dead = 1;
        fprintf(stderr, "[COOP-HUD] split HUD failed at player %u: back to player 1's full-screen HUD\n", (unsigned)v + 1u);
    }
    return 1;
}


/* recomp_manual.c asks before it widens a view: while the co-op split is on, both players keep the game's own field of view (70) */
int game_coop_camera_angle(uint32_t cam)
{
    extern int game_coop_angle(int);
    if (cam == s_coop_cam2) return game_coop_angle(1);
    return cam == MEM32(0x3E8CF8) ? game_coop_angle(0) : 0;
}

int game_coop_split_active(void)
{
    return s_coop_p2 && coop_split_on();
}

/* the weapon pass (recomp_0029.c F4570/F46F0) draws the gun and hands with the view angle x 0.75 (0x37650C); in split screen
 * the user wants the gun at the world's own angle (70) on both halves, so the factor becomes 1 */
float game_coop_wpn_scale(void)
{
    return (s_coop_p2 && coop_split_on()) ? 1.0f : MEMF(0x37650C);
}

/* the hit marker (ai_tuning.c) asks which split-screen half a shooter belongs to: 1 = player 1 (top), 2 = player 2 (bottom), 0 = no split
 * or neither player (the shooter field points inside the player object, bullet+0x180) */
int game_coop_shooter_view(uint32_t shooter)
{
    uint32_t p1 = MEM32(0x3E8D08);
    if (!s_coop_p2 || !coop_split_on())
        return 0;
    if (shooter - s_coop_p2 < 0x400u)
        return 2;
    if (coop_ptr(p1) && shooter - p1 < 0x400u)
        return 1;
    return 0;
}

uint32_t game_coop_player_obj(int slot)         /* the two player objects while the screen is split (0 = player 1), else 0 */
{
    if (!s_coop_p2 || !coop_split_on())
        return 0;
    return slot ? s_coop_p2 : MEM32(0x3E8D08);
}

/* the player hit handler sub_00118640 shows the damage direction on the hit player's HUD (sub_00158680(camera+0x424, dir) -> widget
 * [hud+0x3550] elements at +0x94); player 2's HUD widget has unset parts (0xBFBFBFBF, crash 2026-12-05), so his hits skip it */
int game_coop_hud_unsafe(uint32_t hud)
{
    static int logged;
    uint32_t w;
    if (!s_coop_p2 || !s_coop_cam2 || hud != s_coop_cam2 + 0x424u)
        return 0;
    if (coop_split_on()) {
        extern void game_coop_p2_hit(void);
        game_coop_p2_hit();
    }
    w = MEM32(hud + 0x3550u);       /* round 21: his HUD is now built with the full-screen layout, so the widget is real; check it */
    if (coop_vt_ok(w) && (MEM32(w + 0x94u) == 0 || coop_vt_ok(MEM32(w + 0x94u))))
        return 0;
    if (!logged) {
        logged = 1;
        fprintf(stderr, "[COOP] player 2 was hit: his HUD damage-direction marker is skipped (widget %08X)\n", (unsigned)MEM32(hud + 0x3550u));
    }
    return 1;
}

/* one-off dump: the viewport table (12 entries x 28 dwords), the cameras and what hangs on them, the session's player slots */
static void coop_dump_views(void)
{
    uint32_t i, j, n = MEM32(0x3E8D54), sess = MEM32(0x3888C0);
    fprintf(stderr, "[VIEWS] level %s: players %u, view index 0x3C5FEC %u, render ctx [0x3C3580] %08X scene [0x3C2F14] %08X, session %08X flags %02X count %u\n",
            s_ed_level, (unsigned)n, (unsigned)MEM32(0x3C5FEC), (unsigned)MEM32(0x3C3580), (unsigned)MEM32(0x3C2F14), (unsigned)sess,
            sess ? (unsigned)MEM8(sess + 0x1ED4) : 0u, sess ? (unsigned)MEM8(sess + 0x1ED0) : 0u);
    for (i = 0; i < 12; i++) {
        uint32_t e = 0x3C2FD0u + i * 0x70u;
        fprintf(stderr, "[VIEWS] entry %u @%08X:", (unsigned)i, (unsigned)e);
        for (j = 0; j < 28; j++)
            fprintf(stderr, " %08X", (unsigned)MEM32(e + j * 4u));
        fprintf(stderr, "\n");
    }
    for (i = 0; i < 4; i++) {
        uint32_t c = MEM32(0x3E8CF8u + i * 4u);
        if (coop_ptr(c))
            fprintf(stderr, "[VIEWS] camera slot %u = %08X: +39E8 %08X +39EC %02X +424 %08X vt %08X\n", (unsigned)i, (unsigned)c, (unsigned)MEM32(c + 0x39E8u),
                    (unsigned)MEM8(c + 0x39ECu), (unsigned)MEM32(c + 0x424u), (unsigned)MEM32(c));
        else
            fprintf(stderr, "[VIEWS] camera slot %u = %08X\n", (unsigned)i, (unsigned)c);
    }
    for (i = 0; i < n && i < 4; i++) {
        uint32_t p = MEM32(0x3E8D08u + i * 4u), c = coop_find_cam(p);
        fprintf(stderr, "[VIEWS] player %u = %08X vt %08X -> camera by the multiplayer loop's path %08X", (unsigned)i, (unsigned)p, coop_ptr(p) ? (unsigned)MEM32(p) : 0u,
                (unsigned)c);
        if (c)
            fprintf(stderr, " (+39E8 %08X)", (unsigned)MEM32(c + 0x39E8u));
        fprintf(stderr, "\n");
    }
    if (sess) {
        fprintf(stderr, "[VIEWS] session +1E90..+1ECF:");
        for (i = 0; i < 16; i++)
            fprintf(stderr, " %08X", (unsigned)MEM32(sess + 0x1E90u + i * 4u));
        fprintf(stderr, "\n");
    }
}

/* a level file is opening: the multiplayer flag and the player count we set for the last level go back to single player */
void game_coop_level_open(void)
{
    uint32_t sess = MEM32(0x3888C0);
    s_coop_p2 = 0;
    s_coop_cam2 = 0;
    s_coop_swap = 0;
    s_coop_viewdump = 0;
    s_coop_lvl_t = GetTickCount();
    s_cg_n = 0;
    s_cg_p2v[0] = 0;
    if (!s_coop_flagged)
        return;
    s_coop_flagged = 0;
    if (sess) {
        MEM8(sess + 0x1ED4) = (uint8_t)(MEM8(sess + 0x1ED4) & ~0x10);
        MEM8(sess + 0x1ED0) = 1;
    }
    fprintf(stderr, "[COOP] level opens: multiplayer flag and player count put back\n");
}

static void coop_dump(const char *what)
{
    uint32_t n = MEM32(0x3E8D54), i;
    fprintf(stderr, "[COOP] %s: player count %u, split manager %08X, players:", what, (unsigned)n, (unsigned)MEM32(0x51D660));
    for (i = 0; i < n && i < 4; i++) {
        uint32_t p = MEM32(0x3E8D08 + i * 4u);
        fprintf(stderr, " %08X(vt %08X)", (unsigned)p, p >= 0x10000u ? (unsigned)MEM32(p) : 0u);
    }
    fprintf(stderr, "\n");
    {   /* the split-screen manager's tables: screens at +0x3560 / +0x356C (4 each), +0x3588, +0x35A4, +0x35A8, +0x35BC, layout +0x35C0 */
        uint32_t m = MEM32(0x51D660);
        if (m >= 0x10000u)
            fprintf(stderr, "[COOP]   manager %08X: +3560 %08X %08X %08X %08X | +356C %08X %08X %08X %08X | 3588 %08X 35A4 %08X 35A8 %08X 35BC %08X layout %u\n",
                    (unsigned)m, (unsigned)MEM32(m + 0x3560), (unsigned)MEM32(m + 0x3564), (unsigned)MEM32(m + 0x3568), (unsigned)MEM32(m + 0x356C),
                    (unsigned)MEM32(m + 0x356C), (unsigned)MEM32(m + 0x3570), (unsigned)MEM32(m + 0x3574), (unsigned)MEM32(m + 0x3578),
                    (unsigned)MEM32(m + 0x3588), (unsigned)MEM32(m + 0x35A4), (unsigned)MEM32(m + 0x35A8), (unsigned)MEM32(m + 0x35BC),
                    (unsigned)MEM32(m + 0x35C0));
    }
}

/* The input manager 0x3C6600 has 4 player slots (records of 0xBB4 bytes; byte 0 = the game port behind the slot, 0xFF = none). In a campaign
 * sub_000C6190(port) puts the port that pressed Start in slot 0 and 0xFF in slots 1..3, so player 2's controller (slot 1) reads nothing.
 * Here slot 1 gets game port 1 (RECOMP_COOP_PORT; with RECOMP_SPLIT_PADS=1 that is the first physical pad), the way the multiplayer setup
 * (loc_000C6910) does it: byte mgr+0x2EF1+slot = port, then sub_000C5DE0(slot, port) (sets byte 0, opens the record, recounts +0x2ED0). */
static void coop_bind_pad(void)
{
    uint32_t mgr = 0x3C6600u, port = 1;
    int ok;
    const char *e = getenv("RECOMP_COOP_PORT");
    if (e && *e >= '0' && *e <= '3')
        port = (uint32_t)(*e - '0');
    MEM8(mgr + 0x2EF1u + 1u) = (uint8_t)port;
    coop_call(0x000C5DE0u, mgr, 2, 1u, port, 0, &ok);
    fprintf(stderr, "[COOP] input slot 1 -> game port %u: ok %d, slot bytes %02X %02X %02X %02X, active slots %u\n", (unsigned)port, ok,
            (unsigned)MEM8(mgr), (unsigned)MEM8(mgr + 0xBB4u), (unsigned)MEM8(mgr + 2u * 0xBB4u), (unsigned)MEM8(mgr + 3u * 0xBB4u),
            (unsigned)MEM8(mgr + 0x2ED0u));
}

/* "THE PLAYER" GLOBALS (round 12): his test showed scripts, dialogue and enemy wake-up distance following player 2 while the squad follows
 * player 1 (player array [0]). So some cached "the player" value now holds player 2's. Before player 2 is made, every dword of the static
 * image region that equals one of player 1's values (object, object+0x30, object+0x1CC's value, camera, camera+0x424) is recorded; from
 * 3 s after the spawn, any recorded dword holding the matching player-2 value is logged and put back to player 1's (RECOMP_COOP_P1FIX=0:
 * log only). Restores are counted, the count is logged every few seconds ([COOP-G] lines). */
static const char *s_cg_names[5] = { "player", "player+0x30", "[player+0x1CC]", "camera", "camera+0x424" };

static void coop_player_values(uint32_t pl, uint32_t cam, uint32_t *v)
{
    v[0] = pl;
    v[1] = pl + 0x30u;
    v[2] = coop_ptr(pl) ? MEM32(pl + 0x1CCu) : 0u;
    v[3] = cam;
    v[4] = coop_ptr(cam) ? cam + 0x424u : 0u;
}

/* one range of the scan; returns the number of dwords recorded from it */
static int coop_globals_scan_range(uint32_t from, uint32_t to)
{
    uint32_t a = from, k;
    int n0 = s_cg_n;
    __try {
        for (; a < to && s_cg_n < COOP_G_MAX; a += 4) {
            uint32_t d = MEM32(a);
            if (a >= 0x3E8CF8u && a < 0x3E8D58u)      /* camera slots + player array: known */
                continue;
            for (k = 0; k < 5; k++)
                if (d == s_cg_p1v[k] && coop_ptr(d)) {
                    s_cg_addr[s_cg_n] = a;
                    s_cg_kind[s_cg_n] = (uint8_t)k;
                    s_cg_hit[s_cg_n] = 0;
                    s_cg_n++;
                    break;
                }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fprintf(stderr, "[COOP-G] scan stopped by an exception at %08X\n", (unsigned)a);
    }
    return s_cg_n - n0;
}

/* Round 12 found only 3 static dwords and none of them changed, yet the enemies only wake for player 2: round 13 also scans the game
 * heap (Xbox VA 0x80F80000..0x84000000, where the players and every level object live). */
static void coop_globals_scan(void)
{
    int k, ns, nh;
    DWORD t0 = GetTickCount();
    s_cg_n = 0;
    coop_player_values(MEM32(0x3E8D08), MEM32(0x3E8CF8), s_cg_p1v);
    ns = coop_globals_scan_range(0x002F0000u, 0x00540000u);
    nh = coop_globals_scan_range(0x80F80000u, 0x84000000u);
    fprintf(stderr, "[COOP-G] before player 2 (%u ms): %d static + %d heap dwords hold player 1's values%s:", (unsigned)(GetTickCount() - t0), ns, nh,
            s_cg_n >= COOP_G_MAX ? " (list full)" : "");
    for (k = 0; k < s_cg_n && k < 200; k++)
        fprintf(stderr, " %08X=%s", (unsigned)s_cg_addr[k], s_cg_names[s_cg_kind[k]]);
    fprintf(stderr, "\n");
}

static void coop_globals_frame(DWORD now)
{
    static int fix = -1, fixheap = -1, firsts;
    static DWORD last_log;
    int i, shown;
    if (!s_cg_n || now - s_coop_t0 < 3000u)
        return;
    if (fix < 0) {
        const char *e = getenv("RECOMP_COOP_P1FIX");
        fix = e && *e == '1';               /* round 14: off by default (it never fired; a heap restore could hit a reused block) */
        e = getenv("RECOMP_COOP_P1FIX_HEAP");
        fixheap = e && *e == '1';
    }
    if (!s_cg_p2v[0])
        coop_player_values(s_coop_p2, s_coop_cam2, s_cg_p2v);
    for (i = 0; i < s_cg_n; i++) {
        uint32_t a = s_cg_addr[i], k = s_cg_kind[i];
        int f = a >= 0x80000000u ? fixheap : fix;
        if (MEM32(a) == s_cg_p2v[k] && s_cg_p2v[k]) {
            if (!s_cg_hit[i] && firsts < 80) {
                uint32_t o, vt = 0, vo = 0;
                for (o = 4; o <= 0x800u && o <= a; o += 4) {   /* the nearest vtable-looking dword below it = the owning object */
                    uint32_t d = MEM32(a - o);
                    if (d >= 0x002F0000u && d < 0x00330000u) { vt = d; vo = o; break; }
                }
                firsts++;
                fprintf(stderr, "[COOP-G] %08X (%s) now holds player 2's value %08X (player 1's %08X)%s | object? vt %08X at -0x%X\n", (unsigned)a,
                        s_cg_names[k], (unsigned)s_cg_p2v[k], (unsigned)s_cg_p1v[k], f ? " -> put back" : "", (unsigned)vt, (unsigned)vo);
            }
            s_cg_hit[i]++;
            if (f)
                MEM32(a) = s_cg_p1v[k];
        }
    }
    if (now - last_log > 5000u) {
        last_log = now;
        for (i = shown = 0; i < s_cg_n && shown < 40; i++)
            if (s_cg_hit[i] && ++shown)
                fprintf(stderr, "[COOP-G] %08X (%s): player 2's value seen %u times\n", (unsigned)s_cg_addr[i], s_cg_names[s_cg_kind[i]],
                        (unsigned)s_cg_hit[i]);
    }
}

/* WHO ASKS FOR PLAYER / CAMERA 1+ (round 15): sub_001305A0(i) = player i, sub_00130650(i) = camera i (gen/recomp_0035.c, marker COOP).
 * Single-player code only ever asks for index 0, so the return addresses that ask for index >= 1 are exactly the player-aware code
 * (the enemies' wake-up among it). Counted per (getter, return address, index), logged every 5 s as [COOP-IDX]. */
#define COOP_IDX_MAX 96
static struct { uint32_t ret, idx, n; int kind; } s_cidx[COOP_IDX_MAX];
static int s_cidx_n;

void game_coop_idx_probe(int kind, uint32_t ret, uint32_t idx)
{
    int i;
    for (i = 0; i < s_cidx_n; i++)
        if (s_cidx[i].ret == ret && s_cidx[i].idx == idx && s_cidx[i].kind == kind) {
            s_cidx[i].n++;
            return;
        }
    if (s_cidx_n < COOP_IDX_MAX) {
        s_cidx[s_cidx_n].ret = ret;
        s_cidx[s_cidx_n].idx = idx;
        s_cidx[s_cidx_n].kind = kind;
        s_cidx[s_cidx_n].n = 1;
        s_cidx_n++;
    }
}

static void coop_idx_log(DWORD now)
{
    static DWORD last;
    int i;
    if (now - last < 5000u || !s_cidx_n)
        return;
    last = now;
    fprintf(stderr, "[COOP-IDX] %d sites ask for index >= 1:", s_cidx_n);
    for (i = 0; i < s_cidx_n; i++)
        fprintf(stderr, " %s%u@%08X x%u", s_cidx[i].kind ? "cam" : "player", (unsigned)s_cidx[i].idx, (unsigned)s_cidx[i].ret, (unsigned)s_cidx[i].n);
    fprintf(stderr, "\n");
}

/* LOD PER VIEW (round 16): LODManager [0x3DB614]. Its update (sub_000F1620, per object) keeps a level per camera at obj+0xC+4*i and the
 * NEAREST (smallest) of them at obj+8, so the game logic side already counts every player. But the per-view pass sub_000F20C0 (inside
 * sub_00130FA0, once per drawn view) hands each object the level of the view's OWN camera (vcall +8) and stores "seen in this view" at
 * byte obj+0x1E. Player 2's view is drawn last, so every object ends the frame with player 2's level and visibility: objects near only
 * player 1 look far away -> enemies sleep until player 2 comes near (rounds 13-15 all fit).
 * Mode 0 = game's way, 1 = nearest level (obj+8) in every view, 2 = 1 + "seen" kept if any view saw it. RECOMP_COOP_LOD picks, default 0 (round 16: not the enemy fix). */
static int s_coop_lod = -1;
static const char *s_coop_lod_names[3] = { "game's way (last view wins)", "nearest player's level", "nearest level + seen by any view" };

static int coop_lod_mode(void)
{
    if (s_coop_lod < 0) {
        const char *e = getenv("RECOMP_COOP_LOD");
        /* round 21: default 1. The level each view hands an object also drives the near / far model swap of small props (pole, crate:
         * near model hidden, shared stand-in shown); with "last view wins" the props around player 1 took player 2's distance and
         * vanished from player 1's view once the two were far apart. 0 = the game's way. */
        s_coop_lod = (e && *e >= '0' && *e <= '2') ? *e - '0' : 1;
        fprintf(stderr, "[COOP-LOD] start mode %d = %s\n", s_coop_lod, s_coop_lod_names[s_coop_lod]);
    }
    return (s_coop_p2 && coop_split_on()) ? s_coop_lod : 0;
}

/* gen/recomp_0028.c loc_000F2122, marker COOP: lvl = this view's level for the object */
uint32_t game_coop_lod_level(uint32_t obj, uint32_t lvl)
{
    if (coop_lod_mode() >= 1) {
        uint32_t m = MEM32(obj + 8u);
        if (m < lvl)
            return m;
    }
    return lvl;
}

/* gen/recomp_0028.c loc_000F2148, marker COOP: seen = this view's visibility result (byte obj+0x1E) */
uint32_t game_coop_lod_seen(uint32_t obj, uint32_t seen)
{
    if (coop_lod_mode() >= 2 && MEM32(0x3C5FEC) == 1u)
        return (seen & 0xFFu) | MEM8(obj + 0x1Eu);
    return seen;
}

/* AI / UPDATE LEVEL (round 17) = the real reason enemies only woke for player 2. LODManager's update, per camera record (sub_000F1C90,
 * called for camera 0, then camera 1 ... in one pass), puts every object in a distance bucket and writes obj+4 = the bucket's "update
 * level" (bucket table +0x190; multiplayer forces 0 = fully awake). The level array obj+0xC+4*i keeps one entry per camera, but obj+4 is
 * plain overwritten, so the LAST camera (player 2) wins in every frame whatever the draw order. sub_000F1620 then hands obj+4 to the
 * owner: soldier sub_000F97B0(level) -> its +0x2760 component (vcall +0x74) and the "reduced" bit 7 of byte +0x230 on its weapons, so
 * soldiers near player 1 only were asleep (no reaction even when shot). Hook gen/recomp_0028.c (marker COOP, just before
 * MEM32(edi + 4) = ecx): camera 0 writes as before, later cameras keep the smaller (more awake) level. RECOMP_COOP_AILOD=0 turns it off. */
static int s_coop_ailod = -1;
static uint32_t s_ailod_woken, s_ailod_calls, s_ailod_soldier, s_ailod_saved;

uint32_t game_coop_ailod(uint32_t obj, uint32_t cam_idx, uint32_t lvl)
{
    uint32_t old;
    if (!s_coop_p2 || cam_idx == 0u || cam_idx > 3u)
        return lvl;
    if (s_coop_ailod < 0) {
        const char *e = getenv("RECOMP_COOP_AILOD");
        s_coop_ailod = !(e && *e == '0');
        fprintf(stderr, "[COOP-AILOD] %s: objects keep the most awake update level of all cameras\n", s_coop_ailod ? "on" : "OFF");
    }
    if (!s_coop_ailod)
        return lvl;
    s_ailod_calls++;
    old = MEM32(obj + 4u);
    if ((int32_t)old < (int32_t)lvl) {
        uint32_t owner = MEM32(obj + 0x20u);
        s_ailod_woken++;                    /* player 1's camera wants it more awake than player 2's */
        if (coop_ptr(owner) && MEM32(owner) == 0x317008u) {     /* AI soldier (enemy or ally) */
            s_ailod_soldier++;
            if (lvl >= 2u)                  /* level 2 = brain switched off (component +0x2760 vt+0x58, sub_00017980) */
                s_ailod_saved++;
        }
        return old;
    }
    return lvl;
}

static void coop_ailod_log(DWORD now)
{
    static DWORD last;
    if (now - last < 10000u || !s_ailod_calls)
        return;
    last = now;
    fprintf(stderr, "[COOP-AILOD] last 10 s: %u object updates from camera 2, %u kept player 1's more awake level (%u of them AI soldiers, "
            "%u soldier brains kept ON that player 2's camera would switch off)\n",
            (unsigned)s_ailod_calls, (unsigned)s_ailod_woken, (unsigned)s_ailod_soldier, (unsigned)s_ailod_saved);
    s_ailod_calls = s_ailod_woken = s_ailod_soldier = s_ailod_saved = 0;
}

/* PICKUP POP-UP (crash round 19: picking up a medkit as player 1 -> sub_001188A0 -> sub_0016C630(camera+0x39DC pop-up) -> sub_0015E330 called
 * through the pop-up's +0x98 part, whose vtable was 0xCCCD4000 = a dead object). The pop-up (class methods 0x16BFA0..0x16CBD0, HUD field
 * +0x35B8 = camera +0x39DC) takes its two parts +0x94 / +0x98 as copies out of the CURRENT HUD's ([0x51D65C]) resource table at HUD build
 * time (sub_0016BFA0: hashes 0xE3163676 / 0xF792D001). Building player 2's HUD (sub_000847E0 loads hud2.xml again) is the suspect that
 * kills player 1's copies. [COOP-POPUP] shows both cameras' parts before / after player 2's setup. */
static int coop_vt_ok(uint32_t o)
{
    uint32_t vt;
    if (!coop_ptr(o))
        return 0;
    vt = MEM32(o);
    return vt >= 0x10000u && vt < 0x400000u;
}

static void coop_popup_dump(const char *tag, uint32_t cam)
{
    uint32_t p, a, b;
    if (!coop_ptr(cam))
        return;
    p = MEM32(cam + 0x39DCu);
    a = coop_ptr(p) ? MEM32(p + 0x94u) : 0;
    b = coop_ptr(p) ? MEM32(p + 0x98u) : 0;
    fprintf(stderr, "[COOP-POPUP] %s: camera %08X pop-up %08X (vt %08X) +94 %08X (vt %08X) +98 %08X (vt %08X), current HUD [51D65C] %08X\n", tag,
            (unsigned)cam, (unsigned)p, coop_ptr(p) ? (unsigned)MEM32(p) : 0u, (unsigned)a, coop_ptr(a) ? (unsigned)MEM32(a) : 0u,
            (unsigned)b, coop_ptr(b) ? (unsigned)MEM32(b) : 0u, (unsigned)MEM32(0x51D65C));
}

/* gen/recomp_0042.c sub_0016C630 entry (marker COOP): 1 = this pop-up's parts are dead, skip the pop-up (no crash, no "+" icon this time).
 * Only in co-op; a part pointer of 0 is the game's own "none" and passes. */
int game_coop_popup_bad(uint32_t popup)
{
    static unsigned n;
    uint32_t a, b;
    if (!s_coop_p2)
        return 0;
    if (!coop_ptr(popup)) {         /* round 20 crash: player 2's camera +0x39DC was 0 (his HUD had no pop-up, see game_coop_hud_mode) */
        if (++n <= 10u)
            fprintf(stderr, "[COOP-POPUP] pick-up pop-up pointer %08X (no pop-up in this HUD): skipped (%u)\n", (unsigned)popup, n);
        return 1;
    }
    a = MEM32(popup + 0x94u);
    b = MEM32(popup + 0x98u);
    if (coop_vt_ok(popup) && (a == 0 || coop_vt_ok(a)) && (b == 0 || coop_vt_ok(b)))   /* the pop-up's own vtable: 0x320C68 / 0x320BF4 */
        return 0;
    if (++n <= 10u)
        fprintf(stderr, "[COOP-POPUP] pick-up pop-up %08X (%s, vt %08X) is dead or has a dead part (+94 %08X vt %08X, +98 %08X vt %08X): skipped (%u)\n",
                (unsigned)popup, popup == MEM32(MEM32(0x3E8CF8) + 0x39DCu) ? "player 1's" : coop_ptr(s_coop_cam2) && popup == MEM32(s_coop_cam2 + 0x39DCu) ? "player 2's" : "other",
                (unsigned)MEM32(popup), (unsigned)a, coop_ptr(a) ? (unsigned)MEM32(a) : 0u, (unsigned)b,
                coop_ptr(b) ? (unsigned)MEM32(b) : 0u, n);
    return 1;
}

/* PLAYER 2's HUD LAYOUT (round 21). sub_00158DF0 (HUD build, via sub_0018B2B0(camera, viewport)) turns the viewport into a layout
 * mode [0x3DA490] (table 0x159098: viewport 1/2 = 4 top/bottom split, 3/4 = 5 left/right, else 0 full screen; MP sets 1-3) and the
 * builder sub_000CA5B0 makes an element only when its layout section's mode [0x3DA48C] equals it (loc_000CA75C). The campaign file
 * data/hud/SP/hud2.xml only has full-screen sections, so player 2's HUD (built for viewport 2 -> mode 4) came out EMPTY: no compass,
 * health, ammo, damage widget (+0x3550 = 0) or pick-up pop-up (+0x35B8 = camera +0x39DC = 0 -> the crash when he picked up a medkit).
 * While our player 2 setup runs, the mode is held at 0: his HUD gets the same full-screen layout as player 1's, and the GPU split HUD
 * squeezes it into the bottom half. */
static int s_coop_building;

uint32_t game_coop_hud_mode(uint32_t mode)
{
    if (s_coop_building && mode != 0u) {
        fprintf(stderr, "[COOP-HUD] player 2's HUD layout mode %u -> 0 (full-screen sections of SP/hud2.xml)\n", (unsigned)mode);
        return 0;
    }
    return mode;
}

/* WEAPON VIEW (round 21). The weapon pass's pre/post draw hooks sub_000F4570 / F4650 / F46F0 / F4790 (installed by sub_00130FA0 on the
 * scene renderer) give the view camera the weapon's own narrower angle (0.75 x) for the gun model and put the world angle back. They skip a
 * camera whose player index (+0x39EC) is not below the session's player count byte (+0x1ED0), which stays 1 in the campaign: player 2's gun
 * was drawn with the wide world angle, so his view looked wider than player 1's. Those 4 checks read the count through here. */
uint32_t game_coop_count(uint32_t count)
{
    return s_coop_p2 && count < 2u ? 2u : count;
}

/* SMALL PROPS (round 21): recomp_manual.c game_vis_override holds a prop's near model while the camera is within its multiplied draw
 * distance. Its camera is the last drawn view's (player 2's), so props around player 1 swapped to the stand-in at the game's ~60 m once
 * the players were far apart. With player 2 in, the distance is the nearer of the two players' cameras. */
float game_coop_min_dist(float px, float py, float pz, float d)
{
    uint32_t cams[2];
    int i;
    if (!s_coop_p2)
        return d;
    cams[0] = MEM32(0x3E8CF8);
    cams[1] = s_coop_cam2;
    for (i = 0; i < 2; i++) {
        float dx, dy, dz, e;
        if (!coop_ptr(cams[i]))
            continue;
        dx = px - MEMF(cams[i] + 0x60u);
        dy = py - MEMF(cams[i] + 0x64u);
        dz = pz - MEMF(cams[i] + 0x68u);
        e = sqrtf(dx * dx + dy * dy + dz * dz);
        if (e < d)
            d = e;
    }
    return d;
}

/* DEMOLITION CHARGES (round 22). The charge object (DemoCharge.cpp, state machine Inactive/Ready/Charging/Active/Sleeping, gen/recomp_0016.c
 * sub_0008E0A0..sub_0008F1E0) gets event 0x47 from the trigger when a player walks into its range, 0x48 when he walks out, 0x4B when he
 * presses the button and 0x4D-0x4F when he lets go. Each event carries the player who sent it (event +8 -> sub_00035A30 -> vcall +0x24; the
 * player class's +0x24 returns itself). But the "use" action (the "hold R to set charge" prompt) was always added to and taken from
 * PLAYER 1's list ([0x3E8D08] -> +0x5C0, sub_00114250/sub_00114260), and the charge bar went to whatever HUD was current ([0x51D65C]).
 * So player 2 walked up, player 1 got the prompt and only player 1's button worked. Now the action goes to the player who came in range,
 * leaves the player who walked out, is taken from both when the charge is set or the object turns off, and the bar/prompt writes go to
 * the HUD of the player who uses it (charge +0x84), or who sent the event, or who came in range last. */
#define COOP_DC_N 32
static uint32_t s_dc_obj[COOP_DC_N], s_dc_who[COOP_DC_N];
static uint8_t s_dc_in[COOP_DC_N];  /* bit 0 = player 1 in range, bit 1 = player 2 */
static uint32_t s_dc_enter;         /* the player whose 0x47 event is being handled (sub_0008F1E0 -> sub_0008F070) */

static int coop_dc_is_player(uint32_t p)
{
    return p && (p == MEM32(0x3E8D08) || p == s_coop_p2);
}

/* the player who sent this event, or 0 */
static uint32_t coop_dc_sender(uint32_t ev)
{
    uint32_t o, p;
    int ok;
    if (!coop_ptr(ev) || !MEM32(ev + 8u))
        return 0;
    o = coop_call(0x00035A30u, 0, 1, MEM32(ev + 8u), 0, 0, &ok);
    if (!ok || !coop_ptr(o) || !coop_vt_ok(o))
        return 0;
    p = coop_call(MEM32(MEM32(o) + 0x24u), o, 0, 0, 0, 0, &ok);
    return ok && coop_dc_is_player(p) ? p : 0;
}

static uint32_t coop_dc_last(uint32_t self)
{
    int i;
    for (i = 0; i < COOP_DC_N; i++)
        if (s_dc_obj[i] == self)
            return coop_dc_is_player(s_dc_who[i]) ? s_dc_who[i] : 0;
    return 0;
}

static void coop_dc_remember(uint32_t self, uint32_t p)
{
    int i, j = -1;
    for (i = 0; i < COOP_DC_N; i++) {
        if (s_dc_obj[i] == self) { j = i; break; }
        if (j < 0 && (!s_dc_obj[i] || !coop_dc_is_player(s_dc_who[i])))
            j = i;
    }
    if (j < 0) {
        static int rr;
        j = rr++ % COOP_DC_N;
    }
    if (s_dc_obj[j] != self)
        s_dc_in[j] = 0;
    s_dc_obj[j] = self;
    s_dc_who[j] = p;
}

static uint8_t *coop_dc_mask(uint32_t self)
{
    int i;
    for (i = 0; i < COOP_DC_N; i++)
        if (s_dc_obj[i] == self)
            return &s_dc_in[i];
    return 0;
}

static uint8_t coop_dc_bit(uint32_t p)
{
    return p == s_coop_p2 ? 2u : p ? 1u : 0u;
}

/* sub_0008F1E0 (event 0x47, a player came in range): remember who, for sub_0008F070's "add the action" */
void game_coop_dc_enter(uint32_t self, uint32_t ev)
{
    uint32_t p;
    s_dc_enter = 0;
    if (!s_coop_p2)
        return;
    p = coop_dc_sender(ev);
    s_dc_enter = p;
    if (p) {
        coop_dc_remember(self, p);
        *coop_dc_mask(self) |= coop_dc_bit(p);
    }
    fprintf(stderr, "[COOP-DC] charge %08X: player %u came in range\n", (unsigned)self, p == s_coop_p2 ? 2u : p ? 1u : 0u);
}

/* sub_0008F070: the player who gets the "set charge" action (was always player 1) */
uint32_t game_coop_dc_add_player(void)
{
    uint32_t p = s_dc_enter;
    s_dc_enter = 0;
    return s_coop_p2 && coop_dc_is_player(p) ? p : MEM32(0x3E8D08);
}

/* sub_0008EE00 (event 0x48, a player walked out): the player whose action is taken away (was always player 1) */
uint32_t game_coop_dc_leave_player(uint32_t self, uint32_t ev)
{
    uint32_t p;
    if (!s_coop_p2)
        return MEM32(0x3E8D08);
    p = coop_dc_sender(ev);
    {   uint8_t *m = coop_dc_mask(self);
        if (m && p)
            *m &= (uint8_t)~coop_dc_bit(p);
        fprintf(stderr, "[COOP-DC] charge %08X: player %u walked out (still in range: %u)\n", (unsigned)self, (unsigned)coop_dc_bit(p),
                m ? (unsigned)*m : 0u);
    }
    return p ? p : MEM32(0x3E8D08);
}

/* sub_0008EE00 clears the "someone in range" byte (+0x40) when a player walks out; it stays 1 while the other player is still there,
 * so he can still press (the 0x4B guard sub_0008E0B0 reads it) */
uint8_t game_coop_dc_still_in(uint32_t self)
{
    uint8_t *m;
    if (!s_coop_p2)
        return 0;
    m = coop_dc_mask(self);
    return m && *m ? 1u : 0u;
}

/* sub_0008EE00 puts the walker-out into +0x84 and clears HIS "busy" flag (+0x1C0 bit 0x80000) to cancel a charge. When the other
 * player is the one charging, his flag is the one to clear, else he stays stuck with it */
uint32_t game_coop_dc_leave_fix(uint32_t self, uint32_t walker)
{
    uint32_t u;
    if (!s_coop_p2 || !coop_ptr(self))
        return walker;
    u = MEM32(self + 0x84u);
    return coop_dc_is_player(u) ? u : walker;
}

/* WEAPON SWAP (round 22): a gun on the ground ("Swap?", gen/recomp_0019.c sub_0009D040 in range / sub_0009CAA0 out of range) also
 * added and took its action on player 1 ([0x3E8D08]); its event carries the player like the charge's. Unknown sender = player 1. */
uint32_t game_coop_ev_player(uint32_t ev)
{
    static unsigned logs;
    uint32_t p;
    if (!s_coop_p2)
        return MEM32(0x3E8D08);
    p = coop_dc_sender(ev);
    if (logs < 40u) {
        logs++;
        fprintf(stderr, "[COOP-SWAP] event %08X -> player %u\n", (unsigned)ev, (unsigned)coop_dc_bit(p));
    }
    return p ? p : MEM32(0x3E8D08);
}

/* the charge is set or turned off: forget who is in range */
void game_coop_dc_reset(uint32_t self)
{
    uint8_t *m = coop_dc_mask(self);
    if (m)
        *m = 0;
}

/* sub_0008E2D0 (charge set): the player who set it (charge +0x84), else player 1 */
uint32_t game_coop_dc_user(uint32_t self)
{
    uint32_t p;
    if (!s_coop_p2 || !coop_ptr(self))
        return MEM32(0x3E8D08);
    p = MEM32(self + 0x84u);
    return coop_dc_is_player(p) ? p : MEM32(0x3E8D08);
}

/* the removal sites (sub_0008E270, sub_0008EAF0, sub_0008EBA0, sub_0008EC50) take the action from player 1; take it from player 2 too.
 * sub_000EEC30 looks the id up in his 16 slots and does nothing when it is not there. */
void game_coop_dc_drop(uint32_t player, uint32_t id)
{
    int ok;
    if (!s_coop_p2 || player == s_coop_p2)
        return;
    coop_call(0x00114260u, s_coop_p2, 1, id, 0, 0, &ok);
}

/* the HUD the charge's prompt/bar writes go to (was [0x51D65C], the HUD that happened to be current) */
uint32_t game_coop_dc_hud(uint32_t self, uint32_t ev)
{
    uint32_t p = 0, cam = 0;
    if (!s_coop_p2 || !coop_ptr(self))
        return MEM32(0x51D65C);
    if (coop_dc_is_player(MEM32(self + 0x84u)))
        p = MEM32(self + 0x84u);
    if (!p && ev)
        p = coop_dc_sender(ev);
    if (!p)
        p = coop_dc_last(self);
    if (p == s_coop_p2)
        cam = s_coop_cam2;
    else if (p)
        cam = MEM32(0x3E8CF8);
    return coop_ptr(cam) ? cam + 0x424u : MEM32(0x51D65C);
}

/* called by the single-player branch of the player factory (gen/recomp_0014.c loc_00081A07, marker COOP) */
void game_coop_spawn_p2(void)
{
    uint32_t sess, mem, obj, r, orig_count, i;
    int ok;
    if (!coop_mode())
        return;
    s_coop_p2 = 0;
    sess = MEM32(0x3888C0);
    if (!sess || !s_ed_level[0] || !strcmp(s_ed_level, "1_99"))     /* not the menu shell level */
        return;
    fprintf(stderr, "[COOP] level %s single-player factory done: session %08X count %u flags %02X\n", s_ed_level, (unsigned)sess,
            (unsigned)MEM8(sess + 0x1ED0), (unsigned)MEM8(sess + 0x1ED4));
    coop_dump("before");
    s_coop_p2 = 0;
    s_cg_p2v[0] = 0;
    coop_globals_scan();
    {   /* RECOMP_COOP_MP=1: the multiplayer player class (first try: its init crashed, the MP animation/avatar objects are not in a campaign level);
         * default: a second SINGLE-player class Player (sub_00081FA0, size 0x1530), whose resources the level has loaded for player 1 */
        const char *e = getenv("RECOMP_COOP_MP");
        int mp = e && *e == '1';
        mem = coop_call(0x00155010u, 0, 3, mp ? 0x3079F4u : 0x3079C4u, mp ? 0x1580u : 0x1530u, 0x400u, &ok);
        fprintf(stderr, "[COOP] alloc %s -> %08X ok %d\n", mp ? "0x1580 (MP class)" : "0x1530 (SP class)", (unsigned)mem, ok);
        if (!ok || !mem)
            return;
        obj = coop_call(mp ? 0x00121760u : 0x00081FA0u, mem, 0, 0, 0, 0, &ok);
        fprintf(stderr, "[COOP] player ctor -> %08X ok %d vt %08X\n", (unsigned)obj, ok, obj ? (unsigned)MEM32(obj) : 0u);
        if (!ok || !obj)
            return;
    }
    /* the player count byte decides the viewport mode inside sub_000847E0 and the split manager: 2 players */
    orig_count = MEM8(sess + 0x1ED0);
    MEM8(sess + 0x1ED0) = 2;
    coop_popup_dump("before player 2", MEM32(0x3E8CF8));
    {   /* MP class: its avatar (body + first-person arms) is chosen by the session slot value at +0x1E98 + slot*0x10 (an avatar definition hash);
         * a campaign level leaves it empty, so the class would look up nothing. Slot 1 = the American soldier (256BF40B). */
        const char *e = getenv("RECOMP_COOP_MP");
        if (e && *e == '1') {
            int k;
            fprintf(stderr, "[COOP-MP] session slot avatar values before: %08X %08X %08X %08X\n", (unsigned)MEM32(sess + 0x1E98u),
                    (unsigned)MEM32(sess + 0x1EA8u), (unsigned)MEM32(sess + 0x1EB8u), (unsigned)MEM32(sess + 0x1EC8u));
            MEM32(sess + 0x1EA8u) = 0x256BF40Bu;
            k = (int)MEM32(sess + 0x1EA8u);
            fprintf(stderr, "[COOP-MP] slot 1 avatar set to %08X\n", (unsigned)k);
        }
    }
    s_coop_building = 1;
    r = coop_call(0x000847E0u, 0, 2, obj, 1u, 0, &ok);
    s_coop_building = 0;
    {
        const char *e = getenv("RECOMP_COOP_MP");
        if (e && *e == '1') {
            uint32_t av = MEM32(obj + 0x1F0u);
            fprintf(stderr, "[COOP-MP] P2 +1F0 object %08X vt %08X +EC %08X; +1130 %08X +1150 %08X +1154 %08X\n", (unsigned)av,
                    av ? (unsigned)MEM32(av) : 0u, (av && MEM32(av)) ? (unsigned)MEM32(MEM32(av) + 0xECu) : 0u, (unsigned)MEM32(obj + 0x1130u),
                    (unsigned)MEM32(obj + 0x1150u), (unsigned)MEM32(obj + 0x1154u));
        }
    }
    MEM8(sess + 0x1ED0) = (uint8_t)orig_count;      /* the rest of the game (HUD, tutorial pop-ups) must keep seeing ONE player */
    fprintf(stderr, "[COOP] sub_000847E0(obj, 1) -> %08X ok %d\n", (unsigned)r, ok);
    coop_popup_dump("after player 2 (player 1)", MEM32(0x3E8CF8));
    coop_popup_dump("after player 2 (player 2)", MEM32(0x3E8CFC));
    if (!ok)
        return;
    coop_call(0x00131400u, 0, 1, obj + 0x30u, 0, 0, &ok);
    fprintf(stderr, "[COOP] register sub_00131400 ok %d\n", ok);
    if (!ok)
        return;
    coop_bind_pad();
    for (i = 0; i < 4; i++) {           /* the camera the setup made for him: the camera slot whose owner (+0x424) is his object */
        uint32_t c = MEM32(0x3E8CF8u + i * 4u);
        if (coop_ptr(c) && MEM32(c + 0x424u) == obj)
            s_coop_cam2 = c;
    }
    if (!s_coop_cam2)
        s_coop_cam2 = coop_find_cam(obj);
    fprintf(stderr, "[COOP] cameras: [0x3E8CF8] %08X %08X %08X %08X; player 1's camera %08X, player 2's camera %08X\n", (unsigned)MEM32(0x3E8CF8),
            (unsigned)MEM32(0x3E8CFC), (unsigned)MEM32(0x3E8D00), (unsigned)MEM32(0x3E8D04), (unsigned)coop_find_cam(MEM32(0x3E8D08)),
            (unsigned)s_coop_cam2);
    s_coop_p2 = obj;
    s_coop_t0 = GetTickCount();
    {   /* the per-frame update/draw function sub_00080B40 loops over the players (and draws every view) only when the session's multiplayer
         * flag (+0x1ED4 bit 4) is set; in a campaign level it draws player 1 alone. So the flag is raised for this level and taken back
         * when the next level file opens (game_coop_level_open). RECOMP_COOP_MPFLAG=0 keeps it off. */
        const char *e = getenv("RECOMP_COOP_MPFLAG");
        if (e && *e == '1') {
            MEM8(sess + 0x1ED4) = (uint8_t)(MEM8(sess + 0x1ED4) | 0x10);
            s_coop_flagged = 1;
        }
    }
    {   /* the split-screen manager (RECOMP_COOP_MGR=1): the game's own pop-ups then wait for a second player, so it is off by default */
        const char *e = getenv("RECOMP_COOP_MGR");
        if (e && *e == '1') {
            coop_call(0x00159310u, 0, 0, 0, 0, 0, &ok);
            fprintf(stderr, "[COOP] split-screen manager sub_00159310 ok %d\n", ok);
        }
    }
    coop_dump("after");
}

/* MP-BODY SPLICE test (RECOMP_COOP_MP=1 with mods\recomp\levelpatch\1_2_level_a.str.mp): does the multiplayer-class player 2 own an AvatarBody
 * (vtable 0x3157F0, ctor sub_000EB850)? 5 s and 30 s after it was made, scan the player object (+0..+0x1600, one level deeper) and log
 * [COOP-AVATAR] lines: the pointers to objects with a vtable in .rdata, and the AvatarBody ones marked. */
static void coop_avatar_probe(uint32_t pc)
{
    static DWORD next;
    static int n_scans;
    DWORD now = GetTickCount();
    uint32_t o, o2, tgt, vt, n = 0;
    if (!next)
        next = s_coop_t0 + 5000u;
    if (n_scans >= 2 || (int)(now - next) < 0)
        return;
    n_scans++;
    next = now + 25000u;
    fprintf(stderr, "[COOP-AVATAR] scan %d: player 2 %08X vtable %08X\n", n_scans, pc, MEM32(pc));
    for (o = 4; o < 0x1600; o += 4) {
        tgt = MEM32(pc + o);
        if (tgt < 0x80000000u || tgt >= 0x84000000u || (tgt & 3))
            continue;
        vt = MEM32(tgt);
        if (vt < 0x2FE5C0u || vt >= 0x3554C0u)
            continue;
        if (n < 160)
            fprintf(stderr, "[COOP-AVATAR]  +%04X -> %08X vt %08X%s\n", o, tgt, vt, vt == 0x3157F0u ? "  <== AvatarBody" : "");
        n++;
        for (o2 = 4; o2 < 0x200; o2 += 4) {
            uint32_t t2 = MEM32(tgt + o2);
            if (t2 < 0x80000000u || t2 >= 0x84000000u || (t2 & 3))
                continue;
            if (MEM32(t2) == 0x3157F0u)
                fprintf(stderr, "[COOP-AVATAR]     +%04X -> %08X +%03X -> %08X vt 003157F0  <== AvatarBody\n", o, tgt, o2, t2);
        }
    }
    fprintf(stderr, "[COOP-AVATAR] scan done, %u object pointers\n", n);
}

/* once per look update of player 1 (aim_inject_yaw): keeps player 2 beside player 1 for a few seconds and logs where both are */
void game_coop_frame(uint32_t p1)
{
    static DWORD last;
    static int tp = -1;
    uint32_t p2 = s_coop_p2;
    DWORD now = GetTickCount();
    static int dump_on = -1, f8_was;
    if (dump_on < 0) {
        const char *e = getenv("RECOMP_COOP_DUMP");
        dump_on = (e && *e == '1') || coop_mode();
    }
    if (!dump_on)
        return;
    if (!s_coop_viewdump && s_coop_lvl_t && now - s_coop_lvl_t > 3000u && MEM32(0x3E8D54) > 0) {   /* also in multiplayer: the ground truth for a split screen */
        s_coop_viewdump = 1;
        coop_dump_views();
    }
    if (!p2)
        return;
    {
        static int mp_class = -1;
        if (mp_class < 0) {
            const char *e = getenv("RECOMP_COOP_MP");
            mp_class = e && *e == '1';
        }
        if (mp_class)
            coop_avatar_probe(p2);
    }
    {   /* Both players' feet and yaw; each is drawn only in the partner's view. */
        extern void nv2a_coopbody_player(int i, int on, float x, float y, float z, float yaw);
        extern void game_coop_pose_feed(int slot, uint32_t pc);
        if (coop_split_on()) {
            game_coop_pose_feed(0, p1);
            game_coop_pose_feed(1, p2);
        }
        nv2a_coopbody_player(0, 1, MEMF(p1 + 0x90u), MEMF(p1 + 0x94u), MEMF(p1 + 0x98u), MEMF(p1 + 0x110u));
        nv2a_coopbody_player(1, 1, MEMF(p2 + 0x90u), MEMF(p2 + 0x94u), MEMF(p2 + 0x98u), MEMF(p2 + 0x110u));
    }
    if (MEM8(0x3C6600u + 0xBB4u) == 0xFF) {    /* the game emptied player 2's input slot again (pause menu, checkpoint): bind it again */
        static int rebinds;
        if (rebinds++ < 20)
            coop_bind_pad();
    }
    /* player 2's revives (+0x1440): the death handler sub_001177F0 revives while it is not 0 and otherwise runs the final-death path
     * (vcall +0xB8 = mission over), which crashed for player 2. Player 2 keeps at least 2, so he always revives. */
    if (MEM32(p2 + 0x1440u) < 2u)
        MEM32(p2 + 0x1440u) = 2;
    coop_globals_frame(now);
    coop_idx_log(now);
    coop_ailod_log(now);
    if (s_coop_cam2) {                  /* F8: split screen on/off (RECOMP_COOP_SPLIT=1), else player 2's camera full screen */
        int k = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (k && !f8_was) {
            static int split_wanted = -1;
            if (split_wanted < 0) {
                const char *e = getenv("RECOMP_COOP_SPLIT");
                split_wanted = e && *e == '1';
            }
            coop_split_on();                /* reads RECOMP_COOP_SPLIT once */
            if (split_wanted) {
                s_coop_split_dead = 0;
                s_coop_split = !s_coop_split;
                fprintf(stderr, "[COOP] F8: split screen %s\n", s_coop_split ? "on" : "off");
            } else {
                s_coop_swap = !s_coop_swap;
                fprintf(stderr, "[COOP] F8: the view is now player %d's (camera %08X)\n", s_coop_swap ? 2 : 1, (unsigned)(s_coop_swap ? s_coop_cam2 : 0));
            }
        }
        f8_was = k;
    }
    if (tp < 0) {
        const char *e = getenv("RECOMP_COOP_TP");
        tp = !(e && *e == '0');
    }
    if (tp && now - s_coop_t0 < 6000u) {
        MEMF(p2 + 0x90u) = MEMF(p1 + 0x90u) + 1.5f;
        MEMF(p2 + 0x94u) = MEMF(p1 + 0x94u);
        MEMF(p2 + 0x98u) = MEMF(p1 + 0x98u);
    }
    if (now - last > 2000u) {
        static int dumps;
        last = now;
        if (dumps++ < 3)
            coop_dump("tick");
        {   /* the input manager 0x3C6600: per game port the record's first byte (0xFF = not connected), the port->scheme map and live pad words;
             * and each player's controller list (players hold their controllers in a list at +0x14, node value at +8, controller port byte at +4) */
            uint32_t mgr = 0x3C6600u, pn, k;
            for (pn = 0; pn < 4; pn++) {
                uint32_t rec = mgr + pn * 0xBB4u;
                fprintf(stderr, "[INPUT] port %u rec0 %02X map %04X words", (unsigned)pn, (unsigned)MEM8(rec), (unsigned)MEM16(mgr + pn * 2u + 0x30C8u));
                for (k = 0; k < 8; k++)
                    fprintf(stderr, " %08X", (unsigned)MEM32(rec + 0x7Cu + k * 4u));
                fprintf(stderr, "\n");
            }
            for (pn = 0; pn < 2; pn++) {
                uint32_t pl = pn ? p2 : p1, node = MEM32(pl + 0x14u), n;
                fprintf(stderr, "[INPUT] player %u %08X list: count %u head %08X;", (unsigned)(pn + 1), (unsigned)pl, (unsigned)MEM32(pl + 4u), (unsigned)node);
                for (n = 0; n < 4 && coop_ptr(node); n++) {
                    uint32_t val = MEM32(node + 8u);
                    fprintf(stderr, " [node %08X val %08X port %02X vt %08X]", (unsigned)node, (unsigned)val,
                            coop_ptr(val) ? (unsigned)MEM8(val + 4u) : 0u, coop_ptr(val) ? (unsigned)MEM32(val) : 0u);
                    node = MEM32(node);
                }
                fprintf(stderr, "\n");
            }
        }
        fprintf(stderr, "[COOP] p1 %08X pos %.2f %.2f %.2f | p2 %08X pos %.2f %.2f %.2f (count %u)\n", (unsigned)p1, MEMF(p1 + 0x90u),
                MEMF(p1 + 0x94u), MEMF(p1 + 0x98u), (unsigned)p2, MEMF(p2 + 0x90u), MEMF(p2 + 0x94u), MEMF(p2 + 0x98u),
                (unsigned)MEM32(0x3E8D54));
    }
}
