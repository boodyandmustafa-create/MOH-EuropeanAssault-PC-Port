/**
 * Manual function overrides and ICALL diagnostics
 *
 * This file provides:
 *   - recomp_lookup_manual()  : intercept specific Xbox VAs with hand-written code
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *   - ICALL trace ring buffer  : globals used by the RECOMP_ICALL macro
 *
 * The recomp pipeline generates an auto-dispatch table (recomp_lookup) that
 * resolves most function addresses. recomp_lookup_manual() is called FIRST,
 * giving you a chance to override any function with a custom implementation.
 *
 * Common reasons to add manual overrides:
 *   - Trace a function to understand call flow (wrap the generated version)
 *   - Fix a function the lifter translated incorrectly
 *   - Stub out a function that crashes (return early, set eax to a safe value)
 *   - Redirect a function to a native implementation (e.g., skip CRT init)
 *   - Intercept D3D/audio calls for custom rendering or sound
 */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>
#include <stdint.h>
#include <stddef.h>   /* ptrdiff_t */
#include <math.h>

/* ── ICALL trace ring buffer ───────────────────────────────── */

/*
 * These globals are written by the RECOMP_ICALL macro (defined in
 * recomp_types.h) every time an indirect call is dispatched. When a
 * crash occurs, the VEH handler or recomp_icall_fail_log() can dump
 * the last 16 call targets to help you trace what happened.
 *
 * The runtime owns them: xbox_kernel defines all three in
 * src/kernel/xbox_memory_layout.c, and recomp_types.h declares them extern.
 * Declare, do not define -- a definition here as well is a duplicate symbol,
 * and a project copied from this template failed to link on all three:
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* ── Register state (defined in xbox_memory_layout.c) ──────── */

/* Thread-local in the runtime: a plain extern would name the TLS template,
 * not the calling thread's copy (see main.c). */
extern __declspec(thread) uint32_t g_eax, g_esp;
extern ptrdiff_t g_xbox_mem_offset;

/* ── Manual function overrides ─────────────────────────────── */

/*
 * Return a function pointer to override the given Xbox VA, or NULL
 * to fall through to the auto-generated dispatch table.
 *
 * This is called on every indirect call (RECOMP_ICALL) and every
 * direct call through the dispatch table, so keep it fast. A chain
 * of if-statements on uint32_t compiles to a simple comparison
 * sequence; for large override tables, consider a sorted array
 * with binary search.
 *
 * Examples of common override patterns:
 *
 *   // Trace wrapper: log entry/exit around the generated function
 *   extern void sub_00012345(void);
 *   static void traced_sub_00012345(void) {
 *       fprintf(stderr, "[TRACE] sub_00012345 entered, eax=0x%08X\n", g_eax);
 *       sub_00012345();
 *       fprintf(stderr, "[TRACE] sub_00012345 returned, eax=0x%08X\n", g_eax);
 *   }
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   static void stub_00067890(void) {
 *       g_eax = 0;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   static void fixed_sub_000ABCDE(void) {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t arg1 = g_ecx;
 *       uint32_t arg2 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *   }
 */
recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    /*
     * TODO: Add your overrides here. Examples:
     *
     * if (xbox_va == 0x00012345) return traced_sub_00012345;
     * if (xbox_va == 0x00067890) return stub_00067890;
     * if (xbox_va == 0x000ABCDE) return fixed_sub_000ABCDE;
     */

    /* HUD layout diagnostic (RECOMP_HUDDIAG=1, hud_diag.c): wrappers around the HUD draw functions. */
    {
        extern volatile int g_hud_diag_on;
        extern recomp_func_t hud_diag_lookup(uint32_t va);
        if (g_hud_diag_on) {
            recomp_func_t hd = hud_diag_lookup(xbox_va);
            if (hd)
                return hd;
        }
    }

    /* Customize HUD (hud_layout.c): wrappers around the HUD draw functions while any element is moved / resized. */
    {
        extern volatile long g_hud_layout_on;
        extern recomp_func_t hud_layout_lookup(uint32_t va);
        extern volatile long g_wpnicon_on;                     /* weapon_icon.c: a gun's pickup prompt is up */
        if (g_hud_layout_on || g_wpnicon_on) {
            recomp_func_t hl = hud_layout_lookup(xbox_va);
            if (hl)
                return hl;
        }
    }

    /* Missed by the disassembler; see game_patches.c. */
    extern void sub_001D68F0(void);
    if (xbox_va == 0x001D68F0u)
        return sub_001D68F0;

    /* The vblank callback, for RECOMP_60FPS; see game_patches.c. */
    extern void game_vblank_callback(void);
    if (xbox_va == 0x00013130u)
        return game_vblank_callback;

    (void)xbox_va;
    return (recomp_func_t)0;
}

/* ── ICALL failure logging ─────────────────────────────────── */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 */
void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);

    /* Dump last 16 call targets from the ring buffer */
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        int idx = (g_icall_trace_idx - 16 + i) & 15;
        if (g_icall_trace[idx])
            fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
    fflush(stderr);
}

/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) "
                    "(null or wild function pointer, at call #%llu)\n",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);
    {   /* where it was called from: the return address the call site pushed just before the check (esp is g_esp in generated code) */
        static int site_lines;
        uint32_t sp = g_esp;
        if (site_lines < 12 && sp >= 0x10000u && sp < 0x84000000u - 0x40u) {
            site_lines++;
            fprintf(stderr, "[ICALL]   site ret=%08X stack %08X %08X %08X %08X eax %08X\n",
                    (unsigned)*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + sp),
                    (unsigned)*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + sp + 4u),
                    (unsigned)*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + sp + 8u),
                    (unsigned)*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + sp + 12u),
                    (unsigned)*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + sp + 16u),
                    (unsigned)g_eax);
        }
    }
    fflush(stderr);
}

/* ── Untranslated instructions ───────────────────────────────────────────
 *
 * The lifter emits RECOMP_UNIMPL(text, va) at every instruction it has no
 * translation for, in place of the bare comment it used to leave. The
 * instruction is still a no-op; this only stops the omission being silent.
 * RECOMP_UNIMPL_TRAP=1 aborts at the first hit, at the guest address of the
 * cause rather than wherever the damage surfaces. */
#include <stdlib.h>

void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed;
    const char *trap = getenv("RECOMP_UNIMPL_TRAP");
    int stop = trap && *trap && *trap != '0';

    if (printed < 50 || stop) {
        printed++;
        fprintf(stderr,
                "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X"
                " (a no-op; set RECOMP_UNIMPL_TRAP=1 to stop here)\n",
                text, va);
        fflush(stderr);
    }
    if (stop) abort();
}

/* ── D3D fence semaphore ───────────────────────────────────── */

/* sub_002DE0C0 is XDK D3D_BlockOnTime: it spins until the GPU semaphore at
 * *(device + 0x30) reaches the fence. The pushbuffer executor only writes
 * BACK_END_WRITE_SEMAPHORE_RELEASE (0x1D70) once it is told where that
 * semaphore lives, so on the first wait hand it over
 * (docs/technical/d3d8ltcg-device-context.md). The device pointer is at
 * 0x002E9548. Needs RECOMP_PB_EXEC=1. */
void nv2a_pb_set_semaphore_target(uint32_t guest_va);

#define GAME_D3D_DEVICE_PTR 0x002E9548u

/* D3D's interrupt handler for software method 5, which BlockOnTime pushes
 * (NO_OPERATION 5) before sleeping on the device's event at +0x1DCC when the
 * GPU is far behind: the handler sets that event. Nothing raises GPU
 * interrupts here, so without this the title slept for good -- with the GPU
 * renderer the executor keeps up well enough that D3D takes that path, and
 * the level load hung in BlockOnResource. */
void nv2a_pb_set_swmethod_handler(void (*fn)(uint32_t param));
void xbox_KeSetEventGuest(uint32_t guest_va);
#define GAME_D3D_BUSY_EVENT 0x1DCCu

/* RECOMP_BLOCK_STATS=1: BlockOnTime (sub_002DE0C0) calls a second, how far
 * the GPU's time was behind D3D's at each, and how long the executor took
 * to reach the sw-method a sleeping one waits for (a full drain). */
extern uint64_t xbox_HostNowNs(void);
static int s_blk_stats = -1;
static volatile uint64_t s_blk_enter_ns;
static uint64_t s_blk_drain_ns, s_blk_t0, s_blk_gap;
static unsigned s_blk_calls, s_blk_signals, s_blk_gapmax;
/* who calls BlockOnTime: the three nearest return addresses on the guest stack, with calls / sleeps / drain time */
static struct { uint32_t k[3]; unsigned calls, slept; uint64_t drain_ns; } s_blk_tab[64];
static int s_blk_cur = -1, s_blk_n;

static void game_d3d_swmethod(uint32_t param)
{
    if ((param & 0x1Fu) == 5u) {
        uint32_t dev = *(volatile uint32_t *)((uintptr_t)0x002E9548u + g_xbox_mem_offset);
        if (s_blk_stats > 0 && s_blk_enter_ns) {
            uint64_t dn = xbox_HostNowNs() - s_blk_enter_ns;
            s_blk_drain_ns += dn;
            s_blk_enter_ns = 0;
            s_blk_signals++;
            if (s_blk_cur >= 0) {
                s_blk_tab[s_blk_cur].slept++;
                s_blk_tab[s_blk_cur].drain_ns += dn;
            }
        }
        if (dev)
            xbox_KeSetEventGuest(dev + GAME_D3D_BUSY_EVENT);
    }
}

/* D3D's pushbuffer ring (the commands the game writes for the GPU) is 512 KB by default
 * (sub_002D9CE0 stores 0x80000 at 0x2EBCEC, the kick size 0x8000 at 0x2EBCE8). A frame of ~1000 draws is
 * ~340 KB, so the game wraps onto commands the executor has not finished and sleeps for them
 * (BlockOnTime from sub_002DE230, ~1 ms, about every other frame). RECOMP_PUSHBUF_KB=<n> makes the ring
 * n KB (a power of two, 512..16384), allocated by the same code at device creation. */
uint32_t game_pushbuf_size(uint32_t def)
{
    const char *e = getenv("RECOMP_PUSHBUF_KB");
    unsigned kb = e ? (unsigned)strtoul(e, NULL, 0) : 0;
    if (kb >= 512 && kb <= 16384 && (kb & (kb - 1)) == 0) {
        fprintf(stderr, "[D3D] pushbuffer %u KB (the game's default %u KB)\n", kb, def / 1024);
        return kb * 1024u;
    }
    return def;
}

/* BlockOnResource (sub_002DE800 -> sub_002DE3F0) as the engine's render target switch (sub_001CDD70,
 * sub_001CD5C0) calls it: it waits until the executor has drained everything that used the surface, about
 * two full drains a frame (~12% of the frame). The executor is in order, so the GPU side needs no such
 * wait; RECOMP_SKIP_RT_WAIT=1 skips it at those three call sites (the caller is told by the return address).
 * Switch it off again if reflections / post effects show stale or torn pictures. */
int sub_002DE800_skip(void)
{
    static int on = -1;
    static unsigned skipped;
    uint32_t ret;
    if (on < 0) {
        const char *e = getenv("RECOMP_SKIP_RT_WAIT");
        on = e && *e == '1';
    }
    if (!on)
        return 0;
    ret = *(volatile uint32_t *)((uintptr_t)(uint32_t)g_esp + g_xbox_mem_offset);
    if (ret == 0x001CDDD7u || ret == 0x001CD6EEu || ret == 0x001CD7C9u) {
        if (++skipped == 1 || skipped % 100000 == 0)
            fprintf(stderr, "[RTWAIT] skipped %u waits\n", skipped);
        return 1;
    }
    return 0;
}

void sub_002DE0C0_enter(void)
{
    static int done;
    uint32_t dev, sem;

    if (s_blk_stats < 0)
        s_blk_stats = getenv("RECOMP_BLOCK_STATS") != NULL;
    if (s_blk_stats > 0 && done) {
        uint64_t now = xbox_HostNowNs();
        uint32_t d = *(volatile uint32_t *)((uintptr_t)GAME_D3D_DEVICE_PTR + g_xbox_mem_offset);
        uint32_t cur = *(volatile uint32_t *)((uintptr_t)(d + 0x2C) + g_xbox_mem_offset);
        uint32_t sv = *(volatile uint32_t *)((uintptr_t)(d + 0x30) + g_xbox_mem_offset);
        uint32_t gpu = *(volatile uint32_t *)((uintptr_t)sv + g_xbox_mem_offset);
        uint32_t gap = cur - gpu;
        s_blk_calls++;
        s_blk_gap += gap;
        if (gap > s_blk_gapmax)
            s_blk_gapmax = gap;
        s_blk_enter_ns = now;
        {   /* the caller chain: the first three code addresses on the stack */
            uint32_t k[3] = { 0, 0, 0 }, sp = (uint32_t)g_esp, i, nk = 0;
            int j;
            for (i = 0; i < 96 && nk < 3; i++) {
                uint32_t v = *(volatile uint32_t *)((uintptr_t)(sp + i * 4u) + g_xbox_mem_offset);
                if (v >= 0x00011000u && v < 0x002D8000u)
                    k[nk++] = v;
            }
            for (j = 0; j < s_blk_n; j++)
                if (!memcmp(s_blk_tab[j].k, k, sizeof k))
                    break;
            if (j == s_blk_n && s_blk_n < 64) {
                memcpy(s_blk_tab[j].k, k, sizeof k);
                s_blk_n++;
            }
            s_blk_cur = j < s_blk_n ? j : -1;
            if (s_blk_cur >= 0)
                s_blk_tab[s_blk_cur].calls++;
        }
        if (!s_blk_t0)
            s_blk_t0 = now;
        else if (now - s_blk_t0 >= 1000000000ull) {
            fprintf(stderr, "[BLOCK] 1 s: %u BlockOnTime, mean gap %.1f (max %u),"
                    " %u slept, mean drain %.2f ms, total %.1f ms\n",
                    s_blk_calls, s_blk_calls ? (double)s_blk_gap / s_blk_calls : 0.0,
                    s_blk_gapmax, s_blk_signals,
                    s_blk_signals ? s_blk_drain_ns / 1e6 / s_blk_signals : 0.0,
                    s_blk_drain_ns / 1e6);
            {   /* every 5th second: the callers that sleep the longest */
                static int sec;
                if (++sec % 5 == 0) {
                    int a, b, shown = 0;
                    for (a = 0; a < s_blk_n && shown < 6; a++) {
                        int best = -1;
                        for (b = 0; b < s_blk_n; b++)
                            if (s_blk_tab[b].calls && (best < 0 || s_blk_tab[b].drain_ns > s_blk_tab[best].drain_ns))
                                best = b;
                        if (best < 0)
                            break;
                        fprintf(stderr, "[BLOCKER] %08X <- %08X <- %08X : %u calls, %u slept, %.1f ms drained\n",
                                s_blk_tab[best].k[0], s_blk_tab[best].k[1], s_blk_tab[best].k[2],
                                s_blk_tab[best].calls, s_blk_tab[best].slept, s_blk_tab[best].drain_ns / 1e6);
                        s_blk_tab[best].calls = 0;
                        shown++;
                    }
                    memset(s_blk_tab, 0, sizeof s_blk_tab);
                    s_blk_n = 0;
                    s_blk_cur = -1;
                }
            }
            s_blk_calls = s_blk_signals = s_blk_gapmax = 0;
            s_blk_gap = s_blk_drain_ns = 0;
            s_blk_t0 = now;
        }
    }
    if (done)
        return;
    dev = *(volatile uint32_t *)((uintptr_t)GAME_D3D_DEVICE_PTR + g_xbox_mem_offset);
    if (!dev)
        return;
    sem = *(volatile uint32_t *)((uintptr_t)(dev + 0x30) + g_xbox_mem_offset);
    if (!sem)
        return;
    nv2a_pb_set_semaphore_target(sem);
    nv2a_pb_set_swmethod_handler(game_d3d_swmethod);
    done = 1;
    fprintf(stderr, "[D3D] GPU semaphore at 0x%08X (device 0x%08X)\n", sem, dev);
}

/* ── DirectSound stream flush ──────────────────────────────── */

/* Before loading a level, sub_00196467 flushes the menu music stream
 * (IDirectSoundStream_FlushEx, sub_002ECCBF) and spins on GetStatus until
 * DSSTREAMSTATUS_PLAYING clears. Status comes from sub_002F15BD (CMcpxStream
 * in ecx), which reads the voice state word at +0x12: the flush asks the APU
 * to stop the voice, and only the APU's voice-stopped notification moves that
 * word on. The emulated APU never sends it, so the campaign never loads.
 *
 * Remember the stream FlushEx was called on. If it still reads as active
 * DS_STOP_GRACE_MS later, clear the active/stopping bits the way the
 * notification would. Only inside DS_STOP_WINDOW_MS after the flush, so a
 * stream the title starts again later is left alone. Entry hooks, not
 * overrides: overriding these functions changed codegen elsewhere and broke
 * boot. */
#include <windows.h>

/* RECOMP_DEV_KEYS=1 (dev launchers only) turns on the developer hotkeys: End / Pause marks, the [ ] corpse detail keys,
 * and in the toolkit F2..F9 / F12. A player build ignores all of them. */
int game_dev_keys(void)
{
#ifdef RECOMP_DEV_BUILD                             /* CMake option RECOMP_DEV_BUILD: the published game has no developer keys at all */
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("RECOMP_DEV_KEYS");
        v = (e && *e && *e != '0') ? 1 : 0;
    }
    return v;
#else
    return 0;
#endif
}

extern __declspec(thread) uint32_t g_ecx;

#define GUEST16(va) (*(volatile uint16_t *)((uintptr_t)(uint32_t)(va) + g_xbox_mem_offset))
#define GUEST32(va) (*(volatile uint32_t *)((uintptr_t)(uint32_t)(va) + g_xbox_mem_offset))
#define GUEST8(va)  (*(volatile uint8_t *)((uintptr_t)(uint32_t)(va) + g_xbox_mem_offset))
#define DS_STOP_GRACE_MS   500u
#define DS_STOP_WINDOW_MS 3000u

static volatile uint32_t s_flush_mcpx;     /* CMcpxStream of the last flush */
static volatile DWORD s_flush_tick;

/* Camera projection setup: this = camera, (fov, aspect, near, far) floats at
 * esp+4... The game calls it from the view update (return 0x18E2D2) a few times
 * every frame with different fovs (world, then a narrower one for the weapon,
 * then the world again), so each call position in the frame is tracked on its
 * own. RECOMP_FOV=<deg> widens the view, RECOMP_FAR_MULT the far plane,
 * RECOMP_FOV_BLEND_MS eases the jumps the game makes (scopes), 0 = off. */
#define FOV_ROLES 16 /* world, weapon and restore per player, plus auxiliary views */
typedef struct {
    float to, from, cur;                /* the game's own fov (degrees): target, blend start, shown */
    float wide;                         /* what was written into the camera's fov field last */
    double t0;
} FovRole;
static FovRole s_fovrole[FOV_ROLES];

extern volatile uint32_t g_game_frames;
extern volatile LONG g_mkb_fov_steps;       /* F6 / F7 presses (mkb_input.c) */

static double fov_now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

#define FOV_PI 3.14159265358979
#define FOV_TAN(deg) tan((double)(deg) * FOV_PI / 360.0)
#define FOV_ATAN(t)  ((float)(2.0 * atan(t) * 180.0 / FOV_PI))

static uint32_t s_last_ret;
static float s_last_in, s_last_out;

static float guest_f(uint32_t va)
{
    float f;
    uint32_t w = GUEST32(va);
    memcpy(&f, &w, 4);
    return f;
}

static void guest_set_f(uint32_t va, float f)
{
    uint32_t w;
    memcpy(&w, &f, 4);
    GUEST32(va) = w;
}

static int s_fov_on = -1;                   /* RECOMP_FOV_LOG=1 */
static float s_ads_fov;                     /* the aiming view (iron sights), 0 = the same as the normal one */
static float s_want_fov = -1.0f, s_far_mult = 1.0f, s_blend_ms = 160.0f;
static int s_fov_mode = 2;                  /* 2: widen the half angles where the game sets them; 1: rewrite the camera's fov field each view update; 0: only the projection call's argument (RECOMP_FOV_INPLACE) */

/* Settings from the launcher / fov_saved.txt, and the F6 / F7 steps. */
static void fov_poll(void)
{
    LONG steps;
    if (s_want_fov < 0.0f) {
        const char *e = getenv("RECOMP_FOV"), *f = getenv("RECOMP_FAR_MULT"), *b = getenv("RECOMP_FOV_BLEND_MS");
        const char *l = getenv("RECOMP_FOV_LOG"), *p = getenv("RECOMP_FOV_INPLACE");
        s_want_fov = e ? (float)atof(e) : 0.0f;        /* degrees for the normal view (the game's own is 70) */
        s_far_mult = f ? (float)atof(f) : 1.0f;
        if (b) s_blend_ms = (float)atof(b);
        s_fov_on = l && *l == '1';
        if (p && (*p == '0' || *p == '1')) s_fov_mode = *p - '0';
        if (s_want_fov != 0.0f && (s_want_fov < 30.0f || s_want_fov > 150.0f)) s_want_fov = 0.0f;
        if (s_far_mult < 1.0f || s_far_mult > 50.0f) s_far_mult = 1.0f;
        if (s_blend_ms < 0.0f || s_blend_ms > 2000.0f) s_blend_ms = 160.0f;
        {   /* the value chosen in the last session (F6/F7) wins over the launcher's */
            FILE *fp = fopen("fov_saved.txt", "r");
            float v;
            if (fp) {
                if (fscanf(fp, "%f", &v) == 1 && v >= 50.0f && v <= 140.0f)
                    s_want_fov = v;
                fclose(fp);
            }
            fp = fopen("ads_fov_saved.txt", "r");           /* the aiming view: not there = the same as the normal one */
            if (fp) {
                if (fscanf(fp, "%f", &v) == 1 && v >= 50.0f && v <= 140.0f)
                    s_ads_fov = v;
                fclose(fp);
            }
        }
    }
    {   /* RECOMP_FOV_WWATCH_VA=0x8xxxxxxx: who writes that guest dword (armed at the first view setup) */
        static int armed;
        const char *w = getenv("RECOMP_FOV_WWATCH_VA");
        if (!armed && w && *w) {
            extern int xbox_WatchArmAt(uint32_t va, unsigned max_reports, int reads);
            armed = 1;
            xbox_WatchArmAt((uint32_t)strtoul(w, NULL, 0), 300, 0);
        }
    }
    steps = InterlockedExchange(&g_mkb_fov_steps, 0);
    if (steps) {                                /* F6 / F7: 5 degrees a step */
        float v = (s_want_fov != 0.0f ? s_want_fov : 70.0f) + 5.0f * (float)steps;
        FILE *fp;
        s_want_fov = v < 50.0f ? 50.0f : v > 140.0f ? 140.0f : v;
        fprintf(stderr, "[FOV] field of view now %.0f\n", s_want_fov);
        fp = fopen("fov_saved.txt", "w");
        if (fp) {
            fprintf(fp, "%.0f\n", s_want_fov);
            fclose(fp);
        }
    }
}

/* For the settings menu: the field of view in degrees (70 = the game's own), and a new one. */
float game_fov_get(void)
{
    fov_poll();
    return s_want_fov != 0.0f ? s_want_fov : 70.0f;
}

void game_fov_set(float v)
{
    FILE *fp;
    fov_poll();
    s_want_fov = v < 50.0f ? 50.0f : v > 140.0f ? 140.0f : v;
    fprintf(stderr, "[FOV] field of view now %.0f (settings menu)\n", s_want_fov);
    fp = fopen("fov_saved.txt", "w");
    if (fp) {
        fprintf(fp, "%.0f\n", s_want_fov);
        fclose(fp);
    }
}

/* The field of view while aiming down iron sights (scopes keep the game's own view). */
float game_ads_fov_get(void)
{
    fov_poll();
    return s_ads_fov != 0.0f ? s_ads_fov : game_fov_get();
}

void game_ads_fov_set(float v)
{
    FILE *fp;
    fov_poll();
    s_ads_fov = v < 50.0f ? 50.0f : v > 140.0f ? 140.0f : v;
    fprintf(stderr, "[FOV] aiming field of view now %.0f (settings menu)\n", s_ads_fov);
    fp = fopen("ads_fov_saved.txt", "w");
    if (fp) {
        fprintf(fp, "%.0f\n", s_ads_fov);
        fclose(fp);
    }
}

/* One game frame's length in ms, a running average measured where the view is set each frame. */
static double s_frame_ms, s_frame_mark;
static void fov_frame_clock(void)
{
    double t = fov_now_ms(), d;
    if (s_frame_mark > 0.0 && (d = t - s_frame_mark) > 0.5 && d < 500.0)
        s_frame_ms = s_frame_ms > 0.0 ? s_frame_ms * 0.9 + d * 0.1 : d;
    s_frame_mark = t;
}

/* How long a jump is eased: RECOMP_FOV_BLEND_MS, but at least 8 game frames, so at 30 fps a scope jump shows about
 * 8 steps instead of 5 (5 steps read as a cut). Capped at 400 ms. From 60 fps up it stays RECOMP_FOV_BLEND_MS. */
static double fov_blend_span(void)
{
    double span = s_blend_ms;
    if (s_frame_ms * 8.0 > span)
        span = s_frame_ms * 8.0;
    return span > 400.0 ? 400.0 : span;
}

static float s_zoom_cur;            /* SCOPE ZOOM, defined below */
static int scope_up(void);
static int online_sights(void)
{
    extern int netplay_view, netplay_aiming(unsigned);
    return netplay_view>0 && netplay_aiming((unsigned)netplay_view-1);
}

int game_held_weapon_scoped(void);

/* Separate fields of view: the normal one (s_want_fov, hip), the aiming one (s_ads_fov, iron sights; 0 = same as the normal
 * one) and the scope (the game's own, untouched). Each is a multiplier on tan(half angle) against the game's own 70 degrees.
 * Where the game is between them is read from its own fov: q = tan(g/2) / tan(hip/2), 1 at the hip, smaller while it zooms in. */
static double s_fov_lk;                    /* ln of the multiplier in use, eased */
static double s_fov_k_t;
static float s_hip_g = 0.0f, s_q_end = 0.61f;   /* the game's resting fov; q at the end of an iron sight zoom (learned) */
static int s_scope_latch;

/* third person has its own two (F1 rows; 0 = the same as first person) */
static float s_tp_fov, s_tp_adsfov;
static float s_fov_out0;                    /* see view_fov_drawn */
static int tp_active(void);

static void fov_k_update(const FovRole *r, double now)
{
    extern volatile int g_mkb_aim_held;
    static float last_g;
    static int stable;
    float g = r->to;
    int tp = tp_active();
    float fn = tp && s_tp_fov != 0.0f ? s_tp_fov : s_want_fov != 0.0f ? s_want_fov : 70.0f;
    float fa = tp && s_tp_adsfov != 0.0f ? s_tp_adsfov : s_ads_fov != 0.0f ? s_ads_fov : s_want_fov != 0.0f ? s_want_fov : 70.0f;
    double kn = FOV_TAN(fn) / FOV_TAN(70.0);
    double ka = FOV_TAN(fa) / FOV_TAN(70.0);
    double q, lt, dt;
    stable = fabsf(g - last_g) < 0.01f ? stable + 1 : 0;
    last_g = g;
    if (s_hip_g <= 0.0f || (!g_mkb_aim_held && !s_scope_latch && (g >= s_hip_g || stable >= 20)))
        s_hip_g = g;                                /* the game's resting view (86 at 16:9, 70 at 4:3) */
    q = FOV_TAN(g) / FOV_TAN(s_hip_g);
    if (q >= 0.98)
        s_scope_latch = 0;
    else if (!s_scope_latch && g_mkb_aim_held && q < 0.95 && game_held_weapon_scoped())
        s_scope_latch = 1;                          /* a sniper's scope is up: the game's own view */
    if (s_scope_latch) {
        lt = 0.0;
    } else {
        double p;
        if (g_mkb_aim_held && stable >= 12 && q < 0.9)
            s_q_end = (float)q;                     /* the iron sight zoom has settled: that is its end */
        p = (1.0 - q) / (1.0 - (double)s_q_end);
        p = p < 0.0 ? 0.0 : p > 1.0 ? 1.0 : p;
        lt = log(kn) + (log(ka) - log(kn)) * p;
    }
    dt = now - s_fov_k_t;
    if (s_fov_k_t == 0.0 || dt > 500.0)
        s_fov_lk = lt;
    else
        s_fov_lk += (lt - s_fov_lk) * (1.0 - exp(-dt / 60.0));
    s_fov_k_t = now;
}

/* The game's fov for one call position -> the fov to use: eases jumps, then widens. */
static float fov_step(FovRole *r, float a1, double now)
{
    if (r->cur <= 0.0f) {
        r->cur = r->from = r->to = a1;
    } else if (a1 != r->to) {
        /* small steps are the game's own ramp and are followed as they are; a jump is eased */
        if (s_blend_ms > 0.0f && fabsf(a1 - r->to) > 3.0f) {
            r->from = r->cur;
            r->t0 = now;
        } else {
            r->from = a1;
        }
        r->to = a1;
    }
    if (r->from != r->to) {
        /* ease in zoom space (tan of the half angle): equal steps feel like a steady zoom */
        double u = (now - r->t0) / fov_blend_span(), t0, t1;
        if (u >= 1.0) {
            u = 1.0;
            r->from = r->to;
        }
        u = u * u * (3.0 - 2.0 * u);
        t0 = FOV_TAN(r->from);
        t1 = FOV_TAN(r->to);
        r->cur = FOV_ATAN(t0 + (t1 - t0) * u);
    } else {
        r->cur = a1;
    }
    a1 = r->cur;
    if (s_zoom_cur != 1.0f && scope_up() && fabsf(r->to - s_fovrole[0].to) < 1.0f)
        a1 = FOV_ATAN(FOV_TAN(a1) * s_zoom_cur);        /* SCOPE ZOOM */
    if (s_want_fov != 0.0f || s_ads_fov != 0.0f || s_tp_fov != 0.0f || s_tp_adsfov != 0.0f) {
        /* the multiplier is set once a frame, by the world view (the first call), and kept for the other calls */
        if (r == &s_fovrole[0] || s_fov_k_t == 0.0)
            fov_k_update(&s_fovrole[0], now);
        a1 = FOV_ATAN(FOV_TAN(a1) * exp(s_fov_lk));
    }
    if (r == &s_fovrole[0])
        s_fov_out0 = a1;
    return a1;
}

/* The game's own world fov (degrees) of the last view update: about 70 normally, much smaller in a scope. */
float game_view_fov_deg(void) { return s_fovrole[0].to; }
/* the world view's field of view as it is drawn now (eased and widened), degrees */
static float view_fov_drawn(void) { return s_fov_out0 > 1.0f ? s_fov_out0 : s_fovrole[0].to; }

/* SCOPE ZOOM (new in 0.9.1): while a scope is up (the game's world fov under 45 degrees) the mouse wheel / numpad + and -
 * change the zoom on top of the game's own scope. s_zoom_tgt multiplies tan(half angle): 1 = the scope as the game made it,
 * smaller = closer. Reset when the scope closes. The mouse turns slower in proportion (game_zoom_scale), so the picture
 * moves the same on screen. Costs nothing: a few float operations per frame. */
extern volatile LONG g_mkb_zoom_steps;
static float s_zoom_tgt = 1.0f, s_zoom_cur = 1.0f;
extern volatile int g_mkb_scoped;
int game_held_weapon_scoped(void);
/* A scope is up when the game's fov is under 60, or (a level's first scope, before any zoom: the game opens it at the iron
 * sights' 68 degrees) when Aim is held with a sniper in the hands and the fov has settled under 70. */
static int scope_up(void)
{
    float to = s_fovrole[0].to;
    extern volatile int g_mkb_aim_held;
    if (to > 1.0f && to < 60.0f)
        return 1;
    return (g_mkb_aim_held || online_sights()) && to >= 60.0f && to < 70.0f && game_held_weapon_scoped();
}
int game_scope_up(void) { return scope_up(); }
float game_zoom_scale(void) { return scope_up() ? s_zoom_cur : 1.0f; }
extern volatile unsigned g_mkb_last_btn;
static void zoom_frame(void)
{
    LONG st = InterlockedExchange(&g_mkb_zoom_steps, 0);
    g_mkb_scoped = scope_up();
    {   extern volatile int g_mkb_sniper_scoped;    /* HOLD BREATH: a sniper's scope is up (R3 / the breath key steady the aim) */
        int game_held_weapon_sniper(void);
        g_mkb_sniper_scoped = g_mkb_scoped && game_held_weapon_sniper();
    }
    {   extern volatile int g_mkb_gren_held;        /* GRENADE MACRO: is a grenade in the hands (1) / a gun (0) / not known (-1) */
        extern volatile unsigned g_mkb_held_weapon; /* ... and which weapon object is held (0 = not known), to bring the gun back after the throw */
        int game_held_weapon_grenade(void);
        unsigned game_held_weapon_obj(void);
        g_mkb_gren_held = game_held_weapon_grenade();
        g_mkb_held_weapon = game_held_weapon_obj();
    }
    {   /* ZOOMPROBE: while a scope is up, every change of the game's own fov with the pad / key state at that moment */
        static float last;
        static unsigned n;
        float to = s_fovrole[0].to;
        if (to > 1.0f && to < 45.0f && fabsf(to - last) > 0.05f && n < 300) {
            n++;
            fprintf(stderr, "[ZOOMPROBE] game fov %.2f -> %.2f buttons %06X\n", (double)last, (double)to, g_mkb_last_btn);
        }
        last = to;
    }
    {   /* SCOPEDIAG: the four fov roles while the Aim button is held (what the game's fov is when a scope opens, before any zoom) */
        extern volatile int g_mkb_aim_held;
        static float lr[FOV_ROLES];
        static int was_aim;
        static unsigned n;
        int aim = g_mkb_aim_held, k, ch = aim != was_aim;
        for (k = 0; k < FOV_ROLES; k++)
            if (fabsf(s_fovrole[k].to - lr[k]) > 0.05f)
                ch = 1;
        if ((aim || was_aim) && ch && n < 400) {
            n++;
            fprintf(stderr, "[SCOPEDIAG] aim=%d scope_up=%d roles %.2f %.2f %.2f %.2f\n", aim, scope_up(),
                    (double)s_fovrole[0].to, (double)s_fovrole[1].to, (double)s_fovrole[2].to, (double)s_fovrole[3].to);
        }
        was_aim = aim;
        for (k = 0; k < FOV_ROLES; k++)
            lr[k] = s_fovrole[k].to;
    }
    if (!scope_up()) {
        s_zoom_tgt = s_zoom_cur = 1.0f;
        return;
    }
    if (st) {
        s_zoom_tgt *= (float)pow(st > 0 ? 0.8 : 1.25, (double)(st > 0 ? st : -st));
        s_zoom_tgt = s_zoom_tgt < 0.3f ? 0.3f : s_zoom_tgt > 1.6f ? 1.6f : s_zoom_tgt;
    }
    {
        float k = (float)(s_frame_ms / 90.0);       /* about a tenth of a second to settle */
        s_zoom_cur += (s_zoom_tgt - s_zoom_cur) * (k > 1.0f ? 1.0f : k);
    }
}

static FovRole *fov_next_role(void)
{
    static uint32_t frame = 0xFFFFFFFFu;
    static int calls;
    FovRole *r;
    if (g_game_frames != frame) {
        frame = g_game_frames;
        calls = 0;
        fov_frame_clock();
        zoom_frame();
    }
    /* Each frame starts with N world views followed by weapon and restore
     * calls for each rendered viewport (only one during online play). Keep slot zero local for scope input. */
    extern int netplay_player, netplay_seats;
    int index=calls;
    if (netplay_player>1 && netplay_player<=netplay_seats && calls<netplay_seats) {
        if (calls==netplay_player-1) index=0;
        else if (!calls) index=netplay_player-1;
    }
    r = &s_fovrole[index < FOV_ROLES ? index : FOV_ROLES - 1];
    calls++;
    return r;
}

/* sub_0018B480(this = camera params, halfH, halfV): the one place the view angle is set. It stores both
 * half angles' tangents (+0xB8, +0xBC) and the full angles (+0xC0, +0xC4), and the game's visibility tests
 * for characters and other objects read those. Widening the two half angles here (same zoom ratio against
 * the 70 degree view as before) makes every reader see the new view; jumps are eased per call position. */
static void draw_poll(void);

/* ULTRAWIDE (RECOMP_ASPECT, nv2a_gpu.c): how much wider the player's view is than the game's own 16:9 one, for a view whose
 * aspect (tan h / tan v) the game made 16:9. 1 for everything else, and while a menu is up (the picture is then 16:9).
 * Also tells the presenters the shape of the picture of this frame. */
extern float recomp_wide_target(void);
extern void recomp_wide_frame(float asp);
extern void recomp_wide_set_gate(int (*gate)(void));
extern int recomp_menu_up(void);
static int wide_gate(void) { return !recomp_menu_up(); }
static float wide_view_factor(float game_aspect)
{
    static int reg;
    float t;
    if (!reg) {
        reg = 1;
        recomp_wide_set_gate(wide_gate);
    }
    t = recomp_wide_target();
    if (recomp_menu_up() || game_aspect < 1.70f || game_aspect > 1.85f) {
        recomp_wide_frame(0.0f);
        return 1.0f;
    }
    if (t <= 0.0f) {                            /* plain widescreen gameplay: still marked, so the HUD proportions option knows */
        recomp_wide_frame(game_aspect);
        return 1.0f;
    }
    recomp_wide_frame(t);
    return t / game_aspect;
}

/* WEAPON LIGHTING: 1 while the game thread is between the weapon pass's view updates (0xF463F .. 0xF46DD, see gun_sway_view). */
static int s_wp_in_pass;
extern void nv2a_gpu_weapon_view(float tan_h, float tan_v);
extern void nv2a_gpu_world_view(float tan_h, float tan_v);
extern void nv2a_gpu_ao_proj(const float *m);
int gib_any(void);                                  /* gibs.c: its pieces need the projection too, with every effect off */
extern void nv2a_gpu_cs_cam(const float *m);
extern void nv2a_gpu_cs_pos(const float *eye, const float *t);
extern int nv2a_gpu_ao_level(void);
extern int nv2a_gpu_weapon_level(void);
extern void nv2a_gpu_weapon_clean(void);
extern void nv2a_gpu_weapon_blood_color(float r, float g, float b);
extern void nv2a_gpu_weapon_aim(float f);
static void game_blood_main_rgb(float rgb[3]);             /* the Blood colour setting's main colour, 0..1 (defined with the colour code) */

/* The local viewport expands before the first synchronized snapshot.
 * Correct its half angles on that first call, even during round entry.
 * Only the USA two-player camera uses a double-width projection. */
extern int netplay_render_view(void);
static int online_camera_projection(int view, float *h, float *v)
{
    if (!view || !(*h>.01f && *h<1.45f && *v>.01f && *v<1.45f)) return 0;
    float ratio=tanf(*h)/tanf(*v);
    if (!(ratio>3.45f && ratio<3.65f)) return 0;
    float raw=atanf(tanf(*h)*.75f)*114.591559f;
    if (fabsf(raw-90.f)<.01f) raw=70.f;
    else if (fabsf(raw-67.5f)<.01f) raw=52.5f;
    float horizontal=tanf(raw*.00872664626f)*(4.f/3.f);
    *h=atanf(horizontal);
    *v=atanf(horizontal*(9.f/16.f));
    return 1;
}

static int s_wv_first;                                      /* this call of sub_0018B480 is the frame's first non-weapon one (the world view) */
void sub_0018B480_enter(void)
{
    float h, v, tanh_, tanv, deg, wide, s;
    FovRole *r;
    double now;
    fov_poll();
    draw_poll();
    h = guest_f(g_esp + 4);
    v = guest_f(g_esp + 8);
    if (online_camera_projection(netplay_render_view(), &h, &v)) {
        guest_set_f(g_esp+4,h);
        guest_set_f(g_esp+8,v);
    } else
    /* The weapon pass temporarily replaces the world lens with a narrower
     * native angle. Read this camera's current full angles before that write,
     * including zoom, and pass the same half angles to lighting and rendering. */
    {
        extern int game_coop_split_active(void);
        extern int game_coop_camera_angle(uint32_t);
        uint32_t ret = GUEST32(g_esp);
        if ((ret == 0x0018B800u || ret == 0x0018B833u) && game_coop_split_active()) {
            uint32_t caller = GUEST32(g_esp + 0x10u);
            uint32_t cam = (uint32_t)g_ecx;
            if ((caller == 0x000F4624u || caller == 0x000F4765u) && game_coop_camera_angle(cam)) {
                float wh = guest_f(cam + 0xC0u) * 0.5f;
                float wv = guest_f(cam + 0xC4u) * 0.5f;
                if (wh > 0.01f && wh < 1.45f && wv > 0.01f && wv < 1.45f) {
                    h = wh;
                    v = wv;
                    guest_set_f(g_esp + 4, h);
                    guest_set_f(g_esp + 8, v);
                }
            }
        }
    }
    if (s_wp_in_pass && h > 0.01f && h < 1.45f && v > 0.01f && v < 1.45f)
        nv2a_gpu_weapon_view(tanf(h), tanf(v));  /* the weapon lighting needs the weapon pass's own view cone (widened below when it is) */
    {   /* the game sets the view angle two or three times a frame: the world (first), a narrower second view, the weapon pass. Only the first call that is not the weapon pass is the world: the sky, the AO and the parallax read its angles and rotation */
        static uint32_t wfirst = 0xFFFFFFFFu;
        s_wv_first = 0;
        if (!s_wp_in_pass && g_game_frames != wfirst) { wfirst = g_game_frames; s_wv_first = 1; }
    }
    if (!s_wp_in_pass && s_wv_first && h > 0.01f && h < 1.45f && v > 0.01f && v < 1.45f) {   /* the world view: ambient occlusion needs the projection and the view cone whatever the fov mode */
        float th = tanf(h), tv = tanf(v);
        if (tv > 0.0f && th / tv > 1.2f && th / tv < 2.5f) {
            if (s_fov_mode != 2)
                nv2a_gpu_world_view(th, tv);            /* mode 2 reports the widened one below */
            if (nv2a_gpu_ao_level() > 0 || nv2a_gpu_weapon_level() > 0 || gib_any()) {
                float pm[16];
                int q;
                for (q = 0; q < 16; q++)
                    pm[q] = guest_f((uint32_t)g_ecx + 0x110u + 4u * (uint32_t)q);   /* params + 0x110: the projection matrix (freecam notes) */
                nv2a_gpu_ao_proj(pm);
                for (q = 0; q < 12; q++)
                    pm[q] = guest_f((uint32_t)g_ecx + 0xD0u + 4u * (uint32_t)q);    /* the camera's rotation (rows of four: world axis x camera right / up / forward): the contact shadows' world light */
                nv2a_gpu_cs_cam(pm);
                {   /* the eye in the world (params + 0x60) and the matrix's view translation (params + 0x100): the wet world's ripples stay where they are */
                    float eye[3], tr[3];
                    for (q = 0; q < 3; q++) {
                        eye[q] = guest_f((uint32_t)g_ecx + 0x60u + 4u * (uint32_t)q);
                        tr[q] = guest_f((uint32_t)g_ecx + 0x100u + 4u * (uint32_t)q);
                    }
                    nv2a_gpu_cs_pos(eye, tr);
                }
            }
        }
    }
    {   /* Split cameras use independent horizontal angles. */
        /*
         * [COOP-FOV] logs who sets which camera's angle (sub_0018B780 pushes ecx, makes 8 bytes, calls: its caller is at esp + 0x10) */
        int game_coop_split_active(void);
        void game_coop_fov_call(uint32_t cam, uint32_t ret, uint32_t caller, float h, float v);
        if (game_coop_split_active()) {
            uint32_t ret = GUEST32(g_esp);
            uint32_t caller = (ret == 0x0018B800u || ret == 0x0018B833u) ? GUEST32(g_esp + 0x10u) : ret;
            extern int game_coop_camera_angle(uint32_t);
            /* Both world update and post-weapon restore read the native player angle.
             * Scale its tangent so aiming retains the original zoom ratio. */
            if ((caller == 0x0011CE22u || caller == 0x000F46C2u || caller == 0x000F4802u) && h > 0 && h < 1.45f && v > 0 && v < 1.45f) {
                int angle = game_coop_camera_angle((uint32_t)g_ecx);
                if (angle) {
                    float scale = tanf(angle * 0.00872664626f) / 0.93361005f;
                    h = atanf(tanf(h)*scale);
                    v = atanf(tanf(v)*scale);
                    guest_set_f(g_esp+4,h);
                    guest_set_f(g_esp+8,v);
                }
            }
            game_coop_fov_call((uint32_t)g_ecx, ret, caller, h, v);
            return;
        }
    }
    if (s_fov_mode != 2)
        return;
    if (!(h > 0.01f && h < 1.45f && v > 0.01f && v < 1.45f))
        return;
    tanh_ = (float)tan((double)h);
    tanv = (float)tan((double)v);
    if (!(tanv > 0.0f && tanh_ / tanv > 1.2f && tanh_ / tanv < 2.5f))
        return;                                 /* not the player's wide-screen view (the other cameras are square) */
    {   /* RECOMP_FOV_RWATCH=pfov:<hexoff>: who reads the camera params' view angle fields (use RECOMP_WATCH_RLEN=16 with pfov:B8) */
        static uint32_t armed3, seen_this[16], done3;
        static int seen_n[16], nthis;
        const char *w = getenv("RECOMP_FOV_RWATCH");
        if (w && !strncmp(w, "pfov:", 5)) {
            extern int xbox_WatchArmAt(uint32_t va, unsigned max_reports, int reads);
            extern void xbox_WatchDisarm(void);
            uint32_t self = (uint32_t)g_ecx, off = (uint32_t)strtoul(w + 5, NULL, 16);
            int k;
            for (k = 0; k < nthis && seen_this[k] != self; k++) ;
            if (k == nthis && nthis < 16)
                seen_this[nthis++] = self;
            if (k < 16)
                seen_n[k]++;
            /* follow the camera that lives longest: re-arm on a params object once it has been seen 600 times */
            if (k < 16 && seen_n[k] >= 600 && !(done3 >> k & 1u)) {
                done3 |= 1u << k;
                xbox_WatchDisarm();
                armed3 = self;
                fprintf(stderr, "[FOV] read watch on params %08X + %X (frame %u)\n", self, off, g_game_frames);
                xbox_WatchArmAt(self + off, 3000, 1);
            }
        }
    }
    r = fov_next_role();
    now = fov_now_ms();
    deg = h * 2.0f * 57.29578f;
    wide = fov_step(r, deg, now);               /* eased and widened full angle, degrees */
    s = (float)(FOV_TAN(wide) / tanh_);         /* the factor on tan(halfH); the same on tan(halfV) */
    if (s_fov_on > 0) {
        static int lines;
        if (fabsf(deg - r->to) > 3.0f && lines < 300) {
            fprintf(stderr, "[FOV] %.0f ms game fov %.3f -> %.3f\n", now, r->to, deg);
            lines++;
        }
        (void)lines;
    }
    {   /* ULTRAWIDE: only the horizontal half angle grows (the vertical view stays); the camera's aspect (+0xB8 / +0xBC) and
         * so the projection and every visibility test follow from these two angles */
        float k = wide_view_factor(tanh_ / tanv);
        guest_set_f(g_esp + 4, (float)atan(tanh_ * s * k));
        if (s_wp_in_pass)
            nv2a_gpu_weapon_view(tanh_ * s * k, tanv * s);
        else if (s_wv_first)
            nv2a_gpu_world_view(tanh_ * s * k, tanv * s);   /* the parallax shader rebuilds view positions from these */
    }
    guest_set_f(g_esp + 8, (float)atan(tanv * s));
}

/* Every guest dword outside [skip_lo, skip_hi) that equals target: who holds a pointer to an object (low memory + the heap
 * window). Used by the corpse research (RECOMP_HOLDERS=1) to see which lists / slots a soldier's delete clears. Slow
 * (about 64 MB), so diagnostic only. */
int game_scan_holders(uint32_t target, uint32_t skip_lo, uint32_t skip_hi, uint32_t *out, int max)
{
    static const uint32_t regions[][2] = { {0x00000000u, 0x00800000u}, {0x80000000u, 0x84000000u} };
    int hits = 0, r;
    for (r = 0; r < 2; r++) {
        uint32_t va = regions[r][0];
        while (va < regions[r][1] && hits < max) {
            MEMORY_BASIC_INFORMATION mbi;
            uintptr_t host = (uintptr_t)va + g_xbox_mem_offset;
            uint32_t n;
            if (!VirtualQuery((void *)host, &mbi, sizeof mbi))
                break;
            n = (uint32_t)((uintptr_t)mbi.BaseAddress + mbi.RegionSize - host);
            if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect != 0) {
                const uint32_t *p = (const uint32_t *)host;
                uint32_t off, cnt = n / 4;
                for (off = 0; off < cnt && va + off * 4 < regions[r][1] && hits < max; off++)
                    if (p[off] == target) {
                        uint32_t at = va + off * 4;
                        if (at < skip_lo || at >= skip_hi)
                            out[hits++] = at;
                    }
            }
            if (n == 0)
                break;
            va += n;
        }
    }
    return hits;
}

/* RECOMP_FOV_SCAN=1: once, some seconds into a level, list every guest dword that still holds the game's
 * original view angle in some form (radians, degrees, tan/cos/sin of the half angle, vertical tan). A
 * visibility test that ignores the widened field must be reading one of these. */
static void fov_scan(float rawdeg, float aspect)
{
    static const uint32_t regions[][2] = { {0x00000000u, 0x00800000u}, {0x80000000u, 0x84000000u} };
    double half = (double)rawdeg * FOV_PI / 360.0, ta = tan(half);
    struct { float v; const char *name; } t[] = {
        { (float)(half * 2.0), "rad" }, { rawdeg, "deg" }, { (float)half, "halfrad" }, { (float)ta, "tan(half)" },
        { (float)cos(half), "cos(half)" }, { (float)sin(half), "sin(half)" }, { (float)(1.0 / ta), "cot(half)" },
        { (float)(ta / aspect), "tan(vhalf)" }, { (float)cos(atan(ta / aspect)), "cos(vhalf)" },
        { (float)(half * 2.0 * 0.75), "rad*0.75" }, { (float)tan(half * 0.75), "tan(0.75half)" },
    };
    int hits = 0, r, k;
    for (r = 0; r < 2; r++) {
        uint32_t va = regions[r][0];
        while (va < regions[r][1] && hits < 300) {
            MEMORY_BASIC_INFORMATION mbi;
            uintptr_t host = (uintptr_t)va + g_xbox_mem_offset;
            uint32_t n;
            if (!VirtualQuery((void *)host, &mbi, sizeof mbi))
                break;
            n = (uint32_t)((uintptr_t)mbi.BaseAddress + mbi.RegionSize - host);
            if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect != 0) {
                uint32_t off;
                for (off = 0; off + 4 <= n && va + off < regions[r][1] && hits < 300; off += 4) {
                    float f;
                    memcpy(&f, (const void *)(host + off), 4);
                    if (!(f > 0.01f && f < 200.0f))
                        continue;
                    for (k = 0; k < (int)(sizeof t / sizeof t[0]); k++)
                        if (fabsf(f - t[k].v) <= 2e-5f * fabsf(t[k].v) + 1e-6f) {
                            fprintf(stderr, "[SCAN] %08X = %.5f (%s)\n", va + off, f, t[k].name);
                            hits++;
                            break;
                        }
                }
            }
            if (n == 0)
                break;
            va += n;
        }
    }
    fprintf(stderr, "[SCAN] done, %d hits (raw %.3f deg, aspect %.3f)\n", hits, rawdeg, aspect);
}

/* GUN SWAY: the game fixes the weapon to the camera, so it turns with the view like a rigid stick. The weapon is drawn in the
 * view update's third call of a frame (return 0xF463F, a narrower fov), and the world again after the fourth (0xF46DD). The
 * camera transform sits at params + 0xD0: a 3x3 whose COLUMNS are the camera's right / up / forward axes, in rows of four floats,
 * and a translation row (0x100) = -eye * rotation. Each frame (first call, return 0x80D67) the turn since the last frame is read
 * from that matrix; a spring-damper chases it, and for the weapon call only the camera is turned on by the spring's lag
 * (R' = R * exp(lag), t' = t * exp(lag)), so the gun swings behind the view and catches up with a little overshoot. The
 * transform is put back before the fourth call. Costs a few dozen float operations a frame.
 * RECOMP_GUN_SWAY=0/1 (ini gun_sway), RECOMP_GUN_SWAY_STRENGTH=1..5 (ini gun_sway_strength), RECOMP_GUN_SWAY_LOG=1. */
typedef struct {
    uint32_t view;
    int have, applied;
    float m[9], saved[16];
    float scale;                                /* strength this frame, kept for the weapon call */
    float lag[2], vel[2];                       /* camera-space lag of the weapon behind the view (rad): about the right axis, about the up axis */
    double t;
} GunSway;
static GunSway s_gs[2];
static int s_gs_on = -1, s_gs_str = 3, s_gs_log;

static void gs_cfg(void)
{
    const char *e;
    if (s_gs_on >= 0)
        return;
    e = getenv("RECOMP_GUN_SWAY");
    s_gs_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GUN_SWAY_STRENGTH");
    s_gs_str = e && e[0] ? atoi(e) : 3;
    s_gs_str = s_gs_str < 1 ? 1 : s_gs_str > 5 ? 5 : s_gs_str;
    e = getenv("RECOMP_GUN_SWAY_LOG");
    s_gs_log = e && e[0] == '1';
}
int  game_gunsway_get(void)         { gs_cfg(); return s_gs_on; }
void game_gunsway_set(int on)       { gs_cfg(); s_gs_on = on ? 1 : 0; }
int  game_gunswaystr_get(void)      { gs_cfg(); return s_gs_str; }
void game_gunswaystr_set(int v)     { gs_cfg(); s_gs_str = v < 1 ? 1 : v > 5 ? 5 : v; }

/* RUN POSE: while the player sprints the weapon is carried across the body (muzzle turned aside and lowered, a little roll,
 * like Vanguard) and swings with the steps. game_runpose_tick() is called every frame from sprint_apply with "is sprinting";
 * the pose is blended in/out and added to the weapon pass of gun_sway_view as extra camera rotation (rx about the right axis,
 * ry about the up axis, rz about the forward axis; the weapon is turned by v' = v * E, so ry > 0 swings the muzzle left,
 * rx < 0 lowers it). Only rotations are used, so no world-unit guesses: the arc moves the gun because it sits off the camera.
 * RECOMP_RUN_POSE=0 off; RECOMP_RUN_POSE_TUNE="ry,rx,rz,bobx,boby,bobr" (radians) overrides the pose and swing amplitudes. */
static float s_rp_blend, s_rp_phase;
/* SLIDE pose: while the player slides (game_patches.c sprint_apply) the gun is tipped over and dropped, like a hand-held rifle
 * carried low through a slide; no step bob. Signs are guesses in the same frame as the run pose (see below). RECOMP_SLIDE_POSE="ry,rx,rz". */
volatile int g_slide_active;
static float s_sl_blend, s_sl_t;
static float s_sl_pose[3] = { 0.30f, -0.28f, -0.50f };
void game_slide_pose_tick(int sliding, float dt)
{
    static int cfg = -1;
    if (cfg < 0) {
        const char *e = getenv("RECOMP_SLIDE_POSE");
        float v[3];
        cfg = 1;
        if (e && sscanf(e, "%f,%f,%f", &v[0], &v[1], &v[2]) == 3)
            memcpy(s_sl_pose, v, sizeof s_sl_pose);
    }
    if (dt <= 0.0f || dt > 0.25f)
        dt = 0.0f;
    g_slide_active = sliding;
    {   /* firing / aiming: the gun must be where the bullets leave from (same rule as the run pose) */
        extern volatile int g_mkb_fire_held, g_mkb_aim_held;
        if (g_mkb_fire_held || g_mkb_aim_held || scope_up())
            sliding = 0;
    }
    s_sl_blend += ((sliding ? 1.0f : 0.0f) - s_sl_blend) * (1.0f - expf(-dt / (sliding ? 0.07f : 0.22f)));
    if (s_sl_blend < 0.001f)
        s_sl_blend = 0.0f;
    s_sl_t = sliding ? s_sl_t + dt : 0.0f;
}
static float s_rp_pose[3] = { 0.60f, -0.12f, -0.38f };   /* ry, rx, rz at full blend */
static float s_rp_bob[3]  = { 0.030f, 0.020f, 0.050f };  /* lateral yaw swing, vertical pitch bounce, roll rock */
static int s_rp_on = -1;

volatile int g_cb_sprint;                       /* CAMERA BOB: the raw "is sprinting" of this frame (before the fire / aim hold-off) */
volatile float g_heal_wlow;                     /* HEAL ANIMATION (heal_anim.c): 0..1, how far the gun is lowered out of the view */
void game_runpose_tick(int running, float dt)
{
    extern volatile int g_mkb_fire_held, g_mkb_aim_held;
    static float s_rp_hold;                     /* seconds the pose stays off after the last fire / aim, so it does not flicker */
    float target, tc;
    g_cb_sprint = running;
    if (g_mkb_fire_held || g_mkb_aim_held || online_sights() || scope_up())
        s_rp_hold = 0.25f;                      /* firing or aiming: the gun must be at the muzzle the bullets leave from */
    else if (s_rp_hold > 0.0f)
        s_rp_hold -= dt;
    if (s_rp_hold > 0.0f || g_slide_active)
        running = 0;
    target = running ? 1.0f : 0.0f;
    tc = running ? 0.12f : (s_rp_hold > 0.0f ? 0.05f : 0.18f);    /* fast back to normal on fire / aim */
    if (s_rp_on < 0) {
        const char *e = getenv("RECOMP_RUN_POSE"), *t = getenv("RECOMP_RUN_POSE_TUNE");
        float v[6];
        s_rp_on = !(e && e[0] == '0');
        if (t && sscanf(t, "%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) {
            memcpy(s_rp_pose, v, sizeof s_rp_pose);
            memcpy(s_rp_bob, v + 3, sizeof s_rp_bob);
        }
    }
    if (dt <= 0.0f || dt > 0.25f)
        dt = 0.0f;
    s_rp_blend += (target - s_rp_blend) * (1.0f - expf(-dt / tc));
    if (s_rp_blend < 0.001f)
        s_rp_blend = 0.0f;
    if (s_rp_blend > 0.02f) {
        s_rp_phase += dt * 6.2831853f * 1.5f;               /* 1.5 full lateral swings a second = 3 steps */
        if (s_rp_phase > 6.2831853f)
            s_rp_phase -= 6.2831853f;
    }
}

/* THIRD PERSON (research step 1): the eye is moved straight back along the camera's forward axis by s_tp_dist metres (the world is in
 * metres: player feet z 0.12, eye 1.6). The camera transform at params + 0xD0 is rebuilt by the game each frame, but if the first call of a
 * frame still finds exactly what was written last time it is not taken as the true camera. The original is kept and every call of the frame
 * gets it plus the offset (translation row z, index 14: view z = world . forward + t, so +d = farther from the eye = camera behind). The
 * weapon pass (0xF463F) gets the original pushed 1000 behind the camera so the first-person hands and gun are clipped away. The player has no
 * body object in single player (BODY-PROBE), so for now you see an empty spot where you stand. Gameplay cameras only (fov above 0.3 rad), first
 * view only (split-screen: player 1). Off by default: RECOMP_THIRD=1 (RECOMP_THIRD_DIST=m); with RECOMP_DEV_KEYS=1 Numpad * toggles,
 * Numpad + / - changes the distance by 0.5. */
static int s_tp_on = -1;
static float s_tp_dist = 2.2f;
/* OVER THE SHOULDER (2026-12-16, his choice): the camera sits right of and above the head, closer while aiming; a scope goes back to first
 * person. F7 toggles (RECOMP_THIRD_KEY = another virtual key), F1 row "Third person" (ini third_person). RECOMP_THIRD_SIDE / _UP / _AIMDIST (m). */
static float s_tp_side = 0.55f, s_tp_up = 0.22f, s_tp_aimdist = 1.0f, s_tp_aimside = 0.45f, s_tp_ab;
static int s_tp_key = VK_F7;
static double s_tp_t;
static int s_tp_scope;                          /* scoped now: first person until the scope is down */
static int scope_up(void);
extern int game_coop_split_active(void);
static int tp_active(void) { return s_tp_on > 0 && !s_tp_scope && !game_coop_split_active(); }
/* AIMING in third person (2026-12-18, his choice): 0 = the camera goes to first person while Aim is held (default), 1 = it stays over the shoulder,
 * closer; a real scope always opens in first person. F8 (RECOMP_THIRD_ADSKEY) switches while third person is on, F1 row "Third person aiming"
 * (ini third_ads, RECOMP_THIRD_ADS). */
static int s_tp_ads, s_tp_adskey = VK_F8;
static float s_tp_yaw;                          /* the body's yaw (model +y = (-sin, cos)) */
static float s_tp_fin[16], s_tp_fpm[3];         /* the camera the world was last drawn with (bob and shake in it); the first-person muzzle in his eye's axes */
static uint32_t s_tp_fin_p;
static int s_tp_fin_ok, s_tp_fpm_ok;
extern volatile float g_tp_muzzle[3], g_tp_pitch;       /* nv2a_pb_exec.c */
extern volatile unsigned long long g_tp_muzzle_t;
extern volatile int g_tp_wtype, g_tp_aimpose;
volatile int g_tp_f8;                           /* third person is on: F8 is its key, not the dev keys' */
int  game_third_get(void);
void game_third_set(int on);
static float s_tp_orig[16], s_tp_wr[16];
static int s_tp_have;

static void tp_cfg(void)
{
    const char *e;
    if (s_tp_on >= 0)
        return;
    e = getenv("RECOMP_THIRD");
    s_tp_on = e && e[0] == '1';
    e = getenv("RECOMP_THIRD_DIST");
    if (e && e[0] && atof(e) > 0.0)
        s_tp_dist = (float)atof(e);
    if ((e = getenv("RECOMP_THIRD_SIDE")) && e[0]) s_tp_side = (float)atof(e);
    if ((e = getenv("RECOMP_THIRD_UP")) && e[0]) s_tp_up = (float)atof(e);
    if ((e = getenv("RECOMP_THIRD_AIMDIST")) && e[0] && atof(e) > 0.2) s_tp_aimdist = (float)atof(e);
    s_tp_aimside = s_tp_side * 0.82f;
    if ((e = getenv("RECOMP_THIRD_FOV")) && atof(e) >= 50.0 && atof(e) <= 140.0) s_tp_fov = (float)atof(e);
    if ((e = getenv("RECOMP_THIRD_ADSFOV")) && atof(e) >= 50.0 && atof(e) <= 140.0) s_tp_adsfov = (float)atof(e);
    if ((e = getenv("RECOMP_THIRD_KEY")) && e[0] && atoi(e) > 0) s_tp_key = atoi(e);
    if ((e = getenv("RECOMP_THIRD_ADS")) && e[0]) s_tp_ads = atoi(e) != 0;
    if ((e = getenv("RECOMP_THIRD_ADSKEY")) && e[0] && atoi(e) > 0) s_tp_adskey = atoi(e);
}

/* the F1 rows of the third person camera: 0 distance, 1 distance while aiming, 2 sideways (- = left shoulder), 3 height (all cm),
 * 4 field of view, 5 field of view while aiming (degrees, 0 = as in first person) */
int game_third_cam_get(int w)
{
    float v;
    tp_cfg();
    if (w >= 4)
        return (int)((w == 4 ? s_tp_fov : s_tp_adsfov) + 0.5f);
    v = (w == 0 ? s_tp_dist : w == 1 ? s_tp_aimdist : w == 2 ? s_tp_side : s_tp_up) * 100.0f;
    return (int)(v < 0.0f ? v - 0.5f : v + 0.5f);
}

void game_third_cam_set(int w, int v)
{
    static const int lo[6] = { 50, 50, -100, -50, 50, 50 }, hi[6] = { 500, 300, 100, 100, 140, 140 };
    tp_cfg();
    if (w < 0 || w > 5)
        return;
    if (!(w >= 4 && v == 0))
        v = v < lo[w] ? lo[w] : v > hi[w] ? hi[w] : v;
    if (w == 0) s_tp_dist = v * 0.01f;
    else if (w == 1) s_tp_aimdist = v * 0.01f;
    else if (w == 2) { s_tp_side = v * 0.01f; s_tp_aimside = s_tp_side * 0.82f; }
    else if (w == 3) s_tp_up = v * 0.01f;
    else if (w == 4) s_tp_fov = (float)v;
    else s_tp_adsfov = (float)v;
}
int  game_third_get(void)      { tp_cfg(); return s_tp_on > 0; }
int  game_third_ads_get(void)  { tp_cfg(); return s_tp_ads; }
void game_third_ads_set(int v) { tp_cfg(); s_tp_ads = v ? 1 : 0; fprintf(stderr, "[THIRD] aiming: %s\n", s_tp_ads ? "over the shoulder" : "first person"); }
int  game_third_active(void)   { return tp_active(); }
/* he aims over the shoulder: the game hides its own crosshair then, so ours is drawn (xh_style.c) */
int  game_third_shoulder_aim(void)
{
    extern volatile int g_mkb_aim_held;
    return tp_active() && g_mkb_aim_held;
}
void game_third_set(int on)    { tp_cfg(); s_tp_on = on ? 1 : 0; fprintf(stderr, "[THIRD] %s\n", on ? "ON (over the shoulder)" : "off"); }

/* GHOST BODY (nv2a_pb_exec.c ghost_draw): the game side only says where the player stands and which way the camera looks.
 * RECOMP_GHOST=0 off. Dev key Numpad / turns the body by 90 degrees (the model's forward axis is not known: press until it
 * faces the way you look; RECOMP_GHOST_K=0..3 starts there). */
typedef struct { int on; uint32_t frame; float pos[3]; float yaw; int yawk; float speed; float eyeh; int cycle; float eye[3]; int fp; float back; int nfr; float fr[8][3]; } NvGhost;
extern NvGhost g_nv_ghost;
extern uint32_t lan_local_actor(uint32_t fallback);
extern uint32_t game_pc_get(void);
static int s_gh_on = -1;

extern int  nv2a_fpbody_pos_toggle(void);          /* nv2a_pb_exec.c: Numpad 0, where the own multiplayer body is drawn (weapon pass marker / first object) */
extern void nv2a_fpbody_yawk_next(void);           /* Numpad /: turn the own multiplayer body by 90 degrees */

static void tp_keys(void)
{
    static int dn[6];
    static const int vk[6] = { VK_MULTIPLY, VK_ADD, VK_SUBTRACT, VK_DIVIDE, VK_DECIMAL, VK_NUMPAD0 };
    int i;
    {
        static int kdn;
        int k = (GetAsyncKeyState(s_tp_key) & 0x8000) != 0 && !recomp_menu_up();
        if (k && !kdn)
            game_third_set(!(s_tp_on > 0));
        kdn = k;
        {
            static int k8;
            int kk = s_tp_on > 0 && (GetAsyncKeyState(s_tp_adskey) & 0x8000) != 0 && !recomp_menu_up();
            if (kk && !k8)
                game_third_ads_set(!s_tp_ads);
            k8 = kk;
            g_tp_f8 = s_tp_on > 0 && s_tp_adskey == VK_F8;
        }
        {
            extern volatile int g_mkb_aim_held;
            int game_held_weapon_grenade(void);
            int up = scope_up();
            if (!s_tp_ads)
                up = up || (g_mkb_aim_held && game_held_weapon_grenade() != 1);
            else if (up && !game_held_weapon_scoped() && s_fovrole[0].to >= 45.0f)
                up = 0;                         /* iron sights that zoom a little: over the shoulder */
            s_tp_scope = s_tp_on > 0 && up;
        }
    }
    if (s_gh_on < 0) {
        const char *e = getenv("RECOMP_GHOST"), *k = getenv("RECOMP_GHOST_K");
        s_gh_on = e && e[0] == '1';             /* off unless asked: the ghost is still broken (research build) */
        g_nv_ghost.yawk = k && k[0] ? atoi(k) & 3 : -1;     /* -1: found from the model itself (nv2a_pb_exec.c gh_analyse) */
    }
    if (!game_dev_keys())
        return;
    for (i = 0; i < 6; i++) {
        int k = (GetAsyncKeyState(vk[i]) & 0x8000) != 0;
        if (k && !dn[i]) {
            if (i == 0)
                s_tp_on = !s_tp_on;
            else if (i == 3) {
                g_nv_ghost.yawk = (g_nv_ghost.yawk + 1) & 3;
                nv2a_fpbody_yawk_next();
            } else if (i == 4)
                g_nv_ghost.cycle++;                    /* the next soldier type */
            else if (i == 5)
                nv2a_fpbody_pos_toggle();
            else
                s_tp_dist += i == 1 ? 0.5f : -0.5f;
            if (s_tp_dist < 0.5f)
                s_tp_dist = 0.5f;
            fprintf(stderr, "[THIRD] %s, distance %.1f m, body turn %d x 90 deg\n", s_tp_on ? "ON" : "off", (double)s_tp_dist, g_nv_ghost.yawk);
        }
        dn[i] = k;
    }
}

/* The player's feet (player object + 0x90), his ground speed over the last quarter second (a ring of position samples), and the
 * frame counter the renderer keys on. */
static void gh_track(uint32_t pc)
{
    static double st_t[64];
    static float st_x[64], st_y[64];
    static int st_n, st_i;
    double now = fov_now_ms();
    int k, found = -1;
    g_nv_ghost.pos[0] = guest_f(pc + 0x90u);
    g_nv_ghost.pos[1] = guest_f(pc + 0x94u);
    g_nv_ghost.pos[2] = guest_f(pc + 0x98u);
    st_t[st_i] = now; st_x[st_i] = g_nv_ghost.pos[0]; st_y[st_i] = g_nv_ghost.pos[1];
    st_i = (st_i + 1) & 63;
    if (st_n < 64) st_n++;
    for (k = 2; k <= st_n; k++) {               /* newest first: the first sample at least 250 ms old */
        int j = (st_i - k) & 63;
        if (now - st_t[j] >= 250.0) { found = j; break; }
    }
    if (found >= 0) {
        float dx = g_nv_ghost.pos[0] - st_x[found], dy = g_nv_ghost.pos[1] - st_y[found], v;
        v = sqrtf(dx * dx + dy * dy) / (float)((now - st_t[found]) * 0.001);
        g_nv_ghost.speed = v > 12.0f ? 12.0f : v;
    }
    g_nv_ghost.frame++;
}

/* FIRST-PERSON BODY (RECOMP_FP_BODY=1; RECOMP_FP_BACK=m, default 0.2): the player has no body in single player, so while the third-person
 * camera is off the renderer draws the cached soldier body (nv2a_pb_exec.c) at his feet, a little behind the eye, without head and arms,
 * so looking down shows a chest and legs. The camera is not touched. The heading comes from the camera's RIGHT axis (column 0: it stays
 * horizontal when he looks at the floor, where the flattened forward axis shrinks to nothing and flips); the offset between the two is
 * measured while he looks ahead. Gameplay camera only, first view only. */
static int s_fpb_on = -1;
static float s_fpb_back = 0.2f;
static int s_fpb_back_env;                      /* RECOMP_FP_BACK given: the multiplayer body otherwise sits 18 cm BEHIND the eye (his test 2026-12-09: 5 cm forward put the open waist in front of him) */

static void fpb_cfg(void)
{
    const char *e;
    if (s_fpb_on >= 0)
        return;
    e = getenv("RECOMP_FP_BODY");
    s_fpb_on = e && e[0] == '1';
    e = getenv("RECOMP_FP_BACK");
    if (e && e[0]) {
        s_fpb_back = (float)atof(e);
        s_fpb_back_env = 1;
    }
}
int  game_fpbody_get(void)         { fpb_cfg(); return s_fpb_on > 0; }
void game_fpbody_set(int v)         { fpb_cfg(); s_fpb_on = v ? 1 : 0; }
extern int game_fp_friends(float (*out)[3], int max);
extern int nv2a_fpbody_feed(float x, float y, float z, float yaw, float back, int mode, float eyeh, const float *cam);   /* nv2a_pb_exec.c: 0 = no multiplayer body file */

/* The camera's heading (forward axis flattened) from the matrix at params + 0xD0 (row-vector convention: the right axis is column 0 =
 * m[0], m[4], m[8], the forward axis column 2 = m[2], m[6], m[10], z is up). Looking at the floor the flattened forward axis shrinks to
 * nothing and flips, so the heading is taken from the RIGHT axis plus the offset measured while he looks ahead. */
static float fpb_heading(const float *m)
{
    static float delta;
    static int have_delta;
    float hf = sqrtf(m[2] * m[2] + m[6] * m[6]), hr = atan2f(m[4], m[0]);
    if (hf > 0.8f) {                            /* looking ahead: the forward heading, and how it relates to the right axis */
        float d = atan2f(m[6], m[2]) - hr;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        delta = d;
        have_delta = 1;
    }
    return have_delta ? hr + delta : atan2f(m[6], m[2]);
}

/* The own multiplayer body (mods\recomp\coopbody\body.bin, drawn by the renderer's co-op body code), mode 1 = first person (cut at the neck, no arms),
 * 2 = the third-person test (whole body). Feet at player + 0x90; the body turns with the CAMERA (heading from the matrix m, not the player's
 * +0x110, which does not follow the mouse): the model's forward axis is (-sin y, cos y), so y = heading - 90 degrees. eye = -(rows of the
 * rotation against the translation row) of the ORIGINAL camera (not the pulled-back third-person one); eye height decides the stance. Returns
 * 0 when there is no body file (the old borrowed-soldier body then stays as the fallback). [FPB] every 2 s: heading, yaw, +0x110, eye. */
static int fpb_feed(uint32_t pc, const float *m, int mode, const float *cam_eye)
{
    extern int game_coop_split_active(void);
    if (game_coop_split_active()) return 1;  /* coop.c owns both slots, including player 1. */
    static double last_log;
    float eye[3], psi = fpb_heading(m), yaw = psi - 1.5707963f, eyeh;
    double now = fov_now_ms();
    int i, ok;
    for (i = 0; i < 3; i++)
        eye[i] = -(m[i * 4 + 0] * m[12] + m[i * 4 + 1] * m[13] + m[i * 4 + 2] * m[14]);
    eyeh = eye[2] - guest_f(pc + 0x98u);
    ok = nv2a_fpbody_feed(guest_f(pc + 0x90u), guest_f(pc + 0x94u), guest_f(pc + 0x98u), yaw, s_fpb_back_env ? s_fpb_back : 0.18f, mode, eyeh,
                          cam_eye ? cam_eye : eye);
    if (now - last_log > 2000.0) {
        float own = guest_f(pc + 0x110u), d = own - yaw;
        last_log = now;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        fprintf(stderr, "[FPB] mode %d fed %d | camera heading %.1f deg -> body yaw %.1f deg | player +0x110 %.1f deg (differs by %.1f) | eye h %.2f | "
                "feet %.2f %.2f %.2f camera eye %.2f %.2f %.2f\n", mode, ok, (double)(psi * 57.29578f), (double)(yaw * 57.29578f), (double)(own * 57.29578f),
                (double)(d * 57.29578f), (double)eyeh, (double)guest_f(pc + 0x90u), (double)guest_f(pc + 0x94u), (double)guest_f(pc + 0x98u),
                (double)(cam_eye ? cam_eye : eye)[0], (double)(cam_eye ? cam_eye : eye)[1], (double)(cam_eye ? cam_eye : eye)[2]);
    }
    return ok;
}

static void fp_body(uint32_t p)
{
    static float delta;
    static int have_delta;
    float m[16], hf, hr, eye[3];
    uint32_t pc = game_pc_get();
    int i;
    g_nv_ghost.on = 0;
    g_nv_ghost.fp = 0;
    if (guest_f(p + 0xC0) < 0.3f || pc < 0x80000000u)   /* not a gameplay camera */
        return;
    for (i = 0; i < 16; i++)
        m[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
    /* the multiplayer American soldier is his own body; the borrowed soldier below stays only as the fallback when that file is missing or RECOMP_COOP_BODY=0 */
    if (fpb_feed(pc, m, 1, NULL))
        return;
    hf = sqrtf(m[2] * m[2] + m[6] * m[6]);
    hr = atan2f(m[4], m[0]);
    if (hf > 0.8f) {                            /* looking ahead: the forward heading, and how it relates to the right axis */
        float d = atan2f(m[6], m[2]) - hr;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        delta = d;
        have_delta = 1;
    }
    g_nv_ghost.on = 1;
    g_nv_ghost.fp = 1;
    g_nv_ghost.back = s_fpb_back;
    g_nv_ghost.nfr = game_fp_friends(g_nv_ghost.fr, 8);
    gh_track(pc);
    if (have_delta) {
        g_nv_ghost.yaw = hr + delta;
    } else if (hf > 0.05f) {
        g_nv_ghost.yaw = atan2f(m[6], m[2]);
    }
    for (i = 0; i < 3; i++)                     /* eye = -(translation row) against the rows of the rotation (as in third_view) */
        eye[i] = -(m[i * 4 + 0] * m[12] + m[i * 4 + 1] * m[13] + m[i * 4 + 2] * m[14]);
    memcpy(g_nv_ghost.eye, eye, sizeof eye);
    g_nv_ghost.eyeh = eye[2] - g_nv_ghost.pos[2];
}

/* camera collision (third person): k = the share of the shoulder offset kept (1 = full distance); in fast (RECOMP_THIRD_TIN s, default 0.05),
 * out smooth (RECOMP_THIRD_TOUT, default 0.35), pad = metres kept off the wall (RECOMP_THIRD_PAD, 0.25). RECOMP_THIRD_COLLIDE=0 = off */
static float s_tp_k = 1.0f, s_tp_tin = 0.05f, s_tp_tout = 0.35f, s_tp_pad = 0.25f;
static int s_tp_coll = 1, s_tp_eyemove = 1;      /* RECOMP_THIRD_CULLEYE=0: params + 0x60 left at his eye */
static float s_tp_eyew[3];
static int s_tp_eyew_ok;
static unsigned s_tp_n_eye, s_tp_n_noeye;
/* the camera SETTER (game_fc_setter, as the freecam's attempt 8): the block it hands the renderer's frustum gets the pulled-back eye, so the
 * game culls from where the picture is taken (his test 2026-12-18: soldiers and small things still vanished at the corners) */
static float s_tp_lS, s_tp_lU, s_tp_lD;           /* this frame's camera offset in its own axes (right, up, back), as third_view applied it */
static float s_tp_set_old[3], s_tp_set_new[3];
static int s_tp_set_ok;
static unsigned s_tp_n_set, s_tp_n_unshift;
static unsigned s_tp_nhit;
static double s_tp_logt;

/* which of the multiplayer holds the weapon in his hands takes: 0 rifle / SMG, 1 magazine at the side, 2 bazooka, 3 pistol (by name) */
static char s_held_name[32];
static uint32_t s_held_name_obj;
static int tp_type_for_name(const char *name)
{
    char l[32];
    int i;
    for (i = 0; name[i] && i < 31; i++)
        l[i] = (char)tolower((unsigned char)name[i]);
    l[i] = 0;
    return strstr(l, "bazooka") || strstr(l, "panzer") ? 2 : strstr(l, "sten") || strstr(l, "mp28") ? 1
         : strstr(l, "45") || strstr(l, "luger") || strstr(l, "p38") || strstr(l, "webley") || strstr(l, "pistol") || strstr(l, "tt33")
           || strstr(l, "grenade") || !strcmp(l, "stick") || !strcmp(l, "frag") || !strcmp(l, "brit") ? 3 : 0;
}

static int tp_weapon_type(void)
{
    static uint32_t cw;
    static int ct;
    unsigned w = game_held_weapon_obj();
    if (!w || w == cw)
        return ct;
    game_held_weapon_scoped();                  /* finds the name */
    if (s_held_name_obj != w || !s_held_name[0])
        return 0;
    ct = tp_type_for_name(s_held_name);
    cw = w;
    return ct;
}

/* the muzzle of the gun in his hand, in the world; 0 when the renderer has not drawn it lately */
static int tp_muzzle(float M[3])
{
    uint32_t pc = game_pc_get();
    float cs = cosf(s_tp_yaw), sn = sinf(s_tp_yaw), x = g_tp_muzzle[0], y = g_tp_muzzle[1];
    if (!tp_active() || pc < 0x80000000u || GetTickCount64() - g_tp_muzzle_t > 300ull)
        return 0;
    M[0] = guest_f(pc + 0x90u) + cs * x - sn * y;
    M[1] = guest_f(pc + 0x94u) + sn * x + cs * y;
    M[2] = guest_f(pc + 0x98u) + g_tp_muzzle[2];
    return 1;
}

/* THIRD PERSON SHOT (his spec 2026-12-18, round 2): the DAMAGE flies straight along the camera's centre ray (the crosshair), with the game's own spread;
 * everything SEEN of the bullet (its yellow streak here, flash and smoke in tp_fx_shift) leaves the muzzle in the soldier's hand straight along the
 * barrel. game_third_shot moves the physical bullet (origin P, direction D) onto the crosshair ray, starting beside him; the drawn one is put on its
 * own line only while the game draws its streak (game_tp_streak, sub_00184140). 1 = P and D changed. */
typedef struct { uint32_t obj; float p0[3], d0[3], off[3], turn[3]; ULONGLONG t; } TpShot;
static TpShot s_tp_shots[64], s_tp_shot_new;
static int s_tp_shot_pend, s_tp_shot_i, s_tp_shots_live;
float g_tp_shot_muzzle[3];                      /* where the last bullet is seen to leave (the flash light) */
int game_third_shot(float P[3], float D[3])
{
    extern float game_cam_ray(const float a[3], const float b[3]);
    extern volatile float g_tp_barrel[3];
    static int nl;
    float M[3], B[3], F0[3], F[3], E[3], C[3], A[3], N[3], dl[3], fm[3], l, d, k, cs = cosf(s_tp_yaw), sn = sinf(s_tp_yaw);
    const float *o = s_tp_orig, *m = s_tp_fin;
    int i, ok;
    s_tp_shot_pend = 0;
    if (!s_tp_have || !s_tp_fin_ok || !tp_muzzle(M))
        return 0;
    for (i = 0; i < 3; i++) {
        F0[i] = o[i * 4 + 2];
        F[i] = m[i * 4 + 2];
        E[i] = -(o[i * 4 + 0] * o[12] + o[i * 4 + 1] * o[13] + o[i * 4 + 2] * o[14]);
        C[i] = -(m[i * 4 + 0] * m[12] + m[i * 4 + 1] * m[13] + m[i * 4 + 2] * m[14]);
    }
    if (D[0] * F0[0] + D[1] * F0[1] + D[2] * F0[2] < 0.9f)      /* not fired along the view (a mounted gun, a vehicle) */
        return 0;
    for (i = 0; i < 3; i++) {                   /* where the first-person gun has its muzzle, for the flash and smoke (tp_fx_shift) */
        fm[i] = (P[0] - E[0]) * o[0 * 4 + i] + (P[1] - E[1]) * o[1 * 4 + i] + (P[2] - E[2]) * o[2 * 4 + i];
        dl[i] = D[i] - F0[i];
    }
    ok = fm[2] > 0.15f && fm[2] < 1.6f && fabsf(fm[0]) < 0.6f && fabsf(fm[1]) < 0.6f;       /* some shots start at the pulled-back camera instead */
    d = (E[0] - C[0]) * F[0] + (E[1] - C[1]) * F[1] + (E[2] - C[2]) * F[2];                 /* the ray starts level with him */
    if (d < 0.0f) d = 0.0f;
    for (i = 0; i < 3; i++)
        A[i] = C[i] + F[i] * d;
    k = 1.0f;
    if (d > 0.05f && (k = game_cam_ray(C, A)) < 1.0f) {         /* a wall under the crosshair nearer than that: it takes the bullet */
        float s = d * k - 0.10f;
        if (s < 0.0f) s = 0.0f;
        for (i = 0; i < 3; i++)
            A[i] = C[i] + F[i] * s;
    }
    for (i = 0; i < 3; i++)
        N[i] = F[i] + dl[i];
    l = sqrtf(N[0] * N[0] + N[1] * N[1] + N[2] * N[2]);
    if (!(l > 0.5f && l < 2.0f))
        return 0;
    for (i = 0; i < 3; i++)
        N[i] /= l;
    B[0] = cs * g_tp_barrel[0] - sn * g_tp_barrel[1];
    B[1] = sn * g_tp_barrel[0] + cs * g_tp_barrel[1];
    B[2] = g_tp_barrel[2];
    l = B[0] * F[0] + B[1] * F[1] + B[2] * F[2];
    if (!(l > 0.94f))                           /* the gun points elsewhere (over 20 degrees: a reload, a turn): the streak goes along the view */
        memcpy(B, F, sizeof B);
    for (i = 0; i < 3; i++) {
        s_tp_shot_new.p0[i] = A[i];
        s_tp_shot_new.d0[i] = N[i];
        s_tp_shot_new.off[i] = M[i] - A[i];
        s_tp_shot_new.turn[i] = B[i] - F[i];
        g_tp_shot_muzzle[i] = M[i];
    }
    s_tp_shot_pend = 1;
    if (nl++ < 60)
        fprintf(stderr, "[TPSHOT] game's origin in eye axes %.2f %.2f %.2f (%s) | damage from %.2f %.2f %.2f along the crosshair%s | seen from the muzzle %.2f %.2f %.2f, barrel off the view by %.1f deg | spread %.4f\n",
                (double)fm[0], (double)fm[1], (double)fm[2], ok ? "muzzle" : "not a muzzle", (double)A[0], (double)A[1], (double)A[2], k < 1.0f ? " (wall beside him)" : "",
                (double)M[0], (double)M[1], (double)M[2], (double)(acosf(l > 1.0f ? 1.0f : l < -1.0f ? -1.0f : l) * 57.29578f),
                (double)sqrtf(dl[0] * dl[0] + dl[1] * dl[1] + dl[2] * dl[2]));
    for (i = 0; i < 3; i++) {
        P[i] = A[i];
        D[i] = N[i];
    }
    return 1;
}
/* the projectile object just made (sub_00183C90, right after game_third_shot): remember its seen line, or forget an old one at the same address */
void game_tp_proj_new(uint32_t self)
{
    int i;
    if (s_tp_shots_live)
        for (i = 0; i < 64; i++)
            if (s_tp_shots[i].obj == self)
                s_tp_shots[i].obj = 0;
    if (!s_tp_shot_pend)
        return;
    s_tp_shot_pend = 0;
    s_tp_shots_live = 1;
    i = s_tp_shot_i++ & 63;
    s_tp_shots[i] = s_tp_shot_new;
    s_tp_shots[i].obj = self;
    s_tp_shots[i].t = GetTickCount64();
}
/* around the game's streak drawing (sub_00184140, recomp_0044.c): its positions on the seen line, then back (obj = 0). +0xC0 now, +0x1C0 before, +0x210 the
 * first one, +0x1F0 origin, +0x200 the first-person muzzle the game bends the streak to over the first 25 m (that was the streak from his head) */
static uint32_t s_tp_str_o, s_tp_str_sv[15];

/* CO-OP: the partner's streak. For a player's bullet seen by the OTHER player's camera the game starts the streak at +0x200 and lets it join the real
 * line over 25 m. +0x200 is the muzzle of the game's own third-person gun; in a co-op campaign that gun has no soldier and stands at the player's feet
 * (his video 2026-12-24). Here it becomes the muzzle of the gun in the hand of the body we draw. The shooter's own view never reads +0x200. */
static void coop_streak(uint32_t obj)
{
    extern int game_coop_shooter_view(uint32_t shooter);
    extern uint32_t game_coop_player_obj(int slot);
    extern volatile float g_coop_muzzle[2][3];
    extern volatile unsigned long long g_coop_muzzle_t[2];
    static int nl[2];
    int slot = game_coop_shooter_view(GUEST32(obj + 0x180u)) - 1, i, drawn;
    uint32_t pc;
    float m[3], M[3], F[3], yaw, cs, sn;
    if (slot < 0 || (pc = game_coop_player_obj(slot)) < 0x80000000u)
        return;
    drawn = g_coop_muzzle_t[slot] != 0;
    m[0] = 0.10f; m[1] = 0.75f; m[2] = 1.35f;                   /* his body was not drawn yet: a gun at the shoulder */
    if (drawn)
        for (i = 0; i < 3; i++)
            m[i] = g_coop_muzzle[slot][i];
    if (!(fabsf(m[0]) < 3.0f && fabsf(m[1]) < 3.0f && fabsf(m[2]) < 3.0f))
        return;
    yaw = guest_f(pc + 0x110u);
    cs = cosf(yaw); sn = sinf(yaw);
    for (i = 0; i < 3; i++)
        F[i] = guest_f(pc + 0x90u + 4u * (uint32_t)i);
    M[0] = F[0] + cs * m[0] - sn * m[1];
    M[1] = F[1] + sn * m[0] + cs * m[1];
    M[2] = F[2] + m[2];
    if (nl[slot] < 12) {
        nl[slot]++;
        fprintf(stderr, "[COOPSTREAK] P%d bullet %08X: from his feet, the game's streak start %.2f %.2f %.2f, the bullet's origin %.2f %.2f %.2f -> muzzle in his hand %.2f %.2f %.2f%s\n", slot + 1, obj,
                (double)(guest_f(obj + 0x200u) - F[0]), (double)(guest_f(obj + 0x204u) - F[1]), (double)(guest_f(obj + 0x208u) - F[2]),
                (double)(guest_f(obj + 0x1F0u) - F[0]), (double)(guest_f(obj + 0x1F4u) - F[1]), (double)(guest_f(obj + 0x1F8u) - F[2]),
                (double)(M[0] - F[0]), (double)(M[1] - F[1]), (double)(M[2] - F[2]), drawn ? "" : " (usual place, gun not drawn yet)");
    }
    for (i = 0; i < 3; i++)
        guest_set_f(obj + 0x200u + 4u * (uint32_t)i, M[i]);
}

void game_tp_streak(uint32_t obj)
{
    static const uint16_t at[5] = { 0xC0, 0x1C0, 0x1F0, 0x200, 0x210 };
    static int nl;
    const TpShot *h = NULL;
    int i, k;
    if (s_tp_str_o) {
        for (i = 0; i < 15; i++)
            GUEST32(s_tp_str_o + at[i / 3] + 4u * (uint32_t)(i % 3)) = s_tp_str_sv[i];
        s_tp_str_o = 0;
    }
    if (obj)
        coop_streak(obj);
    if (!obj || !s_tp_shots_live)
        return;
    for (i = 0; i < 64; i++)
        if (s_tp_shots[i].obj == obj) {
            h = &s_tp_shots[i];
            break;
        }
    if (!h)
        return;
    if (GetTickCount64() - h->t > 6000ull) {
        s_tp_shots[i].obj = 0;
        return;
    }
    for (i = 0; i < 15; i++)
        s_tp_str_sv[i] = GUEST32(obj + at[i / 3] + 4u * (uint32_t)(i % 3));
    if (nl < 12) {
        nl++;
        fprintf(stderr, "[TPSTREAK] bullet %08X: now %.2f %.2f %.2f, origin %.2f %.2f %.2f, game's streak start %.2f %.2f %.2f -> seen from %.2f %.2f %.2f\n", obj, (double)guest_f(obj + 0xC0u),
                (double)guest_f(obj + 0xC4u), (double)guest_f(obj + 0xC8u), (double)h->p0[0], (double)h->p0[1], (double)h->p0[2], (double)guest_f(obj + 0x200u), (double)guest_f(obj + 0x204u),
                (double)guest_f(obj + 0x208u), (double)(h->p0[0] + h->off[0]), (double)(h->p0[1] + h->off[1]), (double)(h->p0[2] + h->off[2]));
    }
    for (k = 0; k < 5; k++) {
        float x[3], s = 0.0f;
        for (i = 0; i < 3; i++)
            x[i] = guest_f(obj + at[k] + 4u * (uint32_t)i);
        if (k < 2) {
            for (i = 0; i < 3; i++)
                s += (x[i] - h->p0[i]) * h->d0[i];
            for (i = 0; i < 3; i++)
                x[i] += h->off[i] + h->turn[i] * s;
        } else
            for (i = 0; i < 3; i++)
                x[i] = h->p0[i] + h->off[i];
        for (i = 0; i < 3; i++)
            guest_set_f(obj + at[k] + 4u * (uint32_t)i, x[i]);
    }
    s_tp_str_o = obj;
}

/* HIS OWN HOLD, weapon by weapon: F1 rows move and turn the gun in the soldier's hand; kept by the weapon's name in mods\recomp\fpbody\gun_hold.txt
 * (name = right forward up (cm), yaw pitch roll (degrees), hold (-1 the port's choice, 0 rifle, 1 side magazine, 2 bazooka, 3 pistol)). */
#define TPH_FILE "mods\\recomp\\fpbody\\gun_hold.txt"
typedef struct { char name[32]; int v[7]; } TpHold;
static TpHold s_tph[96];
static int s_tph_n, s_tph_rd, s_tph_dirty;
static ULONGLONG s_tph_t;
static const int k_tph_lim[7][2] = { { -50, 50 }, { -50, 50 }, { -50, 50 }, { -90, 90 }, { -90, 90 }, { -180, 180 }, { -1, 3 } };
static void tph_read(void)
{
    FILE *f;
    char ln[200];
    if (s_tph_rd)
        return;
    s_tph_rd = 1;
    if (!(f = fopen(TPH_FILE, "r")))
        return;
    while (s_tph_n < 96 && fgets(ln, sizeof ln, f)) {
        TpHold h;
        char *e = strchr(ln, '=');
        int k;
        if (ln[0] == '#' || !e || e == ln)
            continue;
        *e = 0;
        for (k = (int)strlen(ln); k > 0 && (ln[k - 1] == ' ' || ln[k - 1] == '\t'); )
            ln[--k] = 0;
        memset(&h, 0, sizeof h);
        snprintf(h.name, sizeof h.name, "%.31s", ln);
        h.v[6] = -1;
        if (!h.name[0] || sscanf(e + 1, "%d %d %d %d %d %d %d", &h.v[0], &h.v[1], &h.v[2], &h.v[3], &h.v[4], &h.v[5], &h.v[6]) < 6)
            continue;
        for (k = 0; k < 7; k++)
            h.v[k] = h.v[k] < k_tph_lim[k][0] ? k_tph_lim[k][0] : h.v[k] > k_tph_lim[k][1] ? k_tph_lim[k][1] : h.v[k];
        s_tph[s_tph_n++] = h;
    }
    fclose(f);
    fprintf(stderr, "[TPGUN] %s: %d weapons\n", TPH_FILE, s_tph_n);
}
static void tph_write(void)
{
    FILE *f = fopen(TPH_FILE, "w");
    int i;
    s_tph_dirty = 0;
    if (!f) {
        fprintf(stderr, "[TPGUN] cannot write %s\n", TPH_FILE);
        return;
    }
    fprintf(f, "# weapon = right forward up (cm) yaw pitch roll (degrees) hold (-1 auto, 0 rifle, 1 side magazine, 2 bazooka, 3 pistol). Made by the F1 rows \"Gun hold\"\n");
    for (i = 0; i < s_tph_n; i++)
        fprintf(f, "%s = %d %d %d %d %d %d %d\n", s_tph[i].name, s_tph[i].v[0], s_tph[i].v[1], s_tph[i].v[2], s_tph[i].v[3], s_tph[i].v[4], s_tph[i].v[5], s_tph[i].v[6]);
    fclose(f);
}
const char *game_tph_name(void)                 /* the weapon the rows act on, "" when none is known */
{
    uint32_t w = game_held_weapon_obj();
    if (!w)
        return "";
    if (s_held_name_obj != w)
        game_held_weapon_scoped();
    return s_held_name_obj == w ? s_held_name : "";
}
/* THIRD PERSON ACTIONS (2026-12-18): what the player's soldier does, told to the renderer (tp_action.h in nv2a_pb_exec.c). Sources: sub_000F31C0 (the one place
 * the game names every weapon animation: Reload, Melee, Lower ...), the player's own bullets, his health, the reload-while-aiming, his feet (jump). */
extern void nv2a_tp_action(int kind, float dur, float p0, float p1);
extern void nv2a_tp_player_action(int slot, int kind, float dur, float p0, float p1);
static uint32_t coop_soldier[2];
static char coop_weapon[2][32];
static int coop_aim[2];
enum { TPA_FIRE = 0, TPA_RELOAD, TPA_MELEE, TPA_HIT, TPA_THROW, TPA_JUMP, TPA_STOP = 20, TPA_LOWER, TPA_RAISE };
#define TPR_FILE "mods\\recomp\\fpbody\\reload_times.txt"
typedef struct { char name[32]; float t; int shells; } TpReload;    /* this weapon's reload as the game runs it, learned while playing */
static TpReload s_tpr[64];
static int s_tpr_n = -1;
static char s_tpr_name[2][32];
static double s_tpr_t0[2], s_tpa_fire_t[2];
static TpReload *tpr_find(const char *n)
{
    int i;
    if (s_tpr_n < 0) {
        FILE *f = fopen(TPR_FILE, "r");
        s_tpr_n = 0;
        if (f) {
            char ln[128];
            while (s_tpr_n < 64 && fgets(ln, sizeof ln, f)) {
                TpReload r;
                memset(&r, 0, sizeof r);
                if (ln[0] != '#' && sscanf(ln, "%31s = %f %d", r.name, &r.t, &r.shells) == 3 && r.t > 0.2f && r.t < 10.0f)
                    s_tpr[s_tpr_n++] = r;
            }
            fclose(f);
        }
    }
    for (i = 0; i < s_tpr_n; i++)
        if (!_stricmp(s_tpr[i].name, n))
            return &s_tpr[i];
    return NULL;
}
static void tpr_learn(const char *n, float t, int shells)
{
    TpReload *r = tpr_find(n);
    FILE *f;
    int i;
    if (!n[0] || !(t > 0.3f && t < 8.0f) || (r && r->shells == shells && fabsf(r->t - t) < 0.06f))
        return;
    if (!r) {
        if (s_tpr_n >= 64)
            return;
        r = &s_tpr[s_tpr_n++];
        snprintf(r->name, sizeof r->name, "%s", n);
    }
    r->t = t;
    r->shells = shells;
    fprintf(stderr, "[TPACT] %s reloads in %.2f s%s\n", n, (double)t, shells ? " (shell by shell)" : "");
    if (!(f = fopen(TPR_FILE, "w")))
        return;
    fprintf(f, "# weapon = seconds its reload takes, 1 = shell by shell. Written by the game while you play (third person body)\n");
    for (i = 0; i < s_tpr_n; i++)
        fprintf(f, "%s = %.2f %d\n", s_tpr[i].name, (double)s_tpr[i].t, s_tpr[i].shells);
    fclose(f);
}
static int tpa_grenade(const char *n)
{
    return !_stricmp(n, "Stick") || !_stricmp(n, "Brit") || !_stricmp(n, "Frag") || strstr(n, "renade") || strstr(n, "moke");
}
static void tp_shot_for(int slot)                         /* the player's own bullet (game_patches.c); pellets of one shot count once */
{
    double t = fov_now_ms();
    if (t - s_tpa_fire_t[slot] < 40.0)
        return;
    s_tpa_fire_t[slot] = t;
    nv2a_tp_player_action(slot, TPA_FIRE, 0.0f, 0.0f, 1.0f);
}
void game_tp_shot(void) { tp_shot_for(0); }
void game_coop_p2_shot(void) { tp_shot_for(1); }
void game_coop_p2_hit(void) { nv2a_tp_player_action(1, TPA_HIT, 0.0f, 0.0f, 1.0f); }
void game_tp_hit(void) { nv2a_tp_action(TPA_HIT, 0.0f, 0.0f, 1.0f); }
void game_tp_aimreload(int start)               /* reload while aiming: 1.5 s */
{
    nv2a_tp_action(start ? TPA_RELOAD : TPA_STOP, 1.5f, 0.0f, 1.0f);
}
static void tpa_reload_over(int slot, int done)
{
    double t = fov_now_ms();
    TpReload *r;
    if (s_tpr_t0[slot] <= 0.0)
        return;
    r = tpr_find(s_tpr_name[slot]);
    if (done && !(r && r->shells))
        tpr_learn(s_tpr_name[slot], (float)((t - s_tpr_t0[slot]) * 0.001), 0);
    s_tpr_t0[slot] = 0.0;
}
void game_tp_wevent(uint32_t ev)                /* the player soldier's events: 53 = the rounds are in */
{
    if (ev == 53)
        tpa_reload_over(0, 1);
}
void game_tp_anim(uint32_t soldier, uint32_t name)      /* sub_000F31C0 (recomp_0028.c), every soldier's */
{
    static unsigned nl;
    uint32_t pc = game_pc_get();
    char n[24];
    const char *w;
    int i, split = game_coop_split_active();
    int slot = split && soldier == coop_soldier[1];
    if (soldier < 0x80000000u || name < 0x10000u)
        return;
    if (!slot && (pc < 0x80000000u || soldier != GUEST32(pc + 0x1CCu)))
        return;
    for (i = 0; i < 23; i++)
        if (!(n[i] = (char)GUEST8(name + (uint32_t)i)))
            break;
    n[i] = 0;
    w = split ? coop_weapon[slot] : game_tph_name();
    if (split) coop_aim[slot] = !_strnicmp(n, "Aim", 3);
    if (nl < 400 && strcmp(n, "Idle") && strcmp(n, "AimIdle") && strcmp(n, "IdleRunWalkBlend")) {
        nl++;
        fprintf(stderr, "[TPACT] t %.2f %s: %s\n", fov_now_ms() * 0.001, w[0] ? w : "?", n);
    }
    if (!_stricmp(n, "Reload")) {
        TpReload *r;
        tpa_reload_over(slot, 0);
        snprintf(s_tpr_name[slot], sizeof s_tpr_name[slot], "%s", w);
        s_tpr_t0[slot] = fov_now_ms();
        r = tpr_find(s_tpr_name[slot]);
        if (r && r->shells)
            nv2a_tp_player_action(slot, TPA_RELOAD, 0.5f, 0.0f, 0.35f);
        else
            nv2a_tp_player_action(slot, TPA_RELOAD, r ? r->t + 0.15f : 1.8f, 0.0f, 1.0f);
    } else if (!_stricmp(n, "ReloadAddBullet")) {
        if (s_tpr_t0[slot] > 0.0)
            tpr_learn(s_tpr_name[slot], 1.0f, 1);
        nv2a_tp_player_action(slot, TPA_RELOAD, 0.5f, 0.35f, 0.6f);
    } else if (!_stricmp(n, "ReloadDone")) {
        s_tpr_t0[slot] = 0.0;
        nv2a_tp_player_action(slot, TPA_RELOAD, 0.45f, 0.75f, 1.0f);
    } else if (!_stricmp(n, "Melee")) {
        tpa_reload_over(slot, 0);
        nv2a_tp_player_action(slot, TPA_MELEE, 0.0f, 0.0f, 1.0f);
    } else if (!_stricmp(n, "Lower")) {
        tpa_reload_over(slot, 0);
        nv2a_tp_player_action(slot, TPA_LOWER, 0.0f, 0.0f, 1.0f);
    } else if (!_stricmp(n, "Raise"))
        nv2a_tp_player_action(slot, TPA_RAISE, 0.0f, 0.0f, 1.0f);
    else if (!_strnicmp(n, "Fire", 4) || !_stricmp(n, "AimFire")) {
        if (!_stricmp(n, "FireBlend"))
            return;
        if (tpa_grenade(w))
            nv2a_tp_player_action(slot, TPA_THROW, 0.0f, 0.0f, 1.0f);
        else
            tp_shot_for(slot);
    }
}
/* a jump: his feet go up and slow down as a thrown stone does (stairs and slopes climb at an even pace) */
static void tpa_jump(uint32_t pc, int slot)
{
    static double t0[2], air_t[2];
    static float z0[2], v0[2];
    static int n[2];
    double t = fov_now_ms(), dt = (t - t0[slot]) * 0.001;
    float z = guest_f(pc + 0x98u), v, a;
    if (dt < 0.024)
        return;
    t0[slot] = t;
    v = (float)((z - z0[slot]) / dt);
    a = (float)((v - v0[slot]) / dt);
    z0[slot] = z;
    v0[slot] = v;
    if (dt > 0.2)
        n[slot] = 0;
    else if (v > 0.8f && v < 8.0f && a < -3.0f && a > -30.0f)
        n[slot]++;
    else
        n[slot] = 0;
    if (n[slot] == 3 && t - air_t[slot] > 700.0) {
        air_t[slot] = t;
        nv2a_tp_player_action(slot, TPA_JUMP, 0.0f, 0.0f, 1.0f);
    }
}

static TpHold *tph_named(const char *n, int make)
{
    int i;
    tph_read();
    if (!n[0])
        return NULL;
    for (i = 0; i < s_tph_n; i++)
        if (!_stricmp(s_tph[i].name, n))
            return &s_tph[i];
    if (!make || s_tph_n >= 96)
        return NULL;
    memset(&s_tph[s_tph_n], 0, sizeof s_tph[0]);
    snprintf(s_tph[s_tph_n].name, sizeof s_tph[0].name, "%s", n);
    s_tph[s_tph_n].v[6] = -1;
    return &s_tph[s_tph_n++];
}
static TpHold *tph_find(int make) { return tph_named(game_tph_name(), make); }
int game_tph_get(int w)
{
    TpHold *h = tph_find(0);
    return h ? h->v[w] : w == 6 ? -1 : 0;
}
/* THE HOLD EDITOR'S FILES (tools\mpbody\hold_editor, edit_weapon_holds.bat): holds_edit.txt = his weapons, hold_defaults.txt = the fingers of the four
 * hold types ("@0".."@3") for every other weapon. name = hold type and 76 numbers (tp_hold.h). Read again when the editor saves. */
#define TPE_NV 76
typedef struct { char name[32]; int type; float v[TPE_NV]; } TpEdit;
static TpEdit s_tpe[100];
static int s_tpe_n;
static void tpe_file(const char *path)
{
    FILE *f = fopen(path, "r");
    char ln[2048];
    if (!f)
        return;
    while (s_tpe_n < 100 && fgets(ln, sizeof ln, f)) {
        TpEdit *h = &s_tpe[s_tpe_n];
        char *e = strchr(ln, '='), *q;
        int k;
        if (ln[0] == '#' || !e)
            continue;
        *e = 0;
        if (sscanf(ln, "%31s", h->name) != 1)
            continue;
        h->type = (int)strtol(e + 1, &q, 10);
        for (k = 0; k < TPE_NV; k++) {
            char *q0 = q;
            h->v[k] = (float)strtod(q0, &q);
            if (q == q0 || !(h->v[k] > -1000.0f && h->v[k] < 1000.0f))
                break;
        }
        if (k == TPE_NV && h->type >= 0 && h->type <= 3)
            s_tpe_n++;
    }
    fclose(f);
}
static const TpEdit *tpe_find(const char *n)
{
    int i;
    for (i = 0; i < s_tpe_n; i++)
        if (!_stricmp(s_tpe[i].name, n))
            return &s_tpe[i];
    return NULL;
}
static const TpEdit *tpe_select(const char *name, int forced, int *type)
{
    static ULONGLONG next;
    static FILETIME was;
    static int rd;
    const TpEdit *h;
    char d[4];
    int k;
    if (GetTickCount64() >= next) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        next = GetTickCount64() + 500ull;
        if (!GetFileAttributesExA("mods\\recomp\\fpbody\\holds_edit.txt", GetFileExInfoStandard, &a))
            memset(&a, 0, sizeof a);
        if (!rd || CompareFileTime(&a.ftLastWriteTime, &was)) {
            rd = 1;
            was = a.ftLastWriteTime;
            s_tpe_n = 0;
            tpe_file("mods\\recomp\\fpbody\\holds_edit.txt");
            k = s_tpe_n;
            tpe_file("mods\\recomp\\fpbody\\hold_defaults.txt");     /* the shipped holds + the four types */
            fprintf(stderr, "[TPGUN] hold editor: %d weapons edited, %d hold types\n", k, s_tpe_n - k);
        }
    }
    h = name[0] ? tpe_find(name) : NULL;
    if (!h && (name[0] == 'M' || name[0] == 'm') && (name[1] == 'P' || name[1] == 'p'))
        h = tpe_find(name + 2);                     /* the multiplayer twin (MP45Auto, MPThompson) */
    if (!h && name[0] && !_strnicmp(name, "panzer", 6))
        h = tpe_find("M9Bazooka");
    if (forced >= 0)
        *type = forced;
    else if (h)
        *type = h->type;
    if (!h) {
        d[0] = '@'; d[1] = (char)('0' + (*type & 3)); d[2] = 0;
        h = tpe_find(d);
    }
    return h;
}
static void tpe_feed(const char *name, int forced)
{
    extern volatile float g_tp_hold[TPE_NV];
    extern volatile int g_tp_hold_on;
    int type = g_tp_wtype;
    const TpEdit *h = tpe_select(name, forced, &type);
    g_tp_wtype = type;
    if (h) for (int k = 0; k < TPE_NV; k++) g_tp_hold[k] = h->v[k];
    g_tp_hold_on = h != NULL;
}
static void tph_feed(void)                      /* each frame: this weapon's numbers to the renderer; the file a second after the last change */
{
    extern volatile float g_tp_hadj[6];
    TpHold *h = tph_find(0);
    int k;
    for (k = 0; k < 6; k++)
        g_tp_hadj[k] = h ? h->v[k] * (k < 3 ? 0.01f : 0.0174532925f) : 0.0f;
    tpe_feed(game_tph_name(), h ? h->v[6] : -1);
    if (s_tph_dirty && GetTickCount64() - s_tph_t > 1000ull)
        tph_write();
}
void game_tph_set(int w, int v)
{
    TpHold *h = tph_find(1);
    if (!h)
        return;
    h->v[w] = v < k_tph_lim[w][0] ? k_tph_lim[w][0] : v > k_tph_lim[w][1] ? k_tph_lim[w][1] : v;
    s_tph_dirty = 1;
    s_tph_t = GetTickCount64();
}

/* The flash, smoke and tracer of the player's gun are drawn by the two view updates after the weapon pass (0xF4780, 0xF481D, the weapon's fov) at the
 * first-person muzzle. In third person that camera is moved so the first-person muzzle shows where the muzzle in the soldier's hand is; the camera
 * comes back at the next view update. */
static uint32_t s_tp_fx_p;
static float s_tp_fx_sv[3];
static void tp_fx_back(void)
{
    int i;
    if (!s_tp_fx_p)
        return;
    for (i = 0; i < 3; i++)
        guest_set_f(s_tp_fx_p + 0x100u + 4u * (uint32_t)i, s_tp_fx_sv[i]);
    s_tp_fx_p = 0;
}
/* where the first-person gun has its muzzle, in his eye's axes (right, up, forward): the renderer says where the weapon pass drew it in the world, and which
 * pass that was (a number in the begin marker); the camera of that pass is kept here. Until then a usual place. */
static float s_tp_ring[8][16];
static uint32_t s_tp_pass;
static uint32_t tp_pass_number(void)
{
    s_tp_pass = (s_tp_pass + 1u) & 7u;
    memcpy(s_tp_ring[s_tp_pass], s_tp_orig, sizeof s_tp_orig);
    return s_tp_pass;
}
static void tp_fpm_update(void)
{
    extern volatile float g_tp_fpw[3];
    extern volatile int g_tp_fpw_seq;
    extern volatile long g_tp_fpw_ver;
    static long ver;
    static int nl;
    static ULONGLONG lt;
    const float *o;
    float v[3], w[3];
    int i, sq = g_tp_fpw_seq, ok;
    if (!s_tp_fpm_ok) {
        s_tp_fpm[0] = 0.08f; s_tp_fpm[1] = -0.10f; s_tp_fpm[2] = 0.75f;
        s_tp_fpm_ok = 1;
    }
    if (ver == g_tp_fpw_ver || sq < 0)
        return;
    ver = g_tp_fpw_ver;
    o = s_tp_ring[sq & 7];
    for (i = 0; i < 3; i++)
        w[i] = g_tp_fpw[i];
    for (i = 0; i < 3; i++)
        v[i] = w[0] * o[i] + w[1] * o[4 + i] + w[2] * o[8 + i] + o[12 + i];
    ok = v[2] > 0.1f && v[2] < 2.2f && fabsf(v[0]) < 0.8f && fabsf(v[1]) < 0.8f;
    if (ok)
        memcpy(s_tp_fpm, v, sizeof v);
    if (nl < 200 && GetTickCount64() - lt > (ok ? 5000ull : 1000ull)) {
        lt = GetTickCount64();
        nl++;
        fprintf(stderr, "[TPFX] first-person muzzle in the world %.2f %.2f %.2f = in his eye's axes right %.2f up %.2f forward %.2f%s\n",
                (double)w[0], (double)w[1], (double)w[2], (double)v[0], (double)v[1], (double)v[2], ok ? "" : " (refused, the last good one stays)");
    }
}
static void tp_fx_shift(uint32_t view)
{
    float Q[3], P[3], R[9], t[3], c[3], tw, tv, k;
    uint32_t p = view ? GUEST32(view + 0xE4) : 0;
    int i, j;
    tp_fpm_update();
    if (!p || !s_tp_have || !tp_muzzle(Q))
        return;
    for (i = 0; i < 3; i++) {
        float e = -(s_tp_orig[i * 4 + 0] * s_tp_orig[12] + s_tp_orig[i * 4 + 1] * s_tp_orig[13] + s_tp_orig[i * 4 + 2] * s_tp_orig[14]);
        P[i] = e + s_tp_orig[i * 4 + 0] * s_tp_fpm[0] + s_tp_orig[i * 4 + 1] * s_tp_fpm[1] + s_tp_orig[i * 4 + 2] * s_tp_fpm[2];
        s_tp_fx_sv[i] = t[i] = guest_f(p + 0x100u + 4u * (uint32_t)i);
        for (j = 0; j < 3; j++)
            R[i * 3 + j] = guest_f(p + 0xD0u + 16u * (uint32_t)i + 4u * (uint32_t)j);
    }
    for (j = 0; j < 3; j++)
        c[j] = Q[0] * R[j] + Q[1] * R[3 + j] + Q[2] * R[6 + j] + t[j];
    if (!(c[2] > 0.2f))
        return;
    tw = tanf(guest_f(p + 0xC0) * 0.5f);
    tv = tanf(view_fov_drawn() * 0.00872665f);
    k = tw > 0.05f && tw < 4.0f && tv > 0.05f && tv < 4.0f ? tw / tv : 1.0f;        /* this pass has the weapon's own fov */
    c[0] *= k; c[1] *= k;
    for (j = 0; j < 3; j++)
        guest_set_f(p + 0x100u + 4u * (uint32_t)j, c[j] - (P[0] * R[j] + P[1] * R[3 + j] + P[2] * R[6 + j]));
    s_tp_fx_p = p;
}

static int third_view(uint32_t p, uint32_t ret)
{
    float cur[16], w[16];
    int i;
    static int envd;
    if (!envd) {
        const char *e;
        envd = 1;
        if ((e = getenv("RECOMP_THIRD_COLLIDE")) && e[0] == '0') s_tp_coll = 0;
        if ((e = getenv("RECOMP_THIRD_CULLEYE")) && e[0] == '0') s_tp_eyemove = 0;
        if ((e = getenv("RECOMP_THIRD_TIN")) && atof(e) > 0.0) s_tp_tin = (float)atof(e);
        if ((e = getenv("RECOMP_THIRD_TOUT")) && atof(e) > 0.0) s_tp_tout = (float)atof(e);
        if ((e = getenv("RECOMP_THIRD_PAD")) && atof(e) >= 0.0 && atof(e) < 1.0) s_tp_pad = (float)atof(e);
    }
    if (guest_f(p + 0xC0) < 0.3f) {             /* not a gameplay camera */
        g_nv_ghost.on = 0;
        return 0;
    }
    for (i = 0; i < 16; i++)
        cur[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
    if (ret == 0x80D67u) {
        uint32_t pc = game_pc_get();
        if (!(s_tp_have && memcmp(cur, s_tp_wr, sizeof cur) == 0)) {
            memcpy(s_tp_orig, cur, sizeof cur);
            if (s_tp_set_ok) {                  /* the setter built this matrix from the pulled-back eye: take his real eye back */
                float ec[3], d2 = 0.0f;
                int k;
                for (k = 0; k < 3; k++) {
                    ec[k] = -(cur[k * 4 + 0] * cur[12] + cur[k * 4 + 1] * cur[13] + cur[k * 4 + 2] * cur[14]);
                    d2 += (ec[k] - s_tp_set_new[k]) * (ec[k] - s_tp_set_new[k]);
                }
                if (d2 < 1e-4f) {
                    for (k = 0; k < 3; k++)
                        s_tp_orig[12 + k] = -(cur[0 * 4 + k] * s_tp_set_old[0] + cur[1 * 4 + k] * s_tp_set_old[1] + cur[2 * 4 + k] * s_tp_set_old[2]);
                    s_tp_n_unshift++;
                }
            }
        }
        s_tp_have = 1;
        g_nv_ghost.on = s_gh_on > 0 && pc >= 0x80000000u;
        g_nv_ghost.fp = 0;
        if (g_nv_ghost.on) {                    /* feet at player + 0x90; heading = the camera's forward axis (column 2) flattened */
            gh_track(pc);
            g_nv_ghost.yaw = atan2f(s_tp_orig[6], s_tp_orig[2]);
            g_nv_ghost.eyeh = -(s_tp_orig[8] * s_tp_orig[12] + s_tp_orig[9] * s_tp_orig[13] + s_tp_orig[10] * s_tp_orig[14]) - g_nv_ghost.pos[2];
        }
    } else if (!s_tp_have)
        return 0;
    memcpy(w, s_tp_orig, sizeof w);
    if (ret == 0x80D67u) {                      /* aiming: closer over the shoulder, eased in and out over ~0.15 s */
        double now = fov_now_ms();
        float dt = s_tp_t > 0.0 ? (float)((now - s_tp_t) * 0.001) : 0.0f;
        if (dt > 0.1f) dt = 0.1f;
        s_tp_t = now;
        extern volatile int g_mkb_aim_held;
        int aim = g_mkb_aim_held || game_view_fov_deg() < 60.0f;
        s_tp_ab += ((aim ? 1.0f : 0.0f) - s_tp_ab) * (1.0f - expf(-dt / 0.06f));
        if (s_tp_coll) {                        /* a wall behind or beside him: the camera comes in along the line from his eye (his choice 2026-12-18: in fast, out smooth) */
            extern float game_cam_ray(const float a[3], const float b[3]);
            float b = s_tp_ab * s_tp_ab * (3.0f - 2.0f * s_tp_ab), t[3], e[3], c[3], len, f, kt;
            t[0] = s_tp_orig[12] - (s_tp_side + (s_tp_aimside - s_tp_side) * b);
            t[1] = s_tp_orig[13] - s_tp_up * (1.0f - 0.4f * b);
            t[2] = s_tp_orig[14] + s_tp_dist + (s_tp_aimdist - s_tp_dist) * b;
            for (i = 0; i < 3; i++) {
                e[i] = -(s_tp_orig[i * 4 + 0] * s_tp_orig[12] + s_tp_orig[i * 4 + 1] * s_tp_orig[13] + s_tp_orig[i * 4 + 2] * s_tp_orig[14]);
                c[i] = -(s_tp_orig[i * 4 + 0] * t[0] + s_tp_orig[i * 4 + 1] * t[1] + s_tp_orig[i * 4 + 2] * t[2]);
            }
            len = sqrtf((c[0] - e[0]) * (c[0] - e[0]) + (c[1] - e[1]) * (c[1] - e[1]) + (c[2] - e[2]) * (c[2] - e[2]));
            if (len > 0.05f) {
                float c2[3];
                for (i = 0; i < 3; i++)         /* look a little past the camera: its near plane must stay out of the wall too */
                    c2[i] = e[i] + (c[i] - e[i]) * (len + s_tp_pad) / len;
                f = game_cam_ray(e, c2) * (len + s_tp_pad);         /* metres to the wall */
                kt = (f - s_tp_pad) / len;
                if (kt > 1.0f) kt = 1.0f;
                if (kt < 0.0f) kt = 0.0f;
                if (f < len + s_tp_pad - 1e-3f)
                    s_tp_nhit++;
            } else
                kt = 1.0f;
            s_tp_k += (kt - s_tp_k) * (1.0f - expf(-dt / (kt < s_tp_k ? s_tp_tin : s_tp_tout)));
            if (s_tp_k > kt && kt < s_tp_k - 0.25f)
                s_tp_k = kt + 0.25f;            /* never more than a quarter of the way inside a wall, even for one frame */
            if (now - s_tp_logt > 5000.0) {
                s_tp_logt = now;
                fprintf(stderr, "[THIRD] camera collision: wall hits %u in 5 s, camera now at %.0f %% of its distance (wanted %.0f %%) | culling eye moved to the camera %u, left (not his eye) %u | camera setter moved %u, eye taken back %u\n",
                        s_tp_nhit, (double)(s_tp_k * 100.0f), (double)(kt * 100.0f), s_tp_n_eye, s_tp_n_noeye, s_tp_n_set, s_tp_n_unshift);
                s_tp_n_set = s_tp_n_unshift = 0;
                s_tp_nhit = 0;
                s_tp_n_eye = s_tp_n_noeye = 0;
            }
        } else
            s_tp_k = 1.0f;
    }
    if (ret == 0xF463Fu)
        w[14] += -1000.0f;
    else {                                      /* view = world . M + t: camera right by x = t.x - x, up by y = t.y - y, back by d = t.z + d */
        float b = s_tp_ab * s_tp_ab * (3.0f - 2.0f * s_tp_ab);
        w[12] -= s_tp_k * (s_tp_side + (s_tp_aimside - s_tp_side) * b);
        w[13] -= s_tp_k * (s_tp_up * (1.0f - 0.4f * b));
        w[14] += s_tp_k * (s_tp_dist + (s_tp_aimdist - s_tp_dist) * b);
        if (ret == 0x80D67u) {
            s_tp_lS = s_tp_k * (s_tp_side + (s_tp_aimside - s_tp_side) * b);
            s_tp_lU = s_tp_k * (s_tp_up * (1.0f - 0.4f * b));
            s_tp_lD = s_tp_k * (s_tp_dist + (s_tp_aimdist - s_tp_dist) * b);
        }
    }
    for (i = 12; i < 16; i++)
        guest_set_f(p + 0xD0u + 4u * (uint32_t)i, w[i]);
    if (ret != 0xF463Fu && s_tp_eyemove) {      /* CORNERS (his video 2026-12-18): the game culls soldiers from the eye at params + 0x60 (as the freecam
                                                 * found), but the picture is taken from behind him: the eye there = the pulled-back camera (no frame cost) */
        float e0[3], ce[3], d2 = 0.0f, w2 = 0.0f;
        for (i = 0; i < 3; i++) {
            float g = guest_f(p + 0x60u + 4u * (uint32_t)i);
            e0[i] = -(s_tp_orig[i * 4 + 0] * s_tp_orig[12] + s_tp_orig[i * 4 + 1] * s_tp_orig[13] + s_tp_orig[i * 4 + 2] * s_tp_orig[14]);
            ce[i] = -(s_tp_orig[i * 4 + 0] * w[12] + s_tp_orig[i * 4 + 1] * w[13] + s_tp_orig[i * 4 + 2] * w[14]);
            d2 += (g - e0[i]) * (g - e0[i]);
            w2 += (g - s_tp_eyew[i]) * (g - s_tp_eyew[i]);
        }
        if (d2 < 0.25f || (s_tp_eyew_ok && w2 < 1e-6f)) {     /* it holds his eye (or what we wrote): move it */
            for (i = 0; i < 3; i++) {
                guest_set_f(p + 0x60u + 4u * (uint32_t)i, ce[i]);
                s_tp_eyew[i] = ce[i];
            }
            s_tp_eyew_ok = 1;
            s_tp_n_eye++;
        } else
            s_tp_n_noeye++;
    }
    if (ret == 0x80D67u) {                      /* the camera as written, for the renderer: the own body's view with no soldier on screen (nv2a_pb_exec cpb_tp_synth) */
        extern volatile float g_tp_view[4][17];
        extern volatile long g_tp_seq;
        long sq = g_tp_seq + 1;
        volatile float *d = g_tp_view[sq & 3];
        for (i = 0; i < 16; i++)
            d[i] = i < 12 ? cur[i] : w[i];
        d[16] = view_fov_drawn();           /* the drawn one: the third person FOV rows change it while the game's own stays */
        InterlockedExchange(&g_tp_seq, sq);
    }
    if (ret == 0x80D67u && s_fpb_on > 0) {      /* the own multiplayer body, third-person test: whole, at his feet, turning with the camera (eye = the pulled-back one) */
        uint32_t pc = game_pc_get();
        float ce[3];
        for (i = 0; i < 3; i++)
            ce[i] = -(s_tp_orig[i * 4 + 0] * w[12] + s_tp_orig[i * 4 + 1] * w[13] + s_tp_orig[i * 4 + 2] * w[14]);
        if (pc >= 0x80000000u) {
            extern volatile int g_mkb_aim_held;
            float up = s_tp_orig[10];
            g_tp_pitch = asinf(up > 1.0f ? 1.0f : up < -1.0f ? -1.0f : up);
            g_tp_aimpose = g_mkb_aim_held != 0;
            g_tp_wtype = tp_weapon_type();
            tph_feed();
            tpa_jump(pc, 0);
            fpb_feed(pc, s_tp_orig, 2, ce);
            s_tp_yaw = fpb_heading(s_tp_orig) - 1.5707963f;
        }
        s_tp_fin_p = p;                         /* the final matrix is taken after the camera bob (sub_0018E150_enter) */
    }
    if (ret == 0x80D67u && g_nv_ghost.on) {     /* the camera's eye after the pull-back: eye = -M * t (rows of M against the translation row) */
        g_nv_ghost.eye[0] = -(cur[0] * w[12] + cur[1] * w[13] + cur[2] * w[14]);
        g_nv_ghost.eye[1] = -(cur[4] * w[12] + cur[5] * w[13] + cur[6] * w[14]);
        g_nv_ghost.eye[2] = -(cur[8] * w[12] + cur[9] * w[13] + cur[10] * w[14]);
    }
    memcpy(s_tp_wr, cur, sizeof cur);           /* what the matrix holds now: the rotation as it was, the translation row replaced */
    for (i = 12; i < 16; i++)
        s_tp_wr[i] = w[i];
    return 1;
}

/* FREECAM: a camera that flies free of the player. Key (default Insert; RECOMP_FREECAM_KEY = a virtual-key number) or the F1 row
 * "Freecam" toggles it. The camera transform at params + 0xD0 (see gun_sway_view) is written in full on every view-update call: the
 * eye, yaw and pitch are kept here. The weapon pass gets the camera 1000 behind so the first-person gun is not drawn. Mouse (taken from
 * the look hook, game_patches.c aim_inject_yaw, and here once a frame) and the right stick turn; WASD / the left stick fly along the view;
 * Space or the right trigger up, C or the left trigger down, Shift or the left-stick click fast, Ctrl slow. The input filter
 * (g_xbox_input_filter) empties the pad the game sees while it is on, except Start and Back, so the soldier stands still and the
 * pause menu still works. World frozen (default): the frame time handed to the game is scaled down to almost nothing
 * (game_patch_000137C0), so enemies, physics and scripts stand still; world running: only the camera moves.
 * ini freecam_world (0 frozen, 1 running), freecam_speed (1..5). RECOMP_FREECAM_LOG=1 logs the toggles. */
typedef struct { DWORD pkt; WORD btn; BYTE an[8]; SHORT lx, ly, rx, ry; } FcPad;   /* XBOX_INPUT_STATE (xinput_xbox.h) */
extern void (*g_xbox_input_filter)(void *pState);
extern volatile long g_input_block;
int mkb_native_aim_take(float *yaw, float *pitch);
void mkb_freecam_move(float *right, float *forward);

static int s_kc_cam;                            /* the kill cam is writing the camera (kill_cam.c gives the pose; the writing below is the free camera's) */
extern int game_killcam_active(void);
extern int game_deadeye_active(void);           /* dead_eye.c (in game_patches.c) */
extern int game_deadeye_pad(int fire_down, int adren_down);
extern void game_deadeye_cam(const float *eye, const float *fwd, const float *right, const float *up, float px, float py, int play, double now);
extern void game_deadeye_abort(void);
extern void game_kc_abort(void);
static int s_fc_on;                             /* flying now */
static int s_fc_want;                           /* asked for (key or menu) */
static int s_fc_cfgd, s_fc_world, s_fc_speed = 3, s_fc_log;
static int s_fc_keyboard;
static int s_fc_key = VK_INSERT;
static int s_fc_pos_ok;                         /* params + 0x60 is the eye position: write it too */
static int s_fc_hand = 1;                      /* +1 right-handed (right x up = forward), -1 mirrored */
static uint32_t s_fc_main;                      /* the view that may fly (first player's) */
static double s_fc_main_ms;                     /* last time it was seen */
static uint32_t s_fc_view0, s_fc_seen;         /* the view flown from, and the last game frame it was seen */
static float s_fc_eye[3], s_fc_yaw, s_fc_pitch, s_fc_mdy, s_fc_mdp;
static volatile int s_fc_lx, s_fc_ly, s_fc_rx, s_fc_ry, s_fc_up, s_fc_dn, s_fc_fast;
static double s_fc_t;

static void fc_filter(void *ps)
{
    FcPad *s = (FcPad *)ps;
    int dm = 0;
    if (GUEST8(0x378964) == 1)                  /* a menu is up (the pause menu keeps its pad) */
        return;
    {   extern void game_qte_pad(int);
        game_qte_pad((s->btn & 0x0080) != 0);    /* MELEE COUNTER: the melee button (right stick click), seen before anything empties the pad */
    }
    {   extern int game_heal_pad_block(void);
        if (game_heal_pad_block()) {            /* HEAL ANIMATION (heal_anim.c): the buttons are held back while it plays, the sticks stay (walk, look) */
            s->btn &= 0x0030;
            memset(s->an, 0, sizeof s->an);
        }
    }
    if (game_deadeye_active())                  /* DEAD EYE (dead_eye.c): marking keeps only the right stick, the volley nothing; it can also hold fire */
        dm = game_deadeye_pad(s->an[7] > 100, s->an[4] > 100);      /* an[7] = RT (fire), an[4] = Black (activate adrenaline) */
    if (dm) {
        SHORT rx = s->rx, ry = s->ry;
        s->btn &= 0x0030;                       /* Start and Back stay */
        memset(s->an, 0, sizeof s->an);
        s->lx = s->ly = 0;
        s->rx = (dm & 1) ? rx : 0;
        s->ry = (dm & 1) ? ry : 0;
        if (dm & 4)
            s->an[7] = 255;
        return;
    }
    if (!s_fc_on && !game_killcam_active())     /* not flying (the kill cam holds the pad too) */
        return;
    s_fc_lx = s->lx;
    s_fc_ly = s->ly;
    s_fc_rx = s->rx;
    s_fc_ry = s->ry;
    s_fc_up = s->an[7] > 100;
    s_fc_dn = s->an[6] > 100;
    s_fc_fast = (s->btn & 0x0040) != 0;
    s->btn &= 0x0030;                           /* Start and Back stay */
    memset(s->an, 0, sizeof s->an);
    s->lx = s->ly = s->rx = s->ry = 0;
}

static void fc_cfg(void)
{
    const char *e;
    if (s_fc_cfgd)
        return;
    s_fc_cfgd = 1;
    s_fc_keyboard = getenv("RECOMP_FREECAM_KEYBOARD") != NULL;
    e = getenv("RECOMP_FREECAM_WORLD");
    s_fc_world = e && e[0] == '1';
    e = getenv("RECOMP_FREECAM_SPEED");
    if (e && e[0])
        s_fc_speed = atoi(e) < 1 ? 1 : atoi(e) > 5 ? 5 : atoi(e);
    e = getenv("RECOMP_FREECAM_KEY");
    if (e && e[0] && atoi(e) > 0 && atoi(e) < 256)
        s_fc_key = atoi(e);
    e = getenv("RECOMP_FREECAM_LOG");
    s_fc_log = e && e[0] == '1';
    g_xbox_input_filter = fc_filter;
}

int  game_freecam_get(void)         { fc_cfg(); return s_fc_want; }
void game_freecam_set(int on)       { fc_cfg(); s_fc_want = on ? 1 : 0; }
int  game_freecamworld_get(void)    { fc_cfg(); return s_fc_world; }
void game_freecamworld_set(int v)   { fc_cfg(); s_fc_world = v ? 1 : 0; }
int  game_freecamspeed_get(void)    { fc_cfg(); return s_fc_speed; }
void game_freecamspeed_set(int v)   { fc_cfg(); s_fc_speed = v < 1 ? 1 : v > 5 ? 5 : v; }
int  game_freecam_active(void)      { return s_fc_on; }
int  game_freecam_frozen(void)      { return s_fc_on && !s_fc_world; }
void game_freecam_mouse(float dyaw, float dpitch) { s_fc_mdy += dyaw; s_fc_mdp += dpitch; }

/* A level starts loading (open of loading.viv / level_a.str, from rs_open_hook): end the flight, or the frozen world and the
 * blocked pad carry over into the next level. The view object can be the same one, so no view test can see this. */
void game_blood_reset(const char *why);
void game_freecam_levelload(void)
{
    game_blood_reset("level load");             /* a new level: a clean weapon, a clean view */
    s_fc_main = 0;                              /* the next level has its own view object */
    game_kc_abort();                            /* KILL CAM: ends, and forgets the soldiers of the old level */
    { extern void game_cg_levelload(void); game_cg_levelload(); }   /* CORPSE GHOST: the copies belong to the old level */
    { extern void game_lod_dead_levelload(void); game_lod_dead_levelload(); }   /* the dead-soldier set belongs to the old level */
    game_deadeye_abort();                       /* DEAD EYE: the frozen world must not carry over */
    { extern void game_qte_abort(void); game_qte_abort(); }   /* MELEE COUNTER */
    s_kc_cam = 0;
    if (s_fc_on || s_fc_want) {
        s_fc_on = 0;
        s_fc_want = 0;
        if (s_fc_log)
            fprintf(stderr, "[FREECAM] off (level load)\n");
    }
}

static int fc_fg(void)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

static float fc_dz(int v)                       /* a stick value, -1..1 with a dead zone */
{
    float f = (float)v / 32767.0f;
    if (f > -0.15f && f < 0.15f)
        return 0.0f;
    return f > 1.0f ? 1.0f : f < -1.0f ? -1.0f : f;
}

static int fc_view(uint32_t view, uint32_t p, uint32_t ret)
{
    static int keydn;
    float m[16], f[3], r[3], u[3], cp;
    int i;
    fc_cfg();
    if (s_fc_on) {  /* a level change (quit from the pause menu, next mission) must end the flight: the old view object is gone, so
                     * this function would never see it again and the world would stay frozen with the pad blocked */
        if (view == s_fc_view0) {
            s_fc_seen = g_game_frames;
        } else if (g_game_frames < s_fc_seen || g_game_frames - s_fc_seen > 30u) {
            s_fc_on = 0;
            s_fc_want = 0;
            if (s_fc_log)
                fprintf(stderr, "[FREECAM] off (level changed, old view %08X now %08X)\n", s_fc_view0, view);
        }
    }
    if (view != s_fc_main)                      /* only the main (first player's) view flies, see fc_track_main */
        return 0;
    if (ret == 0x80D67u) {
        int k = fc_fg() && (GetAsyncKeyState(s_fc_key) & 0x8000) != 0;
        {   /* IN-GAME EDITOR (game_patches.c): one call a frame; returns at once unless RECOMP_EDITOR_LOG=1 */
            extern void game_editor_tick(const float *eye, const float *fwd, int fc_on);
            extern void game_editor_view(const float *right, const float *up, float px, float py);
            float fwd[3], cpe = cosf(s_fc_pitch), er[3], eu[3];
            fwd[0] = cpe * cosf(s_fc_yaw);
            fwd[1] = cpe * sinf(s_fc_yaw);
            fwd[2] = sinf(s_fc_pitch);
            er[0] = -(float)s_fc_hand * sinf(s_fc_yaw);             /* the camera basis as written to the view below */
            er[1] = (float)s_fc_hand * cosf(s_fc_yaw);
            er[2] = 0.0f;
            eu[0] = (float)s_fc_hand * (fwd[1] * er[2] - fwd[2] * er[1]);
            eu[1] = (float)s_fc_hand * (fwd[2] * er[0] - fwd[0] * er[2]);
            eu[2] = (float)s_fc_hand * (fwd[0] * er[1] - fwd[1] * er[0]);
            if (s_fc_on) {                      /* the mouse ray of the editor window: 1 / tan of the half angles */
                float tH = guest_f(p + 0xB8u), tV = guest_f(p + 0xBCu), m0 = guest_f(p + 0x110u), m5 = guest_f(p + 0x110u + 20u), px, py;
                static unsigned nlog;
                if (tH > 0.1f && tH < 10.0f && tV > 0.1f && tV < 10.0f) {
                    px = 1.0f / tH;
                    py = 1.0f / tV;
                } else if (m0 > 0.0f && m5 > 0.0f) {    /* the matrix at +0x110 held a scaled copy in the log: only its x : y ratio is believed (vertical view 70 degrees) */
                    py = 1.0f / tanf(35.0f * 3.14159265f / 180.0f);
                    px = py * (m0 / m5);
                } else {
                    px = m0;
                    py = m5;
                }
                if (s_fc_log && nlog < 6 && (++nlog)) {
                    fprintf(stderr, "[FREECAM] editor view: tan half angles %.4f %.4f, matrix %.3f %.3f -> proj %.3f %.3f\n", (double)tH, (double)tV, (double)m0, (double)m5, (double)px, (double)py);
                }
                game_editor_view(er, eu, px, py);
            }
            game_editor_tick(s_fc_eye, fwd, s_fc_on);
        }
        int play = guest_f(p + 0xC0) >= 0.3f && game_pc_get() >= 0x80000000u;
        if (k && !keydn && !game_killcam_active() && !game_deadeye_active())      /* the kill cam owns the camera for a few seconds; Dead Eye owns the pad */
            s_fc_want = !s_fc_want;
        keydn = k;
        if (s_fc_on && !play)
            s_fc_want = 0;                      /* a cut scene or a level change ends it */
        if (s_fc_want && !s_fc_on && play && GUEST8(0x378964) != 1) {
            float fw[3];
            for (i = 0; i < 16; i++)
                m[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
            for (i = 0; i < 3; i++) {
                s_fc_eye[i] = -(m[i * 4 + 0] * m[12] + m[i * 4 + 1] * m[13] + m[i * 4 + 2] * m[14]);
                fw[i] = m[i * 4 + 2];
            }
            {   /* handedness: (right x up) . forward */
                float cx = m[4] * m[9] - m[8] * m[5], cy = m[8] * m[1] - m[0] * m[9], cz = m[0] * m[5] - m[4] * m[1];
                s_fc_hand = cx * fw[0] + cy * fw[1] + cz * fw[2] >= 0.0f ? 1 : -1;
            }
            {   /* the game's own culling and LOD read the eye position at params + 0x60 (sub_00130010: distance from it, not from the
                 * matrix): if it holds the eye now, it is moved with the camera, or things far from the soldier vanish */
                float dx = guest_f(p + 0x60) - s_fc_eye[0], dy = guest_f(p + 0x64) - s_fc_eye[1], dz = guest_f(p + 0x68) - s_fc_eye[2];
                s_fc_pos_ok = dx * dx + dy * dy + dz * dz < 0.25f;
                if (s_fc_log)
                    fprintf(stderr, "[FREECAM] params+0x60 %.2f %.2f %.2f vs eye %.2f %.2f %.2f -> %s\n", (double)guest_f(p + 0x60),
                            (double)guest_f(p + 0x64), (double)guest_f(p + 0x68), (double)s_fc_eye[0], (double)s_fc_eye[1],
                            (double)s_fc_eye[2], s_fc_pos_ok ? "moved with the camera" : "left alone");
            }
            s_fc_yaw = atan2f(fw[1], fw[0]);
            s_fc_pitch = asinf(fw[2] > 1.0f ? 1.0f : fw[2] < -1.0f ? -1.0f : fw[2]);
            s_fc_mdy = s_fc_mdp = 0.0f;
            s_fc_t = fov_now_ms();
            s_fc_view0 = view;
            s_fc_seen = g_game_frames;
            s_fc_on = 1;
            if (s_fc_log)
                fprintf(stderr, "[FREECAM] ON eye %.2f %.2f %.2f yaw %.3f pitch %.3f hand %d world %s\n", (double)s_fc_eye[0],
                        (double)s_fc_eye[1], (double)s_fc_eye[2], (double)s_fc_yaw, (double)s_fc_pitch, s_fc_hand,
                        s_fc_world ? "running" : "frozen");
        } else if (!s_fc_want && s_fc_on) {
            s_fc_on = 0;
            if (s_fc_log)
                fprintf(stderr, "[FREECAM] off\n");
        } else if (s_fc_want && !s_fc_on && !play) {
            s_fc_want = 0;
        }
        if (!s_fc_on) {
            /* KILL CAM (kill_cam.c): the game's own camera is read here and handed over; while the kill cam runs it gives the pose to write */
            extern int game_kc_frame(const float *cam, int play, double now, float *out);
            float km[16], kf[3], ke[3], kc_cam[5], ko[5];
            int ki;
            for (ki = 0; ki < 16; ki++)
                km[ki] = guest_f(p + 0xD0u + 4u * (uint32_t)ki);
            for (ki = 0; ki < 3; ki++) {
                ke[ki] = -(km[ki * 4 + 0] * km[12] + km[ki * 4 + 1] * km[13] + km[ki * 4 + 2] * km[14]);
                kf[ki] = km[ki * 4 + 2];
            }
            if (!game_killcam_active()) {       /* the matrix is the game's own: measure handedness and the position field now (the free camera does the same when it starts) */
                float cx = km[4] * km[9] - km[8] * km[5], cy = km[8] * km[1] - km[0] * km[9], cz = km[0] * km[5] - km[4] * km[1];
                float dx = guest_f(p + 0x60) - ke[0], dy = guest_f(p + 0x64) - ke[1], dz = guest_f(p + 0x68) - ke[2];
                s_fc_hand = cx * kf[0] + cy * kf[1] + cz * kf[2] >= 0.0f ? 1 : -1;
                s_fc_pos_ok = dx * dx + dy * dy + dz * dz < 0.25f;
            }
            kc_cam[0] = ke[0]; kc_cam[1] = ke[1]; kc_cam[2] = ke[2];
            kc_cam[3] = atan2f(kf[1], kf[0]);
            kc_cam[4] = asinf(kf[2] > 1.0f ? 1.0f : kf[2] < -1.0f ? -1.0f : kf[2]);
            { extern void game_holt_view(float yaw, int hand); game_holt_view(kc_cam[3], s_fc_hand); }   /* holt_voice.c pans the wall echoes */
            { extern void game_airstrike_view(const float *eye, const float *fwd); game_airstrike_view(ke, kf); }   /* airstrike.c: where he aims */
            if (!game_killcam_active()) {       /* DEAD EYE (dead_eye.c): the game's own camera basis and projection scales, same as the editor view above */
                float dyaw = kc_cam[3], dr[3], du[3], dpx, dpy, tH = guest_f(p + 0xB8u), tV = guest_f(p + 0xBCu), m0 = guest_f(p + 0x110u), m5 = guest_f(p + 0x110u + 20u);
                dr[0] = -(float)s_fc_hand * sinf(dyaw);
                dr[1] = (float)s_fc_hand * cosf(dyaw);
                dr[2] = 0.0f;
                du[0] = (float)s_fc_hand * (kf[1] * dr[2] - kf[2] * dr[1]);
                du[1] = (float)s_fc_hand * (kf[2] * dr[0] - kf[0] * dr[2]);
                du[2] = (float)s_fc_hand * (kf[0] * dr[1] - kf[1] * dr[0]);
                if (tH > 0.1f && tH < 10.0f && tV > 0.1f && tV < 10.0f) {
                    dpx = 1.0f / tH;
                    dpy = 1.0f / tV;
                } else if (m0 > 0.0f && m5 > 0.0f) {
                    dpy = 1.0f / tanf(35.0f * 3.14159265f / 180.0f);
                    dpx = dpy * (m0 / m5);
                } else {
                    dpx = m0 > 0.0f ? m0 : 1.0f;
                    dpy = m5 > 0.0f ? m5 : 1.0f;
                }
                game_deadeye_cam(ke, kf, dr, du, dpx, dpy, play, fov_now_ms());
            }
            if (game_kc_frame(kc_cam, play, fov_now_ms(), ko)) {
                s_fc_eye[0] = ko[0]; s_fc_eye[1] = ko[1]; s_fc_eye[2] = ko[2];
                s_fc_yaw = ko[3];
                s_fc_pitch = ko[4];
                s_kc_cam = 1;
            } else {
                s_kc_cam = 0;
                return 0;
            }
        } else {   /* once a frame: turn and fly */
            double now = fov_now_ms(), dt = (now - s_fc_t) * 0.001;
            float my = 0.0f, mp = 0.0f, tx, ty, sp, mvf, mvr, mvu;
            static const float k_speed[5] = { 2.0f, 4.0f, 7.0f, 12.0f, 20.0f };
            s_fc_t = now;
            if (dt < 0.0f || dt > 0.1)
                dt = 0.1;
            if (!g_input_block && GUEST8(0x378964) != 1) {
                if (mkb_native_aim_take(&my, &mp)) {    /* always called: it keeps the mouse deltas off the stick */
                    extern int game_editor_look_ok(void);
                    if (game_editor_look_ok()) {        /* the editor window frees the pointer: the mouse turns the camera only while the right button is held */
                        s_fc_mdy += my;
                        s_fc_mdp += mp;
                    }
                }
                tx = s_fc_mdy + (s_fc_keyboard ? 0.0f : fc_dz(s_fc_rx) * 2.4f * (float)dt);
                ty = s_fc_mdp + (s_fc_keyboard ? 0.0f : fc_dz(s_fc_ry) * 1.8f * (float)dt);
                s_fc_mdy = s_fc_mdp = 0.0f;
                s_fc_yaw += (float)s_fc_hand * tx;
                s_fc_pitch += ty;
                if (s_fc_pitch > 1.5f) s_fc_pitch = 1.5f;
                if (s_fc_pitch < -1.5f) s_fc_pitch = -1.5f;
                sp = k_speed[s_fc_speed - 1];
                mvf = mvr = 0.0f;
                if (fc_fg()) {
                    if (s_fc_keyboard) mkb_freecam_move(&mvr, &mvf);
                    if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) || (!s_fc_keyboard && s_fc_fast)) sp *= 4.0f;
                    if (GetAsyncKeyState(VK_CONTROL) & 0x8000) sp *= 0.25f;
                    mvu = ((GetAsyncKeyState(VK_SPACE) & 0x8000) ? 1.0f : 0.0f) - ((GetAsyncKeyState('C') & 0x8000) ? 1.0f : 0.0f);
                } else {
                    mvu = 0.0f;
                }
                if (!s_fc_keyboard) {
                    extern int game_editor_window_up(void);
                    if (!game_editor_window_up())       /* the editor window uses the mouse buttons: they (the pad triggers they press) do not fly up / down then */
                        mvu += (s_fc_up ? 1.0f : 0.0f) - (s_fc_dn ? 1.0f : 0.0f);
                    mvf = fc_dz(s_fc_ly);
                    mvr = fc_dz(s_fc_lx);
                }
                {
                    float cpp = cosf(s_fc_pitch), fx = cpp * cosf(s_fc_yaw), fy = cpp * sinf(s_fc_yaw), fz = sinf(s_fc_pitch);
                    float rx = -(float)s_fc_hand * sinf(s_fc_yaw), ry = (float)s_fc_hand * cosf(s_fc_yaw);
                    float step = sp * (float)dt;
                    s_fc_eye[0] += (fx * mvf + rx * mvr) * step;
                    s_fc_eye[1] += (fy * mvf + ry * mvr) * step;
                    s_fc_eye[2] += (fz * mvf + mvu) * step;
                }
            }
        }
    }
    if (!s_fc_on && !s_kc_cam)
        return 0;
    cp = cosf(s_fc_pitch);
    f[0] = cp * cosf(s_fc_yaw);
    f[1] = cp * sinf(s_fc_yaw);
    f[2] = sinf(s_fc_pitch);
    r[0] = -(float)s_fc_hand * sinf(s_fc_yaw);      /* right = hand * (Z x forward), normalised */
    r[1] = (float)s_fc_hand * cosf(s_fc_yaw);
    r[2] = 0.0f;
    u[0] = (float)s_fc_hand * (f[1] * r[2] - f[2] * r[1]);          /* up = hand * (forward x right) */
    u[1] = (float)s_fc_hand * (f[2] * r[0] - f[0] * r[2]);
    u[2] = (float)s_fc_hand * (f[0] * r[1] - f[1] * r[0]);
    for (i = 0; i < 3; i++) {
        guest_set_f(p + 0xD0u + 16u * (uint32_t)i + 0u, r[i]);
        guest_set_f(p + 0xD0u + 16u * (uint32_t)i + 4u, u[i]);
        guest_set_f(p + 0xD0u + 16u * (uint32_t)i + 8u, f[i]);
    }
    if (s_fc_pos_ok) {
        guest_set_f(p + 0x60u, s_fc_eye[0]);
        guest_set_f(p + 0x64u, s_fc_eye[1]);
        guest_set_f(p + 0x68u, s_fc_eye[2]);
    }
    guest_set_f(p + 0x100u, -(s_fc_eye[0] * r[0] + s_fc_eye[1] * r[1] + s_fc_eye[2] * r[2]));
    guest_set_f(p + 0x104u, -(s_fc_eye[0] * u[0] + s_fc_eye[1] * u[1] + s_fc_eye[2] * u[2]));
    guest_set_f(p + 0x108u, -(s_fc_eye[0] * f[0] + s_fc_eye[1] * f[1] + s_fc_eye[2] * f[2]) - (ret == 0xF463Fu ? 1000.0f : 0.0f));
    {   /* cached view*projection (p+0x150 = p+0xD0 x p+0x110, same math as sub_00014560): the
           game only rebuilds it when byte p+0x193 is 0, so refresh it ourselves, else the cull
           and sort code keep using the soldier's own camera */
        float A[16], B[16];
        int a, b, k;
        for (i = 0; i < 16; i++) {
            A[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
            B[i] = guest_f(p + 0x110u + 4u * (uint32_t)i);
        }
        for (a = 0; a < 4; a++)
            for (b = 0; b < 4; b++) {
                float s = 0.0f;
                for (k = 0; k < 4; k++)
                    s += A[a * 4 + k] * B[k * 4 + b];
                guest_set_f(p + 0x150u + 4u * (uint32_t)(a * 4 + b), s);
            }
    }
    return 1;
}

/* Called by hand from sub_0018CE80 (gen/recomp_0045.c, loc_0018CE96), the game's camera setter: it copies the camera block at
 * params + 0x30..0x6F (rows right / forward / up / position), applies the shake, hands the copy to the renderer (vtable + 0xEC,
 * frustum planes) and rebuilds the view matrix at +0xD0 from it (sub_0018B540: +0xD0 row k = (row0[k], row2[k], row1[k]),
 * translation = -(pos . row0, pos . row2, pos . row1)). Writing the free camera into the block itself makes all of those agree. */
void game_fc_setter(uint32_t p)
{
    static unsigned n;
    float cp, f[3], r[3], u[3];
    int i;
    if (!p)
        return;
    if (!(s_fc_on || (s_kc_cam && game_killcam_active()))) {
        s_tp_set_ok = 0;
        if (tp_active() && s_tp_have && s_tp_eyemove && guest_f(p + 0xC0) >= 0.3f && (s_tp_lS != 0.0f || s_tp_lU != 0.0f || s_tp_lD != 0.0f)) {
            /* third person: the block's eye pulled back along its own axes (right +0x30, forward +0x40, up +0x50) by this frame's offset */
            float g[3], dn = 0.0f, dw = 0.0f;
            static int had;
            for (i = 0; i < 3; i++) {
                g[i] = guest_f(p + 0x60u + 4u * (uint32_t)i);
                dn += (g[i] - s_tp_set_new[i]) * (g[i] - s_tp_set_new[i]);
                dw += (g[i] - s_tp_eyew[i]) * (g[i] - s_tp_eyew[i]);
            }
            if (!(had && (dn < 1e-6f || (s_tp_eyew_ok && dw < 1e-6f))))   /* still what we wrote (the game did not rewrite it): keep his last real eye, never add twice */
                for (i = 0; i < 3; i++)
                    s_tp_set_old[i] = g[i];
            had = 1;
            for (i = 0; i < 3; i++) {
                float e = s_tp_set_old[i];
                s_tp_set_new[i] = e + s_tp_lS * guest_f(p + 0x30u + 4u * (uint32_t)i) + s_tp_lU * guest_f(p + 0x50u + 4u * (uint32_t)i)
                                    - s_tp_lD * guest_f(p + 0x40u + 4u * (uint32_t)i);
                guest_set_f(p + 0x60u + 4u * (uint32_t)i, s_tp_set_new[i]);
            }
            s_tp_set_ok = 1;
            s_tp_n_set++;
        } else if (!tp_active() && s_tp_lD != 0.0f) {      /* third person just ended: his real eye back, if the block still holds ours */
            float dn = 0.0f, dw = 0.0f, g;
            for (i = 0; i < 3; i++) {
                g = guest_f(p + 0x60u + 4u * (uint32_t)i);
                dn += (g - s_tp_set_new[i]) * (g - s_tp_set_new[i]);
                dw += (g - s_tp_eyew[i]) * (g - s_tp_eyew[i]);
            }
            if (dn < 1e-4f || dw < 1e-4f)
                for (i = 0; i < 3; i++)
                    guest_set_f(p + 0x60u + 4u * (uint32_t)i, s_tp_set_old[i]);
            s_tp_lS = s_tp_lU = s_tp_lD = 0.0f;
        }
        return;
    }
    n++;
    if (s_fc_log && (n % 120u) == 1u)
        fprintf(stderr, "[FREECAM] camera setter hit %u (eye %.1f %.1f %.1f)\n", n, (double)s_fc_eye[0], (double)s_fc_eye[1], (double)s_fc_eye[2]);
    cp = cosf(s_fc_pitch);
    f[0] = cp * cosf(s_fc_yaw);
    f[1] = cp * sinf(s_fc_yaw);
    f[2] = sinf(s_fc_pitch);
    r[0] = -(float)s_fc_hand * sinf(s_fc_yaw);
    r[1] = (float)s_fc_hand * cosf(s_fc_yaw);
    r[2] = 0.0f;
    u[0] = (float)s_fc_hand * (f[1] * r[2] - f[2] * r[1]);
    u[1] = (float)s_fc_hand * (f[2] * r[0] - f[0] * r[2]);
    u[2] = (float)s_fc_hand * (f[0] * r[1] - f[1] * r[0]);
    for (i = 0; i < 3; i++) {
        guest_set_f(p + 0x30u + 4u * (uint32_t)i, r[i]);
        guest_set_f(p + 0x40u + 4u * (uint32_t)i, f[i]);
        guest_set_f(p + 0x50u + 4u * (uint32_t)i, u[i]);
        guest_set_f(p + 0x60u + 4u * (uint32_t)i, s_fc_eye[i]);
    }
}

/* The main (first player's) view: the first one seen, and a new one once the old one has been silent for 1.5 s (a level loaded:
 * every level has its own view object). game_freecam_levelload clears it too. Returns 1 for the main view. */
/* The blood of the life before (the weapon's and the screen's splatters, the 3D puffs) goes when a mission restarts or a level loads.
 * A restart may not open level_a.str again, so the main view is also watched: silent for 1.5 s and then back with a new view object
 * or a new player object ([0x3E8D08]) = a restart. [BLOODRESET] in the log says what fired. */
extern void recomp_screenfx_clear(void);
extern void blood_puff_clear(void);
void game_blood_reset(const char *why)
{
    nv2a_gpu_weapon_clean();
    recomp_screenfx_clear();
    blood_puff_clear();
    { extern void game_gib_clear(void); game_gib_clear(); }                         /* GIBS: the pieces of the life before */
    { extern void blood_flow_clear(void); blood_flow_clear(); }                     /* BLOOD FLOW: the wet blood of the life before */
    { extern void blood_pool_clear(void); extern void game_pool_pend_clear(void); blood_pool_clear(); game_pool_pend_clear(); }                     /* BLOOD POOLS: the pools of the life before */
    { extern void game_armor_reset(const char *why); game_armor_reset(why); }       /* ARMOR: a new life starts without armor */
    { extern void game_smoke_reset(const char *why); game_smoke_reset(why); }       /* SMOKE: no clouds, no canisters of the life before */
    fprintf(stderr, "[BLOODRESET] %s\n", why);
}

static int fc_track_main(uint32_t view)
{
    static uint32_t s_br_cam;
    double nowms = fov_now_ms(), gap = nowms - s_fc_main_ms;
    int fresh = 0;
    uint32_t cam;
    if (!s_fc_main || (view != s_fc_main && gap > 1500.0)) {
        fresh = s_fc_main != 0;
        s_fc_main = view;
    }
    if (view != s_fc_main)
        return 0;
    cam = GUEST32(0x3E8D08);
    if (s_fc_main_ms > 0.0 && gap > 1500.0 && (fresh || cam != s_br_cam))
        game_blood_reset(fresh ? "new view object after a pause" : "new player object after a pause");
    s_br_cam = cam;
    s_fc_main_ms = nowms;
    return 1;
}

static double s_gs_seen_ms[2];                  /* when each gun-sway slot's view was last seen */

/* Weapon Lighting is configured by recomp_settings.c. Blood, dust and rain drops
 * on the weapon and hands are three settings of their own (0 Off, 1 Low,
 * 2 Medium, 3 High): ini weapon_blood / weapon_dust / weapon_rain, env RECOMP_WEAPON_BLOOD / _DUST / _RAIN. */
extern void nv2a_gpu_weapon_config(int level);
extern int nv2a_gpu_weapon_dirt_level(int kind);
extern void nv2a_gpu_weapon_dirt_config(int kind, int level);
extern int nv2a_gpu_weapon_active(void);
static int s_wl_init;
static void wl_cfg(void)
{
    const char *e;
    if (s_wl_init)
        return;
    s_wl_init = 1;
    e = getenv("RECOMP_WEAPON_BLOOD");
    nv2a_gpu_weapon_dirt_config(0, e && e[0] ? atoi(e) : 2);
    e = getenv("RECOMP_WEAPON_DUST");
    nv2a_gpu_weapon_dirt_config(1, e && e[0] ? atoi(e) : 2);
    e = getenv("RECOMP_WEAPON_RAIN");
    nv2a_gpu_weapon_dirt_config(2, e && e[0] ? atoi(e) : 2);
}
int  game_weaponlight_get(void)     { wl_cfg(); return nv2a_gpu_weapon_level(); }
void game_weaponlight_set(int v)    { nv2a_gpu_weapon_config(v); }
int  game_weapondirt_get(int kind)          { wl_cfg(); return nv2a_gpu_weapon_dirt_level(kind); }   /* kind 0 blood, 1 dust, 2 rain */
void game_weapondirt_set(int kind, int v)   { wl_cfg(); nv2a_gpu_weapon_dirt_config(kind, v); }

/* WEAPON LIGHTING: a begin / end marker in the GPU command stream around the weapon pass, so the executor (which runs the commands
 * a little later, on its own thread) knows which draws are the first-person weapon's. The marker is what D3D pushes for its own
 * software methods (sub_002DE0C0 writes 0x40100, 5: NO_OPERATION with one parameter) with a magic value instead. It is written the
 * way D3D writes a push (sub_002DA350): at the device's put pointer [dev], only while it is below the threshold [dev+4], then [dev]
 * moves on. No room: skipped (the draws of that frame are lit as ordinary ones) and counted. The end marker is always written when a
 * begin was. RECOMP_WPN_LOG=1 prints the counts once a second. */
static int s_wm_open;
static unsigned s_wm_sent, s_wm_skipped, s_wm_made;       /* made = times room was made first (sub_002DE370) */
extern void sub_002DE370(void);
extern __declspec(thread) uint32_t g_edx, g_ebx, g_esi, g_edi, g_ebp;
static unsigned s_wm_skip_be[2];                   /* skipped begins / ends */
static int s_wm_last_gap, s_wm_last_end;           /* [dev+4] - put and [dev+0x28] - put at the last skip */
int game_heal_active(void);                     /* heal_anim.c (through game_patches.c) */
int game_radio_active(void);                    /* radio_call.c (through game_patches.c) */
static uint32_t tp_pass_number(void);
static void wpn_mark(int on)
{
    uint32_t dev, put, thr;
    static double last;
    static int log_on = -1;
    s_wp_in_pass = on;
    if (on && nv2a_gpu_weapon_active()) {   /* always on, once per 10 s: begin calls reached vs markers written */
        static unsigned calls;
        static double last10;
        double t10 = fov_now_ms();
        calls++;
        if (t10 - last10 > 10000.0) {
            last10 = t10;
            fprintf(stderr, "[WPNMARK] 10 s: begin calls %u sent %u skipped %u made-room %u\n", calls, s_wm_sent, s_wm_skipped, s_wm_made);
        }
    }
    if (log_on < 0) {
        const char *e = getenv("RECOMP_WPN_LOG");
        log_on = e && e[0] == '1';
    }
    if (on ? !(nv2a_gpu_weapon_active() || nv2a_gpu_ao_level() > 0 || game_heal_active() || game_radio_active() || s_fpb_on > 0 || game_coop_split_active()) : !s_wm_open)   /* the marker also tells the executor where the world ends (ambient occlusion, the own multiplayer body), and where the arms are (heal hand) */
        return;
    if (on) {                                   /* the blood colour follows the setting; aiming down the sights moves the gun to the middle (the light's shading follows) */
        float c[3], f = (1.0f - game_view_fov_deg() / 70.0f) / 0.3f;
        nv2a_gpu_weapon_aim(f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f);
        game_blood_main_rgb(c);
        nv2a_gpu_weapon_blood_color(c[0], c[1], c[2]);
    }
    dev = GUEST32(GAME_D3D_DEVICE_PTR);
    if (!dev || (dev & 3u))
        goto done;
    put = GUEST32(dev);
    thr = GUEST32(dev + 4u);
    if (!(thr > put)) {
        /* D3D's own rule (sub_002DA350): write while put < threshold (16 bytes there, 8 here), and only when put has reached it call
         * sub_002DE370, which returns the new put pointer in eax. A skipped begin leaves this frame's weapon unlit (a flash), a lost end
         * leaves the pass open. The game's registers and stack pointer are kept, as this runs in front of sub_0018E150. */
        uint32_t sv[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_ebp, g_esp }, np;
        g_esp -= 4u;
        GUEST32(g_esp) = 0x002DA399u;
        sub_002DE370();
        np = g_eax;
        g_eax = sv[0]; g_ecx = sv[1]; g_edx = sv[2]; g_ebx = sv[3]; g_esi = sv[4]; g_edi = sv[5]; g_ebp = sv[6]; g_esp = sv[7];
        s_wm_made++;
        if (np >= 0x80000000u && np < 0x84000000u && !(np & 3u)) {
            put = np;
            thr = GUEST32(dev + 4u);
        }
    }
    if (!(put >= 0x80000000u && put < 0x84000000u && !(put & 3u)) || !(thr > put)) {   /* the push buffer's ring runs from 0x80005000 up: a bound of 0x80010000 skipped ~4% of the markers (the blink) */
        s_wm_skipped++;
        if (on)
            s_wm_open = 0;
        s_wm_skip_be[on ? 0 : 1]++;
        s_wm_last_gap = (int)(thr - put);
        s_wm_last_end = (int)(GUEST32(dev + 0x28u) - put);
        if (s_wm_skipped <= 40u)                /* always on: the blink hunt (a skipped marker = an unlit frame) */
            fprintf(stderr, "[WPNMARK] SKIP %s #%u: put %08x thr %08x end %08x made-room %u\n", on ? "begin" : "end", s_wm_skipped, put, thr,
                    GUEST32(dev + 0x28u), s_wm_made);
        goto done;
    }
    GUEST32(put) = 0x00040100u;
    GUEST32(put + 4u) = on ? 0x57504C12u | (game_coop_split_active() ? (GUEST32(0x3C5FECu) & 1u) : tp_pass_number()) << 5 : 0x57504C10u;
    GUEST32(dev) = put + 8u;
    s_wm_open = on;
    s_wm_sent++;
done:
    if (log_on) {
        double t = fov_now_ms();
        if (t - last > 1000.0) {
            last = t;
            fprintf(stderr, "[WPNMARK] game side: sent %u made-room %u skipped %u (begin %u end %u; last skip thr-put %d, [dev+0x28]-put %d) level %d\n",
                    s_wm_sent, s_wm_made, s_wm_skipped, s_wm_skip_be[0], s_wm_skip_be[1], s_wm_last_gap, s_wm_last_end, nv2a_gpu_weapon_level());
        }
    }
}

/* One stream marker (NO_OPERATION + value) for the executor, written the same way as wpn_mark's. Used by the co-op split HUD
 * (coop.c: 0x57504C14 / 16 / 18). Game thread only, from inside game code (the guest registers are kept). 1 = written. */
int game_gpu_marker(uint32_t value)
{
    uint32_t dev = GUEST32(GAME_D3D_DEVICE_PTR), put, thr;
    if (!dev || (dev & 3u))
        return 0;
    put = GUEST32(dev);
    thr = GUEST32(dev + 4u);
    if (!(thr > put)) {
        uint32_t sv[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_ebp, g_esp }, np;
        g_esp -= 4u;
        GUEST32(g_esp) = 0x002DA399u;
        sub_002DE370();
        np = g_eax;
        g_eax = sv[0]; g_ecx = sv[1]; g_edx = sv[2]; g_ebx = sv[3]; g_esi = sv[4]; g_edi = sv[5]; g_ebp = sv[6]; g_esp = sv[7];
        if (np >= 0x80000000u && np < 0x84000000u && !(np & 3u)) {
            put = np;
            thr = GUEST32(dev + 4u);
        }
    }
    if (!(put >= 0x80000000u && put < 0x84000000u && !(put & 3u)) || !(thr > put))
        return 0;
    GUEST32(put) = 0x00040100u;
    GUEST32(put + 4u) = value;
    GUEST32(dev) = put + 8u;
    return 1;
}

int game_blood_style_get(void);
int game_armor_active(void);                 /* armor.c (through game_patches.c): the armor setting is not Off */
int game_crate_active(void);
void game_crate_tick(void);
int game_smoke_active(void);                 /* smoke.c (through game_patches.c): the smoke grenade setting is not Off */
static float s_al_ang;                          /* the auto lean's current angle (rad, + = right), set in cam_bob_view; the weapon pass adds its own lean */
static float s_al_E[9];                        /* the gun's own rotation in camera space (E below): its third row is where the leaned barrel points, for the free crosshair */
static float s_al_wg[16];                     /* the matrix the weapon pass really wrote (un-leaned bobbed camera x gun lean), while the lean is on */
static int s_al_wg_on, s_al_wg_ok;
static unsigned s_al_wg_fr;
/* GUN SWAY WITHOUT A LEAN: the weapon pass turns the gun by the sway's lag (E) on the camera matrix in memory (sw_wv). The shot and the free crosshair follow
 * that barrel like they do for the lean: sw_wg = the gun matrix, sw_E its turn. Only when sway is the only turn (no sprint / slide / heal pose). */
static float s_sw_wg[16], s_sw_wv[16], s_sw_E[9];
static int s_sw_ok;
static unsigned s_sw_fr;
static int s_al_aim;                        /* aiming / scoped: no lean, and the weapon pass gets no lean extras (the scope model must sit exactly where the game puts it) */
static float s_al_eye0[3];                      /* the true (un-leaned) eye, world coordinates */
static float s_al_wpn[16];                      /* the bobbed camera WITHOUT the lean, for the weapon pass */
static int s_al_wpn_ok;
static float s_cb_wr[16];                       /* (tentative definition; the real one is with the camera bob below) what cam_bob_view wrote last */

static uint32_t s_pc_view;                       /* the main view whose camera was given to the puffs / flow / armor this call (refreshed after cam_bob_view) */
int game_blood_flow_get(void);
int gib_any(void);                             /* gibs.c: chunks of blown-apart soldiers are in the world */
int game_blood_fx_get(void);                   /* blood_stain.c: blood flow or blood pools is on (the camera feed and the flow draw pass are needed) */
extern volatile float g_wpn_E[9];               /* nv2a_pb_exec.c: the extra camera turn of this frame's weapon pass (run pose, sway, heal), so his own body can undo it */
extern volatile float g_heal_erel[9];           /* nv2a_pb_exec.c: HEAL HAND, the lowering to undo for the left arm */
static void hl_rodrigues(float lx, float ly, float lz, float E[9])
{
    float ang = sqrtf(lx * lx + ly * ly + lz * lz), ox, oy, oz, s, c1;
    int i;
    if (ang < 1e-6f) {
        for (i = 0; i < 9; i++)
            E[i] = (i % 4 == 0) ? 1.0f : 0.0f;
        return;
    }
    ox = lx / ang; oy = ly / ang; oz = lz / ang;
    s = sinf(ang);
    c1 = 1.0f - cosf(ang);
    E[0] = 1.0f - c1 * (oy * oy + oz * oz);  E[1] = c1 * ox * oy - s * oz;  E[2] = c1 * ox * oz + s * oy;
    E[3] = c1 * ox * oy + s * oz;  E[4] = 1.0f - c1 * (ox * ox + oz * oz);  E[5] = c1 * oy * oz - s * ox;
    E[6] = c1 * ox * oz - s * oy;  E[7] = c1 * oy * oz + s * ox;  E[8] = 1.0f - c1 * (ox * ox + oy * oy);
}
/* CORPSE GHOST: the main camera's eye, once a frame, so the renderer can tell the main pass from the shadow / reflection / weapon passes */
extern int game_ghost_on(void);
extern void nv2a_cg_view(const float *eye);
static void cg_feed_eye(uint32_t p)
{
    float m[16], eye[3];
    int i;
    if (!game_ghost_on() || guest_f(p + 0xC0) < 0.3f)
        return;
    for (i = 0; i < 16; i++)
        m[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
    for (i = 0; i < 3; i++)
        eye[i] = -(m[i * 4 + 0] * m[12] + m[i * 4 + 1] * m[13] + m[i * 4 + 2] * m[14]);
    nv2a_cg_view(eye);
}
static void gun_sway_view(uint32_t view)
{
    uint32_t ret, p;
    GunSway *g = NULL;
    int i, is_main;
    gs_cfg();
    tp_cfg();
    fpb_cfg();
    fc_cfg();
    wl_cfg();
    if (!view)
        return;
    ret = GUEST32(g_esp);
    if (ret != 0x80D67u && ret != 0xBEAC5u && ret != 0xF463Fu && ret != 0xF46DDu)
        return;
    if (ret == 0xF463Fu || ret == 0xF46DDu)    /* before any of the early returns below (freecam, third person): an end must follow a begin */
        wpn_mark(ret == 0xF463Fu);
    p = GUEST32(view + 0xE4);
    if (!p)
        return;
    is_main = fc_track_main(view);
    if (ret == 0x80D67u && is_main && (game_crate_active() || game_blood_style_get() >= 2 || game_armor_active() || game_smoke_active() || game_blood_fx_get() || gib_any())) {
        extern void blood_puff_camera(const float *m12, const float *t3, float tanh_, float tanv);
        float m12[12], t3[3];
        int q;
        for (q = 0; q < 12; q++)
            m12[q] = guest_f(p + 0xD0u + 4u * (uint32_t)q);
        for (q = 0; q < 3; q++)
            t3[q] = guest_f(p + 0x100u + 4u * (uint32_t)q);
        extern void game_puff_occlusion(void);
        extern void game_armor_occlusion(void);
        extern void game_smoke_occlusion(void);
        /* the camera itself is given to the puffs / flow / pickups AFTER cam_bob_view (sub_0018E150_enter): feeding it here and again later made it jump between the two for a moment */
        s_pc_view = view;                                                   /* cam_bob_view (bob, shake, lean) runs after this: the camera is fed again with the final matrix */
        if (game_blood_style_get() >= 2)
            game_puff_occlusion();                                          /* the wall test: a few world rays per frame */
        game_armor_occlusion();                                             /* ARMOR: the same wall test for the shield pickups */
        if (game_crate_active()) game_crate_tick();
        { extern void game_flow_occlusion(void); game_flow_occlusion(); }       /* BLOOD FLOW: the same wall test for its patches */
        game_smoke_occlusion();                                             /* SMOKE: and for the canisters and the smoke puffs */
    }
    if (ret == 0x80D67u)
        tp_keys();
    if (!tp_active() && fc_view(view, p, ret)) {
        if (ret == 0x80D67u && is_main)
            cg_feed_eye(p);                     /* the free camera's eye */
        return;                                 /* flying: the gun sway and the run pose do not apply */
    }
    if (ret == 0x80D67u && is_main)
        cg_feed_eye(p);
    if (!tp_active()) {
        if (s_fpb_on > 0) {                     /* first-person body: set once a frame, kept for the other calls of the frame */
            if (ret == 0x80D67u && is_main)
                fp_body(p);
        } else
            g_nv_ghost.on = 0;
    }
    if (tp_active() && is_main) {
        if (third_view(p, ret))
            return;                             /* the weapon sway and run pose belong to the first-person gun */
    }
    if (ret == 0xBEAC5u)
        return;
    {
        double nowms = fov_now_ms();
        for (i = 0; i < 2; i++)                 /* a slot whose view is gone (an earlier level) is free again */
            if (s_gs[i].view && s_gs[i].view != view && nowms - s_gs_seen_ms[i] > 1500.0)
                memset(&s_gs[i], 0, sizeof s_gs[i]);
        for (i = 0; i < 2; i++)
            if (s_gs[i].view == view) { g = &s_gs[i]; break; }
        if (!g) {
            for (i = 0; i < 2; i++)
                if (!s_gs[i].view) { g = &s_gs[i]; g->view = view; break; }
            if (!g)
                return;
        }
        s_gs_seen_ms[g - s_gs] = nowms;
    }
    if (ret == 0xF46DDu) {                      /* the weapon pass is over: the true camera back */
        if (g->applied) {
            for (i = 0; i < 16; i++)
                guest_set_f(p + 0xD0u + 4u * (uint32_t)i, g->saved[i]);
            g->applied = 0;
        }
        return;
    }
    if (guest_f(p + 0xC0) < 0.3f)               /* not a gameplay camera (menus, cut scenes) */
        return;
    if (ret == 0x80D67u) {                      /* once a frame: how far the camera turned since the last one */
        float cur[9], rel[9], px, py;
        double now = fov_now_ms(), dt = (now - g->t) * 0.001;
        float w, k, d, a, scale;
        int r, c, kk;
        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++)
                cur[r * 3 + c] = guest_f(p + 0xD0u + 16u * (uint32_t)r + 4u * (uint32_t)c);
        g->t = now;
        if (dt < 0.0005 || dt > 0.25)
            g->have = 0;                        /* first frame after a pause or a cut */
        if (!g->have || !s_gs_on) {
            memcpy(g->m, cur, sizeof cur);
            g->have = 1;
            g->lag[0] = g->lag[1] = g->vel[0] = g->vel[1] = 0.0f;
            return;
        }
        for (r = 0; r < 3; r++)                 /* rel = prev^T * cur: the turn in the camera's own axes */
            for (c = 0; c < 3; c++) {
                float s = 0.0f;
                for (kk = 0; kk < 3; kk++)
                    s += g->m[kk * 3 + r] * cur[kk * 3 + c];
                rel[r * 3 + c] = s;
            }
        memcpy(g->m, cur, sizeof cur);
        px = 0.5f * (rel[7] - rel[5]);          /* about the right axis (pitch) */
        py = 0.5f * (rel[2] - rel[6]);          /* about the up axis (yaw) */
        if (fabsf(px) > 0.6f || fabsf(py) > 0.6f) {
            g->lag[0] = g->lag[1] = g->vel[0] = g->vel[1] = 0.0f;
            return;                             /* a jump (respawn, cut): no swing */
        }
        /* heavier = lower spring frequency; a bit under critical damping so the gun settles with a small overshoot */
        w = 19.0f - 2.7f * (float)s_gs_str;     /* 16.3 .. 5.5 rad/s */
        k = w * w;
        d = 2.0f * 0.62f * w;
        if (dt > 0.05)
            dt = 0.05;
        g->lag[0] += px;
        g->lag[1] += py;
        for (i = 0; i < 2; i++) {               /* the weapon follows the view like a mass on a spring */
            a = k * g->lag[i] - d * g->vel[i];
            g->vel[i] += a * (float)dt;
            g->lag[i] -= g->vel[i] * (float)dt;
        }
        scale = 0.30f + 0.10f * (float)s_gs_str;
        {   /* aiming down the sights (the game's own fov falls from 70) steadies the gun */
            float f = game_view_fov_deg() / 70.0f;
            scale *= f < 0.3f ? 0.3f : f > 1.0f ? 1.0f : f;
        }
        {   /* WEAPON MOUNTING: resting on a ledge, the gun hardly lags behind the camera */
            extern float game_mount_amount(void);
            scale *= 1.0f - 0.75f * game_mount_amount();
        }
        g->scale = scale;
        if (s_gs_log) {
            static int n;
            if ((n++ % 30) == 0)
                fprintf(stderr, "[GUNSWAY] frame %u turn %.4f %.4f lag %.4f %.4f vel %.3f %.3f scale %.2f dt %.4f\n", g_game_frames,
                        (double)px, (double)py, (double)g->lag[0], (double)g->lag[1], (double)g->vel[0], (double)g->vel[1],
                        (double)scale, dt);
        }
        return;
    }
    /* Online sights must track the camera. Cosmetic weapon-only rotation
     * moves the sight off the shot axis, especially on a controller. */
    if (online_sights()) return;
    /* ret == 0xF463F: the weapon pass */
    if (!(g_heal_wlow > 0.0f) && g_heal_erel[0] != 1.0f)   /* heal hand: no lowering this frame = the hand needs no undo */
        for (i = 0; i < 9; i++)
            g_heal_erel[i] = (i % 4 == 0) ? 1.0f : 0.0f;
    extern volatile float winter_shiver;
    for (i = 0; i < 9; i++)
        g_wpn_E[i] = (i % 4 == 0) ? 1.0f : 0.0f;
    if (!g->have || (winter_shiver<=0 && !s_gs_on && !(s_rp_on > 0 && s_rp_blend > 0.0f) && !(s_sl_blend > 0.0f) && fabsf(s_al_ang) < 1e-4f && !(g_heal_wlow > 0.0f))) {
        s_sw_ok = 0;
        return;
    }
    {
        float scale = g->scale > 0.0f ? g->scale : 0.5f, lx = 0.0f, ly = 0.0f, lz = 0.0f, lim = 0.14f, ang, s, c1, ox, oy, oz, E[9];
        float M[9], t[3];
        const float *bm;
        float fe;
        int r, c, kk, sw_on;
        if (s_gs_on) {
            lx = g->lag[0] * scale;
            ly = g->lag[1] * scale;
            lx = lim * tanhf(lx / lim);         /* soft stop: a hard flick cannot throw the gun off screen */
            ly = lim * tanhf(ly / lim);
        }
        if(winter_shiver>0){
            float time=(GetTickCount()%1000000u)*.001f;
            float tremor=.004f*winter_shiver*(.45f+.55f*fmaxf(0,sinf(time*2.7f)));
            lx+=tremor*cosf(time*57); ly+=tremor*sinf(time*47+.5f*cosf(time*7));
            lz+=tremor*.8f*sinf(time*39);
        }
        if (s_rp_on > 0 && s_rp_blend > 0.0f) { /* sprint: gun carried across the body, swinging with the steps */
            float b = s_rp_blend * s_rp_blend * (3.0f - 2.0f * s_rp_blend), ph = s_rp_phase;
            ly += b * (s_rp_pose[0] + s_rp_bob[0] * sinf(ph));
            lx += b * (s_rp_pose[1] + s_rp_bob[1] * cosf(2.0f * ph));
            lz += b * (s_rp_pose[2] + s_rp_bob[2] * sinf(ph));
        }
        if (s_sl_blend > 0.0f) {                /* slide: gun tipped and dropped, a slow sway as the ground rushes by */
            float b = s_sl_blend * s_sl_blend * (3.0f - 2.0f * s_sl_blend);
            ly += b * s_sl_pose[0];
            lx += b * (s_sl_pose[1] + 0.012f * sinf(s_sl_t * 9.0f));
            lz += b * s_sl_pose[2];
        }
        if (g_heal_wlow > 0.0f) {               /* HEAL ANIMATION: the gun is dropped out of the view (both hands are busy) */
            float b = g_heal_wlow * g_heal_wlow * (3.0f - 2.0f * g_heal_wlow);
            lx += b * -1.05f;                   /* about the right axis, < 0 lowers it (same frame as the run pose) */
            ly += b * 0.20f;
            lz += b * 0.15f;
        }
        fe = s_al_aim ? 0.0f : 1.0f;            /* no extras while aiming (the scope model must sit where the game puts it); firing keeps them (the shot's start, flash and smoke are mapped on to the gun instead) */
        if (fabsf(s_al_ang) > 1e-4f && fe > 0.0f) {   /* auto lean: the arms and gun lean on their own too, tilted and turned towards the side of the lean (a person bending) */
            lz += 0.9f * s_al_ang * fe;         /* gun tilted towards the lean side (+ rotation about the view axis = top to the right) */
            ly += -0.5f * s_al_ang * fe;        /* gun turned towards the lean side */
        }
        ang =sqrtf(lx * lx + ly * ly + lz * lz);
        if (ang < 1e-5f) {
            if (!s_al_wpn_ok) {
                s_sw_ok = 0;
                return;
            }
            lx = ang = 1e-5f;                   /* no turn, but the matrix is still swapped below */
        }
        for (i = 0; i < 16; i++)
            g->saved[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
        bm = g->saved;
        s_al_wg_on = 0;
        if (s_al_wpn_ok && fabsf(s_al_ang) > 1e-4f) {   /* the matrix is still the one cam_bob_view wrote: draw the weapon with the UN-leaned camera, so the
                                                         * camera's sideways step and roll do not drag it across the screen; its own lean is added below */
            int same = 1;
            for (i = 0; i < 16 && same; i++)
                if (g->saved[i] != s_cb_wr[i] && i != 3 && i != 7 && i != 11 && i != 15)
                    same = 0;
            if (same) {
                bm = s_al_wpn;
                s_al_wg_on = 1;
            }
        }
        ox = lx / ang;                          /* rotation vector (lx, ly, lz): axis, angle */
        oy = ly / ang;
        oz = lz / ang;
        s = sinf(ang);
        c1 = 1.0f - cosf(ang);
        /* Rodrigues: E = I + s [a]x + (1 - cos) [a]x^2, a = (ox, oy, oz) */
        E[0] = 1.0f - c1 * (oy * oy + oz * oz);  E[1] = c1 * ox * oy - s * oz;  E[2] = c1 * ox * oz + s * oy;
        E[3] = c1 * ox * oy + s * oz;  E[4] = 1.0f - c1 * (ox * ox + oz * oz);  E[5] = c1 * oy * oz - s * ox;
        E[6] = c1 * ox * oz - s * oy;  E[7] = c1 * oy * oz + s * ox;  E[8] = 1.0f - c1 * (ox * ox + oy * oy);
        if (g_heal_wlow > 0.0f) {               /* heal hand: the executor undoes the lowering for the left arm, A = E^T * E_without_the_lowering (view space, row vectors) */
            float b = g_heal_wlow * g_heal_wlow * (3.0f - 2.0f * g_heal_wlow), Eo[9];
            hl_rodrigues(lx - b * -1.05f, ly - b * 0.20f, lz - b * 0.15f, Eo);
            for (r = 0; r < 3; r++)
                for (c = 0; c < 3; c++)
                    g_heal_erel[r * 3 + c] = E[0 * 3 + r] * Eo[0 * 3 + c] + E[1 * 3 + r] * Eo[1 * 3 + c] + E[2 * 3 + r] * Eo[2 * 3 + c];
        }
        sw_on = !s_al_wg_on && fabsf(s_al_ang) <= 1e-4f && s_gs_on && !(s_rp_on > 0 && s_rp_blend > 0.0f) && !(s_sl_blend > 0.0f) && !(g_heal_wlow > 0.0f);
        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++)
                M[r * 3 + c] = bm[r * 4 + c];
        t[0] = bm[12]; t[1] = bm[13]; t[2] = bm[14];
        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++) {
                float sum = 0.0f;
                for (kk = 0; kk < 3; kk++)
                    sum += M[r * 3 + kk] * E[kk * 3 + c];
                guest_set_f(p + 0xD0u + 16u * (uint32_t)r + 4u * (uint32_t)c, sum);
                if (s_al_wg_on)
                    s_al_wg[r * 4 + c] = sum;
                if (sw_on)
                    s_sw_wg[r * 4 + c] = sum;
            }
        for (c = 0; c < 3; c++) {
            float tv = t[0] * E[0 * 3 + c] + t[1] * E[1 * 3 + c] + t[2] * E[2 * 3 + c] + (c == 0 ? 0.30f * s_al_ang * fe : 0.0f);   /* + a few cm towards the lean side */
            guest_set_f(p + 0x100u + 4u * (uint32_t)c, tv);
            if (s_al_wg_on)
                s_al_wg[12 + c] = tv;
            if (sw_on)
                s_sw_wg[12 + c] = tv;
        }
        if (sw_on) {
            memcpy(s_sw_wv, g->saved, sizeof s_sw_wv);
            memcpy(s_sw_E, E, sizeof s_sw_E);
            s_sw_fr = g_game_frames;
            s_sw_ok = 1;
        } else
            s_sw_ok = 0;
        if (s_al_wg_on) {
            s_al_wg_fr = g_game_frames;
            s_al_wg_ok = 1;
            memcpy(s_al_E, E, sizeof s_al_E);
        }
        for (i = 0; i < 9; i++)
            g_wpn_E[i] = E[i];
        g->applied = 1;
    }
}

/* CAMERA BOB: the view shakes with the steps. Level 0 Off, 1 Low, 2 Medium, 3 High (ini camera_bob, env RECOMP_CAM_BOB, F1 row "Camera bob").
 * Walking gives a soft sway, sprinting a clearly stronger and faster one; standing still gives nothing. The speed comes from the
 * player's own position (player + 0x90), so a wall or a stop ends the bob at once. Done once a frame in the main call (0x80D67), after
 * gun_sway_view has measured the turn: the camera transform is rotated a little about the eye (pitch / yaw / roll) and dropped a little;
 * the other calls of the frame (world, weapon pass) then carry the same bobbed camera, so the gun shakes with the view. The game
 * rebuilds the matrix each frame; a matrix that still equals what was written last time is not taken as the true camera (as third_view).
 * Weaker while aiming (the game's fov falls from 70). RECOMP_CAM_BOB_LOG=1 prints [CAMBOB] speed lines. */
static int s_cb_lvl = -1;
static int s_cb_log;
static float s_cb_orig[16];
static int s_cb_have;
static float s_cb_phase, s_cb_mv, s_cb_spr;
static float s_cb_hx[32], s_cb_hy[32];
static double s_cb_ht[32];
static int s_cb_hi, s_cb_hn;
static double s_cb_t;
static float s_cb_E[9];                         /* the camera bob's own turn this frame (cam_bob_view): its third row is where the TRUE aim line lands on the bobbed screen */
static unsigned s_cb_E_fr;
static int s_cb_E_ok;

static void cb_cfg(void)
{
    const char *e;
    if (s_cb_lvl >= 0)
        return;
    e = getenv("RECOMP_CAM_BOB");
    s_cb_lvl = e && e[0] ? atoi(e) : 1;
    s_cb_lvl = s_cb_lvl < 0 ? 0 : s_cb_lvl > 3 ? 3 : s_cb_lvl;
    e = getenv("RECOMP_CAM_BOB_LOG");
    s_cb_log = e && e[0] == '1';
}
int  game_cambob_get(void)          { cb_cfg(); return s_cb_lvl; }
void game_cambob_set(int v)         { cb_cfg(); s_cb_lvl = v < 0 ? 0 : v > 3 ? 3 : v; }

/* AUTO LEAN: near a wall corner the view leans round it (detection in auto_lean.c). Level 0 Off, 1 Low (8 deg), 2 Medium (12), 3 High (16)
 * (ini auto_lean, env RECOMP_AUTO_LEAN, F1 row "Auto lean", RECOMP_AUTOLEAN_LOG=1). Applied here on the true camera before the bob: a roll about
 * the view axis plus a sideways shift and a small drop of the eye, as if the body bent at the waist (0.55 m below the eye). The gun and the body
 * ride the same camera matrix, so they lean with it. Positive = lean right. */
extern float game_autolean_target(float speed, const float *cam_fwd, const float *cam_right);
static int s_al_lvl = -1;
static float s_al_cur, s_al_base[16];

static void al_cfg(void)
{
    const char *e;
    if (s_al_lvl >= 0)
        return;
    e = getenv("RECOMP_AUTO_LEAN");
    s_al_lvl = e && e[0] ? atoi(e) : 2;
    s_al_lvl = s_al_lvl < 0 ? 0 : s_al_lvl > 3 ? 3 : s_al_lvl;
}
int  game_autolean_get(void)        { al_cfg(); return s_al_lvl; }
void game_autolean_set(int v)       { al_cfg(); s_al_lvl = v < 0 ? 0 : v > 3 ? 3 : v; }

/* camera matrix (row vectors, 3x3 at [r*4+c], translation row 12..14) with a lean of s radians (positive = right) applied */
static void al_lean_matrix(const float *in, float s, float *out)
{
    float sn = sinf(s), cs = cosf(s), th = -s, ct = cosf(th), st = sinf(th), t[3];
    int r, c;
    memcpy(out, in, 16 * sizeof(float));
    t[0] = in[12] - 0.6f * sn;                  /* eye moves right by L sin(s) ... */
    t[1] = in[13] + 0.6f * (1.0f - cs);        /* ... and down by L (1 - cos(s)) */
    t[2] = in[14];
    for (r = 0; r < 3; r++) {                   /* M * Ez(th): columns 0 and 1 mix, column 2 stays */
        float a = in[r * 4 + 0], b = in[r * 4 + 1];
        out[r * 4 + 0] = a * ct + b * st;
        out[r * 4 + 1] = -a * st + b * ct;
    }
    out[12] = t[0] * ct + t[1] * st;
    out[13] = -t[0] * st + t[1] * ct;
    out[14] = t[2];
    (void)c;
}

/* camera matrix `base` (3x3 at [r*4+c], translation row 12..14) turned by the 3x3 rotation E (row vectors) and dropped by dy -> out */
static void cb_mul(const float *base, const float *E, float dy, float *out)
{
    int r, c, kk;
    memcpy(out, base, 16 * sizeof(float));
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++) {
            float sum = 0.0f;
            for (kk = 0; kk < 3; kk++)
                sum += base[r * 4 + kk] * E[kk * 3 + c];
            out[r * 4 + c] = sum;
        }
    for (c = 0; c < 3; c++)
        out[12 + c] = base[12] * E[0 * 3 + c] + base[13] * E[1 * 3 + c] + base[14] * E[2 * 3 + c];
    out[13] -= dy;                              /* translation row = -eye * R: its second part is the camera's up axis */
}

/* AUTO LEAN, the gun's shots and effects. The game makes the bullet, the muzzle flash and the smoke at the UN-leaned muzzle P (world). The world is drawn
 * through the leaned camera VL (s_cb_wr) but the gun through Wg (s_al_wg: un-leaned bobbed camera x the gun's own lean). A point P that belongs to the gun
 * must appear in the world where the gun shows it: c = P * Wg (camera space), then the world point that VL shows at c: P' = (c - tL) * RL^-1 (RL is
 * orthonormal: its transpose). Bullets: game_autolean_map in proj_fix_main. Effects: every emitter made while the player fires with the lean on is
 * scanned (at its creation and again next frame) for 3-float triples within 1 m of the un-leaned eye; those are mapped, and watched for 0.5 s in case the
 * game rewrites them from the gun each frame. [LEANFX] lines (capped) in play_log.txt show what matched. */
static float s_al_shot_p[3];
static unsigned long long s_al_shot_t;
static int s_alfx_log = -1;

static int al_map_c(const float *P, float *out, int cap);
static int al_map(const float *P, float *out)
{
    return al_map_c(P, out, 1);
}
int game_autolean_map_far(const float *P, float *out)    /* a point down the barrel (up to a few metres): no half-metre limit */
{
    return al_map_c(P, out, 0);
}
static int al_map_c(const float *P, float *out, int cap)
{
    const float *W = s_al_wg, *V = s_cb_wr;
    float c[3], d[3], dx, dy, dz;
    int j, k;
    if (!s_al_wg_ok || g_game_frames - s_al_wg_fr > 4u || fabsf(s_al_ang) <= 1e-4f || !s_al_wpn_ok) {
        if (!s_sw_ok || g_game_frames - s_sw_fr > 2u || fabsf(s_al_ang) > 1e-4f)
            return 0;
        W = s_sw_wg;                            /* no lean: the swaying gun (weapon pass) on the camera matrix in memory */
        V = s_sw_wv;
    }
    for (k = 0; k < 3; k++)
        c[k] = P[0] * W[0 * 4 + k] + P[1] * W[1 * 4 + k] + P[2] * W[2 * 4 + k] + W[12 + k];
    for (k = 0; k < 3; k++)
        d[k] = c[k] - V[12 + k];
    for (j = 0; j < 3; j++)
        out[j] = d[0] * V[j * 4 + 0] + d[1] * V[j * 4 + 1] + d[2] * V[j * 4 + 2];
    dx = out[0] - P[0]; dy = out[1] - P[1]; dz = out[2] - P[2];
    if (cap ? !(dx * dx + dy * dy + dz * dz < 0.25f) : !(dx * dx + dy * dy + dz * dz < 9.0f))     /* more than half a metre: not a point on the gun (also catches nan) */
        return 0;
    return 1;
}

/* The free crosshair while the view leans (xh_style.c). A bullet is made along the leaned barrel: the old aim line's direction (the un-leaned camera's
 * forward, (0,0,1) in camera space) carried by the gun's own rotation E, and the world shows that point at the same camera-space direction. So the bullet's
 * far end is on screen where the direction (0,0,1) * E points: x = E[6] / E[8], y = E[7] / E[8] in units of tan(half fov). Returned as dx = the offset
 * from the middle in screen HEIGHTS (right = +) and cy = the height fraction from the top; 0 = no lean, use the middle. The muzzle's few cm of sideways
 * offset only matters up close. */
int game_autolean_crosshair(float *dx, float *cy)
{
    static unsigned nlog;
    float z, tv;
    const float *E = s_al_E;
    float Ec[9];
    *dx = 0.0f;
    *cy = 0.5f;
    if (!s_al_wg_ok || g_game_frames - s_al_wg_fr > 4u || fabsf(s_al_ang) <= 1e-4f || !s_al_wpn_ok) {
        /* no lean: the shot leaves along the TRUE (un-bobbed) aim line, which the camera bob (Eb) turns on the screen; the swaying gun then carries it
         * by its own turn Es (the shot follows the barrel, game_autolean_map). The aim direction in camera space is (0,0,1) * Eb * Es. */
        int bob = s_cb_E_ok && g_game_frames - s_cb_E_fr <= 4u, sw = s_sw_ok && g_game_frames - s_sw_fr <= 2u, j, k;
        if (!bob && !sw)
            return 0;
        for (j = 0; j < 9; j++)
            Ec[j] = (j % 4 == 0) ? 1.0f : 0.0f;
        if (bob)
            memcpy(Ec, s_cb_E, sizeof Ec);
        if (sw) {
            float row[3];
            for (j = 0; j < 3; j++)
                row[j] = Ec[6] * s_sw_E[0 * 3 + j] + Ec[7] * s_sw_E[1 * 3 + j] + Ec[8] * s_sw_E[2 * 3 + j];
            for (k = 0; k < 3; k++)
                Ec[6 + k] = row[k];
        }
        E = Ec;
    }
    z = E[8];
    tv = tanf(0.5f * game_view_fov_deg() * 3.14159265f / 180.0f);
    if (!(z > 0.2f) || !(tv > 0.05f))
        return 0;
    *dx = 0.5f * (E[6] / z) / tv;
    *cy = 0.5f - 0.5f * (E[7] / z) / tv;
    if (nlog < 40 && (g_game_frames % 20u) == 0u) {
        nlog++;
        fprintf(stderr, "[XHLEAN] lean %.3f E row %.3f %.3f %.3f fov %.1f -> dx %.4f cy %.4f\n", (double)s_al_ang, (double)E[6], (double)E[7], (double)E[8],
                (double)game_view_fov_deg(), (double)*dx, (double)*cy);
    }
    return 1;
}

/* a player's projectile is about to be made at P: map it, remember the shot (for the effects made around it) */
int game_autolean_map(const float *P, float *out)
{
    static int nl;
    int ok = al_map(P, out);
    if (fabsf(s_al_ang) > 1e-4f) {
        s_al_shot_t = GetTickCount64();
        memcpy(s_al_shot_p, P, sizeof s_al_shot_p);
        if (s_alfx_log < 0) {
            const char *e = getenv("RECOMP_AUTOLEAN_NOLOG");
            s_alfx_log = !(e && *e == '1');
        }
        if (s_alfx_log && nl < 40) {
            nl++;
            fprintf(stderr, "[LEANFX] bullet P %.3f %.3f %.3f -> %.3f %.3f %.3f ok %d (lean %.3f aim %d)\n", (double)P[0], (double)P[1], (double)P[2],
                    ok ? (double)out[0] : 0.0, ok ? (double)out[1] : 0.0, ok ? (double)out[2] : 0.0, ok, (double)s_al_ang, s_al_aim);
        }
    }
    return ok;
}

#define ALFX_N 12
#define ALFX_OFFS 8
typedef struct { uint32_t em, def, hash; unsigned long long t; int n, scanned; uint32_t off[ALFX_OFFS]; float w[ALFX_OFFS][3]; unsigned rewrites;
                 int xmapped; float xw[3], orig[3]; unsigned recs; } AlFx;
static AlFx s_alfx[ALFX_N];
static int s_alfx_i;
static int s_alfx_scan_on;                      /* RECOMP_AUTOLEAN_SCAN=1: the old blind scan of the emitter's fields (diagnostic; the matrix hook does the work now) */

static int alfx_near_eye(const float *v)
{
    float dx = v[0] - s_al_eye0[0], dy = v[1] - s_al_eye0[1], dz = v[2] - s_al_eye0[2];
    if (!(v[0] == v[0] && v[1] == v[1] && v[2] == v[2]))
        return 0;
    return dx * dx + dy * dy + dz * dz < 2.25f && fabsf(s_al_eye0[0]) + fabsf(s_al_eye0[1]) > 0.5f;
}

/* scan the emitter's first 0x228 bytes for triples near the un-leaned eye that are not recorded yet; map and record them */
static int alfx_scan(AlFx *f)
{
    uint32_t off;
    int added = 0, i;
    if (!s_alfx_scan_on)
        return 0;
    for (off = 0; off + 12u <= 0x228u && f->n < ALFX_OFFS; off += 4u) {
        float v[3], o[3];
        int known = 0;
        for (i = 0; i < f->n; i++)
            if (off + 12u > f->off[i] && off < f->off[i] + 12u)
                known = 1;
        if (known)
            continue;
        v[0] = guest_f(f->em + off); v[1] = guest_f(f->em + off + 4u); v[2] = guest_f(f->em + off + 8u);
        if (!alfx_near_eye(v) || !al_map(v, o))
            continue;
        guest_set_f(f->em + off, o[0]); guest_set_f(f->em + off + 4u, o[1]); guest_set_f(f->em + off + 8u, o[2]);
        f->off[f->n] = off;
        f->w[f->n][0] = o[0]; f->w[f->n][1] = o[1]; f->w[f->n][2] = o[2];
        f->n++;
        added++;
        off += 8u;
    }
    return added;
}

/* hook at the top of every emitter creation (game_vfx_spawn) */
static void al_cen_new(uint32_t em);
void game_autolean_fx_note(uint32_t em)
{
    static int nl;
    AlFx *f;
    extern volatile int g_mkb_fire_held;
    unsigned long long now;
    int n;
    if (1)
        return;                                 /* the emitter tracking did not move the flash / smoke / beam (they follow the gun pass, see sub_0018E150_enter): off */
    if (fabsf(s_al_ang) <= 1e-4f || !s_al_wpn_ok || em < 0x10000u || em >= 0xFD000000u)
        return;
    now = GetTickCount64();
    if (!g_mkb_fire_held && now - s_al_shot_t > 200ull)
        return;
    f = &s_alfx[s_alfx_i];
    s_alfx_i = (s_alfx_i + 1) % ALFX_N;
    memset(f, 0, sizeof *f);
    f->em = em;
    f->def = GUEST32(em + 0x1E0);
    f->hash = (f->def >= 0x10000u && f->def < 0xFD000000u) ? GUEST32(f->def + 0x100) : 0u;
    f->t = now;
    n = alfx_scan(f);
    if (s_alfx_log < 0) {
        const char *e = getenv("RECOMP_AUTOLEAN_NOLOG");
        s_alfx_log = !(e && *e == '1');
    }
    if (s_alfx_log && nl < 120) {
        nl++;
        fprintf(stderr, "[LEANFX] emitter %08X def %08X hash %08X made while firing: matched %d at creation (offsets %X %X)\n", (unsigned)em, (unsigned)f->def,
                (unsigned)f->hash, n, f->n > 0 ? (unsigned)f->off[0] : 0u, f->n > 1 ? (unsigned)f->off[1] : 0u);
    }
}

/* once a frame: second scan of the new emitters, and re-map what the game rewrote */
static void alfx_tick(void)
{
    static int nl;
    unsigned long long now = GetTickCount64();
    int k, i;
    for (k = 0; k < ALFX_N; k++) {
        AlFx *f = &s_alfx[k];
        if (!f->em)
            continue;
        if (now - f->t > (f->xmapped ? 3000ull : 300ull) || fabsf(s_al_ang) <= 1e-4f || GUEST32(f->em + 0x1E0) != f->def || (f->def >= 0x10000u && f->def < 0xFD000000u && GUEST32(f->def + 0x100) != f->hash)) {
            f->em = 0;                          /* done, or freed and reused by something else */
            continue;
        }
        for (i = 0; i < f->n; i++) {            /* rewritten by the game since we mapped it? */
            float v[3], o[3];
            v[0] = guest_f(f->em + f->off[i]); v[1] = guest_f(f->em + f->off[i] + 4u); v[2] = guest_f(f->em + f->off[i] + 8u);
            if (fabsf(v[0] - f->w[i][0]) + fabsf(v[1] - f->w[i][1]) + fabsf(v[2] - f->w[i][2]) > 1e-4f && alfx_near_eye(v) && al_map(v, o)) {
                guest_set_f(f->em + f->off[i], o[0]); guest_set_f(f->em + f->off[i] + 4u, o[1]); guest_set_f(f->em + f->off[i] + 8u, o[2]);
                f->w[i][0] = o[0]; f->w[i][1] = o[1]; f->w[i][2] = o[2];
                f->rewrites++;
            }
        }
        if (f->xmapped && now - f->t < 800ull) {    /* particles the emitter already made at the un-leaned muzzle: move those still nearer the old spot than the new one */
            uint32_t buf = GUEST32(f->em + 0x130u), cnt = GUEST32(f->em + 0x134u), r;
            float dlt[3] = { f->xw[0] - f->orig[0], f->xw[1] - f->orig[1], f->xw[2] - f->orig[2] };
            if (buf >= 0x10000u && buf < 0xFD000000u && cnt > 0u && cnt <= 512u) {
                for (r = 0; r < cnt; r++) {
                    uint32_t a = buf + (r << 5);
                    float q[3], d2o = 0.0f, d2m = 0.0f;
                    int c3;
                    q[0] = guest_f(a); q[1] = guest_f(a + 4u); q[2] = guest_f(a + 8u);
                    for (c3 = 0; c3 < 3; c3++) {
                        float eo = q[c3] - f->orig[c3], em = q[c3] - f->xw[c3];
                        d2o += eo * eo;
                        d2m += em * em;
                    }
                    if (d2o < 0.1225f && d2o < d2m) {       /* within 0.35 m of the old spot and on its side */
                        for (c3 = 0; c3 < 3; c3++)
                            guest_set_f(a + 4u * (uint32_t)c3, q[c3] + dlt[c3]);
                        f->recs++;
                    }
                }
            }
            if (f->recs && f->recs < 0x40000000u && s_alfx_log && nl < 120) {
                nl++;
                fprintf(stderr, "[LEANFX] emitter %08X hash %08X: %u particle records moved so far (buffer %08X count %u)\n", (unsigned)f->em, (unsigned)f->hash, f->recs, (unsigned)buf, (unsigned)cnt);
                f->recs = 0x40000000u;          /* log once */
            }
        }
        if (!f->scanned) {
            int a = alfx_scan(f);
            f->scanned = 1;
            if (s_alfx_log && nl < 120) {
                nl++;
                fprintf(stderr, "[LEANFX] emitter %08X hash %08X next frame: matched %d more (total %d)\n", (unsigned)f->em, (unsigned)f->hash, a, f->n);
            }
        }
    }
}

/* sub_000B4780 (hook at its entry, this = the emitter): the emitter's world position is worked out here from its matrix (+0x30..+0x6F, translation
 * +0x60) and its definition's offset, into +0x180 (copy +0x1C0), and the particles are made from that. The owner (the gun) has just written the matrix
 * from the un-leaned muzzle, so the translation is mapped on to the leaned gun BEFORE the position is worked out: the first particle of the flash is
 * already in the right place. Only for emitters made while firing (the ring); the value written is remembered, so a second call before the owner
 * writes the matrix again does not map twice. */
/* ---- AUTO LEAN diagnostic: who sets the flash's position, when, and from what. One short test (3 hip shots, 3 scoped shots) answers it from play_log.txt.
 * Any emitter whose matrix translation (+0x60) is within 1.5 m of the un-leaned eye when sub_000B4780 starts, while the lean is on and the player fires,
 * is tracked for 25 frames: [LEANDBG] lines at the entry and the exit of sub_000B4780 (+0x60, +0x180, the [0x3E8D08] anchor and its position), a
 * per-frame diff of the emitter's first 0x230 bytes, the particle buffer (header fields, first records, the layout distances), the class / caller
 * at the first call. Every line has a global sequence number, the game frame and the render-frame count (order of logic, tick and draw). */
#define ALD_N 12
#define ALD_W (0x230 / 4)
typedef struct { uint32_t em, hash; int ticks, have; uint32_t prev[ALD_W]; float orig[3], mapped[3]; int mapped_ok; } AlDbg;
static AlDbg s_ald[ALD_N];
static unsigned s_ald_seq, s_ald_rf, s_ald_lines;
static FILE *s_ald_f;
#define ALD_LOG(...) do { if (s_ald_lines < 6000u) { if (!s_ald_f) s_ald_f = fopen("leandbg.txt", "w"); if (s_ald_f) { s_ald_lines++; fprintf(s_ald_f, __VA_ARGS__); fflush(s_ald_f); } } } while (0)

static AlDbg *ald_find(uint32_t em)
{
    int k;
    for (k = 0; k < ALD_N; k++)
        if (s_ald[k].em == em)
            return &s_ald[k];
    return NULL;
}

static void ald_stack(char *st, size_t n)
{
    int k, len = 0;
    st[0] = 0;
    for (k = 0; k < 48 && len < (int)n - 12; k++) {
        uint32_t v = GUEST32((uint32_t)g_esp + 4u * (uint32_t)k);
        if (v >= 0x11000u && v < 0x2D8000u)
            len += snprintf(st + len, n - (size_t)len, " %X", (unsigned)v);
    }
}

static void ald_vec(uint32_t a, float *v)
{
    v[0] = guest_f(a); v[1] = guest_f(a + 4u); v[2] = guest_f(a + 8u);
}

static float ald_dist(const float *a, const float *b)
{
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}

/* sub_000B4780 entry (called first from game_emitter_xform) */
static void ald_entry(uint32_t em, const float *v, int mapped_now, const float *o)
{
    extern volatile int g_mkb_fire_held;
    AlDbg *d = ald_find(em);
    float anc[3] = { 0, 0, 0 }, a60[3], a180[3];
    uint32_t ap = GUEST32(0x3E8D08u);
    char st[300];
    int k;
    if (!d) {
        unsigned long long now = GetTickCount64();
        uint32_t def0 = GUEST32(em + 0x1E0u), h0 = (def0 >= 0x10000u && def0 < 0xFD000000u) ? GUEST32(def0 + 0x100u) : 0u;
        int gun_hash = h0 == 0x0B430DBEu;
        if (h0 == 0x620381AEu || !(alfx_near_eye(v) || gun_hash) || (!g_mkb_fire_held && now - s_al_shot_t > 400ull))
            return;
        for (k = 0; k < ALD_N; k++)
            if (!s_ald[k].em)
                break;
        if (k == ALD_N)
            return;
        d = &s_ald[k];
        memset(d, 0, sizeof *d);
        d->em = em;
        {   uint32_t def = GUEST32(em + 0x1E0u);
            d->hash = (def >= 0x10000u && def < 0xFD000000u) ? GUEST32(def + 0x100u) : 0u;
            ald_stack(st, sizeof st);
            ALD_LOG("[LEANDBG] #%u gf %u rf %u NEW emitter %08X hash %08X vtbl %08X def+0x20 %u +0x170 %u +0x171 %u +0x172 %u stack:%s\n", ++s_ald_seq, (unsigned)g_game_frames, s_ald_rf,
                    (unsigned)em, (unsigned)d->hash, (unsigned)GUEST32(em), def >= 0x10000u && def < 0xFD000000u ? (unsigned)GUEST32(def + 0x20u) : 0u,
                    def >= 0x10000u && def < 0xFD000000u ? (unsigned)(GUEST32(def + 0x170u) & 0xFF) : 0u, def >= 0x10000u && def < 0xFD000000u ? (unsigned)(GUEST32(def + 0x171u) & 0xFF) : 0u,
                    def >= 0x10000u && def < 0xFD000000u ? (unsigned)(GUEST32(def + 0x172u) & 0xFF) : 0u, st); }
    }
    if (ap >= 0x10000u && ap < 0xFD000000u)
        ald_vec(ap + 0x90u, anc);
    ald_vec(em + 0x60u, a60);
    ald_vec(em + 0x180u, a180);
    if (mapped_now) {
        d->orig[0] = v[0]; d->orig[1] = v[1]; d->orig[2] = v[2];
        d->mapped[0] = o[0]; d->mapped[1] = o[1]; d->mapped[2] = o[2];
        d->mapped_ok = 1;
    }
    ald_stack(st, sizeof st);
    ALD_LOG("[LEANDBG] #%u gf %u rf %u ENTRY %08X +60 %.3f %.3f %.3f (%.2f m from eye) +180 %.3f %.3f %.3f anchor %08X +90 %.3f %.3f %.3f (%.2f m from eye) vt+178 %08X vt+160 %08X | lean %.3f aim %d wgAge %u mapped %d%s stack:%s\n",
            ++s_ald_seq, (unsigned)g_game_frames, s_ald_rf, (unsigned)em, (double)a60[0], (double)a60[1], (double)a60[2], (double)ald_dist(a60, s_al_eye0),
            (double)a180[0], (double)a180[1], (double)a180[2], (unsigned)ap, (double)anc[0], (double)anc[1], (double)anc[2], (double)ald_dist(anc, s_al_eye0),
            (unsigned)GUEST32(GUEST32(em) + 0x178u), (unsigned)GUEST32(GUEST32(em) + 0x160u), (double)s_al_ang, s_al_aim, (unsigned)(g_game_frames - s_al_wg_fr), mapped_now,
            mapped_now ? "" : " (not mapped)", st);
}

/* sub_000B4780 exit (hook before its ret, this = the emitter): did the function itself overwrite what we wrote? */
void game_emitter_xform_exit(uint32_t em)
{
    AlDbg *d;
    float a60[3], a180[3], a1c0[3];
    if (fabsf(s_al_ang) <= 1e-4f)
        return;
    d = ald_find(em);
    if (!d)
        return;
    ald_vec(em + 0x60u, a60);
    ald_vec(em + 0x180u, a180);
    ald_vec(em + 0x1C0u, a1c0);
    ALD_LOG("[LEANDBG] #%u gf %u rf %u EXIT  %08X +60 %.3f %.3f %.3f (to wrote-mapped %.3f, to orig %.3f) +180 %.3f %.3f %.3f (to mapped %.3f, to orig %.3f) +1C0 %.3f %.3f %.3f\n",
            ++s_ald_seq, (unsigned)g_game_frames, s_ald_rf, (unsigned)em, (double)a60[0], (double)a60[1], (double)a60[2],
            d->mapped_ok ? (double)ald_dist(a60, d->mapped) : -1.0, d->mapped_ok ? (double)ald_dist(a60, d->orig) : -1.0,
            (double)a180[0], (double)a180[1], (double)a180[2], d->mapped_ok ? (double)ald_dist(a180, d->mapped) : -1.0, d->mapped_ok ? (double)ald_dist(a180, d->orig) : -1.0,
            (double)a1c0[0], (double)a1c0[1], (double)a1c0[2]);
}

/* ---- AUTO LEAN census: every emitter made while the lean is on, against the line the player's bullet flew (old line = the game's, new line = the leaned barrel).
 * One that lies on the OLD line but not the new one, a few metres out, is the yellow streak: it is turned onto the new line (rigid move about the muzzle). */
typedef struct { uint32_t em, hash; unsigned gf; int type, got, done; float pos[3]; } AlCen;
#define ALC_N 96
static AlCen s_alc[ALC_N];
static int s_alc_i;
static float s_sl_P[3], s_sl_d[3], s_sl_Q[3], s_sl_n[3];
static unsigned s_sl_gf;
static int s_sl_on;

static void al_cen_new(uint32_t em)
{
    AlCen *c;
    uint32_t def;
    if (fabsf(s_al_ang) <= 1e-4f || em < 0x10000u || em >= 0xFD000000u)
        return;
    def = GUEST32(em + 0x1E0u);
    if (!(def >= 0x10000u && def < 0xFD000000u))
        return;
    c = &s_alc[s_alc_i];
    s_alc_i = (s_alc_i + 1) % ALC_N;
    memset(c, 0, sizeof *c);
    c->em = em;
    c->hash = GUEST32(def + 0x100u);
    c->type = (int)GUEST32(def + 0x20u);
    c->gf = g_game_frames;
}

/* the projectile hook: the old line (P, d) and the new one (Q, n) */
void game_autolean_shot_line(const float *P, const float *d, const float *Q, const float *n)
{
    memcpy(s_sl_P, P, sizeof s_sl_P); memcpy(s_sl_d, d, sizeof s_sl_d);
    memcpy(s_sl_Q, Q, sizeof s_sl_Q); memcpy(s_sl_n, n, sizeof s_sl_n);
    s_sl_gf = g_game_frames;
    s_sl_on = 1;
}

static int al_rodrigues(const float *d, const float *n, float *R)
{
    float a[3], sn, cs, K[9], c1;
    int q, r, m;
    a[0] = d[1] * n[2] - d[2] * n[1]; a[1] = d[2] * n[0] - d[0] * n[2]; a[2] = d[0] * n[1] - d[1] * n[0];
    sn = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    cs = d[0] * n[0] + d[1] * n[1] + d[2] * n[2];
    if (!(sn > 1e-5f && sn < 0.6f && cs > 0.0f))
        return 0;
    {
        float ux = a[0] / sn, uy = a[1] / sn, uz = a[2] / sn;
        K[0] = 0; K[1] = -uz; K[2] = uy; K[3] = uz; K[4] = 0; K[5] = -ux; K[6] = -uy; K[7] = ux; K[8] = 0;
    }
    c1 = 1.0f - cs;
    for (q = 0; q < 9; q++)
        R[q] = (q % 4 == 0 ? 1.0f : 0.0f) + sn * K[q];
    for (r = 0; r < 3; r++)
        for (q = 0; q < 3; q++) {
            float s2 = 0.0f;
            for (m = 0; m < 3; m++)
                s2 += K[r * 3 + m] * K[m * 3 + q];
            R[r * 3 + q] += c1 * s2;
        }
    return 1;
}

/* ---- the yellow beam (type-2 emitter at the muzzle, runs along its local y to the hit): drawn in the weapon-fov pass with the GUN matrix W, so a world point Y
 * shows where the leaned camera V would show T(Y) = (Y V_rot + V_t - W_t) W_rot^T (the inverse of al_map). The beam is turned like the bullet (Rigid) and then
 * pushed through T: new rows = rows * (R^T V_rot W_rot^T), new translation = T(Q + (t - P) R^T). Rewritten from the saved originals every frame. */
typedef struct { uint32_t em, hash; unsigned gf0; int on, n; float orig[2][12]; float R[9], P[3], Q[3]; float lastw[3]; int haslast; } AlBeam;
static AlBeam s_beam[4];
static int s_beam_i;

static void al_beam_reg(uint32_t em, uint32_t hash, const float *R)
{
    AlBeam *b = &s_beam[s_beam_i];
    int blk, r, c;
    s_beam_i = (s_beam_i + 1) % 4;
    memset(b, 0, sizeof *b);
    b->em = em; b->hash = hash; b->gf0 = g_game_frames; b->on = 1;
    memcpy(b->R, R, sizeof b->R);
    memcpy(b->P, s_sl_P, sizeof b->P);
    memcpy(b->Q, s_sl_Q, sizeof b->Q);
    for (blk = 0; blk < 2; blk++) {
        uint32_t base = blk ? 0x70u : 0x30u;
        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++)
                b->orig[blk][r * 3 + c] = guest_f(em + base + 0x10u * (uint32_t)r + 4u * (uint32_t)c);
        for (c = 0; c < 3; c++)
            b->orig[blk][9 + c] = guest_f(em + base + 0x30u + 4u * (uint32_t)c);
    }
}

static void al_beam_apply(int in_pass)
{
    static unsigned lines, norm_once;
    int k;
    const float *W = s_al_wg, *V = s_cb_wr;
    if (!s_al_wg_ok || fabsf(s_al_ang) <= 1e-4f || !s_al_wpn_ok || g_game_frames - s_al_wg_fr > 2u)
        return;
    for (k = 0; k < 4; k++) {
        AlBeam *b = &s_beam[k];
        uint32_t def;
        float RT[9], A[9], Lm[9], cur[3], Y[3], Z[3], U[3], T[3], chk[3], dev;
        int blk, r, c, j, kk;
        if (!b->on)
            continue;
        def = GUEST32(b->em + 0x1E0u);
        if (g_game_frames - b->gf0 > 40u || !(def >= 0x10000u && def < 0xFD000000u) || GUEST32(def + 0x100u) != b->hash) {
            b->on = 0;
            continue;
        }
        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++)
                RT[r * 3 + c] = b->R[c * 3 + r];
        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++) {
                float s = 0.0f;
                for (j = 0; j < 3; j++)
                    s += RT[r * 3 + j] * V[j * 4 + c];
                A[r * 3 + c] = s;
            }
        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++) {
                float s = 0.0f;
                for (kk = 0; kk < 3; kk++)
                    s += A[r * 3 + kk] * W[c * 4 + kk];        /* W_rot^T[kk][c] = W[c][kk] */
                Lm[r * 3 + c] = s;
            }
        if (in_pass) {                                          /* does the game rewrite +0x60 between our writes? */
            cur[0] = guest_f(b->em + 0x60u); cur[1] = guest_f(b->em + 0x64u); cur[2] = guest_f(b->em + 0x68u);
            if (b->haslast && ald_dist(cur, b->lastw) > 0.002f && lines < 400u) {
                lines++;
                ALD_LOG("[LEANDBG] BEAM %08X: +60 was rewritten by the game between our writes (%.3f %.3f %.3f vs ours %.3f %.3f %.3f)\n", (unsigned)b->em, (double)cur[0], (double)cur[1], (double)cur[2],
                        (double)b->lastw[0], (double)b->lastw[1], (double)b->lastw[2]);
            }
        }
        for (blk = 0; blk < 2; blk++) {
            uint32_t base = blk ? 0x70u : 0x30u;
            const float *o = b->orig[blk];
            for (r = 0; r < 3; r++)
                for (c = 0; c < 3; c++) {
                    float s = 0.0f;
                    for (kk = 0; kk < 3; kk++)
                        s += o[r * 3 + kk] * Lm[kk * 3 + c];
                    guest_set_f(b->em + base + 0x10u * (uint32_t)r + 4u * (uint32_t)c, s);
                }
            for (c = 0; c < 3; c++)
                Y[c] = o[9 + c] - b->P[c];
            for (c = 0; c < 3; c++) {
                float s = 0.0f;
                for (j = 0; j < 3; j++)
                    s += Y[j] * b->R[c * 3 + j];               /* (Y R^T)_c = sum_j Y_j R[c][j] */
                Z[c] = b->Q[c] + s;
            }
            for (c = 0; c < 3; c++) {
                float s = V[12 + c] - W[12 + c];
                for (j = 0; j < 3; j++)
                    s += Z[j] * V[j * 4 + c];
                U[c] = s;
            }
            for (c = 0; c < 3; c++) {
                float s = 0.0f;
                for (kk = 0; kk < 3; kk++)
                    s += U[kk] * W[c * 4 + kk];
                T[c] = s;
            }
            guest_set_f(b->em + base + 0x30u, T[0]); guest_set_f(b->em + base + 0x34u, T[1]); guest_set_f(b->em + base + 0x38u, T[2]);
            if (blk == 0) {
                b->lastw[0] = T[0]; b->lastw[1] = T[1]; b->lastw[2] = T[2];
                b->haslast = 1;
            }
        }
        /* self-check: T(Q) must give P back */
        for (c = 0; c < 3; c++) {
            float s = V[12 + c] - W[12 + c];
            for (j = 0; j < 3; j++)
                s += b->Q[j] * V[j * 4 + c];
            U[c] = s;
        }
        for (c = 0; c < 3; c++) {
            float s = 0.0f;
            for (kk = 0; kk < 3; kk++)
                s += U[kk] * W[c * 4 + kk];
            chk[c] = s;
        }
        dev = ald_dist(chk, b->P);
        if (b->n < 6 && lines < 400u) {
            lines++;
            ALD_LOG("[LEANDBG] BEAM %08X gf+%u %s: wrote +60 %.3f %.3f %.3f (orig %.3f %.3f %.3f) selfcheck |T(Q)-P| %.4f\n", (unsigned)b->em, g_game_frames - b->gf0, in_pass ? "pass" : "tick",
                    (double)b->lastw[0], (double)b->lastw[1], (double)b->lastw[2], (double)b->orig[0][9], (double)b->orig[0][10], (double)b->orig[0][11], (double)dev);
        }
        b->n++;
        if (!norm_once) {
            float n0 = sqrtf(W[0] * W[0] + W[1] * W[1] + W[2] * W[2]), n1 = sqrtf(W[4] * W[4] + W[5] * W[5] + W[6] * W[6]), n2 = sqrtf(W[8] * W[8] + W[9] * W[9] + W[10] * W[10]);
            norm_once = 1;
            ALD_LOG("[LEANDBG] BEAM W row norms %.4f %.4f %.4f\n", (double)n0, (double)n1, (double)n2);
        }
    }
}

void game_al_beam_pass(void)
{
    al_beam_apply(1);
}

static void alc_tick(void)
{
    int k, i;
    al_beam_apply(0);
    for (k = 0; k < ALC_N; k++) {
        AlCen *c = &s_alc[k];
        uint32_t def;
        float x[3];
        if (!c->em || c->done || c->got)
            continue;
        def = GUEST32(c->em + 0x1E0u);
        if (!(def >= 0x10000u && def < 0xFD000000u) || GUEST32(def + 0x100u) != c->hash || g_game_frames - c->gf > 8u) {
            c->done = 1;
            continue;
        }
        ald_vec(c->em + 0x60u, x);
        if (fabsf(x[0]) + fabsf(x[1]) > 0.01f && x[0] == x[0] && x[1] == x[1] && x[2] == x[2]) {
            c->pos[0] = x[0]; c->pos[1] = x[1]; c->pos[2] = x[2];
            c->got = 1;
        }
    }
    if (!s_sl_on)
        return;
    if (g_game_frames - s_sl_gf > 8u) {
        s_sl_on = 0;
        return;
    }
    for (k = 0; k < ALC_N; k++) {
        AlCen *c = &s_alc[k];
        float rel[3], al_o, lat_o, al_n, lat_n, R[9];
        int dv;
        if (!c->em || !c->got || c->done)
            continue;
        dv = (int)c->gf - (int)s_sl_gf;
        if (dv < -3 || dv > 4)
            continue;
        c->done = 1;
        for (i = 0; i < 3; i++)
            rel[i] = c->pos[i] - s_sl_P[i];
        al_o = rel[0] * s_sl_d[0] + rel[1] * s_sl_d[1] + rel[2] * s_sl_d[2];
        lat_o = sqrtf(fabsf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2] - al_o * al_o));
        for (i = 0; i < 3; i++)
            rel[i] = c->pos[i] - s_sl_Q[i];
        al_n = rel[0] * s_sl_n[0] + rel[1] * s_sl_n[1] + rel[2] * s_sl_n[2];
        lat_n = sqrtf(fabsf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2] - al_n * al_n));
        ALD_LOG("[LEANDBG] CENSUS emitter %08X hash %08X type %d frames %+d pos %.3f %.3f %.3f | old line: along %.2f lateral %.3f | new line: along %.2f lateral %.3f\n",
                (unsigned)c->em, (unsigned)c->hash, c->type, dv, (double)c->pos[0], (double)c->pos[1], (double)c->pos[2], (double)al_o, (double)lat_o, (double)al_n, (double)lat_n);
        if (c->type == 2 && al_o > 0.2f && al_o < 1.5f && lat_o < 0.3f && al_rodrigues(s_sl_d, s_sl_n, R)) {   /* the muzzle beam: registered, moved every frame by al_beam_apply */
            al_beam_reg(c->em, c->hash, R);
            ALD_LOG("[LEANDBG] BEAM registered emitter %08X hash %08X\n", (unsigned)c->em, (unsigned)c->hash);
        }
        if (0 && al_o > 1.5f && al_o < 80.0f && lat_o < 0.3f && al_rodrigues(s_sl_d, s_sl_n, R)) {
            float X[3], Y[3], A0[3], base;
            uint32_t b;
            int r, q;
            for (i = 0; i < 3; i++)
                X[i] = c->pos[i] - s_sl_P[i];
            for (q = 0; q < 3; q++)
                Y[q] = s_sl_Q[q] + R[q * 3] * X[0] + R[q * 3 + 1] * X[1] + R[q * 3 + 2] * X[2];
            ald_vec(c->em + 0xA0u, A0);
            guest_set_f(c->em + 0x60u, Y[0]); guest_set_f(c->em + 0x64u, Y[1]); guest_set_f(c->em + 0x68u, Y[2]);
            if (ald_dist(A0, c->pos) < 0.05f) {
                guest_set_f(c->em + 0xA0u, Y[0]); guest_set_f(c->em + 0xA4u, Y[1]); guest_set_f(c->em + 0xA8u, Y[2]);
            }
            for (b = 0x30u; b <= 0x70u; b += 0x40u)
                for (r = 0; r < 3; r++) {
                    uint32_t ra = c->em + b + 0x10u * (uint32_t)r;
                    float w[3] = { guest_f(ra), guest_f(ra + 4u), guest_f(ra + 8u) };
                    for (q = 0; q < 3; q++)
                        guest_set_f(ra + 4u * (uint32_t)q, R[q * 3] * w[0] + R[q * 3 + 1] * w[1] + R[q * 3 + 2] * w[2]);
                }
            (void)base;
            ALD_LOG("[LEANDBG] CENSUS FIX emitter %08X moved to %.3f %.3f %.3f\n", (unsigned)c->em, (double)Y[0], (double)Y[1], (double)Y[2]);
        }
    }
}

/* the game's world ray casts (sub_002236B0 entry) close to the eye while firing */
void game_ray_note(uint32_t ray, uint32_t ret)
{
    extern volatile int g_mkb_fire_held;
    static unsigned long long last_shot;
    static int budget;
    float a[3], b[3];
    unsigned long long now;
    if (1 || fabsf(s_al_ang) <= 1e-4f || ray < 0x10000u || ray >= 0xFD000000u)
        return;                                 /* the ray log showed nothing (our own detector rays and the AI's): off */
    now = GetTickCount64();
    if (!g_mkb_fire_held && now - s_al_shot_t > 300ull)
        return;
    if (s_al_shot_t != last_shot) {
        last_shot = s_al_shot_t;
        budget = 10;
    }
    if (budget <= 0)
        return;
    ald_vec(ray, a);
    ald_vec(ray + 0x10u, b);
    if (ald_dist(a, s_al_eye0) > 1.5f)
        return;
    budget--;
    ALD_LOG("[LEANDBG] #%u gf %u RAY ret %08X start %.3f %.3f %.3f (%.2f from eye) end %.3f %.3f %.3f\n", ++s_ald_seq, (unsigned)g_game_frames, (unsigned)ret, (double)a[0], (double)a[1], (double)a[2],
            (double)ald_dist(a, s_al_eye0), (double)b[0], (double)b[1], (double)b[2]);
}

/* once a frame for every tracked emitter */
static void ald_tick(void)
{
    int k, i;
    s_ald_rf++;
    alc_tick();
    for (k = 0; k < ALD_N; k++) {
        AlDbg *d = &s_ald[k];
        uint32_t cur[ALD_W], def, buf, cnt;
        int changed = 0;
        if (!d->em)
            continue;
        def = GUEST32(d->em + 0x1E0u);
        if (d->ticks >= 25 || !(def >= 0x10000u && def < 0xFD000000u) || GUEST32(def + 0x100u) != d->hash) {
            d->em = 0;
            continue;
        }
        d->ticks++;
        for (i = 0; i < ALD_W; i++)
            cur[i] = GUEST32(d->em + 4u * (uint32_t)i);
        if (d->have) {
            char line[700];
            int len = 0;
            line[0] = 0;
            for (i = 0; i < ALD_W; i++)
                if (cur[i] != d->prev[i]) {
                    float fo, fn;
                    changed++;
                    if (len < (int)sizeof line - 60 && changed <= 24) {
                        memcpy(&fo, &d->prev[i], 4);
                        memcpy(&fn, &cur[i], 4);
                        len += snprintf(line + len, sizeof line - (size_t)len, " +%X:%g>%g", (unsigned)(4 * i), (double)fo, (double)fn);
                    }
                }
            ALD_LOG("[LEANDBG] #%u gf %u rf %u TICK %08X t%d changed %d:%s\n", ++s_ald_seq, (unsigned)g_game_frames, s_ald_rf, (unsigned)d->em, d->ticks, changed, line);
        }
        memcpy(d->prev, cur, sizeof cur);
        d->have = 1;
        buf = GUEST32(d->em + 0x130u);
        cnt = GUEST32(d->em + 0x134u);
        ALD_LOG("[LEANDBG] #%u gf %u rf %u BUF %08X t%d +130 %08X +134 %u +13C %u +140 %u def+171 %u\n", ++s_ald_seq, (unsigned)g_game_frames, s_ald_rf, (unsigned)d->em, d->ticks,
                (unsigned)buf, (unsigned)cnt, (unsigned)GUEST32(d->em + 0x13Cu), (unsigned)GUEST32(d->em + 0x140u), (unsigned)(GUEST32(def + 0x171u) & 0xFF));
        if (buf >= 0x10000u && buf < 0xFD000000u && cnt > 0u && cnt <= 512u && (d->ticks == 1 || d->ticks == 2 || d->ticks == 4)) {
            uint32_t r;
            int off;
            float best[3][8], tgt[3][3];
            int besto[3][8];
            for (r = 0; r < 4u && r < cnt; r++) {
                float q[8];
                for (i = 0; i < 8; i++)
                    q[i] = guest_f(buf + (r << 5) + 4u * (uint32_t)i);
                ALD_LOG("[LEANDBG] REC %08X t%d r%u %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n", (unsigned)d->em, d->ticks, (unsigned)r, (double)q[0], (double)q[1], (double)q[2], (double)q[3],
                        (double)q[4], (double)q[5], (double)q[6], (double)q[7]);
            }
            tgt[0][0] = d->orig[0]; tgt[0][1] = d->orig[1]; tgt[0][2] = d->orig[2];
            tgt[1][0] = d->mapped[0]; tgt[1][1] = d->mapped[1]; tgt[1][2] = d->mapped[2];
            tgt[2][0] = s_al_eye0[0]; tgt[2][1] = s_al_eye0[1]; tgt[2][2] = s_al_eye0[2];
            for (i = 0; i < 3; i++)
                for (off = 0; off < 6; off++) {
                    best[i][off] = 1e9f;
                    besto[i][off] = -1;
                }
            for (r = 0; r < cnt; r++)
                for (off = 0; off < 6; off++) {
                    float q[3];
                    ald_vec(buf + (r << 5) + 4u * (uint32_t)off, q);
                    for (i = 0; i < 3; i++) {
                        float dd = ald_dist(q, tgt[i]);
                        if (dd < best[i][off]) {
                            best[i][off] = dd;
                            besto[i][off] = (int)r;
                        }
                    }
                }
            for (off = 0; off < 6; off++)
                ALD_LOG("[LEANDBG] LAYOUT %08X t%d record offset +%X: nearest to orig %.3f (rec %d), to mapped %.3f (rec %d), to eye %.3f (rec %d)\n", (unsigned)d->em, d->ticks, 4 * off,
                        (double)best[0][off], besto[0][off], (double)best[1][off], besto[1][off], (double)best[2][off], besto[2][off]);
        }
    }
}

void game_emitter_xform(uint32_t em)
{
    static int nl;
    int k;
    float v[3], o[3];
    AlFx *f = NULL;
    if (1)
        return;     /* the gun effects (tracer, flash, smoke) are drawn in the weapon-fov pass now, with the gun's own matrix: their ORIGINAL positions already sit right there, mapping them moved them back to the old place */
    if (fabsf(s_al_ang) <= 1e-4f || !s_al_wpn_ok)
        return;
    v[0] = guest_f(em + 0x60u); v[1] = guest_f(em + 0x64u); v[2] = guest_f(em + 0x68u);
    for (k = 0; k < ALFX_N; k++)
        if (s_alfx[k].em == em) {
            f = &s_alfx[k];
            break;
        }
    if (!f) {
        ald_entry(em, v, 0, v);
        return;
    }
    if (f->xmapped && fabsf(v[0] - f->xw[0]) + fabsf(v[1] - f->xw[1]) + fabsf(v[2] - f->xw[2]) < 1e-4f)
        return;                                 /* still what we wrote */
    if (!alfx_near_eye(v) || !al_map(v, o)) {
        ald_entry(em, v, 0, v);
        return;
    }
    guest_set_f(em + 0x60u, o[0]); guest_set_f(em + 0x64u, o[1]); guest_set_f(em + 0x68u, o[2]);
    ald_entry(em, v, 1, o);
    {   /* the emitter keeps more copies of its translation (+0xA0 is the second matrix: the screen-fx code reads the position there): shift every aligned triple in +0x70..+0x230 that equals the old one by the same step, so the drawn streak follows */
        uint32_t off;
        for (off = 0x70u; off + 12u <= 0x230u; off += 4u) {
            float u[3];
            if (off >= 0x170u && off < 0x1C0u + 0x10u && off != 0x1C0u && off != 0x180u)
                continue;                       /* +0x170.. is the def offset, +0x180 / +0x1C0 are recomputed by sub_000B4780 itself */
            u[0] = guest_f(em + off); u[1] = guest_f(em + off + 4u); u[2] = guest_f(em + off + 8u);
            if (fabsf(u[0] - v[0]) < 0.02f && fabsf(u[1] - v[1]) < 0.02f && fabsf(u[2] - v[2]) < 0.02f && fabsf(u[0]) + fabsf(u[1]) > 0.5f) {
                guest_set_f(em + off, u[0] + (o[0] - v[0])); guest_set_f(em + off + 4u, u[1] + (o[1] - v[1])); guest_set_f(em + off + 8u, u[2] + (o[2] - v[2]));
                ALD_LOG("[LEANDBG] copy of the translation at emitter +%X shifted\n", (unsigned)off);
                off += 8u;
            }
        }
    }
    if (!f->xmapped) {   /* the tracer flies along the emitter's own y axis (row +0x40): turn the emitter the way the bullet is turned (along the leaned barrel) */
        float d[3], F[3], G[3], n[3], dl, nl2, a[3], sn, cs;
        int q;
        d[0] = guest_f(em + 0x40u); d[1] = guest_f(em + 0x44u); d[2] = guest_f(em + 0x48u);
        dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dl > 0.9f && dl < 1.1f) {
            for (q = 0; q < 3; q++) {
                d[q] /= dl;
                F[q] = v[q] + d[q] * 3.0f;
            }
            if (al_map_c(F, G, 0)) {
                for (q = 0; q < 3; q++)
                    n[q] = G[q] - o[q];
                nl2 = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (nl2 > 2.0f && nl2 < 4.0f) {
                    uint32_t base;
                    float K[9], R[9];
                    int r;
                    for (q = 0; q < 3; q++)
                        n[q] /= nl2;
                    a[0] = d[1] * n[2] - d[2] * n[1]; a[1] = d[2] * n[0] - d[0] * n[2]; a[2] = d[0] * n[1] - d[1] * n[0];
                    sn = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
                    cs = d[0] * n[0] + d[1] * n[1] + d[2] * n[2];
                    if (sn > 1e-5f && sn < 0.5f) {   /* Rodrigues about the unit axis, angle atan2(sn, cs) */
                        float ux = a[0] / sn, uy = a[1] / sn, uz = a[2] / sn, c1 = 1.0f - cs;
                        K[0] = 0; K[1] = -uz; K[2] = uy; K[3] = uz; K[4] = 0; K[5] = -ux; K[6] = -uy; K[7] = ux; K[8] = 0;
                        for (q = 0; q < 9; q++)
                            R[q] = (q % 4 == 0 ? 1.0f : 0.0f) + sn * K[q];
                        for (r = 0; r < 3; r++)
                            for (q = 0; q < 3; q++) {
                                float s2 = 0.0f;
                                int m;
                                for (m = 0; m < 3; m++)
                                    s2 += K[r * 3 + m] * K[m * 3 + q];
                                R[r * 3 + q] += c1 * s2;
                            }
                        for (base = 0x30u; base <= 0x70u; base += 0x40u)
                            for (r = 0; r < 3; r++) {
                                uint32_t ra = em + base + 0x10u * (uint32_t)r;
                                float w[3] = { guest_f(ra), guest_f(ra + 4u), guest_f(ra + 8u) };
                                for (q = 0; q < 3; q++)   /* new = R * w */
                                    guest_set_f(ra + 4u * (uint32_t)q, R[q * 3] * w[0] + R[q * 3 + 1] * w[1] + R[q * 3 + 2] * w[2]);
                            }
                        ALD_LOG("[LEANDBG] emitter %08X turned: dir %.3f %.3f %.3f -> %.3f %.3f %.3f\n", (unsigned)em, (double)d[0], (double)d[1], (double)d[2], (double)n[0], (double)n[1], (double)n[2]);
                    }
                }
            }
        }
    }
    f->xw[0] = o[0]; f->xw[1] = o[1]; f->xw[2] = o[2];
    if (!f->xmapped) {
        f->orig[0] = v[0]; f->orig[1] = v[1]; f->orig[2] = v[2];   /* where the game put the muzzle (for the particles made there) */
        f->t = GetTickCount64();                /* the 3 s life counts from here */
    }
    f->xmapped = 1;
    f->rewrites++;
    if (s_alfx_log && nl < 80) {
        nl++;
        fprintf(stderr, "[LEANFX] xform emitter %08X hash %08X matrix translation %.3f %.3f %.3f -> %.3f %.3f %.3f (call %u)\n", (unsigned)em, (unsigned)f->hash,
                (double)v[0], (double)v[1], (double)v[2], (double)o[0], (double)o[1], (double)o[2], f->rewrites);
    }
}

extern float game_mount_raise(void);           /* high_recoil.c: metres the weapon mount lifts the camera over the cover */
extern float game_mount_lean_ang(void);        /* high_recoil.c: radians the weapon mount leans the head round a corner (+ = right) */
static void cam_bob_view(uint32_t view)
{
    static const float lvl_k[4] = { 0.0f, 0.6f, 0.8f, 1.0f };
    /* walk: pitch, yaw, roll (rad), drop (m); sprint: the same, stronger */
    static const float wk[4] = { 0.0030f, 0.0020f, 0.0040f, 0.010f };
    static const float rn[4] = { 0.0100f, 0.0055f, 0.0110f, 0.035f };
    uint32_t p, pc;
    double now;
    float dt, speed = 0.0f, mvt, k, f, a[4], lx, ly, lz, ang, ox, oy, oz, s, c1, E[9], M[9], t[3], cur[16], w[16], dy, ph;
    int i, r, c, kk, j;
    cb_cfg();
    al_cfg();
    if (GUEST32(g_esp) == 0x80D67u && view && view == s_fc_main && !s_fc_on) {   /* WEAPON MOUNTING (high_recoil.c): once a frame, on the main view */
        extern void game_mount_tick(void);
        game_mount_tick();
    }
    if (s_cb_lvl <= 0 && s_al_lvl <= 0 && fabsf(game_mount_lean_ang()) < 1e-4f && game_mount_raise() < 1e-4f) {      /* (a mount leans / lifts the camera by itself, whatever the auto lean row says) */
        s_cb_have = 0;
        s_cb_E_ok = 0;
        s_al_wpn_ok = 0;
        s_al_ang = 0.0f;
        return;
    }
    if (GUEST32(g_esp) != 0x80D67u || !view || view != s_fc_main || s_fc_on || tp_active())
        return;
    p = GUEST32(view + 0xE4);
    if (!p || guest_f(p + 0xC0) < 0.3f) {       /* menus, cut scenes */
        s_cb_have = 0;
        s_cb_E_ok = 0;
        s_al_wpn_ok = 0;
        s_al_ang = 0.0f;
        s_al_cur = 0.0f;
        return;
    }
    now = fov_now_ms();
    dt = (float)((now - s_cb_t) * 0.001);
    s_cb_t = now;
    if (dt <= 0.0005f || dt > 0.25f) {          /* first frame after a pause or a cut */
        s_cb_hn = 0;
        s_cb_mv = s_cb_spr = 0.0f;
        dt = 0.0f;
    }
    pc = game_pc_get();
    if (pc >= 0x80000000u) {                    /* speed along the ground over the last 100+ ms (the game logic may run slower than the frames) */
        float x = guest_f(pc + 0x90u), y = guest_f(pc + 0x94u);
        s_cb_hx[s_cb_hi] = x; s_cb_hy[s_cb_hi] = y; s_cb_ht[s_cb_hi] = now;
        s_cb_hi = (s_cb_hi + 1) & 31;
        if (s_cb_hn < 32)
            s_cb_hn++;
        for (j = 2; j <= s_cb_hn; j++) {
            int q = (s_cb_hi - j) & 31;
            if (now - s_cb_ht[q] >= 100.0) {
                float dx = x - s_cb_hx[q], dyy = y - s_cb_hy[q];
                speed = sqrtf(dx * dx + dyy * dyy) / (float)((now - s_cb_ht[q]) * 0.001);
                if (speed > 15.0f)
                    speed = 0.0f;               /* respawn / teleport */
                break;
            }
        }
    }
    mvt = speed < 0.3f ? 0.0f : speed > 1.5f ? 1.0f : (speed - 0.3f) / 1.2f;
    {   /* aiming or scoped: no bob at all (the scope sway row owns that view) */
        extern volatile int g_mkb_aim_held;
        s_al_aim = g_mkb_aim_held || scope_up() || game_view_fov_deg() < 60.0f;
        if (s_al_aim)
            mvt = 0.0f;
    }
    s_cb_mv += (mvt - s_cb_mv) * (1.0f - expf(-dt / (mvt > s_cb_mv ? 0.12f : 0.10f)));
    s_cb_spr += ((g_cb_sprint ? 1.0f : 0.0f) - s_cb_spr) * (1.0f - expf(-dt / 0.25f));
    if (s_cb_log) {
        static int n;
        if ((n++ % 60) == 0)
            fprintf(stderr, "[CAMBOB] speed %.2f mv %.2f sprint %.2f lvl %d\n", (double)speed, (double)s_cb_mv, (double)s_cb_spr, s_cb_lvl);
    }
    for (i = 0; i < 16; i++)
        cur[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
    kk = s_cb_have && memcmp(cur, s_cb_wr, sizeof cur) == 0;   /* still what was written last time: the game did not rebuild it */
    if (!kk)
        memcpy(s_cb_orig, cur, sizeof cur);     /* the game rebuilt it: the true camera */
    s_cb_have = 1;
    {   /* auto lean: ease towards the corner detector's answer (in a bit faster than out) */
        static const float al_max[4] = { 0.0f, 0.09f, 0.14f, 0.19f };
        float axf[3] = { s_cb_orig[2], s_cb_orig[6], s_cb_orig[10] }, axr[3] = { s_cb_orig[0], s_cb_orig[4], s_cb_orig[8] };   /* camera forward / right (columns 2, 0) */
        float tg = s_al_lvl > 0 && dt > 0.0f ? game_autolean_target(speed, axf, axr) : 0.0f;   /* the lean stays while aiming / scoped */
        float mrise;
        float ml = game_mount_lean_ang();       /* WEAPON MOUNT at a corner: its own, bigger lean (replaces the auto lean's while it is on) */
        if (fabsf(ml) > 1e-4f)
            tg = 0.0f;
        s_al_cur += (tg - s_al_cur) * (1.0f - expf(-dt / (fabsf(tg) > fabsf(s_al_cur) ? 0.14f : 0.20f)));
        if (s_al_lvl <= 0)
            s_al_cur = 0.0f;
        ph = s_al_cur * al_max[s_al_lvl < 0 ? 0 : s_al_lvl] + ml;
        mrise = game_mount_raise();             /* WEAPON MOUNT behind cover higher than the crouched eye: the camera rises to the cover's edge */
        if (mrise > 1e-4f && fabsf(ph) < 2e-4f)
            ph = 2e-4f;                         /* (a hair of lean keeps the lean path on: the gun is drawn with the un-lifted camera and the shots / flash are mapped from it, like for a lean) */
        if (fabsf(ph) > 1e-4f)
            al_lean_matrix(s_cb_orig, ph, s_al_base);   /* the bob below works on this leaned camera; s_cb_orig stays the true one */
        else
            memcpy(s_al_base, s_cb_orig, sizeof s_al_base);
        if (mrise > 1e-4f) {                    /* world up in this camera's axes = the third row of the 3x3 (row vectors, translation = -eye * R) */
            s_al_base[12] -= mrise * s_al_base[8];
            s_al_base[13] -= mrise * s_al_base[9];
            s_al_base[14] -= mrise * s_al_base[10];
        }
        s_al_ang = ph;
        for (j = 0; j < 3; j++)                 /* the true (un-leaned) eye in world coordinates: -t * R^T */
            s_al_eye0[j] = -(s_cb_orig[12] * s_cb_orig[j * 4 + 0] + s_cb_orig[13] * s_cb_orig[j * 4 + 1] + s_cb_orig[14] * s_cb_orig[j * 4 + 2]);
    }
    s_al_wpn_ok = 0;
    if ((s_cb_lvl <= 0 || s_cb_mv < 0.003f) && fabsf(s_al_ang) <= 1e-4f) {   /* standing, no lean: the true camera */
        if (kk) {
            for (r = 0; r < 3; r++)
                for (c = 0; c < 3; c++)
                    guest_set_f(p + 0xD0u + 16u * (uint32_t)r + 4u * (uint32_t)c, s_cb_orig[r * 4 + c]);
            for (c = 0; c < 3; c++)
                guest_set_f(p + 0x100u + 4u * (uint32_t)c, s_cb_orig[12 + c]);
        }
        s_cb_have = 0;
        s_cb_E_ok = 0;
        return;
    }
    s_cb_phase += dt * 6.2831853f * (1.0f + 0.5f * s_cb_spr);   /* one cycle = two steps: 1.0 Hz walking, 1.5 Hz sprinting */
    if (s_cb_phase > 6.2831853f)
        s_cb_phase -= 6.2831853f;
    k = lvl_k[s_cb_lvl] * s_cb_mv;
    f = game_view_fov_deg() / 70.0f;            /* aiming down the sights steadies the view */
    k *= f < 0.25f ? 0.25f : f > 1.0f ? 1.0f : f;
    for (i = 0; i < 4; i++)
        a[i] = k * (wk[i] + (rn[i] - wk[i]) * s_cb_spr);
    ph = s_cb_phase;
    lx = a[0] * sinf(2.0f * ph - 0.6f);         /* pitch: nods with each step */
    ly = a[1] * cosf(ph);                       /* yaw: a little side to side */
    lz = a[2] * sinf(ph);                       /* roll: rocks from foot to foot */
    dy = a[3] * sinf(2.0f * ph);                /* eye drops and rises with each step */
    ang = sqrtf(lx * lx + ly * ly + lz * lz);
    if (ang < 1e-7f) {                          /* no bob (Off or standing) but a lean: identity rotation */
        for (i = 0; i < 9; i++)
            E[i] = (i % 4 == 0) ? 1.0f : 0.0f;
        dy = 0.0f;
    } else {
        ox = lx / ang; oy = ly / ang; oz = lz / ang;
        s = sinf(ang);
        c1 = 1.0f - cosf(ang);
        E[0] = 1.0f - c1 * (oy * oy + oz * oz);  E[1] = c1 * ox * oy - s * oz;  E[2] = c1 * ox * oz + s * oy;
        E[3] = c1 * ox * oy + s * oz;  E[4] = 1.0f - c1 * (ox * ox + oz * oz);  E[5] = c1 * oy * oz - s * ox;
        E[6] = c1 * ox * oz - s * oy;  E[7] = c1 * oy * oz + s * ox;  E[8] = 1.0f - c1 * (ox * ox + oy * oy);
    }
    cb_mul(s_al_base, E, dy, w);
    memcpy(s_cb_E, E, sizeof s_cb_E);
    s_cb_E_fr = g_game_frames;
    s_cb_E_ok = 1;
    s_al_wpn_ok = fabsf(s_al_ang) > 1e-4f;
    if (s_al_wpn_ok)
        cb_mul(s_cb_orig, E, dy, s_al_wpn);     /* the same bob WITHOUT the lean: what the weapon pass is drawn with */
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++)
            guest_set_f(p + 0xD0u + 16u * (uint32_t)r + 4u * (uint32_t)c, w[r * 4 + c]);
    for (c = 0; c < 3; c++)
        guest_set_f(p + 0x100u + 4u * (uint32_t)c, w[12 + c]);
    memcpy(s_cb_wr, cur, sizeof s_cb_wr);      /* what the matrix holds now: cur with the 3x3 and the translation row replaced */
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++)
            s_cb_wr[r * 4 + c] = w[r * 4 + c];
    for (c = 0; c < 3; c++)
        s_cb_wr[12 + c] = w[12 + c];
}

/* The view update (this = view, camera params at +0xE4), several times a frame. Everything that reads the
 * params' fov (+0xC0), not only the projection call, has to see the widened value, or the game's own
 * visibility tests keep culling with the old view cone: characters and objects vanish at the screen edges.
 * So the field itself is rewritten here. The game writes it as an absolute value each time (its ramp
 * 70 -> 46 is then re-widened), and a value equal to the one written last time is not widened again. */
static uint32_t s_al_pv_p;
static float s_al_pv_sv[16];
static void view_update_enter(void);
void sub_0018E150_enter(void)
{
    uint32_t view = g_ecx, rt = GUEST32(g_esp);
    tp_fx_back();
    view_update_enter();
    if (tp_active() && (rt == 0xF4780u || rt == 0xF481Du))
        tp_fx_shift(view);
}
static void view_update_enter(void)
{
    uint32_t view = g_ecx, params;
    float asp_w, asp_h, near_, far_, v, deg;
    FovRole *r;
    int k, mine = 0;
    double now;
    fov_poll();
    {   /* AUTO LEAN: the two view updates right AFTER the weapon pass (ret 0xF4780, 0xF481D, weapon fov) draw what hangs on the gun in the world: the muzzle
         * flash and smoke. They set the leaned CAMERA, the gun itself was drawn with the weapon matrix, so those effects stayed at the un-leaned muzzle. Give
         * them the weapon pass's matrix too (same frame, same fov); the camera comes back at the next view update. */
        uint32_t rt = GUEST32(g_esp);
        if (s_al_pv_p) {
            int q;
            for (q = 0; q < 16; q++)
                guest_set_f(s_al_pv_p + 0xD0u + 4u * (uint32_t)q, s_al_pv_sv[q]);
            s_al_pv_p = 0;
        }
        if ((rt == 0xF4780u || rt == 0xF481Du) && s_al_wg_ok && fabsf(s_al_ang) > 1e-4f && g_game_frames - s_al_wg_fr <= 1u && view && GUEST32(view + 0xE4)) {
            uint32_t pq = GUEST32(view + 0xE4);
            int q, r, c;
            for (q = 0; q < 16; q++)
                s_al_pv_sv[q] = guest_f(pq + 0xD0u + 4u * (uint32_t)q);
            s_al_pv_p = pq;
            for (r = 0; r < 3; r++)
                for (c = 0; c < 3; c++)
                    guest_set_f(pq + 0xD0u + 16u * (uint32_t)r + 4u * (uint32_t)c, s_al_wg[r * 4 + c]);
            for (c = 0; c < 3; c++)
                guest_set_f(pq + 0x100u + 4u * (uint32_t)c, s_al_wg[12 + c]);
        }
    }
    if (fabsf(s_al_ang) > 1e-4f && view && GUEST32(view + 0xE4)) {   /* AUTO LEAN diagnostic: every view update in the 7 frames after a shot (and a baseline of every 40th), as the game sets it */
        static unsigned base;
        uint32_t pq = GUEST32(view + 0xE4);
        unsigned long long tn = GetTickCount64();
        if (0 && guest_f(pq + 0xC0) > 0.3f && ((tn - s_al_shot_t) < 160ull || (++base % 40u) == 0u)) {
            float a[9], b[9];
            int q, r, c, eqwr = 1, eqwp = 1;
            for (r = 0; r < 3; r++)
                for (c = 0; c < 3; c++) {
                    a[r * 3 + c] = guest_f(pq + 0xD0u + 16u * (uint32_t)r + 4u * (uint32_t)c);
                    if (fabsf(a[r * 3 + c] - s_cb_wr[r * 4 + c]) > 1e-4f) eqwr = 0;
                    if (fabsf(a[r * 3 + c] - s_al_wpn[r * 4 + c]) > 1e-4f) eqwp = 0;
                }
            (void)q; (void)b;
            ALD_LOG("[LEANDBG] #%u gf %u rf %u VIEW %s ret %08X arg %08X view %08X fov %.1f r0 %.3f %.3f %.3f r1 %.3f %.3f %.3f r2 %.3f %.3f %.3f pos %.3f %.3f %.3f eq_wr %d eq_wpn %d inpass %d\n",
                    ++s_ald_seq, (unsigned)g_game_frames, s_ald_rf, (tn - s_al_shot_t) < 160ull ? "SHOT" : "base", (unsigned)GUEST32(g_esp), (unsigned)GUEST32(g_esp + 4), (unsigned)view,
                    (double)(guest_f(pq + 0xC0) * 57.29578f), (double)a[0], (double)a[1], (double)a[2], (double)a[3], (double)a[4], (double)a[5], (double)a[6], (double)a[7], (double)a[8],
                    (double)guest_f(pq + 0x100u), (double)guest_f(pq + 0x104u), (double)guest_f(pq + 0x108u), eqwr, eqwp, s_wp_in_pass);
        }
    }
    gun_sway_view(view);
    cam_bob_view(view);
    if (s_tp_fin_p) {                           /* THIRD PERSON: the camera as the world is drawn with it, for the shot's target point */
        int q;
        if (view && GUEST32(view + 0xE4) == s_tp_fin_p) {
            for (q = 0; q < 16; q++)
                s_tp_fin[q] = guest_f(s_tp_fin_p + 0xD0u + 4u * (uint32_t)q);
            s_tp_fin_ok = 1;
        }
        s_tp_fin_p = 0;
    }
    if (s_pc_view == view) {                    /* the camera the world is really drawn with is the one AFTER the bob / shake / lean: give it to the puffs, the flow and the pickups again */
        extern void blood_puff_camera(const float *m12, const float *t3, float tanh_, float tanv);
        uint32_t pp = GUEST32(view + 0xE4);
        s_pc_view = 0;
        if (pp) {
            float m12[12], t3[3];
            int q;
            for (q = 0; q < 12; q++)
                m12[q] = guest_f(pp + 0xD0u + 4u * (uint32_t)q);
            for (q = 0; q < 3; q++)
                t3[q] = guest_f(pp + 0x100u + 4u * (uint32_t)q);
            blood_puff_camera(m12, t3, guest_f(pp + 0xB8), guest_f(pp + 0xBC));
            {   extern void blood_puff_camera_near(float near_, float far_);
                blood_puff_camera_near(guest_f(pp + 0xB0), guest_f(pp + 0xB4));   /* the projection's near / far (sub_0018B6C0): the chunks' depth */
            }
        }
    }
    {   /* RECOMP_VIEW_LOG=1: every call in three short windows of the player's view updates (who calls, arg, fov, camera transform) */
        static int on = -1;
        static uint32_t n;
        if (on < 0) {
            const char *e = getenv("RECOMP_VIEW_LOG");
            on = e && *e == '1';
        }
        if (on && view && GUEST32(view + 0xE4)) {
            uint32_t p = GUEST32(view + 0xE4);
            if (guest_f(p + 0xC0) > 0.3f) {
                n++;
                if ((n >= 600 && n < 680) || (n >= 1500 && n < 1580) || (n >= 2400 && n < 2480))
                    fprintf(stderr, "[VCALL] n %u frame %u ret %08X arg %08X view %08X fov %.2f r0 %.3f %.3f %.3f r1 %.3f %.3f %.3f r2 %.3f %.3f %.3f pos %.2f %.2f %.2f f190 %u\n",
                            n, g_game_frames, GUEST32(g_esp), GUEST32(g_esp + 4), view, (double)(guest_f(p + 0xC0) * 57.29578f),
                            (double)guest_f(p + 0xD0), (double)guest_f(p + 0xD4), (double)guest_f(p + 0xD8),
                            (double)guest_f(p + 0xE0), (double)guest_f(p + 0xE4), (double)guest_f(p + 0xE8),
                            (double)guest_f(p + 0xF0), (double)guest_f(p + 0xF4), (double)guest_f(p + 0xF8),
                            (double)guest_f(p + 0x100), (double)guest_f(p + 0x104), (double)guest_f(p + 0x108), (unsigned)GUEST8(p + 0x190));
            }
        }
    }
    if (s_fov_mode != 1 || !view)
        return;
    params = GUEST32(view + 0xE4);
    if (!params || !GUEST8(params + 0x190))
        return;
    asp_w = guest_f(params + 0xB8);
    asp_h = guest_f(params + 0xBC);
    near_ = guest_f(params + 0xB0);
    far_  = guest_f(params + 0xB4);
    v     = guest_f(params + 0xC0);                 /* radians */
    if (!(asp_h > 0.0f && asp_w / asp_h > 1.2f && asp_w / asp_h < 2.5f && near_ < 0.5f && far_ >= 100.0f &&
          v > 0.02f && v < 2.9f))
        return;
    {   /* RECOMP_FOV_WWATCH=<offset>: who writes that dword of the camera params */
        static int armed;
        const char *w = getenv("RECOMP_FOV_WWATCH");
        if (!armed && w && *w) {
            extern int xbox_WatchArmAt(uint32_t va, unsigned max_reports, int reads);
            armed = 1;
            fprintf(stderr, "[FOV] write watch on %08X\n", params + (uint32_t)strtoul(w, NULL, 0));
            xbox_WatchArmAt(params + (uint32_t)strtoul(w, NULL, 0), 400, 0);
        }
    }
    {   /* RECOMP_FOV_SCAN=1: after ~1500 gameplay view updates */
        static int cnt, done;
        const char *w = getenv("RECOMP_FOV_SCAN");
        if (!done && w && *w == '1' && ++cnt == 1500) {
            done = 1;
            fov_scan(s_fovrole[0].to > 1.0f ? s_fovrole[0].to : v * 57.29578f, asp_w / asp_h);
        }
    }
    {   /* RECOMP_FOV_RWATCH=1: who reads the camera's fov field (needs the read watch of the memory layer) */
        static int armed;
        const char *w = getenv("RECOMP_FOV_RWATCH");
        if (!armed && w && *w == '1') {
            extern int xbox_WatchArmAt(uint32_t va, unsigned max_reports, int reads);
            armed = 1;
            fprintf(stderr, "[FOV] read watch on %08X\n", params + 0xC0);
            xbox_WatchArmAt(params + 0xC0, 1200, 1);
        }
    }
    r = fov_next_role();
    if (s_fov_on > 0) {
        static int ent;
        if (ent < 60) {
            fprintf(stderr, "[ENTRY] frame %u role %d v %.4f wide %.4f to %.3f\n",
                    g_game_frames, (int)(r - s_fovrole), v, r->wide, r->to);
            ent++;
        }
    }
    for (k = 0; k < FOV_ROLES; k++)
        if (s_fovrole[k].wide != 0.0f && v == s_fovrole[k].wide)
            mine = 1 + (&s_fovrole[k] == r);
    if (mine == 1)
        return;                                 /* a value of ours another position wrote: already wide */
    now = fov_now_ms();
    deg = mine ? r->to : v * 57.29578f;         /* still ours: the game's value is the target, an ease may go on */
    if (s_fov_on > 0) {
        static int lines;
        if (fabsf(deg - r->to) > 3.0f && lines < 300) {
            fprintf(stderr, "[FOV] %.0f ms game fov %.3f -> %.3f\n", now, r->to, deg);
            lines++;
        }
    }
    r->wide = fov_step(r, deg, now) / 57.29578f;
    guest_set_f(params + 0xC0, r->wide);
    if (r->from != r->to)
        GUEST8(params + 0x194) = 1;             /* an ease is running: rebuild the projection every frame */
}

/* GUN SWAY research: sub_0018E150 builds the view matrix (4x4 floats at mat) of one view (this = view) just
 * before it hands it to the camera. RECOMP_VIEW_LOG=1 logs, per view object, every time that matrix or the
 * camera params' transform (params + 0xD0) changes, so the weapon's view (fixed to the camera?) can be told apart. */
void game_view_matrix_hook(uint32_t mat, uint32_t view)
{
    static int on = -1, lines, nseen;
    static uint32_t seen[8], seen_frame, calls_in_frame;
    static float last[8][16];
    float m[16], p[16];
    uint32_t params;
    int k, i, changed = 0;
    if (on < 0) {
        const char *e = getenv("RECOMP_VIEW_LOG");
        on = e && *e == '1';
    }
    if (g_game_frames != seen_frame) {
        seen_frame = g_game_frames;
        calls_in_frame = 0;
    }
    calls_in_frame++;
    if (!on || lines >= 400)
        return;
    for (k = 0; k < nseen && seen[k] != view; k++) {}
    if (k == nseen) {
        if (nseen >= 8)
            return;
        seen[nseen++] = view;
        memset(last[k], 0, sizeof last[k]);
        changed = 1;
    }
    for (i = 0; i < 16; i++)
        m[i] = guest_f(mat + 4u * (uint32_t)i);
    for (i = 0; i < 16; i++)
        if (fabsf(m[i] - last[k][i]) > 1e-4f)
            changed = 1;
    if (!changed)
        return;
    memcpy(last[k], m, sizeof m);
    params = GUEST32(view + 0xE4);
    for (i = 0; i < 16; i++)
        p[i] = params ? guest_f(params + 0xD0u + 4u * (uint32_t)i) : 0.0f;
    lines++;
    fprintf(stderr, "[VIEW] frame %u call %u view %08X params %08X cam %08X fov %.2f\n", g_game_frames, calls_in_frame, view,
            params, GUEST32(view + 0x8C4), params ? (double)(guest_f(params + 0xC0) * 57.29578f) : 0.0);
    fprintf(stderr, "[VIEW]   mat %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
            (double)m[0], (double)m[1], (double)m[2], (double)m[3], (double)m[4], (double)m[5], (double)m[6], (double)m[7],
            (double)m[8], (double)m[9], (double)m[10], (double)m[11], (double)m[12], (double)m[13], (double)m[14], (double)m[15]);
    fprintf(stderr, "[VIEW]   d0  %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
            (double)p[0], (double)p[1], (double)p[2], (double)p[3], (double)p[4], (double)p[5], (double)p[6], (double)p[7],
            (double)p[8], (double)p[9], (double)p[10], (double)p[11], (double)p[12], (double)p[13], (double)p[14], (double)p[15]);
}

/* The game's per-object draw distance test (sub_00130010 / sub_0012FCA0): an object is drawn while
 * dist^2 * s < maxdist^2, with s = camera view angle (radians) * K, which is 1 at the game's 70 degrees.
 * A wider view makes s > 1, so it hid objects at a shorter distance (the wider the fov the nearer), and a
 * narrower one (aiming) showed them farther. Here s is held at 1 at most (a wide view keeps the 70 degree
 * distance) and divided by RECOMP_DRAW_MULT^2: the multiplier makes every object's distance that many times
 * longer (RECOMP_DRAW_MULT=3: three times as far). */
extern volatile LONG g_mkb_draw_steps;          /* F4 / F5 presses (mkb_input.c) */
static float s_draw_inv = -1.0f, s_draw_mult = 1.0f;

static void draw_poll(void);

/* For the settings menu: the draw distance multiplier and a new one (1..20). */
float game_draw_get(void)
{
    draw_poll();
    return s_draw_mult;
}

void game_draw_set(float v)
{
    FILE *fp;
    draw_poll();
    s_draw_mult = v < 1.0f ? 1.0f : v > 20.0f ? 20.0f : v;
    s_draw_inv = 1.0f / (s_draw_mult * s_draw_mult);
    fprintf(stderr, "[DRAW] distance multiplier now %.2f (settings menu)\n", s_draw_mult);
    fp = fopen("draw_saved.txt", "w");
    if (fp) {
        fprintf(fp, "%.1f\n", s_draw_mult);
        fclose(fp);
    }
}

/* The multiplier in effect, for the game-thread sampler (main.c). */
float game_draw_mult_now(void)
{
    return s_draw_mult;
}

/* RECOMP_DRAW_MULT=<x> from the launcher, draw_saved.txt (the F4 / F5 choice of the last session) wins;
 * F4 / F5 step 0.5 (to 1 at the lowest, 20 at the highest) while playing. */
static void draw_poll(void)
{
    extern void game_wdef_poll(void);
    extern void game_prof_poll(void);
    extern void game_corpse_watch_poll(void);
    extern void game_vfx_poll(void);
    extern void game_rain_poll(void);
    LONG steps = InterlockedExchange(&g_mkb_draw_steps, 0);
    game_wdef_poll();
    game_prof_poll();
    game_corpse_watch_poll();
    game_vfx_poll();
    game_rain_poll();
    if (s_draw_inv < 0.0f) {
        const char *e = getenv("RECOMP_DRAW_MULT");
        FILE *fp = fopen("draw_saved.txt", "r");
        float v;
        s_draw_mult = e ? (float)atof(e) : 1.0f;
        if (fp) {
            if (fscanf(fp, "%f", &v) == 1 && v >= 0.5f && v <= 20.0f)
                s_draw_mult = v;
            fclose(fp);
        }
        if (!(s_draw_mult >= 0.25f && s_draw_mult <= 50.0f))
            s_draw_mult = 1.0f;
        s_draw_inv = 1.0f / (s_draw_mult * s_draw_mult);
        fprintf(stderr, "[DRAW] distance multiplier %.2f\n", s_draw_mult);
    }
    if (steps) {
        float v = s_draw_mult + 0.5f * (float)steps;
        FILE *fp;
        s_draw_mult = v < 1.0f ? 1.0f : v > 20.0f ? 20.0f : v;
        s_draw_inv = 1.0f / (s_draw_mult * s_draw_mult);
        fprintf(stderr, "[DRAW] distance multiplier now %.2f (game frame %u)\n", s_draw_mult, g_game_frames);
        fp = fopen("draw_saved.txt", "w");
        if (fp) {
            fprintf(fp, "%.1f\n", s_draw_mult);
            fclose(fp);
        }
    }
}

/* RECOMP_DRAW_ADAPT=1: the draw distance multiplier in use (s_draw_eff) follows the frame time. When the game loop
 * runs slower than 100 fps for a moment (a firefight, explosions: the game's own work grows, 7 ms -> 15 ms) it
 * comes down fast toward RECOMP_DRAW_ADAPT_MIN (1 = the game's own distance), taking the extra objects'
 * work with it; when the frames are quick again it climbs back slowly, never past the F4 / F5 value.
 * Called once per frame by game_sampler_note_thread (main.c) with the smoothed frame time in ms. */
static float s_draw_eff = -1.0f;
float game_draw_eff_now(void)
{
    return s_draw_eff > 0.0f ? s_draw_eff : s_draw_mult;
}

void game_draw_adapt(double ema_ms)
{
    static int on = -1;
    static float lo_mult = 1.0f;
    if (s_draw_inv < 0.0f)
        draw_poll();
    if (on < 0) {
        const char *e = getenv("RECOMP_DRAW_ADAPT"), *m = getenv("RECOMP_DRAW_ADAPT_MIN");
        on = e && *e && *e != '0';
        if (m && atof(m) >= 1.0)
            lo_mult = (float)atof(m);
        if (on)
            fprintf(stderr, "[DRAW] adaptive distance: down toward x%.1f while frames are slower than"
                    " 100 fps, back up to the F4 / F5 value when they are quick\n", lo_mult);
    }
    if (!on)
        return;
    if (s_draw_eff < 0.0f || s_draw_eff > s_draw_mult)
        s_draw_eff = s_draw_mult;
    {
        /* Relative to the frame rate the launcher asks for (RECOMP_FPS; the game's own 30 without it): down when
         * a frame takes 20% longer than that, up when it is within 4.5% of it (a limiter that is waiting). */
        static double target = -1.0;
        if (target < 0.0) {
            const char *f = getenv("RECOMP_FPS"), *s = getenv("RECOMP_60FPS");
            target = 1000.0 / ((f && atoi(f) > 60) ? atoi(f) : (s && *s && *s != '0') ? 60 : 30);
        }
        if (ema_ms > target * 1.2)
            s_draw_eff -= 0.08f;
        else if (ema_ms < target * 1.045)
            s_draw_eff += 0.02f;
    }
    if (s_draw_eff < lo_mult)
        s_draw_eff = lo_mult;
    if (s_draw_eff > s_draw_mult)
        s_draw_eff = s_draw_mult;
    s_draw_inv = 1.0f / (s_draw_eff * s_draw_eff);
}

/* Compartment fade (sub_00071990, called before a compartment is drawn; this = the compartment, near +0x10C, far +0x110
 * and a bias +0x114 that the zoom adds): it writes the vertex shader's "Compartment::FadeParams" block at 0x3BCA50 =
 * { (far+bias)^2, (near+bias)^2, 1 / (that difference) }, so level geometry fades out between near and far whatever the
 * object draw distance says. Here all distances are multiplied by the draw distance multiplier (squares by m^2).
 * Level 4+ of "Culling test" pushes the fade out to the far plane. [COMPFADE] lines log each new near / far pair. */
static int s_culldbg;

/* OBJECT PROBE (F1 row "Object probe", a diagnostic): the next-but-one game frame logs every object that reaches the
 * draw distance test (the pointer, position, distance from the camera, its own max distance, whether it passes) and
 * every compartment that is set up for drawing. Capture one frame with the missing object visible and one with it
 * gone, from the same spot, and compare: if it is absent from the list the object never gets here (an earlier stage
 * drops it), if it is there with pass 0 the distance test drops it. */
static uint32_t s_probe_frame;
static int s_probe_n, s_probe_total, s_probe_comp;

volatile long g_draw_probe;                     /* the executor's draw log (nv2a_pb_exec.c): 1 = armed */

/* The row arms two captures by the clock: one 6 s after the press (stand still near the object, looking at it), the
 * second 16 s after (walk backwards from it meanwhile). The screen says when each one is taken. */
static DWORD s_probe_t[2];
static int s_probe_ti, s_probe_nt;

static void game_probe_arm_timed(void)
{
    extern void recomp_osd_show(const char *msg);
    DWORD now = GetTickCount();
    s_probe_t[0] = now + 6000;
    s_probe_t[1] = now + 16000;
    s_probe_ti = 0;
    s_probe_nt = 2;
    fprintf(stderr, "[PROBE] armed: capture 1 in 6 s, capture 2 in 16 s\n");
    recomp_osd_show("Probe: stand still near the object. Capture 1 in 6 s, then walk back, capture 2 at 16 s");
}

static int probe_now(void)
{
    if (!s_probe_frame && s_probe_ti < s_probe_nt && GetTickCount() >= s_probe_t[s_probe_ti]) {
        extern void recomp_osd_show(const char *msg);
        s_probe_frame = g_game_frames + 2;
        g_draw_probe = 1;
        s_probe_n = s_probe_total = s_probe_comp = 0;
        fprintf(stderr, "[PROBE] capture %d: logging game frame %u\n", s_probe_ti + 1, (unsigned)s_probe_frame);
        recomp_osd_show("Probe: frame captured");
        s_probe_ti++;
    }
    if (!s_probe_frame)
        return 0;
    if (g_game_frames > s_probe_frame) {
        fprintf(stderr, "[PROBE] frame %u done: %d objects tested, %d compartments set up\n", (unsigned)s_probe_frame,
                s_probe_total, s_probe_comp);
        s_probe_frame = 0;
        return 0;
    }
    return g_game_frames == s_probe_frame;
}

/* SWAP WATCH (always on in this diagnostic build, no arming): every object of the prop class (vtable 0x31AED0) that
 * reaches the distance test, plus the neighbours 0x1A0 before and after it (the near and far versions of a prop sit side
 * by side in memory), is snapshotted (words 0x5C..0xB4) every game frame. Any word that changes is logged with the
 * object's distance from the camera, so the line where a near version switches off at ~63 m names the field and the
 * distance. game_act_probe adds who called activate / deactivate, with a scan of the guest stack. */
#define SW_MAX 3000
#define SW_WORDS 24
static uint32_t sw_obj[SW_MAX];
static uint32_t sw_snap[SW_MAX][SW_WORDS];
static unsigned char sw_cnt[SW_MAX];            /* [SWAP] lines logged for this object (cap 8) */
static unsigned char sw_acnt[SW_MAX];           /* [ACT] lines logged for this object (cap 8) */
static uint32_t sw_flag[SW_MAX];                /* last seen word at +0x6C, to log only real changes */
static int sw_n, sw_lines, sw_actlines;
static uint32_t sw_cam, sw_frame;

static int sw_find(uint32_t obj)
{
    int i;
    for (i = 0; i < sw_n; i++)
        if (sw_obj[i] == obj)
            return i;
    return -1;
}

static void sw_add(uint32_t obj)
{
    int k;
    if (sw_n >= SW_MAX || obj < 0x10000u || obj > 0xFC000000u || sw_find(obj) >= 0)
        return;
    sw_obj[sw_n] = obj;
    sw_flag[sw_n] = GUEST32(obj + 0x6C) & 0xFFFFu;
    for (k = 0; k < 19; k++)
        sw_snap[sw_n][k] = GUEST32(obj + 0x5C + 4u * (uint32_t)k);
    sw_n++;
}

static void sw_poll(void)
{
    int i, k;
    float cx = 0, cy = 0, cz = 0;
    if (sw_cam > 0x10000u && sw_cam < 0xFD000000u) {
        cx = guest_f(sw_cam + 0x60);
        cy = guest_f(sw_cam + 0x64);
        cz = guest_f(sw_cam + 0x68);
    }
    {
        /* the object list the draw loop (sub_00130FA0) walks: array at [0x3E8B60+0x18], stride [0x3E8B60+0x14]+0x10,
         * count [0x3E8B60+8]; an entry whose second word is 0 is skipped. Log changes of an entry's two words. */
        static uint32_t e_w0[4096], e_w1[4096];
        static unsigned char e_cnt[4096];
        static int hdr, primed;
        uint32_t base = GUEST32(0x3E8B60u + 0x18), stride = GUEST32(0x3E8B60u + 0x14) + 0x10u, cnt = GUEST32(0x3E8B60u + 8);
        if (!hdr) {
            hdr = 1;
            fprintf(stderr, "[SWAP] list base %08X stride %u count %u\n", (unsigned)base, (unsigned)stride, (unsigned)cnt);
        }
        if (base > 0x10000u && base < 0xFC000000u && stride >= 8 && stride <= 2048 && cnt > 0 && cnt <= 4096) {
            for (i = 0; i < (int)cnt; i++) {
                uint32_t e = base + (uint32_t)i * stride, w0 = GUEST32(e), w1 = GUEST32(e + 4);
                if (primed && (w0 != e_w0[i] || w1 != e_w1[i]) && e_cnt[i] < 8 && sw_lines < 6000) {
                    uint32_t ob = w0 ? w0 - 0x70u : 0;
                    float dx = guest_f(ob + 0x50) - cx, dy = guest_f(ob + 0x54) - cy, dz = guest_f(ob + 0x58) - cz;
                    sw_lines++;
                    e_cnt[i]++;
                    fprintf(stderr, "[SWAP] LIST frame %u entry %d obj %08X w0 %08X>%08X w1 %08X>%08X maxdist %.0f dist %.1f\n",
                            (unsigned)g_game_frames, i, (unsigned)ob, (unsigned)e_w0[i], (unsigned)w0, (unsigned)e_w1[i],
                            (unsigned)w1, (double)guest_f(ob + 0xA0), (double)sqrtf(dx * dx + dy * dy + dz * dz));
                }
                e_w0[i] = w0;
                e_w1[i] = w1;
            }
            primed = 1;
        }
    }
    for (i = 0; i < sw_n; i++) {
        uint32_t o = sw_obj[i];
        char b[400];
        int len = 0;
        for (k = 0; k < 19; k++) {
            uint32_t v = GUEST32(o + 0x5C + 4u * (uint32_t)k);
            if (v != sw_snap[i][k]) {
                if (len < 340)
                    len += snprintf(b + len, sizeof b - (size_t)len, " +%X:%08X>%08X", (unsigned)(0x5C + 4 * k),
                                    (unsigned)sw_snap[i][k], (unsigned)v);
                sw_snap[i][k] = v;
            }
        }
        if (len && sw_cnt[i] < 24 && sw_lines < 6000) {
            float dx = guest_f(o + 0x50) - cx, dy = guest_f(o + 0x54) - cy, dz = guest_f(o + 0x58) - cz;
            sw_lines++;
            sw_cnt[i]++;
            fprintf(stderr, "[SWAP] frame %u obj %08X maxdist %.0f dist %.1f pos %.1f %.1f %.1f cam %.1f %.1f %.1f:%s\n",
                    (unsigned)g_game_frames, (unsigned)o, (double)guest_f(o + 0xA0), (double)sqrtf(dx * dx + dy * dy + dz * dz),
                    (double)guest_f(o + 0x50), (double)guest_f(o + 0x54), (double)guest_f(o + 0x58), (double)cx, (double)cy,
                    (double)cz, b);
        }
    }
}

/* MARK (F1 row "Object probe", Right): names the thing the player is looking at. Every draw object (any class) the
 * distance test has seen within 8 m of the camera, and every level piece queued within 8 m, is marked. From then on
 * each frame the marked object's stages are compared with the last frame and a [MARK] line is written when one flips:
 *   tested  = the distance test was reached (the object is on in sub_00130FA0's walk),
 *   pass    = it passed the distance test, st2 = the model check after it (sub_0014DF30) said yes,
 *   flags   = the enable bytes +0x6C/+0x6D;
 * a piece flips when it stops being queued by sub_00135530. Walking away until it vanishes shows the first stage that
 * flips and the distance. */
#define MK_OBJ 96
#define MK_PC 64
static uint32_t mk_obj[MK_OBJ], mk_seen[MK_OBJ];
static unsigned char mk_pass[MK_OBJ], mk_st2[MK_OBJ], mk_cnt[MK_OBJ];
static int mk_state[MK_OBJ];
static int mk_n, mk_pending, mk_pc_pending;
static uint32_t mk_pc[MK_PC], mk_pc_comp[MK_PC], mk_pc_seen[MK_PC], mk_pc_frame;
static unsigned char mk_pc_cnt[MK_PC];
static int mk_pc_state[MK_PC], mk_pc_n;

void game_probe_arm(void)
{
    extern void recomp_osd_show(const char *msg);
    DWORD now = GetTickCount();
    mk_pending = 1;
    mk_pc_pending = 1;
    /* each press also logs one frame (objects, pieces, the executor's draw list) 0.4 s later */
    s_probe_t[0] = now + 400;
    s_probe_ti = 0;
    s_probe_nt = 1;
    recomp_osd_show("Probe: press 1 = pole visible, walk back, press 2 = pole gone");
    fprintf(stderr, "[MARK] armed\n");
}

static int mk_find(uint32_t obj)
{
    int i;
    for (i = 0; i < mk_n; i++)
        if (mk_obj[i] == obj)
            return i;
    return -1;
}

static float mk_dist(uint32_t o, int piece)
{
    float cx = guest_f(sw_cam + 0x60), cy = guest_f(sw_cam + 0x64), cz = guest_f(sw_cam + 0x68);
    float dx = guest_f(o + (piece ? 0x8C : 0x50)) - cx, dy = guest_f(o + (piece ? 0x90 : 0x54)) - cy,
          dz = guest_f(o + (piece ? 0x94 : 0x58)) - cz;
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

extern volatile int g_gpu_rtest;
int game_rtest_get(void)
{
    return g_gpu_rtest;
}

/* GONE DETECTOR (no keys): everything that was drawn steadily (20+ frames) and then stops being drawn while the camera is
 * still near it is logged once, with the distance it was last drawn at and the stage that dropped it. Objects: tested every
 * frame by sub_00130010 (pass = draw distance test, model_ok = model / view check). Pieces: queued by sub_00135530 while
 * their compartment is visible. A piece that stops being queued while still near = the compartment test or the walker; an
 * object tested but not model_ok = the model / view check. Nothing logged for a thing that was still drawn means the
 * game submits it and the loss is later (renderer). */
#define GV_N 8192
static struct { uint32_t k, a, tested, drawn, first, comp; float d; unsigned char pass, mok, rep, kind; } gv[GV_N];
static int gv_lines;

static int gv_slot(uint32_t key, int kind)
{
    unsigned h = (unsigned)((key >> 4) * 2654435761u) & (GV_N - 1), n;
    for (n = 0; n < 64; n++, h = (h + 1) & (GV_N - 1)) {
        if (gv[h].k == key && gv[h].kind == kind)
            return (int)h;
        if (!gv[h].k) {
            gv[h].k = key;
            gv[h].kind = (unsigned char)kind;
            return (int)h;
        }
    }
    return -1;
}

static void gv_note_obj(uint32_t obj, int pass)
{
    int i;
    if (sw_cam < 0x10000u || sw_cam > 0xFC000000u || gv_lines >= 260)
        return;
    i = gv_slot(obj, 1);
    if (i >= 0) {
        gv[i].tested = g_game_frames;
        gv[i].pass = (unsigned char)pass;
    }
}

static void gv_note_piece(uint32_t comp, uint32_t piece, float dist2)
{
    int i;
    if (gv_lines >= 260)
        return;
    i = gv_slot(piece, 2);
    if (i >= 0) {
        if (gv[i].drawn + 1 < g_game_frames)
            gv[i].first = g_game_frames;
        gv[i].drawn = g_game_frames;
        gv[i].tested = g_game_frames;
        gv[i].comp = comp;
        gv[i].d = sqrtf(dist2 > 0.0f ? dist2 : 0.0f);
        gv[i].rep = 0;
    }
}

static void gv_scan(void)
{
    uint32_t f = g_game_frames;
    int i;
    if (gv_lines >= 260 || sw_cam < 0x10000u || sw_cam > 0xFC000000u)
        return;
    for (i = 0; i < GV_N; i++) {
        float nd;
        if (!gv[i].k || gv[i].rep || gv[i].drawn + 2 >= f || gv[i].drawn < gv[i].first + 20u)
            continue;
        if (gv[i].d < 25.0f || gv[i].d > 140.0f)
            continue;
        if (gv[i].kind == 1 && gv[i].tested + 1 < f)
            continue;                          /* an object that is not even tested any more: not interesting */
        nd = mk_dist(gv[i].k, gv[i].kind == 2);
        if (nd > 170.0f)
            continue;
        gv[i].rep = 1;
        gv_lines++;
        if (gv[i].kind == 1)
            fprintf(stderr, "[GONE] frame %u OBJECT %08X maxdist %.0f lastdrawn_dist %.1f now %.1f gone_for %u frames dist_test_pass %d"
                    " model_ok %d flags %04X\n", (unsigned)f, (unsigned)gv[i].k, (double)guest_f(gv[i].k + 0xA0), (double)gv[i].d,
                    (double)nd, (unsigned)(f - gv[i].drawn), gv[i].pass, gv[i].mok, (unsigned)(GUEST32(gv[i].k + 0x6C) & 0xFFFFu));
        else
            fprintf(stderr, "[GONE] frame %u PIECE %08X comp %08X lastqueued_dist %.1f now %.1f gone_for %u frames comp_far %.1f"
                    " comp_flags %04X\n", (unsigned)f, (unsigned)gv[i].k, (unsigned)gv[i].comp, (double)gv[i].d, (double)nd,
                    (unsigned)(f - gv[i].drawn), (double)guest_f(gv[i].comp + 0x110),
                    (unsigned)(GUEST32(gv[i].comp + 0x6C) & 0xFFFFu));
    }
}

void game_cull_stage2(uint32_t obj, uint32_t ok)
{
    int i = mk_n ? mk_find(obj) : -1;
    if (i >= 0)
        mk_st2[i] = (unsigned char)(1 + (ok & 1u));
    if (sw_cam > 0x10000u && sw_cam < 0xFC000000u && gv_lines < 260) {
        int j = gv_slot(obj, 1);
        if (j >= 0) {
            gv[j].mok = (unsigned char)(ok & 1u);
            if (ok & 1u) {
                if (gv[j].drawn + 1 < g_game_frames)
                    gv[j].first = g_game_frames;
                gv[j].drawn = g_game_frames;
                gv[j].d = mk_dist(obj, 0);
                gv[j].rep = 0;
            }
        }
    }
}

static void mk_obs(uint32_t obj, int pass)
{
    int i = mk_n ? mk_find(obj) : -1;
    if (i >= 0) {
        mk_seen[i] = g_game_frames;
        mk_pass[i] = (unsigned char)(1 + pass);
        mk_st2[i] = 0;
    }
}

static void mk_poll(void)
{
    int i;
    uint32_t f = g_game_frames;
    if (sw_cam < 0x10000u || sw_cam > 0xFC000000u)
        return;
    if (mk_pending) {
        mk_pending = 0;
        mk_n = 0;
        for (i = 0; i < sw_n && mk_n < MK_OBJ; i++) {
            if (mk_dist(sw_obj[i], 0) < 8.0f) {
                uint32_t o = sw_obj[i];
                mk_obj[mk_n] = o;
                mk_seen[mk_n] = 0;
                mk_pass[mk_n] = mk_st2[mk_n] = mk_cnt[mk_n] = 0;
                mk_state[mk_n] = -1;
                fprintf(stderr, "[MARK] object %08X vt %08X maxdist %.0f dist %.1f model %08X pos %.1f %.1f %.1f flags %04X\n",
                        (unsigned)o, (unsigned)GUEST32(o), (double)guest_f(o + 0xA0), (double)mk_dist(o, 0),
                        (unsigned)GUEST32(o + 0x80), (double)guest_f(o + 0x50), (double)guest_f(o + 0x54), (double)guest_f(o + 0x58),
                        (unsigned)(GUEST32(o + 0x6C) & 0xFFFFu));
                mk_n++;
            }
        }
        fprintf(stderr, "[MARK] %d objects marked\n", mk_n);
    }
    for (i = 0; i < mk_n; i++) {
        uint32_t o = mk_obj[i];
        int st = (mk_seen[i] + 1 >= f ? 1 : 0) | (mk_pass[i] == 2 ? 2 : 0) | (mk_st2[i] == 2 ? 4 : 0) |
                 ((GUEST32(o + 0x6C) & 0x101u) == 0x101u ? 8 : 0);
        if (mk_state[i] != st && mk_cnt[i] < 30) {
            if (mk_state[i] != -1)
                mk_cnt[i]++;
            fprintf(stderr, "[MARK] frame %u obj %08X maxdist %.0f dist %.1f tested %d pass %d model_ok %d enabled %d\n",
                    (unsigned)f, (unsigned)o, (double)guest_f(o + 0xA0), (double)mk_dist(o, 0), st & 1, (st >> 1) & 1, (st >> 2) & 1,
                    (st >> 3) & 1);
        }
        mk_state[i] = st;
    }
    for (i = 0; i < mk_pc_n; i++) {
        int st = mk_pc_seen[i] + 1 >= mk_pc_frame ? 1 : 0;
        if (mk_pc_state[i] != st && mk_pc_cnt[i] < 30) {
            if (mk_pc_state[i] != -1)
                mk_pc_cnt[i]++;
            fprintf(stderr, "[MARK] frame %u piece %08X comp %08X dist %.1f queued %d comp_far %.1f\n", (unsigned)f,
                    (unsigned)mk_pc[i], (unsigned)mk_pc_comp[i], (double)mk_dist(mk_pc[i], 1), st,
                    (double)guest_f(mk_pc_comp[i] + 0x110));
        }
        mk_pc_state[i] = st;
    }
    if ((mk_n || mk_pc_n) && f % 300 == 0)
        fprintf(stderr, "[MARK] heartbeat frame %u objects %d pieces %d\n", (unsigned)f, mk_n, mk_pc_n);
    mk_pc_frame = f;
}

/* COMPARTMENT WATCH: sub_00135360 decides per frame whether a compartment object (class with the same +0x6C enable
 * byte as a prop; +0x80 = the compartment, +0xD0 = its piece list) is drawn. Reasons: 0 visible, 1 its enable byte is 0,
 * 2 no pieces, 3 the frustum test culled it. A change of reason is logged with the camera position and the compartment's
 * near / far fade, so the compartment that holds a vanished pole and the stage that drops it can be read off. The object is
 * also added to the swap watch, so a flip of its enable byte is logged with who wrote it ([ACT] / [SWAP]). */
static uint32_t cv_obj;
static uint32_t cv_seen[512];
static signed char cv_state[512];
static unsigned char cv_cnt[512];
static int cv_n;

void game_comp_enter(uint32_t obj)
{
    cv_obj = obj;
    if (obj > 0x10000u && obj < 0xFC000000u)
        sw_add(obj);
}

void game_comp_vis(int reason)
{
    int i;
    uint32_t o = cv_obj, comp;
    if (o < 0x10000u || o > 0xFC000000u)
        return;
    for (i = 0; i < cv_n; i++)
        if (cv_seen[i] == o)
            break;
    if (i == cv_n) {
        if (cv_n >= 512)
            return;
        cv_seen[cv_n] = o;
        cv_state[cv_n] = -1;
        cv_n++;
    }
    if (cv_state[i] == reason || cv_cnt[i] >= 40)
        return;
    comp = GUEST32(o + 0x80);
    if (cv_state[i] != -1)
        cv_cnt[i]++;
    cv_state[i] = (signed char)reason;
    if (sw_cam > 0x10000u && sw_cam < 0xFC000000u && comp > 0x10000u && comp < 0xFC000000u)
        fprintf(stderr, "[COMPVIS] frame %u obj %08X comp %08X reason %d cam %.1f %.1f %.1f fade %.1f/%.1f flags %04X\n",
                (unsigned)g_game_frames, (unsigned)o, (unsigned)comp, reason, (double)guest_f(sw_cam + 0x60),
                (double)guest_f(sw_cam + 0x64), (double)guest_f(sw_cam + 0x68), (double)guest_f(comp + 0x10C),
                (double)guest_f(comp + 0x110), (unsigned)(GUEST32(o + 0x6C) & 0xFFFFu));
}

static void sw_note(uint32_t obj, uint32_t cam)
{
    if (cam > 0x10000u && cam < 0xFD000000u)
        sw_cam = cam;
    if (obj > 0x10000u && obj < 0xFC000000u && sw_find(obj) < 0) {
        uint32_t vt = GUEST32(obj);
        sw_add(obj);
        if (GUEST32(obj - 0x1A0u) == vt)
            sw_add(obj - 0x1A0u);
        if (GUEST32(obj + 0x1A0u) == vt)
            sw_add(obj + 0x1A0u);
    }
    if (g_game_frames != sw_frame) {
        sw_frame = g_game_frames;
        sw_poll();
        mk_poll();
        gv_scan();
        if (g_game_frames % 300 == 0)
            fprintf(stderr, "[DIAG] frame %u watched %d swaplines %d actlines %d\n", (unsigned)g_game_frames, sw_n, sw_lines,
                    sw_actlines);
    }
}

/* Movement history of draw objects, used by game_vis_override: an object may only be held visible once it has been seen
 * still for VIS_MIN_AGE frames. Filled every frame from the draw-distance test (game_cull_probe) and on every
 * visibility call. 4-way buckets so two objects sharing a bucket do not keep resetting each other. */
#define VIS_MV_N 4096
#define VIS_MIN_AGE 45u
typedef struct { uint32_t o, first, last; float x, y, z; int mover; } VisMv;
static VisMv vis_mv[VIS_MV_N];

static VisMv *vis_track(uint32_t o)
{
    unsigned b = ((o >> 4) * 2654435761u >> 20) & (VIS_MV_N - 1u & ~3u);
    VisMv *e = 0, *oldest = &vis_mv[b];
    float px = guest_f(o + 0x50), py = guest_f(o + 0x54), pz = guest_f(o + 0x58);
    unsigned k;
    for (k = 0; k < 4; k++) {
        VisMv *c = &vis_mv[b + k];
        if (c->o == o) {
            e = c;
            break;
        }
        if (c->last < oldest->last)
            oldest = c;
    }
    if (!e) {
        e = oldest;
        e->o = o; e->first = g_game_frames; e->mover = 0;
        e->x = px; e->y = py; e->z = pz;
    } else if (fabsf(e->x - px) > 0.02f || fabsf(e->y - py) > 0.02f || fabsf(e->z - pz) > 0.02f) {
        e->mover = 1;
        e->x = px; e->y = py; e->z = pz;
    }
    e->last = g_game_frames;
    return e;
}

void game_cull_probe(uint32_t obj, uint32_t cam, float lhs, float a0sq)
{
    if (obj > 0x10000u && obj < 0xFC000000u)
        vis_track(obj);
    sw_note(obj, cam);
    mk_obs(obj, lhs < a0sq);
    gv_note_obj(obj, lhs < a0sq);
    if (!probe_now())
        return;
    s_probe_total++;
    if (s_probe_n < 700 && obj > 0x10000u && obj < 0xFD000000u && cam > 0x10000u && cam < 0xFD000000u) {
        float ox = guest_f(obj + 0x50), oy = guest_f(obj + 0x54), oz = guest_f(obj + 0x58);
        float cx = guest_f(cam + 0x60), cy = guest_f(cam + 0x64), cz = guest_f(cam + 0x68);
        float dx = ox - cx, dy = oy - cy, dz = oz - cz;
        if (s_probe_n == 0)
            fprintf(stderr, "[PROBE] camera %.1f %.1f %.1f\n", (double)cx, (double)cy, (double)cz);
        s_probe_n++;
        fprintf(stderr, "[PROBE] obj %08X vt %08X pos %.1f %.1f %.1f dist %.1f maxdist %.1f pass %d\n", (unsigned)obj,
                (unsigned)GUEST32(obj), (double)ox, (double)oy, (double)oz, (double)sqrtf(dx * dx + dy * dy + dz * dz),
                (double)sqrtf(a0sq > 0.0f ? a0sq : 0.0f), lhs < a0sq ? 1 : 0);
        {
            /* raw words 0x5C..0xB4 + the model pointer's vt, to compare near and far versions of one prop */
            char b[600];
            int o = 0;
            uint32_t k;
            for (k = 0x5C; k <= 0xB4 && o < 560; k += 4)
                o += snprintf(b + o, sizeof b - (size_t)o, " %X:%08X", (unsigned)k, (unsigned)GUEST32(obj + k));
            fprintf(stderr, "[PROBE] raw %08X%s\n", (unsigned)obj, b);
            {
                static int ns, nf;
                float md = sqrtf(a0sq > 0.0f ? a0sq : 0.0f);
                if ((md < 100.0f && ns++ < 3) || (md >= 100.0f && nf++ < 3)) {
                    uint32_t sp = g_esp, j;
                    o = 0;
                    for (j = 0; j < 96 && o < 560; j++) {
                        uint32_t v = GUEST32(sp + j * 4);
                        if (v > 0x11000u && v < 0x310000u)
                            o += snprintf(b + o, sizeof b - (size_t)o, " %X", (unsigned)v);
                    }
                    fprintf(stderr, "[PROBE] stack %08X maxd %.0f:%s\n", (unsigned)obj, (double)md, b);
                }
            }
        }
    }
}

/* Object probe, level pieces: sub_00135530 queues every piece of a visible compartment (list at compartment+0xD0).
 * Logs the compartment, the piece, its centre and its distance from the camera. */
void game_piece_probe(uint32_t comp, uint32_t piece, float dist2, uint32_t idx)
{
    static int n;
    static uint32_t last_frame, collect_frame;
    if (piece > 0x10000u && piece < 0xFD000000u)
        gv_note_piece(comp, piece, dist2);
    if (mk_pc_pending == 1) {
        mk_pc_pending = 2;
        collect_frame = g_game_frames;
        mk_pc_n = 0;
    }
    if (mk_pc_pending == 2) {
        if (g_game_frames == collect_frame) {
            if (dist2 < 64.0f && mk_pc_n < MK_PC && piece > 0x10000u && piece < 0xFD000000u) {
                mk_pc[mk_pc_n] = piece;
                mk_pc_comp[mk_pc_n] = comp;
                mk_pc_seen[mk_pc_n] = g_game_frames;
                mk_pc_cnt[mk_pc_n] = 0;
                mk_pc_state[mk_pc_n] = -1;
                mk_pc_n++;
            }
        } else {
            mk_pc_pending = 0;
        }
    }
    if (mk_pc_n) {
        int q;
        for (q = 0; q < mk_pc_n; q++)
            if (mk_pc[q] == piece)
                mk_pc_seen[q] = g_game_frames;
    }
    if (!probe_now())
        return;
    if (last_frame != s_probe_frame) {
        last_frame = s_probe_frame;
        n = 0;
    }
    if (n++ < 1500 && piece > 0x10000u && piece < 0xFD000000u)
        fprintf(stderr, "[PROBE] piece comp %08X #%u %08X pos %.1f %.1f %.1f dist %.1f far %.1f\n", (unsigned)comp, (unsigned)idx,
                (unsigned)piece, (double)guest_f(piece + 0x8C), (double)guest_f(piece + 0x90), (double)guest_f(piece + 0x94),
                (double)sqrtf(dist2 > 0.0f ? dist2 : 0.0f), (double)guest_f(comp + 0x110));
}

/* sub_000F8A90 = the entity's event handler; event 0x3C makes it tear itself down (releases its slot objects, the
 * props' render objects are deleted after that). Logs who sends 0x3C: entity, its position (+0x20 matrix row guess is
 * not trusted, so the raw words at +0x50..58 are printed too), the camera distance of the first sane triple, and the
 * caller chain. */
void game_ev3c_probe(uint32_t self, uint32_t ev, uint32_t sp)
{
    static unsigned n;
    char b[300];
    int o = 0;
    uint32_t j;
    if (ev != 0x3C || n >= 120 || self < 0x10000u || self > 0xFC000000u)
        return;
    n++;
    for (j = 0; j < 40 && o < 260; j++) {
        uint32_t v = GUEST32(sp + j * 4);
        if (v > 0x11000u && v < 0x310000u)
            o += snprintf(b + o, sizeof b - (size_t)o, " %X", (unsigned)v);
    }
    b[o] = 0;
    fprintf(stderr, "[EV3C] frame %u entity %08X vt %08X done %u pos50 %.1f %.1f %.1f cam %.1f %.1f %.1f stack:%s\n",
            (unsigned)g_game_frames, (unsigned)self, (unsigned)GUEST32(self), (unsigned)(GUEST32(self + 0x26C0) & 0xFFu),
            (double)guest_f(self + 0x50), (double)guest_f(self + 0x54), (double)guest_f(self + 0x58),
            sw_cam > 0x10000u && sw_cam < 0xFD000000u ? (double)guest_f(sw_cam + 0x60) : 0.0,
            sw_cam > 0x10000u && sw_cam < 0xFD000000u ? (double)guest_f(sw_cam + 0x64) : 0.0,
            sw_cam > 0x10000u && sw_cam < 0xFD000000u ? (double)guest_f(sw_cam + 0x68) : 0.0, b);
}

/* Object activate (sub_001317C0) / deactivate (sub_00131940) calls while the probe is armed: which code switches the
 * near and far versions of a prop on and off. Logs the object, its max distance, where the call came from. */
void game_act_probe(uint32_t obj, uint32_t ret, int on)
{
    int idx;
    if (sw_actlines >= 4000 || sw_n == 0 || obj < 0x10000u || obj > 0xFC000000u)
        return;
    idx = sw_find(obj);
    if (idx >= 0 && (GUEST32(obj + 0x6C) & 0xFFFFu) != sw_flag[idx] && sw_acnt[idx] < 24) {
        float cx = 0, cy = 0, cz = 0, dx, dy, dz;
        char b[400];
        int o = 0;
        uint32_t sp = g_esp, j;
        sw_flag[idx] = GUEST32(obj + 0x6C) & 0xFFFFu;
        sw_acnt[idx]++;
        if (sw_cam > 0x10000u && sw_cam < 0xFD000000u) {
            cx = guest_f(sw_cam + 0x60);
            cy = guest_f(sw_cam + 0x64);
            cz = guest_f(sw_cam + 0x68);
        }
        dx = guest_f(obj + 0x50) - cx;
        dy = guest_f(obj + 0x54) - cy;
        dz = guest_f(obj + 0x58) - cz;
        for (j = 0; j < 64 && o < 340; j++) {
            uint32_t v = GUEST32(sp + j * 4);
            if (v > 0x11000u && v < 0x310000u)
                o += snprintf(b + o, sizeof b - (size_t)o, " %X", (unsigned)v);
        }
        b[o] = 0;
        sw_actlines++;
        fprintf(stderr, "[ACT] %s flags %04X obj %08X ret %X maxdist %.0f dist %.1f frame %u stack:%s\n", on ? "ON " : "OFF", (unsigned)(GUEST32(obj + 0x6C) & 0xFFFFu), (unsigned)obj,
                (unsigned)ret, (double)guest_f(obj + 0xA0), (double)sqrtf(dx * dx + dy * dy + dz * dz), (unsigned)g_game_frames, b);
        {   /* the delayed command that is running now (a delete) and who scheduled it */
            extern const char *game_sched_who(char *, size_t);
            char w[420];
            game_sched_who(w, sizeof w);
            if (w[0])
                fprintf(stderr, "[ACT]   run by %s\n", w);
        }
    }
}

/* NEAR / FAR PROP SWAP. A small prop (pole, crate, fence post) is two draw objects side by side in memory: a near one
 * with the real model (own max distance 30..60 m) and a far one 0x1A0 bytes before it (max distance 10100) that shares
 * one stand-in model between all props. The entity's "set visible" (sub_000FCBB0) shows the far one and hides the near
 * one when the camera goes beyond about 60 m, whatever the draw distance is (the F1 multiplier only changes the near
 * object's own distance test, which is why props still vanished at x20). With a multiplier above 1 the swap is held
 * back until the camera passes the near object's own multiplied distance (max distance x multiplier). */
uint32_t game_vis_override(uint32_t robj, uint32_t value)
{
    float m, md, cx, cy, cz, dx, dy, dz, dist;
    uint32_t near_o;
    if (robj < 0x10000u || robj > 0xFC000000u || GUEST32(robj) != 0x31AED0u || sw_cam < 0x10000u || sw_cam > 0xFC000000u)
        return value;
    m = game_draw_eff_now();
    if (m <= 1.01f)
        return value;
    md = guest_f(robj + 0xA0);
    if (md >= 200.0f) {
        /* far object: only a stand-in while its near twin (0x1A0 after it) is still within its own distance */
        near_o = robj + 0x1A0u;
        if (GUEST32(near_o) != 0x31AED0u)
            return value;
        md = guest_f(near_o + 0xA0);
        if (md >= 200.0f || md < 5.0f)
            return value;
        if (!(value & 1u))
            return value;
    } else {
        near_o = robj;
        if (md < 5.0f || (value & 1u))
            return value;
    }
    {   /* weapons, grenades and other things carried by a soldier are the same kind of pair but MOVE: forcing them
         * visible left a grenade floating in the air and the player's own gun under the camera. Only objects that
         * have never moved (poles, crates, fences) are held. */
        VisMv *e = vis_track(near_o);
        /* A weapon added to the inventory (a pickup) is a NEW object that starts hidden; its first calls look like a
         * still prop, and holding it visible left the picked-up gun drawn under the player until a restart. Only an
         * object seen still for VIS_MIN_AGE frames, not sitting at the unset origin, is held. */
        if (e->mover || g_game_frames - e->first < VIS_MIN_AGE ||
            (fabsf(e->x) < 0.001f && fabsf(e->y) < 0.001f && fabsf(e->z) < 0.001f))
            return value;
    }
    cx = guest_f(sw_cam + 0x60);
    cy = guest_f(sw_cam + 0x64);
    cz = guest_f(sw_cam + 0x68);
    dx = guest_f(near_o + 0x50) - cx;
    dy = guest_f(near_o + 0x54) - cy;
    dz = guest_f(near_o + 0x58) - cz;
    dist = sqrtf(dx * dx + dy * dy + dz * dz);
    {   /* CO-OP: sw_cam is the last drawn view's camera (player 2's); a prop counts as near when EITHER player is near it */
        float game_coop_min_dist(float px, float py, float pz, float d);
        dist = game_coop_min_dist(guest_f(near_o + 0x50), guest_f(near_o + 0x54), guest_f(near_o + 0x58), dist);
    }
    if (dist < 20.0f) {
        /* The game's own near/far swap only happens beyond ~60 m. A hide or show this close is deliberate (a weapon
         * picked up from the floor, a carried item, a deleted prop); holding it visible left the picked-up Kar drawn
         * on the player forever, even after a restart. Leave it to the game. */
        static int nskip;
        if (nskip < 12) {
            nskip++;
            fprintf(stderr, "[VISOVR] near-camera override skipped obj %08X value %u dist %.1f\n", (unsigned)robj, (unsigned)value,
                    (double)dist);
        }
        return value;
    }
    if (dist < md * m * 0.97f) {
        uint32_t r = near_o == robj ? 1u : 0u; /* near stays shown, far stays hidden */
        static int nforce;
        if (r != (value & 1u) && nforce < 60) {
            nforce++;
            fprintf(stderr, "[VISFORCE] robj %08X near %08X value %u -> %u dist %.1f md %.0f x%.1f pos %.1f %.1f %.1f frame %u\n",
                    (unsigned)robj, (unsigned)near_o, (unsigned)value, (unsigned)r, (double)dist, (double)md, (double)m,
                    (double)guest_f(near_o + 0x50), (double)guest_f(near_o + 0x54), (double)guest_f(near_o + 0x58),
                    (unsigned)g_game_frames);
        }
        return r;
    }
    return value;
}

/* The level geometry's view volume (sub_00071100, before a compartment is drawn): the camera's frustum planes with a FAR
 * PLANE at the compartment's fade far distance + zoom bias (30 / 40 m for the pieces in the yard). A far plane stands
 * square to the view, so a piece at 45 m is cut when it is straight ahead (45 m deep) and kept near the screen's
 * edge (less deep): level pieces such as poles and beams vanished when centred. Scaled by the draw distance
 * multiplier like the fade; Culling test 4+ pushes it out to x1000. */
float game_compfar_scale(float far_dist)
{
    float m = game_draw_eff_now();
    if (s_draw_inv < 0.0f)
        draw_poll();
    if (s_culldbg >= 4)
        m = 1000.0f;
    return m > 1.0f && far_dist > 0.0f ? far_dist * m : far_dist;
}

void game_compfade_hook(uint32_t self)
{
    if (probe_now()) {
        s_probe_comp++;
        if (s_probe_comp <= 200)
            fprintf(stderr, "[PROBE] compartment %08X vt %08X fade near %.1f far %.1f\n", (unsigned)self,
                    (unsigned)GUEST32(self), (double)guest_f(self + 0x10C), (double)guest_f(self + 0x110));
    }
    static float seen_n[16], seen_f[16];
    static int nseen;
    float n = guest_f(self + 0x10C), f = guest_f(self + 0x110), b = guest_f(self + 0x114);
    float m = game_draw_eff_now(), a, c;
    int i;
    for (i = 0; i < nseen && !(seen_n[i] == n && seen_f[i] == f); i++) ;
    if (i == nseen && nseen < 16) {
        seen_n[nseen] = n;
        seen_f[nseen++] = f;
        fprintf(stderr, "[COMPFADE] compartment %08X fade near %.1f far %.1f bias %.2f (draw multiplier x%.1f)\n",
                (unsigned)self, (double)n, (double)f, (double)b, (double)m);
    }
    if (s_draw_inv < 0.0f)
        draw_poll();
    if (m <= 1.0f && s_culldbg < 4)
        return;
    if (s_culldbg >= 4)
        m = 1000.0f;
    a = (f + b) * m;
    c = (n + b) * m;
    a *= a;
    c *= c;
    if (a - c > 0.0f) {
        guest_set_f(0x3BCA50, a);
        guest_set_f(0x3BCA54, c);
        guest_set_f(0x3BCA58, 1.0f / (a - c));
    }
}

/* RECOMP_CULL_STATS=1: every ~5 s, how many objects passed the draw distance test, how many of those only
 * because of the multiplier (visible at x m but not at x1), by the object's own max distance (obj+0xA0). The
 * arguments are the values the game compares: dist^2 * scale (scale already divided by m^2) and maxdist^2. */
void game_cull_note(float lhs, float a0sq)
{
    static int on = -1;
    static uint32_t total, vis_m, vis_1, last_frame, ext[8], extall[8];
    static const float edge[7] = { 10, 25, 50, 100, 200, 500, 1000 };
    int k;
    if (on < 0) {
        const char *e = getenv("RECOMP_CULL_STATS");
        on = e && *e == '1';
    }
    if (!on)
        return;
    total++;
    if (lhs < a0sq) {
        float a0 = sqrtf(a0sq > 0.0f ? a0sq : 0.0f);
        vis_m++;
        for (k = 0; k < 7 && a0 >= edge[k]; k++) ;
        extall[k]++;
        if (lhs * s_draw_mult * s_draw_mult >= a0sq)   /* hidden at x1 */
            ext[k]++;
        else
            vis_1++;
    }
    if (g_game_frames - last_frame >= 600) {
        fprintf(stderr, "[CULL] x%.1f frames %u: tests %u visible %u (only because of the multiplier %u);"
                " extra by object max distance <10:%u <25:%u <50:%u <100:%u <200:%u <500:%u <1000:%u >=1000:%u"
                " | all visible by max distance: %u %u %u %u %u %u %u %u\n",
                s_draw_mult, g_game_frames - last_frame, total, vis_m, vis_m - vis_1,
                ext[0], ext[1], ext[2], ext[3], ext[4], ext[5], ext[6], ext[7],
                extall[0], extall[1], extall[2], extall[3], extall[4], extall[5], extall[6], extall[7]);
        total = vis_m = vis_1 = 0;
        memset(ext, 0, sizeof ext);
        memset(extall, 0, sizeof extall);
        last_frame = g_game_frames;
    }
}

/* The draw-distance test's right-hand side (the object's max distance squared). RECOMP_SMALL_CAP=<x>: objects
 * whose own max distance is under RECOMP_SMALL_MAXDIST (default 100: the tiny props that make up nearly all of
 * the extra draws at high multipliers) are extended at most x times, however high the multiplier is; bigger
 * objects keep the full multiplier. Off (0) by default. */
static int s_culldbg;                           /* "Culling test" diagnostic level, see game_culldbg_set */
static float s_cap = -1.0f, s_cap_maxd2 = 10000.0f;
static int s_cap_on;

static void cap_init(void)
{
    const char *e = getenv("RECOMP_SMALL_CAP"), *m = getenv("RECOMP_SMALL_MAXDIST");
    s_cap = e ? (float)atof(e) : 0.0f;
    if (m && atof(m) > 0.0)
        s_cap_maxd2 = (float)(atof(m) * atof(m));
    s_cap_on = s_cap >= 1.0f;
    if (s_cap < 1.0f)
        s_cap = 2.5f;                       /* what F12 switches on without a launcher value */
    if (s_cap_on)
        fprintf(stderr, "[DRAW] objects with max distance under %.0f are extended at most x%.1f"
                " (F12 switches it)\n", sqrtf(s_cap_maxd2), s_cap);
}

/* F12 (toggle != 0) flips the cap; returns whether it is on. */
int game_cap_state(int toggle)
{
    if (s_cap < 0.0f)
        cap_init();
    if (toggle)
        s_cap_on = !s_cap_on;
    return s_cap_on;
}

/* The "Small objects" row (F1 / launcher): 0 = they follow the Draw distance row like everything else, 1 = they
 * stop at x2.5 (the old default: it saved frames, but it also hid every small prop past 2.5 times the game's
 * distance, whatever the Draw distance said). */
void game_cap_set(int on)
{
    if (s_cap < 0.0f)
        cap_init();
    s_cap_on = on ? 1 : 0;
    fprintf(stderr, "[DRAW] small objects now %s\n", s_cap_on ? "limited to x2.5" : "follow the draw distance");
}

float game_cull_adjust(float lhs, float a0sq)
{
    const float cap = s_cap, maxd2 = s_cap_maxd2;
    game_cull_note(lhs, a0sq);
    if (s_culldbg >= 2)
        return 3.0e38f;
    if (s_cap < 0.0f) {
        cap_init();
        return a0sq;
    }
    if (s_cap_on && game_draw_eff_now() > cap && a0sq < maxd2) {
        float r = cap / game_draw_eff_now();
        return a0sq * r * r;
    }
    return a0sq;
}

float game_cull_scale(float s)
{
    if (s_draw_inv < 0.0f)
        draw_poll();
    if (!(s < 1.0f))                              /* also catches NaN */
        s = 1.0f;
    return s * s_draw_inv;
}

/* ===== LOST DETECTOR v2 (no keys, whole session) =====================================================================
 * Layer 1, the render queue: every item any system queues for drawing (sub_0018D620) is noted under (owner +0x48, callback
 * +0x58, sub +0x50, model +0x4C). A thing seen 30+ frames that is then gone 10+ frames, last seen 30..150 m away, with its
 * distance having risen 5+ m over the last ~2 s (he walks away) and the camera not turned (every axis within 5 degrees of
 * the last-seen frame) is logged once as [LOST]; it is logged as [BACK] when it returns. The callback names the system.
 * Layer 2, the prop lists: both lists sub_00130FA0 walks are scanned every frame whatever the object's flags; a still prop
 * (it did not move) at 30..150 m whose +0x6C / +0x6D goes 1 -> 0 or whose fade +0x98 drops below 0.05 is logged [LOSTP].
 * Layer 3 is in the renderer (nv2a_gpu.c, nv2a_gpu_census_*): the same loss rule on the GPU draws.
 * Every 10 s a [HB] line gives the callback counts, the GPU draws, the camera and the settings, so a dead hook shows as 0. */
extern void nv2a_gpu_census_cam(const float *col9, const float *pos3, const char *cfg);
extern void nv2a_gpu_census_stats(uint32_t *keys, uint32_t *lost, uint32_t *draws_tot);
extern int game_lod_idx_now(void);
int game_culldbg_get(void);
int game_cap_state(int toggle);

#define QL_N 32768
typedef struct {
    uint32_t owner, cb, sub, model, first, last, seen, win;
    float d, d_a, d_b;
    float col[9];
    unsigned char rep, hasb, dsrc, used;
} QLEnt;
static QLEnt ql[QL_N];
static int ql_lines, ql_cnt;
static uint32_t ql_frame, ql_total;
static struct { uint32_t cb, n; } ql_cb[48];
static int ql_ncb;

static int ql_cam(float *col)
{
    int r, c;
    if (sw_cam < 0x10000u || sw_cam > 0xFC000000u)
        return 0;
    for (c = 0; c < 3; c++)
        for (r = 0; r < 3; r++)
            col[c * 3 + r] = guest_f(sw_cam + 0xD0u + 16u * (uint32_t)r + 4u * (uint32_t)c);
    return 1;
}

static float ql_min_dot(const float *a, const float *b)
{
    float m = 1.0f;
    int c;
    for (c = 0; c < 3; c++) {
        float d = a[c * 3] * b[c * 3] + a[c * 3 + 1] * b[c * 3 + 1] + a[c * 3 + 2] * b[c * 3 + 2];
        if (d < m)
            m = d;
    }
    return m;
}

static void ql_cfg(char *out, size_t cap)
{
    snprintf(out, cap, "mult %.1f culldbg %d rtest %d lod %d smallcap %d", (double)game_draw_eff_now(), game_culldbg_get(),
             g_gpu_rtest, game_lod_idx_now(), game_cap_state(0));
}

static float ql_dist(uint32_t cb, uint32_t item, uint32_t owner, int *src)
{
    float q;
    if (cb == 0x12FD90u && owner > 0x10000u && owner < 0xFC000000u && sw_cam > 0x10000u && sw_cam < 0xFC000000u) {
        *src = 1;
        return mk_dist(owner, 0);
    }
    q = guest_f(item + 0x44);
    if (cb == 0x135460u && q >= 0.0f && q < 1.0e8f) {
        *src = 2;
        return sqrtf(q);
    }
    *src = 0;
    return -1.0f;
}

/* the prop lists: both are walked by sub_00130FA0; entry = {node (object + 0x70), flag}, array [list+0x18], stride [list+0x14]+0x10 */
#define PL_N 8192
static struct { uint32_t obj; unsigned char f6c, f6d, logs, init; float fade, x, y, z; } pl[PL_N];
static int pl_lines;

static void pl_scan_list(uint32_t list, const float *cp)
{
    uint32_t base = GUEST32(list + 0x18), stride = GUEST32(list + 0x14) + 0x10u, cnt = GUEST32(list + 8);
    uint32_t i;
    if (base < 0x10000u || base > 0xFC000000u || stride < 8 || stride > 2048 || cnt == 0 || cnt > 4096)
        return;
    for (i = 0; i < cnt; i++) {
        uint32_t e = base + i * stride, w0 = GUEST32(e), obj, h, n;
        float x, y, z, fade, dx, dy, dz, dist;
        unsigned f6c, f6d;
        if (!w0 || !GUEST32(e + 4))
            continue;
        obj = w0 - 0x70u;
        if (obj < 0x10000u || obj > 0xFC000000u || GUEST32(obj) != 0x31AED0u)
            continue;
        x = guest_f(obj + 0x50);
        y = guest_f(obj + 0x54);
        z = guest_f(obj + 0x58);
        fade = guest_f(obj + 0x98);
        f6c = GUEST32(obj + 0x6C) & 0xFFu;
        f6d = (GUEST32(obj + 0x6C) >> 8) & 0xFFu;
        h = (obj >> 4) * 2654435761u & (PL_N - 1u);
        for (n = 0; n < 64 && pl[h].obj && pl[h].obj != obj; n++)
            h = (h + 1u) & (PL_N - 1u);
        if (pl[h].obj != obj) {
            if (pl[h].obj)
                continue;
            pl[h].obj = obj;
            pl[h].init = 0;
        }
        dx = x - cp[0];
        dy = y - cp[1];
        dz = z - cp[2];
        dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (pl[h].init && fabsf(pl[h].x - x) + fabsf(pl[h].y - y) + fabsf(pl[h].z - z) < 0.5f && dist > 30.0f && dist < 150.0f &&
            pl[h].logs < 3 && pl_lines < 4000) {
            int off6c = pl[h].f6c && !f6c, off6d = pl[h].f6d && !f6d, fadeout = pl[h].fade > 0.5f && fade < 0.05f;
            if (off6c || off6d || fadeout) {
                pl[h].logs++;
                pl_lines++;
                fprintf(stderr, "[LOSTP] frame %u prop %08X list %05X dist %.1f maxdist %.0f +6C %u>%u +6D %u>%u fade %.2f>%.2f model %08X%s%s%s\n",
                        (unsigned)g_game_frames, (unsigned)obj, (unsigned)list, (double)dist, (double)guest_f(obj + 0xA0), pl[h].f6c,
                        f6c, pl[h].f6d, f6d, (double)pl[h].fade, (double)fade, (unsigned)GUEST32(obj + 0x80), off6c ? " [6C OFF]" : "",
                        off6d ? " [6D OFF]" : "", fadeout ? " [FADE OUT]" : "");
            }
        }
        pl[h].f6c = (unsigned char)f6c;
        pl[h].f6d = (unsigned char)f6d;
        pl[h].fade = fade;
        pl[h].x = x;
        pl[h].y = y;
        pl[h].z = z;
        pl[h].init = 1;
    }
}

static void ql_scan(uint32_t f, const float *col)
{
    int i;
    for (i = 0; i < QL_N; i++) {
        QLEnt *e = &ql[i];
        float dot, rose;
        if (!e->used || e->rep != 0 || e->last + 10u > f)
            continue;
        if (e->last + 300u < f) {
            e->rep = 3;                       /* too old to judge any more */
            continue;
        }
        if (e->seen < 30 || e->dsrc == 0 || e->d < 30.0f || e->d > 150.0f || !e->hasb)
            continue;
        rose = e->d - e->d_b;
        if (rose < 5.0f)
            continue;
        dot = ql_min_dot(e->col, col);
        if (dot < 0.9962f)
            continue;
        e->rep = 1;
        if (ql_lines < 6000) {
            char cfg[160];
            ql_lines++;
            ql_cfg(cfg, sizeof cfg);
            fprintf(stderr, "[LOST] Q frame %u cb %06X owner %08X sub %u model %08X lastdist %.1f rose %.1f seen %u gone %u frames camdot %.4f | %s",
                    (unsigned)f, (unsigned)e->cb, (unsigned)e->owner, (unsigned)e->sub, (unsigned)e->model, (double)e->d,
                    (double)rose, (unsigned)e->seen, (unsigned)(f - e->last), (double)dot, cfg);
            if (e->cb == 0x12FD90u)
                fprintf(stderr, " | PROP maxdist %.0f +6C %04X fade98 %.2f +9C %.1f vt %08X",
                        (double)guest_f(e->owner + 0xA0), (unsigned)(GUEST32(e->owner + 0x6C) & 0xFFFFu), (double)guest_f(e->owner + 0x98),
                        (double)guest_f(e->owner + 0x9C), (unsigned)GUEST32(e->owner));
            else
                fprintf(stderr, " | raw owner words %08X %08X %08X %08X", (unsigned)GUEST32(e->owner), (unsigned)GUEST32(e->owner + 4),
                        (unsigned)GUEST32(e->owner + 8), (unsigned)GUEST32(e->owner + 0xC));
            fprintf(stderr, "\n");
        }
    }
}

static void ql_heartbeat(uint32_t f, const float *cp)
{
    static unsigned long long next;
    unsigned long long now = GetTickCount64();
    char cfg[160], b[900];
    uint32_t gk = 0, gl = 0, gd = 0;
    int i, o = 0;
    if (now < next)
        return;
    next = now + 10000ull;
    nv2a_gpu_census_stats(&gk, &gl, &gd);
    for (i = 0; i < ql_ncb && o < 860; i++)
        o += snprintf(b + o, sizeof b - (size_t)o, " %06X:%u", (unsigned)ql_cb[i].cb, (unsigned)ql_cb[i].n);
    b[o < (int)sizeof b ? o : (int)sizeof b - 1] = 0;
    ql_cfg(cfg, sizeof cfg);
    fprintf(stderr, "[HB] frame %u cam %.1f %.1f %.1f | queue items(10s) %u by callback:%s | tracked %d lost %d lostp %d | gpu keys %u lost %u draws_total %u | %s\n",
            (unsigned)f, (double)cp[0], (double)cp[1], (double)cp[2], (unsigned)ql_total, b, ql_cnt, ql_lines, pl_lines, (unsigned)gk,
            (unsigned)gl, (unsigned)gd, cfg);
    ql_total = 0;
    ql_ncb = 0;
}

static void ql_tick(void)
{
    uint32_t f = g_game_frames;
    float col[9], cp[3];
    if (f == ql_frame)
        return;
    ql_frame = f;
    if (!ql_cam(col))
        return;
    cp[0] = guest_f(sw_cam + 0x60);
    cp[1] = guest_f(sw_cam + 0x64);
    cp[2] = guest_f(sw_cam + 0x68);
    {
        char cfg[160];
        ql_cfg(cfg, sizeof cfg);
        nv2a_gpu_census_cam(col, cp, cfg);
    }
    ql_scan(f, col);
    pl_scan_list(0x3E8B60u, cp);
    pl_scan_list(0x3E8B90u, cp);
    ql_heartbeat(f, cp);
}

/* hooked at the top of sub_0018D620 (recomp_0045.c): bucket = arg 0, item = arg 1 */
void game_q_insert(uint32_t bucket, uint32_t item)
{
    uint32_t cb, owner, sub, model, h, n, f = g_game_frames;
    float d;
    int src, i;
    QLEnt *e = NULL;
    (void)bucket;
    ql_tick();
    if (item < 0x10000u || item > 0xFC000000u)
        return;
    cb = GUEST32(item + 0x58);
    owner = GUEST32(item + 0x48);
    model = GUEST32(item + 0x4C);
    sub = GUEST32(item + 0x50);
    ql_total++;
    for (i = 0; i < ql_ncb; i++)
        if (ql_cb[i].cb == cb)
            break;
    if (i == ql_ncb && ql_ncb < 48) {
        ql_cb[ql_ncb].cb = cb;
        ql_cb[ql_ncb].n = 0;
        ql_ncb++;
    }
    if (i < ql_ncb)
        ql_cb[i].n++;
    d = ql_dist(cb, item, owner, &src);
    h = ((owner >> 4) * 2654435761u ^ (model >> 3) * 40503u ^ cb ^ sub * 977u) & (QL_N - 1u);
    for (n = 0; n < 64; n++, h = (h + 1u) & (QL_N - 1u)) {
        QLEnt *c = &ql[h];
        if (!c->used) {
            c->used = 1;
            c->owner = owner;
            c->cb = cb;
            c->sub = sub;
            c->model = model;
            c->first = f;
            c->seen = 0;
            c->last = 0;
            ql_cnt++;
            e = c;
            break;
        }
        if (c->owner == owner && c->cb == cb && c->sub == sub && c->model == model) {
            e = c;
            break;
        }
    }
    if (!e)
        return;
    if (e->last && f > e->last + 3u) {
        e->first = f;                         /* it was away: a new run of sightings */
        e->seen = 0;
    }
    if (e->last == f)
        return;                               /* once a frame is enough */
    if (e->rep == 1 && d >= 0.0f && ql_lines < 6000) {
        ql_lines++;
        fprintf(stderr, "[BACK] frame %u cb %06X owner %08X sub %u model %08X now at %.1f (was lost at %.1f)\n", (unsigned)f,
                (unsigned)cb, (unsigned)owner, (unsigned)sub, (unsigned)model, (double)d, (double)e->d);
        e->rep = 2;
    } else if (e->rep == 2 || e->rep == 3) {
        e->rep = 0;
    }
    e->last = f;
    e->seen++;
    e->dsrc = (unsigned char)src;
    if (d >= 0.0f) {
        e->d = d;
        if (e->win == 0) {
            e->d_a = d;
            e->win = f;
        } else if (f - e->win >= 120u) {
            e->d_b = e->d_a;
            e->hasb = 1;
            e->d_a = d;
            e->win = f;
        }
    }
    ql_cam(e->col);
}

/* COMPARTMENT STREAM WINDOW. The level geometry manager (sub_0010AAE0 ctor, class vtable 0x3185B0) loads a 5x5 window of map
 * cells (centre + ring 1 + ring 2, sub_0010B440 flags 2/4/8) around a stream point P; the 25 is also the size of its slot pool,
 * render object pool, load gate and cell vector, so those stay 25 (a pool of 64 crashed a level load). The render queue dump
 * showed the compartments 70-85 m out (poles, wires, fences) NOT queued while the far low-detail twin stayed: they are outside
 * the window. sub_0010BAA0 puts P ahead of the camera: P = camera + forward * t, t = clamp(c4*3*(1 - c0*zoom), 0, 2*c4) (c4 =
 * cell size). game_stream_t raises t above Draw distance x1.5, so the window reaches farther along the view. */
float game_stream_t(float t, float tmax, uint32_t mgr)
{
    static unsigned long long next;
    float out = t, c4 = tmax * 0.5f;
    if (game_draw_eff_now() >= 1.5f && c4 > 1.0f && c4 < 1000.0f && out < 1.5f * c4)
        out = 1.5f * c4 <= tmax ? 1.5f * c4 : tmax;
    {
        unsigned long long now = GetTickCount64();
        if (now >= next) {
            next = now + 1000ull;
            fprintf(stderr, "[STREAM] frame %u cell c4 %.1f t game %.1f used %.1f max %.1f loaded %d draw x%.1f\n", (unsigned)g_game_frames,
                    (double)c4, (double)t, (double)out, (double)tmax, (int)GUEST32(mgr + 0x12Cu), (double)game_draw_eff_now());
        }
    }
    return out;
}
static uint32_t s_comp_pool_n = 25;

uint32_t game_comp_pool_init(void)
{
    s_comp_pool_n = 25u;   /* the 5x5 stream window: 25 is the game's own size; 64 here crashed a level load (heap corruption) */
    fprintf(stderr, "[COMPPOOL] compartment slots %u (draw x%.1f)\n", (unsigned)s_comp_pool_n, (double)game_draw_eff_now());
    return s_comp_pool_n;
}

uint32_t game_comp_pool_n(void)
{
    return s_comp_pool_n;
}

/* ===== RENDER QUEUE DUMP (F12 / F2) =====
 * Hooked around the callback call in sub_0018D6B0 (recomp_0045.c). Every queue item the executor draws in the two frames after a
 * F12 press is logged with how many bytes of pushbuffer its callback wrote (device + 0 = pb_put, taken before and after the
 * call): 0 bytes = the item was queued but drew nothing. tools\xd_diff.py compares two dumps (visible / vanished). */
extern volatile LONG g_exec_dump_req;
static uint32_t xd_put0, xd_item, xd_f0, xd_n, xd_sum[48][3], xd_cbs[48];
static int xd_arm, xd_left, xd_ncb;

void game_exec_pre(uint32_t item)
{
    uint32_t f = g_game_frames, dev;
    if (g_exec_dump_req) {
        g_exec_dump_req = 0;
        xd_arm = 1;
    }
    if (xd_arm && f != xd_f0) {
        float cp[3] = { 0, 0, 0 };
        xd_arm = 0;
        xd_left = 1;
        xd_f0 = f;
        xd_n = 0;
        xd_ncb = 0;
        if (sw_cam > 0x10000u && sw_cam < 0xFC000000u) {
            cp[0] = guest_f(sw_cam + 0x60);
            cp[1] = guest_f(sw_cam + 0x64);
            cp[2] = guest_f(sw_cam + 0x68);
        }
        fprintf(stderr, "[XD] ===== dump start frame %u cam %.2f %.2f %.2f fwd %.3f %.3f %.3f =====\n", (unsigned)f, (double)cp[0], (double)cp[1],
                (double)cp[2], (double)guest_f(sw_cam + 0xD8), (double)guest_f(sw_cam + 0xE8), (double)guest_f(sw_cam + 0xF8));
    }
    xd_item = 0;
    if (!xd_left)
        return;
    if (f > xd_f0 + 1u) {
        int i;
        xd_left = 0;
        for (i = 0; i < xd_ncb; i++)
            fprintf(stderr, "[XD] cb %06X items %u zero-byte %u bytes %u\n", (unsigned)xd_cbs[i], (unsigned)xd_sum[i][0], (unsigned)xd_sum[i][1],
                    (unsigned)xd_sum[i][2]);
        fprintf(stderr, "[XD] ===== dump end frame %u items %u =====\n", (unsigned)f, (unsigned)xd_n);
        return;
    }
    dev = GUEST32(0x002E9548u);
    if (dev < 0x10000u || dev > 0xFC000000u)
        return;
    xd_item = item;
    xd_put0 = GUEST32(dev);
}

void game_exec_post(uint32_t item)
{
    uint32_t dev, put1, cb, owner, model, sub, k;
    int bytes, i;
    if (!xd_item || xd_item != item)
        return;
    xd_item = 0;
    dev = GUEST32(0x002E9548u);
    put1 = GUEST32(dev);
    bytes = put1 >= xd_put0 ? (int)(put1 - xd_put0) : -1;
    cb = GUEST32(item + 0x58);
    owner = GUEST32(item + 0x48);
    model = GUEST32(item + 0x4C);
    sub = GUEST32(item + 0x50);
    for (i = 0; i < xd_ncb && xd_cbs[i] != cb; i++)
        ;
    if (i == xd_ncb && xd_ncb < 48) {
        xd_cbs[i] = cb;
        xd_sum[i][0] = xd_sum[i][1] = xd_sum[i][2] = 0;
        xd_ncb++;
    }
    if (i < xd_ncb) {
        xd_sum[i][0]++;
        if (bytes == 0)
            xd_sum[i][1]++;
        if (bytes > 0)
            xd_sum[i][2] += (uint32_t)bytes;
    }
    k = ++xd_n;
    if (k > 6000)
        return;
    fprintf(stderr, "[XD] f %u #%u cb %06X owner %08X model %08X sub %u d40 %.1f d44 %.1f fade %.2f bytes %d", (unsigned)g_game_frames, (unsigned)k,
            (unsigned)cb, (unsigned)owner, (unsigned)model, (unsigned)sub, (double)guest_f(item + 0x40), (double)guest_f(item + 0x44),
            (double)guest_f(item + 0x54), bytes);
    if (cb == 0x12FD90u && owner > 0x10000u && owner < 0xFC000000u && sw_cam > 0x10000u && sw_cam < 0xFC000000u)
        fprintf(stderr, " pdist %.1f pos %.1f %.1f %.1f maxd %.0f 6c %04X", (double)mk_dist(owner, 0), (double)guest_f(owner + 0x50),
                (double)guest_f(owner + 0x54), (double)guest_f(owner + 0x58), (double)guest_f(owner + 0xA0), (unsigned)(GUEST32(owner + 0x6C) & 0xFFFFu));
    fprintf(stderr, "\n");
}

/* ===== end LOST DETECTOR v2 ===== */

/* COMPARTMENT KEEP-ON (draw distance fix): the game switches a level-geometry compartment's render object off (+0x6C low byte 0,
 * +0x6D 1: flags 0100) when the player is about 60-85 m from it, so its pieces stop being queued (LOST DETECTOR v2: cb 135460
 * pieces vanish ~10 frames after a [COMPVIS] reason 1 line). With the draw distance above the game's own, such a compartment
 * is treated as enabled; the mesh / frustum / fade tests after it still apply. Called from sub_00135360. */
/* Draw distance above x1.5: a compartment is not frustum-culled as a whole (LOST DETECTOR v2 showed building pieces dropped at
 * 54 m with the camera still: [COMPVIS] reason 3). Its pieces are still view-tested one by one when drawn. */
int game_comp_nofrustum(void)
{
    return game_draw_eff_now() >= 1.5f;
}

int game_comp_force(uint32_t o)
{
    static int lines;
    if (o < 0x10000u || o > 0xFC000000u || (GUEST32(o + 0x6C) & 0xFFFFu) != 0x0100u || !GUEST32(o + 0x80))
        return 0;
    if (game_draw_eff_now() < 1.5f)
        return 0;
    {   /* comp_keep.c hides a cell outside the window on purpose and keeps it loaded */
        extern int game_comp_is_kept(uint32_t);
        if (game_comp_is_kept(GUEST32(o + 0x80)))
            return 0;
    }
    if (lines < 80) {
        lines++;
        fprintf(stderr, "[COMPKEEP] frame %u compartment object %08X kept enabled (cam %.1f %.1f %.1f)\n", (unsigned)g_game_frames,
                (unsigned)o, sw_cam > 0x10000u && sw_cam < 0xFC000000u ? (double)guest_f(sw_cam + 0x60) : 0.0,
                sw_cam > 0x10000u && sw_cam < 0xFC000000u ? (double)guest_f(sw_cam + 0x64) : 0.0,
                sw_cam > 0x10000u && sw_cam < 0xFC000000u ? (double)guest_f(sw_cam + 0x68) : 0.0);
    }
    return 1;
}

/* Camera sphere-in-view test (this = camera). RECOMP_FOV_NOCULL=1 skips it (everything counts as visible);
 * RECOMP_FOV_LOG=1 counts the tests per cone fov. */
/* CULL TEST (F1 row "Culling test", a diagnostic): 0 = normal; 1 = the camera view test (sphere in view) passes every
 * object; 2 = + the draw distance test passes every object; 3 = + the object's area filter passes. When an object that
 * is missing shows up at one of these levels, that is the test that hid it. Costs frames (everything is drawn). */
int game_culldbg_get(void) { return s_culldbg; }
void game_culldbg_set(int v)
{
    s_culldbg = v < 0 ? 0 : v > 5 ? 5 : v;
    fprintf(stderr, "[CULLTEST] level %d (1 view test off, 2 + distance test off, 3 + area filter off, 4 + compartment fade off, 5 + compartment view test off)\n", s_culldbg);
}

int sub_001C66F0_hook(uint32_t cam)
{
    static int nocull = -1;
    static uint32_t last_frame;
    static float bin_fov[8];
    static int bin_n[8], nbins;
    if (nocull < 0) {
        const char *e = getenv("RECOMP_FOV_NOCULL");
        nocull = e && *e == '1';
    }
    if (s_fov_on > 0) {
        float f = guest_f(cam + 0x130);
        int k;
        for (k = 0; k < nbins && fabsf(bin_fov[k] - f) > 0.5f; k++) ;
        if (k == nbins && nbins < 8)
            bin_fov[nbins++] = f;
        if (k < 8)
            bin_n[k]++;
        if (g_game_frames - last_frame >= 120) {
            int i;
            fprintf(stderr, "[CULLTEST] frame %u:", g_game_frames);
            for (i = 0; i < nbins; i++) {
                fprintf(stderr, "  cone %.1f x%d", bin_fov[i], bin_n[i]);
                bin_n[i] = 0;
            }
            fprintf(stderr, "\n");
            last_frame = g_game_frames;
        }
    }
    return nocull || s_culldbg >= 1;
}

/* End of the projection setup (this = camera): the view cone the game culls with is in +0x160..+0x17C. */
void sub_001C68C0_leave(uint32_t cam)
{
    static int lines;
    {   /* RECOMP_FOV_CONE_MARGIN=<x>: widen the cone the game's visibility tests use (tan of each half angle * x) */
        static float margin = -1.0f;
        if (margin < 0.0f) {
            const char *e = getenv("RECOMP_FOV_CONE_MARGIN");
            margin = e ? (float)atof(e) : 1.0f;
            if (margin < 1.0f || margin > 20.0f) margin = 1.0f;
        }
        if (margin != 1.0f && s_last_ret == 0x0018E2D2u) {
            static const uint32_t offs[4] = { 0x160, 0x168, 0x170, 0x178 };
            int k;
            for (k = 0; k < 4; k++) {
                float t = guest_f(cam + offs[k]) * margin;
                guest_set_f(cam + offs[k], t);
                guest_set_f(cam + offs[k] + 4, 1.0f / sqrtf(1.0f + t * t));
            }
        }
    }
    {   /* RECOMP_FOV_RWATCH=cone: who reads the camera's view cone (+0x160..) */
        static int armed;
        const char *w = getenv("RECOMP_FOV_RWATCH");
        if (!armed && w && !strcmp(w, "cone") && s_last_ret == 0x0018E2D2u) {
            extern int xbox_WatchArmAt(uint32_t va, unsigned max_reports, int reads);
            armed = 1;
            fprintf(stderr, "[FOV] read watch on the cone %08X\n", cam + 0x168);
            xbox_WatchArmAt(cam + 0x168, 1500, 1);
        }
    }
    {   /* RECOMP_FOV_RWATCH=cam:<hex offset>: who reads that field of the camera (e.g. cam:13C = the stored far plane) */
        static int armed2;
        const char *w = getenv("RECOMP_FOV_RWATCH");
        if (!armed2 && w && !strncmp(w, "cam:", 4) && s_last_ret == 0x0018E2D2u) {
            extern int xbox_WatchArmAt(uint32_t va, unsigned max_reports, int reads);
            uint32_t off = (uint32_t)strtoul(w + 4, NULL, 16);
            armed2 = 1;
            fprintf(stderr, "[FOV] read watch on camera field %08X (cam %08X + %X)\n", cam + off, cam, off);
            xbox_WatchArmAt(cam + off, 1500, 1);
        }
    }
    if (s_fov_on > 0 && s_last_ret == 0x0018E2D2u && lines < 40) {
        fprintf(stderr, "[CONE] fov %.2f->%.2f  160: %.3f %.3f  168: %.3f %.3f  170: %.3f %.3f  178: %.3f %.3f  scale180: %.3f %.3f %.3f %.3f  130: %.3f %.3f %.3f %.3f\n",
                s_last_in, s_last_out,
                guest_f(cam + 0x160), guest_f(cam + 0x164), guest_f(cam + 0x168), guest_f(cam + 0x16C),
                guest_f(cam + 0x170), guest_f(cam + 0x174), guest_f(cam + 0x178), guest_f(cam + 0x17C),
                guest_f(cam + 0x180), guest_f(cam + 0x184), guest_f(cam + 0x188), guest_f(cam + 0x18C),
                guest_f(cam + 0x130), guest_f(cam + 0x134), guest_f(cam + 0x138), guest_f(cam + 0x13C));
        lines++;
    }
}

void sub_001C68C0_enter(void)
{
    float a1, a2, a3, a4;
    uint32_t w;
    fov_poll();
    w = GUEST32(g_esp + 4);  memcpy(&a1, &w, 4);
    w = GUEST32(g_esp + 8);  memcpy(&a2, &w, 4);
    w = GUEST32(g_esp + 12); memcpy(&a3, &w, 4);
    w = GUEST32(g_esp + 16); memcpy(&a4, &w, 4);
    s_last_ret = GUEST32(g_esp);
    s_last_in = s_last_out = a1;
    {   /* RECOMP_FOV_SCAN=1: after ~1500 projection calls, once */
        static int cnt, done;
        const char *w = getenv("RECOMP_FOV_SCAN");
        if (!done && w && *w == '1' && s_last_ret == 0x0018E2D2u && ++cnt == 1500) {
            done = 1;
            fov_scan(s_fovrole[0].to > 1.0f ? s_fovrole[0].to : a1, a2);
        }
    }
    if (s_fov_on > 0) {   /* every distinct kind of call (caller, fov, aspect, near, far), once */
        static struct { uint32_t ret; float a1, a2, a3, a4; } seen[128];
        static int nseen;
        uint32_t ret = GUEST32(g_esp);
        int k;
        for (k = 0; k < nseen; k++)
            if (seen[k].ret == ret && fabsf(seen[k].a1 - a1) < 0.01f && fabsf(seen[k].a2 - a2) < 0.001f &&
                fabsf(seen[k].a3 - a3) < 0.001f && fabsf(seen[k].a4 - a4) < 0.01f)
                break;
        if (k == nseen && nseen < 128) {
            seen[nseen].ret = ret; seen[nseen].a1 = a1; seen[nseen].a2 = a2;
            seen[nseen].a3 = a3; seen[nseen].a4 = a4;
            nseen++;
            fprintf(stderr, "[FOVCALL] ret %08X fov %.3f aspect %.4f near %.4f far %.1f\n", ret, a1, a2, a3, a4);
        }
    }
    /* the player's camera: from the view update (0x18E2D2), 4:3 or 16:9, far >= 100 */
    if (GUEST32(g_esp) == 0x0018E2D2u && a2 > 1.2f && a2 < 2.5f && a3 < 0.5f && a4 >= 100.0f &&
        a1 > 1.0f && a1 < 160.0f) {
        if (s_fov_mode == 0 && a1 < 120.0f) {
            /* old path: only the argument of this call is widened */
            a1 = fov_step(fov_next_role(), a1, fov_now_ms());
            s_last_out = a1;
            guest_set_f(g_esp + 4, a1);
        }
        if (s_far_mult != 1.0f)
            guest_set_f(g_esp + 16, a4 * s_far_mult);
    }
}

/* FlushEx(iface, rt, flags) */
void sub_002ECCBF_enter(void)
{
    uint32_t iface = GUEST32(g_esp + 4);

    if (!iface)
        return;
    /* As the thunk does: CDirectSoundStream = iface - 0x1C, its
     * CMcpxStream at +0x20. */
    s_flush_mcpx = GUEST32(iface - 0x1C + 0x20);
    s_flush_tick = GetTickCount();
    {
        static int shown;
        uint16_t st = s_flush_mcpx ? GUEST16(s_flush_mcpx + 0x12) : 0;
        if ((st & 3) == 3 && shown++ < 50)
            fprintf(stderr, "[DSOUND] FlushEx active stream 0x%08X flags %u state 0x%04X\n",
                    s_flush_mcpx, GUEST32(g_esp + 16), st);
    }
}

/* CMcpxStream::GetStatus */
void sub_002F15BD_enter(void)
{
    static int enabled = -1;
    uint32_t mcpx = g_ecx;
    uint16_t state;
    DWORD age;

    /* Opt-in (RECOMP_DS_FORCE_STOP=1): forcing the state lets the title
     * release a stream the APU still has on its voice list, and DirectSound's
     * service routine then walks freed memory. */
    if (enabled < 0) {
        const char *e = getenv("RECOMP_DS_FORCE_STOP");
        enabled = e && *e == '1';
    }
    if (!mcpx || mcpx != s_flush_mcpx)
        return;
    if (!enabled) {
        /* Diagnostic: a flushed stream still active 2 s on -- dump it once. */
        static uint32_t dumped;
        if (dumped != mcpx && GetTickCount() - s_flush_tick > 2000
                && (GUEST16(mcpx + 0x12) & 3) == 3) {
            int k;
            dumped = mcpx;
            fprintf(stderr, "[DSOUND] stream 0x%08X still active 2 s after FlushEx:", mcpx);
            for (k = 0; k < 0x90; k += 4) {
                if (!(k & 0x1F))
                    fprintf(stderr, "\n  +%02X:", k);
                fprintf(stderr, " %08X", GUEST32(mcpx + k));
            }
            fprintf(stderr, "\n");
            /* Each voice's four notifier slots (FENADDR 0x590000, base
             * offset 2, four per voice), status bytes 14/15, as the
             * contiguous window (0x8...) and as RAM hold them. */
            {
                uint16_t v[3];
                int a, n;
                v[0] = (uint16_t)GUEST32(mcpx + 0x0C);
                v[1] = (uint16_t)(GUEST32(mcpx + 0x0C) >> 16);
                v[2] = (uint16_t)GUEST32(mcpx + 0x10);
                for (a = 0; a < 3; a++) {
                    fprintf(stderr, "  voice %u notifiers win/ram:", v[a]);
                    for (n = 0; n < 4; n++) {
                        uint32_t p = 0x590000u + 16u * (2u + v[a] * 4u + (uint32_t)n);
                        fprintf(stderr, " [%d] %04X/%04X", n,
                                GUEST16(0x80000000u + p + 14), GUEST16(p + 14));
                    }
                    fprintf(stderr, "\n");
                }
            }
        }
        return;
    }
    age = GetTickCount() - s_flush_tick;
    if (age > DS_STOP_WINDOW_MS) {
        s_flush_mcpx = 0;
        return;
    }
    state = GUEST16(mcpx + 0x12);
    if ((state & 3) != 3 && (state & 0x8001) != 0x8001) {
        s_flush_mcpx = 0;                  /* stopped on its own */
        return;
    }
    if (age > DS_STOP_GRACE_MS) {
        GUEST16(mcpx + 0x12) = (uint16_t)(state & ~0x8003u);
        s_flush_mcpx = 0;
        fprintf(stderr, "[DSOUND] stream 0x%08X (state 0x%04X) stop never acknowledged "
                        "by the APU; marking it stopped\n", mcpx, state);
    }
}

/* ── AC'97 channel reset ───────────────────────────────────── */

/* sub_002F3C24 resets an AC'97 bus-master channel: it writes RR (2) to the
 * channel's control byte at 0xFEC0010B + offset, reads it back once and spins
 * while RR is set. The runtime's write trap clears RR as the write lands, but
 * only while the page is still protected; make sure it is before the write. */
void xbox_Ac97EnsureTrap(void);

void sub_002F3C24_enter(void)
{
    xbox_Ac97EnsureTrap();
}

/* ── DirectSound GetStatus poll ────────────────────────────── */

/* sub_00196467 polls IDirectSoundStream_GetStatus (this thunk) in a tight loop
 * until a flushed stream stops. The stop is DirectSound's DPC processing the
 * APU's voice-done notifications, and that DPC needs the DirectSound lock the
 * poll takes and drops millions of times a second; host critical sections are
 * not fair, so the DPC never got it and the campaign never loaded. Before the
 * lock is taken: once the same stream has been polled many times in a row,
 * give the CPU away for a millisecond. Ordinary play polls several streams in
 * turn and never builds a streak. */
void sub_002ECD1F_enter(void)
{
    static __declspec(thread) uint32_t last_iface;
    static __declspec(thread) unsigned streak;
    uint32_t iface = GUEST32(g_esp + 4);

    if (iface != last_iface) {
        last_iface = iface;
        streak = 0;
        return;
    }
    if (++streak > 64)
        Sleep(1);
}

/* ── Hand-edited functions (game_patches.c) ────────────────── */

/* Defined here so the recompiler skips the original; the body lives in
 * game_patches.c, which includes the generated headers. */
void game_patch_00196467(void);

void sub_00196467(void)
{
    game_patch_00196467();
}

/* The frame limiter, for RECOMP_FPS (game_patches.c). */
void game_patch_000137C0(void);

void sub_000137C0(void)
{
    game_patch_000137C0();
}

/* The per-frame millisecond timer, for frame times under a frame. */
void game_patch_0017B210(void);

void sub_0017B210(void)
{
    game_patch_0017B210();
}

/* The sound system's per-frame update, 60 Hz under RECOMP_FPS. */
void game_patch_001AD630(void);

void sub_001AD630(void)
{
    game_patch_001AD630();
}

/* The look update's yaw and pitch steps, with native mouse aim. */
void game_patch_001149E0(void);
void game_patch_00114B60(void);

void sub_001149E0(void)
{
    game_patch_001149E0();
}

void sub_00114B60(void)
{
    game_patch_00114B60();
}

/* The character's move update, with the sprint. */
void game_patch_0011AC60(void);

void sub_0011AC60(void)
{
    game_patch_0011AC60();
}

/* The A/B experiment's line (scratchpad abconv.py): one lifted function as
 * generated (old) against the same with its registers in locals (new),
 * calls alternating, mean cycles per call each. */
void recomp_ab_report(const char *name, uint64_t c0, uint64_t n0, uint64_t c1, uint64_t n1)
{
    double a = n0 ? (double)c0 / n0 : 0, b = n1 ? (double)c1 / n1 : 0;
    fprintf(stderr, "[AB] %s: old %.0f cycles/call (%llu), new %.0f (%llu), new/old %.3f\n",
            name, a, (unsigned long long)n0, b, (unsigned long long)n1, a ? b / a : 0.0);
}

/* RECOMP_RNG_LOG=1: which code calls the random functions while the fire trigger is held.
 * ids: 1 = CRT rand (sub_002BE66C), 2 = game int rand (sub_002404E0), 3 = game float rand
 * (sub_00240540), 4 = game rand fill (sub_00240580). Every 5 s the table is printed, best "fire only"
 * callers first, then cleared. */
extern volatile int g_pad_rt_down;

#define RNG_TAB 256
static struct { uint32_t id, k[3]; unsigned fire, idle; } s_rng[RNG_TAB];
static int s_rng_n;
static uint64_t s_rng_t0;
static int s_rng_on = -1;

void game_rng_enter(uint32_t id)
{
    uint32_t k[3] = { 0, 0, 0 }, sp, i, nk = 0;
    uint64_t now;
    int j, fire;

    if (s_rng_on < 0) {
        const char *e = getenv("RECOMP_RNG_LOG");
        s_rng_on = e && *e == '1';
    }
    if (!s_rng_on)
        return;
    sp = (uint32_t)g_esp;
    for (i = 0; i < 64 && nk < 3; i++) {
        uint32_t v = *(volatile uint32_t *)((uintptr_t)(sp + i * 4u) + g_xbox_mem_offset);
        if (v >= 0x00011000u && v < 0x002D8000u)
            k[nk++] = v;
    }
    fire = g_pad_rt_down;
    for (j = 0; j < s_rng_n; j++)
        if (s_rng[j].id == id && !memcmp(s_rng[j].k, k, sizeof k))
            break;
    if (j == s_rng_n) {
        if (s_rng_n >= RNG_TAB)
            return;
        s_rng[j].id = id;
        memcpy(s_rng[j].k, k, sizeof k);
        s_rng_n++;
    }
    if (fire)
        s_rng[j].fire++;
    else
        s_rng[j].idle++;
    now = xbox_HostNowNs();
    if (!s_rng_t0)
        s_rng_t0 = now;
    else if (now - s_rng_t0 >= 5000000000ull) {
        int a, shown = 0;
        s_rng_t0 = now;
        fprintf(stderr, "[RNG] --- 5 s window, %d callers (fire = trigger held) ---\n", s_rng_n);
        for (a = 0; a < s_rng_n && shown < 24; a++) {
            int best = -1, b;
            for (b = 0; b < s_rng_n; b++) {
                if (s_rng[b].id == 0xFFFFFFFFu)
                    continue;
                if (best < 0 || (long)s_rng[b].fire - (long)s_rng[b].idle > (long)s_rng[best].fire - (long)s_rng[best].idle)
                    best = b;
            }
            if (best < 0)
                break;
            fprintf(stderr, "[RNG] id%u %06X < %06X < %06X   fire %u  idle %u\n", s_rng[best].id,
                    s_rng[best].k[0], s_rng[best].k[1], s_rng[best].k[2], s_rng[best].fire, s_rng[best].idle);
            s_rng[best].id = 0xFFFFFFFFu;
            shown++;
        }
        s_rng_n = 0;
    }
}

/* RECOMP_WDEF_LOG=1: the weapon definition loader (sub_000F6B40: one call per data field of one weapon, this+0x20C =
 * the entries' base, this+0x214 = the entry being filled, 0x164 bytes each; the field is the third argument and its
 * name CRC32 is MEM32(MEM32(field))). The previous call's changes to the entry are printed at the next call:
 * "[WDEF] w<n> h<name crc> +<offset> = <hex> (<float>)".
 *
 * RECOMP_WDEF_KEYS=1: numpad 1..6 zero a group of the loaded weapon entries' fields live (pressed again: the
 * original values come back), to find which fields are the spread / recoil without a rebuild per guess. */
#define WD_MAX 48
#define WD_WORDS (0x164 / 4)
static struct { uint32_t va; uint32_t orig[WD_WORDS]; int have; uint32_t sig;
                uint32_t dmg_va; float dmg_orig; int dmg_have;
                char name[32]; int name_have;                      /* 0 untried, 1 tried+failed, 2 have it */
                uint32_t wmod_ballist_va; int wmod_ballist_tried;
                int mag_wr, name_wr; } s_wd[WD_MAX];                /* MAG-AT-LOAD: this load's loader wrote +0x114 / +0xE0 */
/* +0x114 is NOT in the signature: its low 16 bits are magazine size, which a live ammo test (below)
 * writes on purpose -- including it here would make wd_apply() see a "changed" entry and drop it,
 * silently breaking Super Accuracy for that weapon. */
#define WD_SIG(p) ((p)[0x0E0 / 4] ^ ((p)[0x128 / 4] * 5u) ^ ((p)[0x02C / 4] * 7u))
static int s_wd_n;
/* The next level can reuse both the definition slots and the held object address. */
static unsigned s_hud_def_epoch;
static uint64_t s_wd_last_ns;
static unsigned s_wd_mask;                      /* groups currently zeroed */
static const struct { const char *name; int n; uint32_t off[4]; } k_wd_grp[6] = {
    { "1: +134 +138", 2, { 0x134, 0x138, 0, 0 } },
    { "2: +038 +040 +044 +04C", 4, { 0x038, 0x040, 0x044, 0x04C } },
    { "3: +050 +05C", 2, { 0x050, 0x05C, 0, 0 } },
    { "4: +130", 1, { 0x130, 0, 0, 0 } },
    { "5: +13C(CameraKick) +140", 2, { 0x13C, 0x140, 0, 0 } },
    { "6: +0C8", 1, { 0x0C8, 0, 0, 0 } },
};

static const int k_wd_key[6] = { VK_INSERT, VK_DELETE, VK_HOME, VK_END, VK_PRIOR, VK_NEXT };

extern int game_recoil_get(void);               /* high_recoil.c */
static float s_wd_kick_last = 1.0f;             /* the CameraKick factor written the last time */
/* "Weapon recoil" Medium / High / Extreme also scales the game's own CameraKick (+0x13C) of every weapon, so the setting is felt on every shot
 * and not only through the port's extra climb (high_recoil.c). Super Accuracy (group 5 zeroed) wins: zero times anything is zero. */
static float wd_kick_mul(void)
{
    static const float k_mul[4] = { 1.0f, 1.25f, 1.6f, 2.2f };
    int l = game_recoil_get();
    return k_mul[l < 0 ? 0 : l > 3 ? 3 : l];
}

static void wd_apply(int force_all)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int e, g, k;
    float kmul = wd_kick_mul();
    (void)force_all;
    s_wd_kick_last = kmul;
    for (e = 0; e < s_wd_n; e++) {
        uint32_t *p;
        if (!s_wd[e].have)
            continue;
        p = (uint32_t *)(mem + s_wd[e].va);
        if (WD_SIG(p) != s_wd[e].sig) {            /* no longer the definition we captured: leave it alone */
            s_wd[e].have = 0;
            continue;
        }
        for (g = 0; g < 6; g++)
            for (k = 0; k < k_wd_grp[g].n; k++) {
                uint32_t o = k_wd_grp[g].off[k] / 4, v = (s_wd_mask >> g & 1) ? 0u : s_wd[e].orig[o];
                if (g == 4 && k == 0 && kmul != 1.0f && v) {            /* +0x13C CameraKick */
                    float f;
                    memcpy(&f, &v, 4);
                    f *= kmul;
                    memcpy(&v, &f, 4);
                }
                p[o] = v;
            }
    }
}

/* the recoil setting changed: write the definitions now */
void game_wd_refresh(void)
{
    wd_apply(1);
}

/* RECOMP_WDEF_KEYS=1, key 'O': a live test of the three fields the value table suggests are magazine
 * size (+0x114 low 16 bits), maximum carried ammo (+0x154 low 16 bits) and starting ammo (+0x01C, a
 * full word) -- see [[moh-weapon-field-map]]. Each write is masked to its own sub-word so it does not
 * disturb FireRate (+0x114 high 16), CanMelee/SoundLoop (+0x154 high 16). The definition is a shared
 * template: the effect is expected at the next reload or the next time this weapon is picked up, not
 * on the one already in the player's hands. */
static int s_wd_ammo_test;

static void wd_apply_ammo(void)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int e;
    for (e = 0; e < s_wd_n; e++) {
        uint32_t *p;
        if (!s_wd[e].have)
            continue;
        p = (uint32_t *)(mem + s_wd[e].va);
        if (s_wd_ammo_test) {
            p[0x114 / 4] = (p[0x114 / 4] & 0xFFFF0000u) | 99u;          /* magazine size -> 99 */
            p[0x154 / 4] = (p[0x154 / 4] & 0xFFFF0000u) | 999u;         /* max carried ammo -> 999 */
            p[0x01C / 4] = s_wd[e].orig[0x01C / 4] * 5u;                /* starting ammo x5 */
        } else {
            p[0x114 / 4] = (p[0x114 / 4] & 0xFFFF0000u) | (s_wd[e].orig[0x114 / 4] & 0xFFFFu);
            p[0x154 / 4] = (p[0x154 / 4] & 0xFFFF0000u) | (s_wd[e].orig[0x154 / 4] & 0xFFFFu);
            p[0x01C / 4] = s_wd[e].orig[0x01C / 4];
        }
    }
}

/* RECOMP_WDEF_KEYS=1, key 'P': a live test of the candidate Damage field found 2026-10-31 night in the
 * separate ~28-byte ballistics-table slot that +0x124 keys into (see [[moh-weapon-field-map]], the
 * [WDEF-SCAN]/[WDEF-DUMP] lines) -- NOT inside the weapon entry itself, so it needs its own address
 * (s_wd[e].dmg_va, set the first time wd_scan_for_value sees a real lead for that weapon). Sets it to
 * 500.0 (huge, so any effect is obvious) or restores the captured original. */
static int s_wd_dmg_test;
static int wd_guest_readable(uint32_t va, uint32_t n);        /* defined below, needed here first */

static void wd_apply_damage(void)
{
    uint8_t *mem = (uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int e;
    for (e = 0; e < s_wd_n; e++) {
        float v;
        if (!s_wd[e].dmg_have || !wd_guest_readable(s_wd[e].dmg_va, 4))
            continue;
        v = s_wd_dmg_test ? 500.0f : s_wd[e].dmg_orig;
        memcpy(mem + s_wd[e].dmg_va, &v, 4);
    }
}

/* RECOMP_WDEF_LOG=1 (same env var as above): once the weapon entries settle, follow two fields that
 * look like pointers/references rather than plain numbers, not to change them, only to read them:
 * +0E0 (a candidate weapon NAME string -- a future mods\weapons\<name>.txt needs a real, stable key,
 * not the unstable w<n> load order) and +124 (what the "ProjectileBullet" field points to or hashes;
 * looking for a separate projectile/bullet definition, which is the likely home of Damage and Range --
 * neither is a plain number anywhere in this 0x164-byte entry). Every read is checked with VirtualQuery
 * first (committed, readable, not a guard page); a wrong guess here must never crash the game. */
/* The two guest regions that hold real game data (same ranges fov_scan uses): low memory and the main
 * heap. A host VirtualQuery alone is not enough -- some "hash" values happen to also be a committed
 * HOST address by pure coincidence, which is not evidence of a guest pointer (it produced two false
 * "valid pointer, all zero" hits the first time this ran). Restricting to these ranges first removes
 * that false-positive class entirely. */
static int wd_guest_readable(uint32_t va, uint32_t n)
{
    static const uint32_t regions[][2] = { {0x00000000u, 0x00800000u}, {0x80000000u, 0x84000000u} };
    /* The answer is remembered per region: Windows walks every page up to the end of the region for one VirtualQuery (measured
     * 0.4 ms on the 64 MB heap), and the "what is he holding" helpers below ask dozens of times a frame -- it was half of the
     * game thread's time in a slow frame (2026-12-22). Guest RAM is one fixed view that is never unmapped or decommitted, so a
     * range found readable stays so; it is asked again after every level load anyway. One cache per thread. */
    static __declspec(thread) struct { uint32_t lo, hi; unsigned epoch; } known[2];
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t host;
    int r, in_region = 0;
    if (va < 0x10000)                        /* small numbers are never real pointers here; skip the query */
        return 0;
    for (r = 0; r < 2; r++)
        if (va >= regions[r][0] && va < regions[r][1] && n <= regions[r][1] - va) {   /* va < end first: the subtraction is unsigned */
            in_region = 1;
            break;
        }
    if (!in_region)
        return 0;
    if (known[r].hi && known[r].epoch == s_hud_def_epoch && va >= known[r].lo && va + n <= known[r].hi)
        return 1;
    host = (uintptr_t)va + g_xbox_mem_offset;
    if (!VirtualQuery((void *)host, &mbi, sizeof mbi))
        return 0;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || mbi.Protect == 0)
        return 0;
    {   /* remember [page of va, end of the region); a lower address in the same region widens it downwards */
        uint64_t lo = (uint64_t)((uintptr_t)mbi.BaseAddress - (uintptr_t)g_xbox_mem_offset), hi = lo + mbi.RegionSize;
        if (hi > regions[r][1])
            hi = regions[r][1];
        if (lo >= regions[r][0] && lo < hi
            && (known[r].epoch != s_hud_def_epoch || !known[r].hi || (uint32_t)hi != known[r].hi || (uint32_t)lo < known[r].lo)) {
            known[r].lo = (uint32_t)lo;
            known[r].hi = (uint32_t)hi;
            known[r].epoch = s_hud_def_epoch;
        }
        return (uint64_t)va + n <= hi;
    }
}

/* Reads the weapon's own name string (the +0x0E0 pointer) -- used by the weapon mods file reader below
 * to match a mods\weapons\<Name>.txt to the right entry. Same safety rule as everything else here:
 * every byte is checked with wd_guest_readable first. */
static int wd_read_name(uint32_t name_ptr, char *out, size_t outsz)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int nlen = 0;
    if (!wd_guest_readable(name_ptr, 1))
        return 0;
    for (; nlen < (int)outsz - 1; nlen++) {
        uint8_t c;
        if (!wd_guest_readable(name_ptr + (uint32_t)nlen, 1))
            return 0;
        c = mem[name_ptr + (uint32_t)nlen];
        if (!c)
            break;
        if (c < 0x20 || c > 0x7E)
            return 0;
        out[nlen] = (char)c;
    }
    out[nlen] = 0;
    return nlen > 0;
}

/* RECOMP_WDEF_LOG=1: +124 failed the pointer test for every weapon once wd_guest_readable was fixed to
 * the real guest ranges -- it is a hash/id, not an address. This searches both guest ranges for that
 * exact 32-bit value (read-only, never writes), on the theory that it is the CRC32 key of a separate
 * projectile/bullet definition kept in some OTHER table -- finding that table's entries is how Damage
 * and Range (absent from the weapon entry itself) might be reached. At most 8 hits are logged per
 * weapon so one coincidence-heavy value cannot flood the log. */
/* A hit inside the weapon entry that owns `target` itself is expected (that is just +0x124 of that
 * same entry, found again) and not interesting. Anything else is a real lead. */
static int wd_is_home(uint32_t addr)
{
    int k;
    for (k = 0; k < s_wd_n; k++)
        if (s_wd[k].have && addr >= s_wd[k].va && addr < s_wd[k].va + 0x164u)
            return 1;
    return 0;
}

static void wd_scan_for_value(uint32_t target, int wi)
{
    static const uint32_t regions[][2] = { {0x00000000u, 0x00800000u}, {0x80000000u, 0x84000000u} };
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int r, hits = 0, shown = 0;
    for (r = 0; r < 2 && hits < 8; r++) {
        uint32_t va = regions[r][0];
        while (va < regions[r][1] && hits < 8) {
            MEMORY_BASIC_INFORMATION mbi;
            uintptr_t host = (uintptr_t)va + g_xbox_mem_offset;
            uint32_t n, off, blockEnd;
            if (!VirtualQuery((void *)host, &mbi, sizeof mbi))
                break;
            blockEnd = (uint32_t)((uintptr_t)mbi.BaseAddress + mbi.RegionSize - g_xbox_mem_offset);
            n = blockEnd > va ? blockEnd - va : 0;
            if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect != 0) {
                for (off = 0; off + 4 <= n && va + off < regions[r][1] && hits < 8; off += 4) {
                    uint32_t v, hit = va + off;
                    memcpy(&v, mem + hit, 4);
                    if (v != target)
                        continue;
                    hits++;
                    if (wd_is_home(hit)) {
                        fprintf(stderr, "[WDEF-SCAN] w%d target=%08X found at %08X (its own entry, expected)\n",
                                wi, target, hit);
                        continue;
                    }
                    fprintf(stderr, "[WDEF-SCAN] w%d target=%08X found at %08X -- NOT inside any captured "
                            "weapon entry (a real lead)\n", wi, target, hit);
                    /* The FIRST real lead per weapon: remember +8 of this slot (a candidate Damage field,
                     * see [[moh-weapon-field-map]] -- across 5 weapons it read 24,25,26,24,50, MG42
                     * clearly highest) for a live test key, same idea as the magazine-size test above. */
                    if (!s_wd[wi].dmg_have && wd_guest_readable(hit, 12)) {
                        s_wd[wi].dmg_va = hit + 8;
                        memcpy(&s_wd[wi].dmg_orig, mem + hit + 8, 4);
                        s_wd[wi].dmg_have = 1;
                    }
                    if (shown++ < 3 && hit >= 32u && wd_guest_readable(hit - 32u, 64u)) {
                        /* dump a small window around it: 8 dwords before, the hit, 7 dwords after,
                         * as both hex and float, to look for weapon-shaped numbers (e.g. the Kar98k
                         * reading higher than the SMGs would be a strong sign of Damage or Range). */
                        int d;
                        fprintf(stderr, "[WDEF-DUMP] around %08X:\n", hit);
                        for (d = -8; d <= 7; d++) {
                            uint32_t a = hit + (uint32_t)(d * 4);
                            uint32_t w;
                            float f;
                            memcpy(&w, mem + a, 4);
                            memcpy(&f, mem + a, 4);
                            fprintf(stderr, "  %08X %+3d: %08X  %g%s\n", a, d * 4, w, (double)f,
                                    a == hit ? "   <-- hash" : "");
                        }
                    }
                }
            }
            if (!n)
                break;
            va += n;
        }
    }
    if (!hits)
        fprintf(stderr, "[WDEF-SCAN] w%d target=%08X not found in guest memory (0x0-0x800000 / 0x80000000-0x84000000)\n", wi, target);
}

/* Same idea as wd_scan_for_value, quiet (no logging, no dump) and stops at the first external hit --
 * used by the weapon mods file reader below to locate a weapon's ballistics-table slot ONLY when a
 * mods file actually asks for Damage/Range/Falloff (so a player not using those pays nothing). */
static uint32_t wd_find_ballist_base(uint32_t target)
{
    static const uint32_t regions[][2] = { {0x00000000u, 0x00800000u}, {0x80000000u, 0x84000000u} };
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int r;
    for (r = 0; r < 2; r++) {
        uint32_t va = regions[r][0];
        while (va < regions[r][1]) {
            MEMORY_BASIC_INFORMATION mbi;
            uintptr_t host = (uintptr_t)va + g_xbox_mem_offset;
            uint32_t n, off, blockEnd;
            if (!VirtualQuery((void *)host, &mbi, sizeof mbi))
                break;
            blockEnd = (uint32_t)((uintptr_t)mbi.BaseAddress + mbi.RegionSize - g_xbox_mem_offset);
            n = blockEnd > va ? blockEnd - va : 0;
            if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect != 0) {
                for (off = 0; off + 4 <= n && va + off < regions[r][1]; off += 4) {
                    uint32_t v;
                    memcpy(&v, mem + va + off, 4);
                    if (v == target && !wd_is_home(va + off))
                        return va + off;
                }
            }
            if (!n)
                break;
            va += n;
        }
    }
    return 0;
}

/* Damage mode (ai_tuning.c): is the weapon whose ballistics row starts with this id (= weapon entry +0x124) one of the
 * single-shot heavy guns (bolt-action / scoped / semi-auto rifles)? Names come from the entries the weapon loader
 * captured; a name that cannot be read counts as light. name_out (optional) gets the weapon's name for the log. */
int game_weapon_is_heavy(uint32_t row_id, char *name_out, size_t name_sz)
{
    int e;
    for (e = 0; e < s_wd_n; e++) {
        char *n;
        if (!s_wd[e].have || s_wd[e].orig[0x124 / 4] != row_id)
            continue;
        if (!s_wd[e].name_have)
            s_wd[e].name_have = wd_read_name(s_wd[e].orig[0x0E0 / 4], s_wd[e].name, sizeof s_wd[e].name) ? 2 : 1;
        if (s_wd[e].name_have != 2)
            return 0;
        n = s_wd[e].name;
        if (name_out && name_sz) {
            strncpy(name_out, n, name_sz - 1);
            name_out[name_sz - 1] = 0;
        }
        return !_stricmp(n, "M1") || strstr(n, "Karabiner") || strstr(n, "Scoped") || strstr(n, "scoped") ||
               strstr(n, "Sniper") || strstr(n, "sniper") || strstr(n, "Springfield") || strstr(n, "Enfield") ||
               strstr(n, "enfield") || strstr(n, "Kar98") || strstr(n, "Gewehr") || strstr(n, "gewehr") ||
               strstr(n, "Mosin") || strstr(n, "Garand") || strstr(n, "MN1891") || strstr(n, "MNVP") || strstr(n, "SVT") || strstr(n, "Tokarev");
    }
    return 0;
}

/* SCOPE ZOOM: is the weapon in the player's hands one with a real scope (a sniper)? At the start of a level the game's scope
 * opens at the same fov as iron sights (68 degrees) until the first D-pad press sets its zoom, so the fov alone cannot tell
 * a scope from aiming down the sights. The held weapon object (soldier + 0x1128) points at its definition entry somewhere in
 * its first 0x400 bytes; the entry's name says if it has a scope. Cached per weapon object. */
#define SW_MEM32(a) (*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + (uint32_t)(a)))
static char s_held_name[32];       /* the name of the held weapon found by game_held_weapon_scoped (cached with it) */
static uint32_t s_held_name_obj;   /* the weapon object s_held_name belongs to */
int game_held_weapon_scoped(void);
unsigned game_held_weapon_obj(void);
/* FIRE MODE: 1 when the weapon in the hands is a sub-machine gun / automatic gun that may be set to burst or single (name copied
 * to name_out), 0 for anything else (pistol, rifles, shotgun, grenades, bazooka) and when the name is not known yet. */
const char *snow6_item_label(void){
    game_held_weapon_scoped();
    return s_held_name_obj && s_held_name_obj==game_held_weapon_obj()?s_held_name:"unknown";
}
int game_held_weapon_smg(char *name_out, size_t name_sz)
{
    char l[32];
    unsigned w = game_held_weapon_obj();
    int i;
    if (!w)
        return 0;
    game_held_weapon_scoped();                   /* finds the entry's name and caches it with the object */
    if (s_held_name_obj != w || !s_held_name[0])
        return 0;
    for (i = 0; s_held_name[i] && i < 31; i++)
        l[i] = (char)tolower((unsigned char)s_held_name[i]);
    l[i] = 0;
    if (strstr(l, "scoped") || strstr(l, "grenade"))
        return 0;
    if (!(strstr(l, "thompson") || strstr(l, "mp40") || strstr(l, "mp28") || strstr(l, "sten") || strstr(l, "ppsh") ||
          !strcmp(l, "stg") || !strcmp(l, "bar") || strstr(l, "mg42") || strstr(l, "mp44")))
        return 0;
    if (name_out && name_sz)
        snprintf(name_out, name_sz, "%s", s_held_name);
    return 1;
}
/* SNIPER sway / hold breath / recoil: only these rifles (the player's list): GewehrScoped, EnfieldScoped (Lee-Enfield No.1 Mk3),
 * M1Scoped (M1C Garand), MNVP (Mosin-Nagant PU 91/30). Every other gun, scoped or not, is left alone. */
int game_held_weapon_sniper(void)
{
    char l[32];
    int i;
    if (!game_held_weapon_scoped())
        return 0;
    for (i = 0; s_held_name[i] && i < 31; i++)
        l[i] = (char)tolower((unsigned char)s_held_name[i]);
    l[i] = 0;
    {   static char logged[32];                  /* once per weapon name: which name the check saw, and what it decided */
        if (strcmp(logged, l)) {
            snprintf(logged, sizeof logged, "%s", l);
            fprintf(stderr, "[SNIPERWPN] held scoped weapon '%s'\n", s_held_name);
        }
    }
    return strstr(l, "gewehrscoped") || strstr(l, "enfieldscoped") || strstr(l, "m1scoped") || strstr(l, "m1c") ||
           strstr(l, "mnvp") || strstr(l, "mn1891") || strstr(l, "lee");
}
/* HIGH RECOIL: how hard the held gun kicks, relative (pistol 0.8, SMG 1.0, assault rifle 1.2, BAR / MG42 1.5, rifle 1.4, bazooka 1.8, shotgun 2.0).
 * 0 = no kick from us: a sniper (it has its own kick, game_sfx.c) and an unknown / grenade / no weapon. An unnamed gun gets 1.0. */
float game_held_weapon_recoil_mul(void)
{
    char l[32];
    int i;
    unsigned w = game_held_weapon_obj();
    if (!w)
        return 0.0f;
    if (game_held_weapon_sniper())
        return 0.0f;
    if (s_held_name_obj != w || !s_held_name[0])
        return 1.0f;
    for (i = 0; s_held_name[i] && i < 31; i++)
        l[i] = (char)tolower((unsigned char)s_held_name[i]);
    l[i] = 0;
    if (strstr(l, "grenade") || !strcmp(l, "stick") || !strcmp(l, "frag") || !strcmp(l, "brit"))
        return 0.0f;
    if (strstr(l, "shotgun"))
        return 2.0f;
    if (strstr(l, "bazooka") || strstr(l, "panzer"))
        return 1.8f;
    if (!strcmp(l, "bar") || strstr(l, "mg42") || strstr(l, "mg34"))
        return 1.5f;
    if (strstr(l, "45auto") || strstr(l, "pistol") || strstr(l, "luger") || strstr(l, "colt") || strstr(l, "walther"))
        return 0.8f;
    if (!strcmp(l, "stg") || strstr(l, "mp44"))
        return 1.2f;
    if (strstr(l, "thompson") || strstr(l, "mp40") || strstr(l, "mp28") || strstr(l, "sten") || strstr(l, "ppsh"))
        return 1.0f;
    if (!strcmp(l, "m1") || strstr(l, "karabiner") || strstr(l, "gewehr") || strstr(l, "mn1891") || strstr(l, "enfield") || strstr(l, "springfield"))
        return 1.4f;
    return 1.0f;
}
static int tp_identify_weapon(uint32_t w, uint32_t *matched, char out[32])
{
    int e;
    uint32_t i;
    /* the object holds the weapon's id (entry + 0x124), a pointer to its entry, or a pointer to the ballistics row whose first
     * word is that id: any of the three names the entry */
    for (e = 0; e < s_wd_n; e++) {
        if (!s_wd[e].have) continue;
        uint32_t id = s_wd[e].orig[0x124 / 4], va = s_wd[e].va;
        char n[32];
        if (!id || !va)
            continue;
        for (i = 0; i < 0x400; i += 4) {
            uint32_t v = SW_MEM32(w + i);
            int hit = v == id || (v >= va && v < va + 0x164u) ||
                      (v >= 0x80000000u && v < 0x84000000u && wd_guest_readable(v, 4) && SW_MEM32(v) == id);
            if (!hit)
                continue;
            if (!wd_read_name(s_wd[e].orig[0x0E0 / 4], n, sizeof n))
                break;
            *matched = w;
            
            snprintf(out, 32, "%s", n);
            int cres = strstr(n, "Scoped") || strstr(n, "scoped") || strstr(n, "Sniper") ||     /* Karabiner is not a scope here: it takes FOV (ADS) */
                   strstr(n, "sniper") || strstr(n, "MN1891") || strstr(n, "MNVP") || strstr(n, "Springfield");
            fprintf(stderr, "[SCOPEWPN] weapon object %08X entry %d '%s' (word +0x%X = %08X) scoped=%d\n", w, e, n, i, v, cres);
            return cres;
        }
    }
    return 0;
}

/* Preserve the single-player scope cache. The other soldier has his own weapon and hold. */
void game_coop_pose_feed(int slot, uint32_t pc)
{
    extern void nv2a_coop_hold(int, int, int, const float *, const float *);
    static uint32_t seen[2], epoch[2];
    uint32_t sol = GUEST32(pc + 0x1CCu);
    uint32_t w = sol >= 0x80000000u && wd_guest_readable(sol, 0x1130) ? GUEST32(sol + 0x1128u) : 0;
    float adj[6];
    int type = 0;
    if (coop_soldier[slot] != sol || seen[slot] != w || epoch[slot] != s_hud_def_epoch) {
        uint32_t found = 0;
        coop_soldier[slot] = sol;
        coop_aim[slot] = 0;
        epoch[slot] = s_hud_def_epoch;
        seen[slot] = w;
        coop_weapon[slot][0] = 0;
        if (w >= 0x80000000u && wd_guest_readable(w, 0x400))
            tp_identify_weapon(w, &found, coop_weapon[slot]);
        fprintf(stderr, "[COOP-HOLD] P%d weapon %08X %s\n", slot+1, w, coop_weapon[slot]);
    }
    TpHold *h = tph_named(coop_weapon[slot], 0);
    type = tp_type_for_name(coop_weapon[slot]);
    const TpEdit *edit = tpe_select(coop_weapon[slot], h ? h->v[6] : -1, &type);
    for (int k = 0; k < 6; k++) adj[k] = h ? h->v[k] * (k < 3 ? 0.01f : 0.0174532925f) : 0.0f;
    nv2a_coop_hold(slot, type, coop_aim[slot], edit ? edit->v : NULL, adj);
    tpa_jump(pc, slot);
}

int game_held_weapon_scoped(void)
{
    static unsigned epoch;
    extern uint32_t game_pc_get(void);
    static uint32_t cw, cfail;
    static int cres;
    uint32_t pc = game_pc_get(), sol, w, i;
    if (pc < 0x80000000u || !wd_guest_readable(pc, 0x1D0))     /* the player object is freed / rebuilt while a level loads: never trust the pointers blindly */
        return 0;
    sol = SW_MEM32(pc + 0x1CC);
    if (sol < 0x80000000u || !wd_guest_readable(sol, 0x1130))
        return 0;
    w = SW_MEM32(sol + 0x1128);
    if (w < 0x80000000u || !wd_guest_readable(w, 0x400))
        return 0;
    if (epoch!=s_hud_def_epoch) {
        epoch=s_hud_def_epoch;
        cw=cfail=s_held_name_obj=0;
        s_held_name[0]=0;
    }
    if (w == cw)
        return cres;
    cres = tp_identify_weapon(w, &s_held_name_obj, s_held_name);
    if (s_held_name_obj == w) {
        cw = w;
        return cres;
    }
    cw = 0;
    if (cfail != w) {
        cfail = w;
        fprintf(stderr, "[SCOPEWPN] weapon object %08X: no entry found (%d entries); first words:", w, s_wd_n);
        for (i = 0; i < 0x80; i += 4)
            fprintf(stderr, " %08X", SW_MEM32(w + i));
        fprintf(stderr, "\n");
    }
    return 0;
}

/* The weapon object in the player's hands (guest address), 0 when there is no player yet. Used by the grenade macro. */
unsigned game_held_weapon_obj(void)
{
    extern uint32_t game_pc_get(void);
    uint32_t pc = game_pc_get(), sol, w;
    if (pc < 0x80000000u || !wd_guest_readable(pc, 0x1D0))
        return 0;
    sol = SW_MEM32(pc + 0x1CC);
    if (sol < 0x80000000u || !wd_guest_readable(sol, 0x1130))
        return 0;
    w = SW_MEM32(sol + 0x1128);
    return w >= 0x80000000u && w < 0x84000000u ? w : 0;
}

/* The magazine size of the weapon in the player's hands (its definition entry's +0x114, low 16 bits: live-confirmed as the
 * magazine size), 0 when not known. The weapon OBJECT has no such field. Found like game_held_weapon_scoped; cached per object. */
unsigned game_held_weapon_mag(void)
{
    static unsigned epoch;
    extern uint32_t game_pc_get(void);
    static uint32_t cw;
    static unsigned cmag;
    static int retry;
    uint32_t pc = game_pc_get(), sol, w, i;
    int e;
    if (pc < 0x80000000u || !wd_guest_readable(pc, 0x1D0))
        return 0;
    sol = SW_MEM32(pc + 0x1CC);
    if (sol < 0x80000000u || !wd_guest_readable(sol, 0x1130))
        return 0;
    w = SW_MEM32(sol + 0x1128);
    if (w < 0x80000000u || !wd_guest_readable(w, 0x400))
        return 0;
    if (epoch!=s_hud_def_epoch) {
        epoch=s_hud_def_epoch;
        cw=cmag=retry=0;
    }
    if (w == cw && (cmag || ++retry < 240))
        return cmag;
    retry = 0;
    cw = w;
    cmag = 0;
    for (e = 0; e < s_wd_n && !cmag; e++) {
        if (!s_wd[e].have) continue;
        uint32_t id = s_wd[e].orig[0x124 / 4], va = s_wd[e].va;
        if (!id || !va)
            continue;
        for (i = 0; i < 0x400; i += 4) {
            uint32_t v = SW_MEM32(w + i);
            int hit = v == id || (v >= va && v < va + 0x164u) ||
                      (v >= 0x80000000u && v < 0x84000000u && wd_guest_readable(v, 4) && SW_MEM32(v) == id);
            if (!hit)
                continue;
            cmag = s_wd[e].orig[0x114 / 4] & 0xFFFFu;
            fprintf(stderr, "[AIMRELOAD] weapon object %08X entry %d magazine size %u\n", w, e, cmag);
            break;
        }
    }
    return cmag;
}

/* Is the weapon in the player's hands a grenade (Stick, Brit, Frag, anything named *renade)? 1 yes, 0 a gun, -1 not known
 * (no player yet, or no definition entry matches the held weapon object). Found like game_held_weapon_scoped; cached per
 * weapon object, so a frame costs one compare. Used by the grenade countdown. */
int game_held_weapon_grenade(void)
{
    extern uint32_t game_pc_get(void);
    static uint32_t cw;
    static int cres = -1;
    uint32_t pc = game_pc_get(), sol, w, i;
    int e;
    if (pc < 0x80000000u || !wd_guest_readable(pc, 0x1D0))     /* the player object is freed / rebuilt while a level loads (crash 2026-11-20 at 1_11) */
        return -1;
    sol = SW_MEM32(pc + 0x1CC);
    if (sol < 0x80000000u || !wd_guest_readable(sol, 0x1130))
        return -1;
    w = SW_MEM32(sol + 0x1128);
    if (w < 0x80000000u || !wd_guest_readable(w, 0x400))
        return -1;
    static unsigned epoch;
    if (epoch!=s_hud_def_epoch) {epoch=s_hud_def_epoch;cw=0;cres=-1;}
    if (w == cw) {
        static int retry;
        if (cres >= 0 || ++retry < 240)             /* a weapon not found yet is looked for again now and then (the table may load late) */
            return cres;
        retry = 0;
    }
    cw = w;
    cres = -1;
    for (e = 0; e < s_wd_n && cres < 0; e++) {
        if (!s_wd[e].have) continue;
        uint32_t id = s_wd[e].orig[0x124 / 4], va = s_wd[e].va;
        char n[32];
        if (!id || !va)
            continue;
        for (i = 0; i < 0x400; i += 4) {
            uint32_t v = SW_MEM32(w + i);
            int hit = v == id || (v >= va && v < va + 0x164u) ||
                      (v >= 0x80000000u && v < 0x84000000u && wd_guest_readable(v, 4) && SW_MEM32(v) == id);
            if (!hit)
                continue;
            if (!wd_read_name(s_wd[e].orig[0x0E0 / 4], n, sizeof n))
                break;
            cres = !_stricmp(n, "Stick") || !_stricmp(n, "Brit") || !_stricmp(n, "Frag") || strstr(n, "renade") ? 1 : 0;
            fprintf(stderr, "[GRENWPN] weapon object %08X entry %d '%s' grenade=%d\n", w, e, n, cres);
            break;
        }
    }
    if (cres < 0) {
        static uint32_t said_w;
        if (said_w != w) {
            said_w = w;
            fprintf(stderr, "[GRENWPN] weapon object %08X: no entry found (%d entries)\n", w, s_wd_n);
        }
    }
    return cres;
}

/* WEAPON ICON (weapon_icon.c): the weapon-definition name an object (the gun lying on the ground, or the component of its "swap" trigger) points
 * to. The object is searched for a word that names a definition entry: a pointer to the entry, to its name string, or to its ballistics row, or the
 * id of the entry itself; then, one level down, the same for the first 0x200 bytes behind each pointer found in its first 0x100. Returns 1 and
 * the name in out, or 0. *where (optional) says which word it was ("root offset" or "pointer offset > offset") for the log. */
static int wd_word_entry(uint32_t v, int allow_id)
{
    int e;
    if (v < 0x10000u)
        return -1;
    for (e = 0; e < s_wd_n; e++) {
        uint32_t id = s_wd[e].orig[0x124 / 4], va = s_wd[e].va, nm = s_wd[e].orig[0x0E0 / 4];
        if (!va)
            continue;
        if (v >= va && v < va + 0x164u)
            return e;
        if (nm && v == nm)
            return e;
        if (id > 0x10000u && allow_id && v == id)
            return e;
        if (id > 0x10000u && v >= 0x80000000u && v < 0x84000000u && wd_guest_readable(v, 4) && SW_MEM32(v) == id)
            return e;
    }
    return -1;
}

/* the weapon in the player's hands (a swap prompt may point at both guns: the one on the ground is the OTHER one) */
static int wd_is_held_name(const char *n)
{
    unsigned w = game_held_weapon_obj();
    if (!w)
        return 0;
    game_held_weapon_scoped();
    return s_held_name_obj == w && s_held_name[0] && !_stricmp(s_held_name, n);
}

/* a printable ASCII string at a guest address (weapon_icon.c: the gun's name in the pickup prompt); 0 = not readable / not text */
int game_guest_string(uint32_t va, char *out, size_t outsz)
{
    if (!out || !outsz)
        return 0;
    out[0] = 0;
    return wd_read_name(va, out, outsz);
}

int game_weapon_name_of_object(uint32_t obj, char *out, size_t outsz, char *where, size_t wsz)
{
    uint32_t roots[2], r, i, j;
    int ri, e;
    if (!out || !outsz)
        return 0;
    out[0] = 0;
    if (where && wsz)
        where[0] = 0;
    roots[0] = obj;
    roots[1] = (obj >= 0x80000000u && wd_guest_readable(obj + 8, 4)) ? SW_MEM32(obj + 8) : 0;
    for (ri = 0; ri < 2; ri++) {           /* the words of the root objects themselves first */
        r = roots[ri];
        if (r < 0x80000000u || !wd_guest_readable(r, 0x400))
            continue;
        for (i = 0; i < 0x400; i += 4) {
            e = wd_word_entry(SW_MEM32(r + i), 1);
            if (e >= 0 && wd_read_name(s_wd[e].orig[0x0E0 / 4], out, outsz) && !wd_is_held_name(out)) {
                if (where && wsz)
                    snprintf(where, wsz, "root%d+%X", ri, (unsigned)i);
                return 1;
            }
        }
    }
    for (ri = 0; ri < 2; ri++) {           /* then one pointer further */
        r = roots[ri];
        if (r < 0x80000000u || !wd_guest_readable(r, 0x100))
            continue;
        for (i = 0; i < 0x100; i += 4) {
            uint32_t q = SW_MEM32(r + i);
            if (q < 0x80000000u || q >= 0x84000000u || q == r || !wd_guest_readable(q, 0x200))
                continue;
            for (j = 0; j < 0x200; j += 4) {
                e = wd_word_entry(SW_MEM32(q + j), 0);
                if (e >= 0 && wd_read_name(s_wd[e].orig[0x0E0 / 4], out, outsz) && !wd_is_held_name(out)) {
                    if (where && wsz)
                        snprintf(where, wsz, "root%d+%X>%X", ri, (unsigned)i, (unsigned)j);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* ============================================================
 * Weapon mods (mods\weapons\<WeaponName>.txt, RECOMP_MODS / RECOMP_MODS_DIR)
 *
 * key=value lines naming the fields [[moh-weapon-field-map]] found 2026-10-31:
 *   MagazineSize, MaxAmmo, StartingAmmo  -- MagazineSize is LIVE-CONFIRMED (key 'O' test); MaxAmmo and
 *                                           StartingAmmo are strong value-based guesses, not yet tested.
 *   FireRate                             -- name CONFIRMED by CRC32; which direction is faster is NOT.
 *   Spread, Recoil                       -- CONFIRMED (the same groups Super Accuracy already uses).
 *   MuzzleSpeed, ZoomFOV, ZoomSensitivity -- name CONFIRMED by CRC32, in-game feel not separately tested.
 *   Damage, Range, Falloff               -- EXPERIMENTAL: a separate ~28-byte table reached through the
 *                                           +0x124 field; candidate meaning only (see the field-map doc),
 *                                           found by a one-time guest-memory scan the first time a mods
 *                                           file for that weapon asks for one of these three.
 * The file's name is the weapon's own name (the +0x0E0 string, e.g. "Karabiner.txt"), not the unstable
 * load-order index. Same pack rule as every other mod type: mods\weapons\<Name>.txt first, then every
 * mods\<pack>\weapons\<Name>.txt by name, a later one overriding an earlier one.
 * ============================================================ */

typedef struct {
    char name[32];
    int has_mag, has_maxammo, has_startammo, has_firerate, has_spread, has_recoil,
        has_muzzlespeed, has_zoomfov, has_zoomsens, has_damage, has_range, has_falloff;
    uint32_t mag, maxammo, startammo, firerate;
    float spread, recoil, muzzlespeed, zoomfov, zoomsens, damage, range, falloff;
} WMod;
static WMod *s_wm;
static int s_wm_n, s_wm_cap, s_wm_init;

static WMod *wmod_slot(const char *name)
{
    int i;
    WMod *p;
    for (i = 0; i < s_wm_n; i++)
        if (!_stricmp(s_wm[i].name, name))
            return &s_wm[i];
    if (s_wm_n == s_wm_cap) {
        p = (WMod *)realloc(s_wm, (size_t)(s_wm_cap ? s_wm_cap * 2 : 16) * sizeof *p);
        if (!p)
            return NULL;
        s_wm = p;
        s_wm_cap = s_wm_cap ? s_wm_cap * 2 : 16;
    }
    p = &s_wm[s_wm_n++];
    memset(p, 0, sizeof *p);
    snprintf(p->name, sizeof p->name, "%s", name);
    return p;
}

static void wmod_parse_file(const char *path, const char *name)
{
    FILE *f = fopen(path, "r");
    char line[192];
    WMod *w;
    if (!f)
        return;
    w = wmod_slot(name);
    if (!w) {
        fclose(f);
        return;
    }
    while (fgets(line, sizeof line, f)) {
        char *eq, *k, *v, *tail;
        line[strcspn(line, "\r\n")] = 0;
        tail = strchr(line, '#');
        if (tail)
            *tail = 0;
        k = line;
        while (*k == ' ' || *k == '\t')
            k++;
        if (!*k)
            continue;
        eq = strchr(k, '=');
        if (!eq)
            continue;
        *eq = 0;
        v = eq + 1;
        tail = k + strlen(k);
        while (tail > k && (tail[-1] == ' ' || tail[-1] == '\t'))
            *--tail = 0;
        while (*v == ' ' || *v == '\t')
            v++;
        tail = v + strlen(v);
        while (tail > v && (tail[-1] == ' ' || tail[-1] == '\t'))
            *--tail = 0;
        if (!*k || !*v)
            continue;
        if (!_stricmp(k, "MagazineSize"))       { w->mag = (uint32_t)atoi(v); w->has_mag = 1; }
        else if (!_stricmp(k, "MaxAmmo"))        { w->maxammo = (uint32_t)atoi(v); w->has_maxammo = 1; }
        else if (!_stricmp(k, "StartingAmmo"))   { w->startammo = (uint32_t)atoi(v); w->has_startammo = 1; }
        else if (!_stricmp(k, "FireRate"))       { w->firerate = (uint32_t)atoi(v); w->has_firerate = 1; }
        else if (!_stricmp(k, "Spread"))         { w->spread = (float)atof(v); w->has_spread = 1; }
        else if (!_stricmp(k, "Recoil"))         { w->recoil = (float)atof(v); w->has_recoil = 1; }
        else if (!_stricmp(k, "MuzzleSpeed"))    { w->muzzlespeed = (float)atof(v); w->has_muzzlespeed = 1; }
        else if (!_stricmp(k, "ZoomFOV"))        { w->zoomfov = (float)atof(v); w->has_zoomfov = 1; }
        else if (!_stricmp(k, "ZoomSensitivity")) { w->zoomsens = (float)atof(v); w->has_zoomsens = 1; }
        else if (!_stricmp(k, "Damage"))         { w->damage = (float)atof(v); w->has_damage = 1; }
        else if (!_stricmp(k, "Range"))          { w->range = (float)atof(v); w->has_range = 1; }
        else if (!_stricmp(k, "Falloff"))        { w->falloff = (float)atof(v); w->has_falloff = 1; }
        else
            fprintf(stderr, "[WMOD] %s: unknown key \"%s\" (skipped)\n", name, k);
    }
    fclose(f);
}

static void wmod_scan_dir(const char *dir)
{
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH + 8];
    HANDLE h;
    snprintf(pat, sizeof pat, "%s\\*.txt", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        char name[32], path[MAX_PATH + 16];
        size_t L;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        L = strlen(fd.cFileName);
        if (L < 5 || L - 4 >= sizeof name)             /* need at least "x.txt", and the name must fit */
            continue;
        memcpy(name, fd.cFileName, L - 4);
        name[L - 4] = 0;
        if (!_strnicmp(name, "README", 6))              /* notes for players, not a weapon */
            continue;
        snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
        wmod_parse_file(path, name);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void wmod_init(void)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char root[MAX_PATH], sub[MAX_PATH + 24], pat[MAX_PATH + 8];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    s_wm_init = 1;
    {   /* built-in realistic magazine sizes (2026-12-11 request); a mods\weapons\<Name>.txt below overrides them,
         * RECOMP_REAL_MAGS=0 turns them off */
        static const struct { const char *name; uint32_t mag; } real_mags[] = {
            { "Thompson", 30 },          /* was 20 */
            { "enfieldScoped", 10 },     /* Lee-Enfield, was 5 */
            { "Shotgun", 5 },            /* Winchester, was 8 */
            { "MG42", 250 },             /* belt, was 1000 */
        };
        const char *rm = getenv("RECOMP_REAL_MAGS");
        if (!(rm && rm[0] == '0')) {
            size_t i;
            for (i = 0; i < sizeof real_mags / sizeof real_mags[0]; i++) {
                WMod *w = wmod_slot(real_mags[i].name);
                if (w) {
                    w->mag = real_mags[i].mag;
                    w->has_mag = 1;
                }
            }
        }
    }
    if (e && e[0] == '0')
        return;
    snprintf(root, sizeof root, "%s", d && d[0] ? d : "mods");
    snprintf(sub, sizeof sub, "%s\\weapons", root);
    wmod_scan_dir(sub);                                  /* mods\weapons */
    snprintf(pat, sizeof pat, "%s\\*", root);            /* then every pack: mods\<pack>\weapons, by name */
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.') {
                snprintf(sub, sizeof sub, "%s\\%s\\weapons", root, fd.cFileName);
                wmod_scan_dir(sub);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (s_wm_n) {
        fprintf(stderr, "  [WMOD] %d weapon entr(ies) (built-in realistic magazines + mod files under %s)\n", s_wm_n, root);
        fflush(stderr);
    }
}

static WMod *wmod_find(const char *name)
{
    int i;
    for (i = 0; i < s_wm_n; i++)
        if (!_stricmp(s_wm[i].name, name))
            return &s_wm[i];
    return NULL;
}

static void wmod_apply(void)
{
    uint8_t *mem = (uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int e;

    if (!s_wm_init)
        wmod_init();
    if (!s_wm_n)
        return;
    for (e = 0; e < s_wd_n; e++) {
        uint32_t *p;
        WMod *w;
        if (!s_wd[e].have)
            continue;
        p = (uint32_t *)(mem + s_wd[e].va);
        if (WD_SIG(p) != s_wd[e].sig) {            /* no longer the entry we captured: leave it alone */
            s_wd[e].have = 0;
            continue;
        }
        if (!s_wd[e].name_have)
            s_wd[e].name_have = wd_read_name(s_wd[e].orig[0x0E0 / 4], s_wd[e].name, sizeof s_wd[e].name) ? 2 : 1;
        if (s_wd[e].name_have != 2)
            continue;
        w = wmod_find(s_wd[e].name);
        if (!w)
            continue;
        if (w->has_mag)        p[0x114 / 4] = (p[0x114 / 4] & 0xFFFF0000u) | (w->mag & 0xFFFFu);
        if (w->has_firerate)   p[0x114 / 4] = (p[0x114 / 4] & 0x0000FFFFu) | (w->firerate << 16);
        if (w->has_maxammo)    p[0x154 / 4] = (p[0x154 / 4] & 0xFFFF0000u) | (w->maxammo & 0xFFFFu);
        if (w->has_startammo)  p[0x01C / 4] = w->startammo;
        if (w->has_spread)   { memcpy(&p[0x134 / 4], &w->spread, 4); memcpy(&p[0x138 / 4], &w->spread, 4); }
        if (w->has_recoil)   { memcpy(&p[0x13C / 4], &w->recoil, 4); memcpy(&p[0x140 / 4], &w->recoil, 4); }
        if (w->has_muzzlespeed) memcpy(&p[0x120 / 4], &w->muzzlespeed, 4);
        if (w->has_zoomfov)     memcpy(&p[0x0BC / 4], &w->zoomfov, 4);
        if (w->has_zoomsens)    memcpy(&p[0x0C0 / 4], &w->zoomsens, 4);
        if (w->has_damage || w->has_range || w->has_falloff) {
            if (!s_wd[e].wmod_ballist_tried) {
                s_wd[e].wmod_ballist_tried = 1;
                s_wd[e].wmod_ballist_va = wd_find_ballist_base(s_wd[e].orig[0x124 / 4]);
                if (!s_wd[e].wmod_ballist_va)
                    fprintf(stderr, "[WMOD] %s: Damage/Range/Falloff requested but the ballistics table "
                            "was not found this run (not applied, nothing else is affected)\n", s_wd[e].name);
            }
            if (s_wd[e].wmod_ballist_va && wd_guest_readable(s_wd[e].wmod_ballist_va, 24)) {
                if (w->has_damage)  memcpy(mem + s_wd[e].wmod_ballist_va + 8,  &w->damage,  4);
                if (w->has_falloff) memcpy(mem + s_wd[e].wmod_ballist_va + 12, &w->falloff, 4);
                if (w->has_range)   memcpy(mem + s_wd[e].wmod_ballist_va + 20, &w->range,   4);
                {   /* read-back, once per weapon, so a mod test is never ambiguous */
                    static uint32_t rb_done[64];
                    if (e < 64 && !rb_done[e]) {
                        float d, fo, r;
                        rb_done[e] = 1;
                        memcpy(&d,  mem + s_wd[e].wmod_ballist_va + 8,  4);
                        memcpy(&fo, mem + s_wd[e].wmod_ballist_va + 12, 4);
                        memcpy(&r,  mem + s_wd[e].wmod_ballist_va + 20, 4);
                        fprintf(stderr, "[WMOD] %s: ballistics row %08X read back: damage %g falloff %g range %g\n",
                                s_wd[e].name, s_wd[e].wmod_ballist_va, (double)d, (double)fo, (double)r);
                    }
                }
            }
        }
    }
}

static void wd_deref_log(void)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int e;
    static int on = -1;
    if (on < 0) {                            /* research only: 25 searches of all guest memory froze the first level for 2 seconds (2026-12-22) */
        const char *l = getenv("RECOMP_WDEF_LOG"), *k = getenv("RECOMP_WDEF_KEYS");
        on = (l && *l == '1') || (k && *k == '1');       /* the 'P' damage test needs the slots this search finds */
    }
    if (!on)
        return;
    for (e = 0; e < s_wd_n; e++) {
        uint32_t name_ptr, ref124;
        char name[64];
        int nlen, i;

        if (!s_wd[e].have)
            continue;
        name_ptr = s_wd[e].orig[0x0E0 / 4];
        nlen = 0;
        if (wd_guest_readable(name_ptr, 1)) {
            for (; nlen < (int)sizeof name - 1; nlen++) {
                uint8_t c;
                if (!wd_guest_readable(name_ptr + (uint32_t)nlen, 1)) {
                    nlen = -1;
                    break;
                }
                c = mem[name_ptr + (uint32_t)nlen];
                if (!c)
                    break;
                if (c < 0x20 || c > 0x7E) {      /* not printable text: this guess is wrong, say so */
                    nlen = -1;
                    break;
                }
                name[nlen] = (char)c;
            }
        } else {
            nlen = -1;
        }
        if (nlen > 0) {
            name[nlen] = 0;
            fprintf(stderr, "[WDEF-NAME] w%d +0E0=%08X \"%s\"\n", e, name_ptr, name);
        } else {
            fprintf(stderr, "[WDEF-NAME] w%d +0E0=%08X (not a readable text string)\n", e, name_ptr);
        }

        ref124 = s_wd[e].orig[0x124 / 4];
        if (wd_guest_readable(ref124, 64)) {
            fprintf(stderr, "[WDEF-REF124] w%d ptr=%08X floats:", e, ref124);
            for (i = 0; i < 16; i++) {
                float f;
                memcpy(&f, mem + ref124 + (uint32_t)i * 4, 4);
                fprintf(stderr, " %g", (double)f);
            }
            fprintf(stderr, "\n");
        } else {
            fprintf(stderr, "[WDEF-REF124] w%d +124=%08X (not a valid pointer -- a hash/id, not an address)\n",
                    e, ref124);
            wd_scan_for_value(ref124, e);       /* does this value appear anywhere else, as a key into another table? */
        }
    }
}

void game_wdef_poll(void)
{
    static int keys = -1;
    static unsigned down;
    int g, e;
    uint64_t now;

    if (keys < 0) {
        const char *e2 = getenv("RECOMP_WDEF_KEYS");
        const char *e3 = getenv("RECOMP_NO_RECOIL");
        keys = (e2 && *e2 == '1') ? 1 : 0;          /* the hotkeys (Insert... / numpad) only when asked for with RECOMP_WDEF_KEYS=1: a player
                                                     * build must not toggle Super Accuracy groups from keys a player may have bound */
        if (e3 && *e3 == '1')
            s_wd_mask = 1u | 16u;          /* groups 1 (+134 +138) and 5 (CameraKick +13C +140) together:
                                            * recoil steady, spread zero, the aim ring closes to a small circle.
                                            * Group 5 alone leaves the spread random (user test 2026-10-29). */
    }
    now = xbox_HostNowNs();
    {   /* the zeroing is written again every second: the game may rewrite a definition (a reload, a pickup) */
        static uint64_t last_apply;
        if (now - last_apply > 1000000000ull) {
            last_apply = now;
            if (s_wd_mask || s_wd_ammo_test || s_wd_dmg_test || wd_kick_mul() != 1.0f || s_wd_kick_last != 1.0f)
                wd_apply(1);
            if (s_wd_ammo_test)
                wd_apply_ammo();
            if (s_wd_dmg_test)
                wd_apply_damage();
            wmod_apply();                   /* mods\weapons\<Name>.txt -- cheap no-op with no mod files */
        }
    }
    if (s_wd_last_ns && now - s_wd_last_ns > 2000000000ull) {   /* loading settled: remember the real values */
        int got = 0;
        for (e = 0; e < s_wd_n; e++)
            if (!s_wd[e].have) {
                memcpy(s_wd[e].orig, (const uint8_t *)(uintptr_t)g_xbox_mem_offset + s_wd[e].va, sizeof s_wd[e].orig);
                s_wd[e].sig = WD_SIG(s_wd[e].orig);
                s_wd[e].have = 1;
                got++;
            }
        if (got) {
            ++s_hud_def_epoch;
            fprintf(stderr, "[WDEF] %d weapon entries ready (keys Insert Delete Home End PageUp PageDown = groups 1..6, or numpad 1..6)\n", s_wd_n);
            if (s_wd_mask || wd_kick_mul() != 1.0f)
                wd_apply(1);
            wd_deref_log();
        }
    }
    for (g = 0; keys && g < 6; g++) {
        int dn = ((GetAsyncKeyState(k_wd_key[g]) | GetAsyncKeyState(VK_NUMPAD1 + g)) & 0x8000) != 0;
        if (dn && !(down >> g & 1)) {
            s_wd_mask ^= 1u << g;
            fprintf(stderr, "[WDEF] group %s now %s\n", k_wd_grp[g].name, (s_wd_mask >> g & 1) ? "ZERO" : "original");
            wd_apply(0);
        }
        down = dn ? (down | 1u << g) : (down & ~(1u << g));
    }
    if (keys) {
        static unsigned odown;
        int dn = (GetAsyncKeyState('O') & 0x8000) != 0;
        if (dn && !odown) {
            s_wd_ammo_test = !s_wd_ammo_test;
            wd_apply_ammo();
            fprintf(stderr, "[WDEF] ammo test (magazine 99 / max ammo 999 / starting ammo x5) now %s "
                    "-- reload or pick up a fresh weapon to see it\n", s_wd_ammo_test ? "ON" : "off");
        }
        odown = dn;
    }
    if (keys) {
        static unsigned pdown;
        int dn = (GetAsyncKeyState('P') & 0x8000) != 0;
        if (dn && !pdown) {
            s_wd_dmg_test = !s_wd_dmg_test;
            wd_apply_damage();
            fprintf(stderr, "[WDEF] damage test (candidate Damage field -> 500.0) now %s "
                    "-- shoot an enemy and see if it dies in one hit; weapons with no [WDEF-SCAN] lead "
                    "yet are unaffected\n", s_wd_dmg_test ? "ON" : "off");
        }
        pdown = dn;
    }
}

/* Super Accuracy (zero spread + steady recoil = groups 1 and 5), for the settings menu. */
int game_super_accuracy_get(void)
{
    return (s_wd_mask & 17u) == 17u;
}

void game_super_accuracy_set(int on)
{
    s_wd_mask = on ? (s_wd_mask | 17u) : (s_wd_mask & ~17u);
    wd_apply(1);
    fprintf(stderr, "[WDEF] Super Accuracy %s (settings menu)\n", on ? "on" : "off");
}

/* ARR-DTOR-DBG (cross-level weapon splice): sub_000631D0 is the destructor of the component container (vtable 0x3055E4,
 * u16 count at +8, entries [object, x] stride 8 from +0x10; each live entry gets object->vtbl[+0x10](1)). A spliced
 * weapon leaves one entry as heap garbage. This logs every entry whose object or vtable slot is not code, so the log
 * shows which slot / which neighbour entries are good. Always on, cheap: only walks the entries and prints bad ones. */
#define DT_M32(a) (*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + (uint32_t)(a)))
#define DT_M16(a) (*(volatile uint16_t *)((uintptr_t)g_xbox_mem_offset + (uint32_t)(a)))
void game_arr_dtor_dbg(uint32_t self)
{
    static int lines, calls;
    uint32_t cnt, i;
    int bad = 0;

    if (self < 0x10000u || self >= 0x84000000u - 0x40u || (self & 3u))
        return;
    cnt = DT_M16(self + 8u);
    if (self < 0x600000u || cnt > 2048u) {          /* static container or absurd count: print its raw words (the crash run had this = 0x466960) */
        static int big;
        if (big < 12) {
            uint32_t k;
            big++;
            fprintf(stderr, "[ARRDTOR] RAW self %08X cnt %u words:", (unsigned)self, (unsigned)cnt);
            for (k = 0; k < 16; k++)
                fprintf(stderr, " %X", (unsigned)DT_M32(self + k * 4u));
            fprintf(stderr, "\n");
        }
    }
    if (cnt == 0 || cnt > 2048u || self + 0x10u + cnt * 8u >= 0x84000000u)
        return;
    calls++;
    for (i = 0; i < cnt; i++) {
        uint32_t p = DT_M32(self + 0x10u + i * 8u), x = DT_M32(self + 0x14u + i * 8u), v = 0, slot = 0;
        int ok = 1;
        if (!p)
            continue;
        if (p < 0x10000u || p >= 0x84000000u - 0x40u || (p & 3u)) {
            ok = 0;
        } else {
            v = DT_M32(p);
            if (v < 0x10000u || v >= 0x84000000u - 0x40u) {
                ok = 0;
            } else {
                slot = DT_M32(v + 0x10u);
                if (slot < 0x11000u || slot >= 0x540000u)
                    ok = 0;
            }
        }
        if (!ok && lines < 80) {
            uint32_t k;
            bad = 1;
            lines++;
            fprintf(stderr, "[ARRDTOR] call#%d self %08X vtbl %08X cnt %u entry %u obj %08X x %08X vt %08X slot %08X\n",
                    calls, (unsigned)self, (unsigned)DT_M32(self), (unsigned)cnt, (unsigned)i, (unsigned)p, (unsigned)x,
                    (unsigned)v, (unsigned)slot);
            if (p >= 0x10000u && p < 0x84000000u - 0x40u) {
                fprintf(stderr, "[ARRDTOR]   obj dwords:");
                for (k = 0; k < 12; k++)
                    fprintf(stderr, " %X", (unsigned)DT_M32(p + k * 4u));
                fprintf(stderr, "\n");
            }
        }
    }
    if (bad) {                                  /* the whole container once: which neighbours are good (object, vtable) */
        fprintf(stderr, "[ARRDTOR]   entries:");
        for (i = 0; i < cnt && i < 40u; i++)
            fprintf(stderr, " %X/%X", (unsigned)DT_M32(self + 0x10u + i * 8u), (unsigned)DT_M32(self + 0x14u + i * 8u));
        fprintf(stderr, "\n");
    }
}

/* SAMPLER-DBG (cross-level weapon splice): sub_00062E40 samples an animation: for each track index edi of the clip it calls
 * channel[edi]->vtbl+0x10 on two 80-entry object arrays at this+0x14 and this+0x154. A spliced weapon's clip leaves a slot as
 * uninitialised heap (target 0x824A1600/1680 moved with the file size). This logs, for every bad slot, which index / how many
 * slots are built, and once for each of the first 6 distinct good animation objects (baseline). */
static int dt_slot_ok(uint32_t p)
{
    uint32_t vt, sl;
    if (p < 0x10000u || p >= 0x84000000u - 0x40u || (p & 3u))
        return 0;
    vt = DT_M32(p);
    if (vt < 0x10000u || vt >= 0x84000000u - 0x40u)
        return 0;
    sl = DT_M32(vt + 0x10u);
    return sl >= 0x11000u && sl < 0x540000u;
}

/* SAMPLERFIX (cross-level BAR): the animation sampler walks arrays of channel
 * objects and calls their vtable slot +0x10. A spliced-in weapon leaves some
 * of those slots as heap garbage (e.g. a data pointer 0x824A1200), and the
 * generated code faults while dereferencing the vtable before the generic
 * indirect-call guard can skip it. Validate the whole object -> vtable ->
 * slot chain first. Called from sub_00062E40 and sub_000631D0.
 *
 * Only REAL mapped guest windows may be read. 0x74E9D814 (seen in the first
 * fixed build) is in the uncommitted gap between the mirror top 0x74000000
 * and the contiguous window 0x80000000, so a plain <0x84000000 test faults
 * inside this helper. */
static int game_sampler_addr_ok(uint32_t a)
{
    return (a >= 0x00010000u && a < 0x74000000u - 0x10u) ||
           (a >= 0x80000000u && a < 0x84000000u - 0x10u) ||
           (a >= 0xF0000000u && a < 0xF4000000u - 0x10u);
}
/* ANIMLOOP (cross-level BAR, 2026-12-05): sub_00060A60 advances a looping animation player (vtable 0x305440): t += dt, then
 * "while (t >= length) t -= length" with the length at obj+8. The BAR splice froze 1_2 right after the player appeared: the game thread
 * spun in that loop (guest caller 0x60EA5) = a player whose length is 0 (or t too big to shrink). Break out with t = 0 and log the player
 * once per object, so the next run names the clip instead of freezing. Called at loc_00060A84 (only when t >= length). */
int game_animloop_guard(uint32_t obj, uint32_t frame, uint32_t tp)
{
    static uint32_t seen[16];
    static int nseen;
    float len, t;
    uint32_t lw = DT_M32(obj + 8u), tw = DT_M32(tp), res, i;
    memcpy(&len, &lw, 4);
    memcpy(&t, &tw, 4);
    if (len > 1e-4f && t < len * 1e4f && isfinite(len) && isfinite(t))
        return 0;
    for (i = 0; i < (uint32_t)nseen; i++)
        if (seen[i] == obj)
            return 1;
    if (nseen < 16)
        seen[nseen++] = obj;
    res = DT_M32(obj + 4u);
    fprintf(stderr, "[ANIMLOOP] player %08X len %g t %g: loop skipped (vt %08X res %08X +C %08X) ret %08X caller-ret %08X args %08X %08X %08X %08X\n",
            (unsigned)obj, (double)len, (double)t, (unsigned)DT_M32(obj), (unsigned)res, (unsigned)DT_M32(obj + 12u),
            (unsigned)DT_M32(frame + 4u), game_sampler_addr_ok(DT_M32(frame)) ? (unsigned)DT_M32(DT_M32(frame) + 4u) : 0u,
            (unsigned)DT_M32(frame + 8u), (unsigned)DT_M32(frame + 12u), (unsigned)DT_M32(frame + 16u), (unsigned)DT_M32(frame + 20u));
    if (game_sampler_addr_ok(res)) {
        fprintf(stderr, "[ANIMLOOP]   res:");
        for (i = 0; i < 16; i++)
            fprintf(stderr, " %08X", (unsigned)DT_M32(res + 4u * i));
        fprintf(stderr, "\n");
        for (i = 0; i < 16; i++) {
            uint32_t p = DT_M32(res + 4u * i), j;
            if (!game_sampler_addr_ok(p) || (p & 3u) || p < 0x80000000u)
                continue;
            fprintf(stderr, "[ANIMLOOP]   res+%02X -> %08X:", (unsigned)(4u * i), (unsigned)p);
            for (j = 0; j < 8; j++)
                fprintf(stderr, " %08X", (unsigned)DT_M32(p + 4u * j));
            fprintf(stderr, "\n");
        }
    }
    fflush(stderr);
    return 1;
}
/* ANIMSTEP (cross-level BAR, 2026-12-05, 2nd run): the real spin is sub_0004C7E0 (called by sub_0004CA90 from the player's vtable+0x14):
 * it walks from the previous time (+0xD4) to the new one (+0x24) in steps of the clip length at +0x30 (object vtable 0x303B60, ctors
 * sub_0004C160 / sub_0004C430). Length 0 = endless. Skip the walk and log the object once (with every pointer it holds, and the
 * AnimationData (class 4FA41874) it reaches) so the clip can be found in the bank offline. */
static void animstep_dump_ptr(const char *tag, uint32_t p)
{
    uint32_t j;
    if (!game_sampler_addr_ok(p) || (p & 3u) || p < 0x80000000u)
        return;
    fprintf(stderr, "[ANIMSTEP]   %s -> %08X:", tag, (unsigned)p);
    for (j = 0; j < 12; j++)
        fprintf(stderr, " %08X", (unsigned)DT_M32(p + 4u * j));
    fprintf(stderr, "\n");
}
int game_animstep_guard(uint32_t obj)
{
    static uint32_t seen[16];
    static int nseen;
    float len, t, prev;
    uint32_t lw = DT_M32(obj + 0x30u), tw = DT_M32(obj + 0x24u), pw = DT_M32(obj + 0xD4u), i;
    char tag[16];
    memcpy(&len, &lw, 4);
    memcpy(&t, &tw, 4);
    memcpy(&prev, &pw, 4);
    if (!DT_M32(obj + 0xCCu))
        return 0;
    /* run 3 (21:11) still spun with a positive length: a NaN/inf time never ends the walk either (every compare is unordered) */
    if (len > 1e-6f && isfinite(len) && isfinite(t) && isfinite(prev) && fabsf(t - prev) <= len * 1e5f)
        return 0;
    fprintf(stderr, "[ANIMSTEP] time %g prev %g (%08X %08X)\n", (double)t, (double)prev, (unsigned)tw, (unsigned)pw);
    for (i = 0; i < (uint32_t)nseen; i++)
        if (seen[i] == obj)
            return 1;
    if (nseen < 16)
        seen[nseen++] = obj;
    fprintf(stderr, "[ANIMSTEP] object %08X length %g: event walk skipped. dwords:", (unsigned)obj, (double)len);
    for (i = 0; i < 0xE0u / 4u; i++)
        fprintf(stderr, "%s%08X", (i % 8u) ? " " : (i ? " |" : " "), (unsigned)DT_M32(obj + 4u * i));
    fprintf(stderr, "\n");
    for (i = 1; i < 0xE0u / 4u; i++) {
        uint32_t p = DT_M32(obj + 4u * i), j;
        snprintf(tag, sizeof tag, "+%02X", (unsigned)(4u * i));
        animstep_dump_ptr(tag, p);
        if (game_sampler_addr_ok(p) && !(p & 3u) && p >= 0x80000000u)
            for (j = 0; j < 8; j++) {
                uint32_t q = DT_M32(p + 4u * j);
                if (game_sampler_addr_ok(q) && !(q & 3u) && q >= 0x80000000u && DT_M32(q) == 0x4FA41874u) {
                    snprintf(tag, sizeof tag, "+%02X+%02X", (unsigned)(4u * i), (unsigned)(4u * j));
                    animstep_dump_ptr(tag, q);
                }
            }
    }
    fflush(stderr);
    return 1;
}
/* RATEDBG (cross-level BAR, 2026-12-05, run 5): the bank-only archive (merged bank, no BAR records) still gives every soldier a NaN
 * animation time. The NaN is the locomotion rate stored at loc_00060E2B of sub_00060C80: rate = x * [esp+0x34] / [esp+0x38]
 * ([esp+0x34] = +0x28 of the global registry item type 4 / id 2: sub_0005DDA0 -> 0x3A7708, sub_0005D830). Log the inputs the first
 * times the result is not finite (and a few healthy ones for comparison), plus the registry item and the controller object. */
void game_rate_dbg(uint32_t esp_, uint32_t esi_, float x)
{
    static int bad, good;
    uint32_t aw = DT_M32(esp_ + 0x34u), bw = DT_M32(esp_ + 0x38u), i, reg = 0x3A7708u, n, it;
    float a, b, r;
    memcpy(&a, &aw, 4);
    memcpy(&b, &bw, 4);
    r = x * a / b;
    if (isfinite(r)) {
        if (good >= 3)
            return;
        good++;
    } else if (bad++ >= 4)
        return;
    fprintf(stderr, "[RATEDBG] %s x %g a %g b %g -> %g | ctl %08X:", isfinite(r) ? "ok " : "NAN", (double)x, (double)a, (double)b, (double)r,
            (unsigned)esi_);
    for (i = 0; i < 0x50u / 4u; i++)
        fprintf(stderr, " %08X", (unsigned)DT_M32(esi_ + 4u * i));
    fprintf(stderr, "\n[RATEDBG]   stack+20:");
    for (i = 0; i < 0x40u / 4u; i++)
        fprintf(stderr, " %08X", (unsigned)DT_M32(esp_ + 0x20u + 4u * i));
    fprintf(stderr, "\n");
    n = DT_M32(reg + 8u);
    for (i = 0; i < n && i < 64u; i++) {
        uint32_t j;
        it = DT_M32(reg + 0xCu + 4u * i);
        if (!game_sampler_addr_ok(it) || DT_M32(it + 0x14u) != 4u)
            continue;
        fprintf(stderr, "[RATEDBG]   reg item %u %08X (id %u):", (unsigned)i, (unsigned)it, (unsigned)DT_M32(it + 0x18u));
        for (j = 0; j < 0x40u / 4u; j++)
            fprintf(stderr, " %08X", (unsigned)DT_M32(it + 4u * j));
        fprintf(stderr, "\n");
    }
    fflush(stderr);
}
/* LOCODBG (cross-level BAR, run 6): the NaN rate above is LocomotionBank item +0x2C (cycle distance) = 0, summed by sub_0005DEF0
 * from root positions sampled over the cycle (+0x28 = duration). Log every item built (loc_0005EC08 of sub_0005EBB0), every
 * index-based clip fetch (sub_00063060 with a bank argument: clip = bank + idx*8 + 0x10) and every key the bank search misses. */
void game_loco_dbg(uint32_t item)
{
    static int n;
    float dur, dist;
    uint32_t a = DT_M32(item + 0x28u), b = DT_M32(item + 0x2Cu);
    if (n++ >= 64)
        return;
    memcpy(&dur, &a, 4);
    memcpy(&dist, &b, 4);
    fprintf(stderr, "[LOCODBG] item %08X name %08X type %u id %u dur %g dist %g\n", (unsigned)item, (unsigned)DT_M32(item + 0x10u),
            (unsigned)DT_M32(item + 0x14u), (unsigned)DT_M32(item + 0x18u), (double)dur, (double)dist);
    fflush(stderr);
}
/* first 2 items, first 4 samples: the anim source object, its vtable slots +0x18 (sample) / +0x1C (duration), the scale [arg2+0x44]
 * that multiplies every sample, and the raw sample words at esp+0x60.. right after the sample call (loc_0005E0F0 of sub_0005DEF0) */
void game_loco_sample(uint32_t item, uint32_t sp, uint32_t fr, uint32_t i)
{
    static uint32_t items[2];
    static int ni;
    uint32_t src, vt, ch, j;
    int k = -1;
    for (j = 0; j < (uint32_t)ni; j++)
        if (items[j] == item)
            k = (int)j;
    if (k < 0) {
        if (ni >= 2)
            return;
        items[ni] = item;
        k = ni++;
    }
    if (i >= 4u)
        return;
    src = DT_M32(sp + 0xA4u);
    vt = game_sampler_addr_ok(src) ? DT_M32(src) : 0;
    ch = DT_M32(fr + 0xCu);
    fprintf(stderr, "[LOCOSAMP] item %08X i %u src %08X vt %08X s18 %08X s1C %08X scale %08X raw", (unsigned)item, (unsigned)i, (unsigned)src,
            (unsigned)vt, game_sampler_addr_ok(vt) ? (unsigned)DT_M32(vt + 0x18u) : 0u, game_sampler_addr_ok(vt) ? (unsigned)DT_M32(vt + 0x1Cu) : 0u,
            game_sampler_addr_ok(ch) ? (unsigned)DT_M32(ch + 0x44u) : 0u);
    for (j = 0; j < 8u; j++)
        fprintf(stderr, " %08X", (unsigned)DT_M32(sp + 0x60u + 4u * j));
    fprintf(stderr, "\n");
    fflush(stderr);
}
void game_clipidx_dbg(uint32_t bank, uint32_t idx, uint32_t ret)
{
    static int n;
    if (n++ >= 64)
        return;
    if (!game_sampler_addr_ok(bank) || idx >= (DT_M32(bank + 8u) & 0xFFFFu)) {
        fprintf(stderr, "[CLIPIDX] bank %08X idx %u OUT OF RANGE caller %08X\n", (unsigned)bank, (unsigned)idx, (unsigned)ret);
        fflush(stderr);
        return;
    }
    fprintf(stderr, "[CLIPIDX] bank %08X idx %u count %u key %08X clip %08X caller %08X\n", (unsigned)bank, (unsigned)idx,
            (unsigned)(DT_M32(bank + 8u) & 0xFFFFu), (unsigned)DT_M32(bank + 0xCu + idx * 8u), (unsigned)DT_M32(bank + 0x10u + idx * 8u),
            (unsigned)ret);
    fflush(stderr);
}
void game_clipmiss_dbg(uint32_t key, uint32_t ret)
{
    static int n;
    if (n++ >= 64)
        return;
    fprintf(stderr, "[CLIPMISS] key %08X caller %08X\n", (unsigned)key, (unsigned)ret);
    fflush(stderr);
}
/* A slot that merely points into code is not enough: 0x00260ED0 is the STRING
 * destructor (sub_00260ED0 -> sub_00260E30), and a garbage "channel object"
 * whose vtable is 0x34A1F8 passes the code-range test, then crashes inside the
 * string walker (fault 0x74615273, ICALL site ret=00260E7F). Reject that
 * family. Log the accepted slots once each so the next bad one is identified
 * immediately instead of another blind iteration. */
static int game_sampler_slot_ok(uint32_t sl)
{
    if (sl < 0x11000u || sl >= 0x540000u)
        return 0;
    if (sl >= 0x00260D00u && sl < 0x00261200u)
        return 0;
    return 1;
}
/* BANKLD (all-weapons splice, 2026-12-06): the level animation bank is deserialized by sub_00063250 (args ctx, header) which calls
 * sub_00153270(ctx, &field) for each table pointer: field = base + offset; the object is constructed (class id -> vtable, size = vt[1],
 * cursor ctx+4 = object + align4(size), members via vt[0]) only when it is >= the cursor. In the 14-weapon file some donor objects were
 * never built (class id still in place, 0x243408 of the bank). Log, per bank load: every object skipped while it still holds a class
 * id (first 24) with the cursor and the last built object (offset, class, runtime size), and the final cursor vs the built count. */
static uint32_t s_bl_ctx, s_bl_base, s_bl_built, s_bl_skipbad, s_bl_last, s_bl_lastcls, s_bl_lastsz, s_bl_hdr, s_bl_pend;
static int bankld_is_class(uint32_t w)
{
    static const uint32_t k[] = { 0x4fa41874, 0x1c482529, 0x7c3e2e80, 0xdafb2d4f, 0x16d565ff, 0x3c0fa344, 0x1cf22eec, 0x761193df,
                                  0x7d942824, 0x826eb040, 0x12076aa4, 0x7eb2da60, 0x5a517317, 0xd543c8da, 0x34684110, 0x28198223,
                                  0xf0ca79df, 0xe7d2690f, 0xb4ef0349 };
    int i;
    for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++)
        if (k[i] == w)
            return 1;
    return 0;
}
void game_bankld_begin(uint32_t ctx, uint32_t hdr)
{
    if (!game_sampler_addr_ok(ctx))
        return;
    s_bl_ctx = ctx;
    s_bl_hdr = hdr;
    s_bl_base = DT_M32(ctx);
    s_bl_built = s_bl_skipbad = s_bl_last = s_bl_lastcls = s_bl_lastsz = 0;
    fprintf(stderr, "[BANKLD] begin ctx %08X base %08X cursor +%X header %08X clips %u\n", (unsigned)ctx, (unsigned)s_bl_base,
            (unsigned)(DT_M32(ctx + 4u) - s_bl_base), (unsigned)hdr, game_sampler_addr_ok(hdr) ? (unsigned)(DT_M32(hdr + 8u) & 0xFFFFu) : 0u);
    fflush(stderr);
}
void game_bankld_obj(uint32_t ctx, uint32_t obj)
{
    uint32_t cur;
    if (ctx != s_bl_ctx || !s_bl_ctx || obj < s_bl_base)
        return;
    cur = DT_M32(ctx + 4u);
    if (!game_sampler_addr_ok(obj))
        return;
    if (obj >= cur) {
        s_bl_pend = DT_M32(obj);                /* class id, before the constructor puts the vtable there */
        return;
    }
    if (!bankld_is_class(DT_M32(obj)))
        return;
    if (++s_bl_skipbad <= 24) {
        fprintf(stderr, "[BANKLD] NOT BUILT +%X class %08X: cursor +%X, last built +%X class %08X runtime size %u (built %u)\n",
                (unsigned)(obj - s_bl_base), (unsigned)DT_M32(obj), (unsigned)(cur - s_bl_base), (unsigned)(s_bl_last - s_bl_base),
                (unsigned)s_bl_lastcls, (unsigned)s_bl_lastsz, (unsigned)s_bl_built);
        fflush(stderr);
    }
}
void game_bankld_built(uint32_t ctx, uint32_t obj, uint32_t size)
{
    if (ctx != s_bl_ctx || !s_bl_ctx)
        return;
    s_bl_built++;
    s_bl_last = obj;
    s_bl_lastcls = s_bl_pend;
    s_bl_lastsz = size;
}
void game_bankld_end(void)
{
    if (!s_bl_ctx)
        return;
    fprintf(stderr, "[BANKLD] end header %08X: built %u objects, final cursor +%X, skipped while unbuilt %u, last built +%X size %u\n",
            (unsigned)s_bl_hdr, (unsigned)s_bl_built, (unsigned)(DT_M32(s_bl_ctx + 4u) - s_bl_base), (unsigned)s_bl_skipbad,
            (unsigned)(s_bl_last - s_bl_base), (unsigned)s_bl_lastsz);
    fflush(stderr);
    s_bl_ctx = 0;
}
/* Real animation channel vtables observed in this title are 0x2FEFB8..0x3062CC.
 * Garbage that merely pointed into code before: 0x34A1F8 (string destructor) and
 * 0xF350244C (tiled aperture). Both are outside this window. */
int game_sampler_obj_ok(uint32_t obj)
{
    uint32_t vt, sl;
    if (!game_sampler_addr_ok(obj) || (obj & 3u))
        return 0;
    vt = DT_M32(obj);
    if (vt < 0x002E0000u || vt > 0x00310000u || (vt & 3u))
        return 0;
    sl = DT_M32(vt + 0x10u);
    return game_sampler_slot_ok(sl);
}
/* The two channel arrays live at +0x14 and +0x154: (0x154-0x14)/4 = 80 slots.
 * A count above that means the weapon's animation definition is corrupt, and
 * the sampler walks past both arrays into random heap/stack words (the
 * 0x824A1200 / 0x48454258 / 0xA44BB3FF channel objects in the log). */
uint32_t game_sampler_count(uint32_t n)
{
    static int once;
    if (n > 80u) {
        if (!once++) {
            fprintf(stderr, "[SAMPLERFIX] bogus channel count %08X clamped to 0\n",
                    (unsigned)n);
            fflush(stderr);
        }
        return 0;
    }
    return n;
}
/* sub_00198254 hashes a 4-byte name at  esi + MEM32(esi+0x48)*4 + 8.
 * The BAR splice leaves MEM32(esi+0x48) = 0x3F800000 (float 1.0), so the
 * product is 0xFE000000 and the "name" lands in the uncommitted kernel gap.
 * Fall back to the object's own first name slot when the computed VA is not
 * mapped; that keeps the hash valid without touching the rest of the object. */
uint32_t game_name_ptr_fix(uint32_t p, uint32_t base)
{
    static int once;
    if (!game_sampler_addr_ok(p)) {
        if (!once++)
            fprintf(stderr, "[NAMEPTR] bad %08X base %08X field %08X -> base+8\n",
                    (unsigned)p, (unsigned)base, (unsigned)DT_M32(base + 0x48u));
        return base + 8u;
    }
    return p;
}
void game_sampler_bad(uint32_t obj, uint32_t site)
{
    static uint32_t seen[16];
    static int nseen, lines;
    uint32_t vt = 0, sl = 0, i;
    for (i = 0; i < nseen; i++)
        if (seen[i] == obj)
            return;
    if (nseen < 16)
        seen[nseen++] = obj;
    if (game_sampler_addr_ok(obj) && !(obj & 3u)) {
        vt = DT_M32(obj);
        if (game_sampler_addr_ok(vt) && !(vt & 3u))
            sl = DT_M32(vt + 0x10u);
    }
    if (lines++ < 24)
        fprintf(stderr, "[SAMPLERFIX] site %08X skipped bad channel object %08X (vt %08X slot %08X)\n",
                (unsigned)site, (unsigned)obj, (unsigned)vt, (unsigned)sl);
}

static void dt_sampler_dump(const char *tag, uint32_t self, uint32_t idx)
{
    uint32_t j, a = 0, b = 0, first_bad_a = 0xFFFFu, last_good_a = 0xFFFFu;
    uint32_t o8 = DT_M32(self + 8u);
    for (j = 0; j < 80; j++) {
        int oa = dt_slot_ok(DT_M32(self + 0x14u + j * 4u)), ob = dt_slot_ok(DT_M32(self + 0x154u + j * 4u));
        a += (uint32_t)oa;
        b += (uint32_t)ob;
        if (oa)
            last_good_a = j;
        else if (first_bad_a == 0xFFFFu && DT_M32(self + 0x14u + j * 4u))
            first_bad_a = j;
    }
    fprintf(stderr, "[SAMPLER] %s this %08X idx %u validA %u validB %u lastGoodA %u firstBadNonNullA %u +8 %08X +10 %08X +294 %08X\n",
            tag, (unsigned)self, (unsigned)idx, (unsigned)a, (unsigned)b, (unsigned)last_good_a, (unsigned)first_bad_a,
            (unsigned)o8, (unsigned)DT_M32(self + 0x10u), (unsigned)DT_M32(self + 0x294u));
    fprintf(stderr, "[SAMPLER]   slotsA:");
    for (j = 0; j < 12; j++)
        fprintf(stderr, " %X", (unsigned)DT_M32(self + 0x14u + j * 4u));
    fprintf(stderr, "\n[SAMPLER]   slotsB:");
    for (j = 0; j < 12; j++)
        fprintf(stderr, " %X", (unsigned)DT_M32(self + 0x154u + j * 4u));
    fprintf(stderr, "\n[SAMPLER]   obj8:");
    if (o8 >= 0x10000u && o8 < 0x84000000u - 0x60u)
        for (j = 0; j < 12; j++)
            fprintf(stderr, " %X", (unsigned)DT_M32(o8 + j * 4u));
    fprintf(stderr, "\n");
}
void game_sampler_dbg(uint32_t ebx_arrA, uint32_t ebp_arrB, uint32_t idx)
{
    static uint32_t seen[8];
    static int nseen, nbad;
    uint32_t self = ebx_arrA - 0x14u;
    int i;
    if (ebx_arrA < 0x10000u || ebx_arrA >= 0x84000000u - 0x400u) {
        static int odd;
        if (odd++ < 4)
            fprintf(stderr, "[SAMPLER] odd this %08X idx %u\n", (unsigned)self, (unsigned)idx);
        return;
    }
    if (idx >= 80u) {                                   /* track index past the 80-entry channel arrays: the BAD case of the crash dumps (edi=0x140) */
        if (nbad < 6) {
            nbad++;
            dt_sampler_dump("BAD-idx>=80", self, idx);
        }
        return;
    }
    if (!dt_slot_ok(DT_M32(ebx_arrA + idx * 4u)) || !dt_slot_ok(DT_M32(ebp_arrB + idx * 4u))) {
        if (nbad < 6) {
            nbad++;
            dt_sampler_dump("BAD", self, idx);
        }
        return;
    }
    for (i = 0; i < nseen; i++)
        if (seen[i] == self)
            return;
    if (nseen < 6) {
        seen[nseen++] = self;
        dt_sampler_dump("good", self, idx);
    }
}

/* SAMPLER2-DBG: the all-channels loop of sub_00062E40 (loc_00062F27): count = MEM32(this+0x10) channels, objects in the arrays at this+0x14 / this+0x154.
 * A bad run (merged animation bank) crashed here at load with 10000+ wild icalls: log this / count / how many slots are valid. */
void game_sampler2_dbg(uint32_t arrA, uint32_t arrB, uint32_t count, uint32_t esp_)
{
    static int lines;
    static uint32_t seen[8];
    static int nseen;
    uint32_t self = arrA - 0x14u, j, okA = 0, okB = 0, firstBad = 0xFFFFu;
    int i, isnew = 1;
    (void)arrB;
    if (arrA < 0x10000u || arrA >= 0x84000000u - 0x400u)
        return;
    for (i = 0; i < nseen; i++)
        if (seen[i] == self)
            isnew = 0;
    if (count <= 80u && !isnew)
        return;
    for (j = 0; j < count && j < 80u; j++) {
        int a = dt_slot_ok(DT_M32(arrA + j * 4u)), b = dt_slot_ok(DT_M32(arrB + j * 4u));
        okA += (uint32_t)a;
        okB += (uint32_t)b;
        if ((!a || !b) && firstBad == 0xFFFFu)
            firstBad = j;
    }
    if (lines >= 14)
        return;
    if (count <= 80u && firstBad == 0xFFFFu) {                       /* a good new object: baseline, small ones only */
        if (nseen < 8 && count <= 16u)
            seen[nseen++] = self;
        else
            return;
    } else if (isnew && nseen < 8)
        seen[nseen++] = self;
    lines++;
    fprintf(stderr, "[SAMPLER2] this %08X count %u okA %u okB %u firstBadSlot %u +8 %08X ret %08X args %08X %08X %08X\n",
            (unsigned)self, (unsigned)count, (unsigned)okA, (unsigned)okB, (unsigned)firstBad, (unsigned)DT_M32(self + 8u),
            (unsigned)DT_M32(esp_), (unsigned)DT_M32(esp_ + 0x34u), (unsigned)DT_M32(esp_ + 0x38u), (unsigned)DT_M32(esp_ + 0x3Cu));
    if (firstBad != 0xFFFFu) {
        fprintf(stderr, "[SAMPLER2]   slots around first bad A:");
        for (j = firstBad > 3u ? firstBad - 3u : 0u; j < firstBad + 6u && j < 90u; j++)
            fprintf(stderr, " [%u]%X", (unsigned)j, (unsigned)DT_M32(arrA + j * 4u));
        fprintf(stderr, "\n");
    }
}

/* ARR-WATCH: log every change of the 0x466960 global container (this of the crashing destructor) as seen from the load pump / sampler. */
void game_arr_watch(void)
{
    static uint32_t snap[8];
    static int have, lines;
    uint32_t k;
    int ch = 0;
    for (k = 0; k < 8; k++) {
        uint32_t w = DT_M32(0x466960u + k * 4u);
        if (!have || w != snap[k]) {
            ch = 1;
            snap[k] = w;
        }
    }
    if (ch && lines < 40) {
        lines++;
        fprintf(stderr, "[ARRWATCH] #%d 466960:", lines);
        for (k = 0; k < 8; k++)
            fprintf(stderr, " %X", (unsigned)snap[k]);
        fprintf(stderr, "\n");
    }
    have = 1;
}

void game_wdef_enter(void)
{
    static int on = -1;
    static uint32_t prev_va;
    static uint32_t prev_idx, prev_hash;
    static uint32_t prev[WD_WORDS];
    uint32_t hash, arg;
    uint32_t this_, base, idx, va, i;
    const uint8_t *mem;

    if (on < 0) {
        const char *e = getenv("RECOMP_WDEF_LOG");
        const char *k = getenv("RECOMP_WDEF_KEYS");
        const char *nr = getenv("RECOMP_NO_RECOIL");
        (void)k; (void)nr;
        on = (e && *e == '1') | (1 << 1);          /* the definitions are always collected (Super Accuracy can be switched live) */
    }
    if (!on)
        return;
    mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    this_ = g_ecx;
    arg = *(const uint32_t *)(mem + g_esp + 0xC);   /* the third argument (edi after the prologue: esp+0x20) */
    hash = *(const uint32_t *)(mem + *(const uint32_t *)(mem + arg));
    base = *(const uint32_t *)(mem + this_ + 0x20C);
    idx = *(const uint32_t *)(mem + this_ + 0x214);
    va = base + idx * 0x164u;
    if (on & 1 && prev_va) {
        const uint32_t *cur = (const uint32_t *)(mem + prev_va);
        for (i = 0; i < WD_WORDS; i++) {
            if (cur[i] != prev[i]) {
                float f;
                memcpy(&f, &cur[i], 4);
                fprintf(stderr, "[WDEF] w%u h%08X +%03X = %08X (%g)\n", prev_idx, prev_hash, i * 4, cur[i], (double)f);
            }
        }
    }
    prev_va = va;
    prev_idx = idx;
    prev_hash = hash;
    memcpy(prev, mem + va, sizeof prev);
    if (on & 2) {
        uint64_t now = xbox_HostNowNs();
        int e;
        if (s_wd_last_ns && now - s_wd_last_ns > 5000000000ull)     /* a new load: forget the old entries */
            s_wd_n = 0;
        ++s_hud_def_epoch;
        s_wd_last_ns = now;
        for (e = 0; e < s_wd_n; e++)
            if (s_wd[e].va == va)
                break;
        if (e == s_wd_n && s_wd_n < WD_MAX) {
            s_wd[e].va = va;
            s_wd[e].have = 0;
            s_wd[e].name_have = 0;                                  /* a slot reused by a later level must not keep the old weapon's name */
            s_wd[e].wmod_ballist_va = 0;
            s_wd[e].wmod_ballist_tried = 0;
            s_wd[e].mag_wr = s_wd[e].name_wr = 0;
            s_wd_n++;
        } else if (e < s_wd_n) {
            s_wd[e].have = 0;                                       /* being filled again: capture later */
            s_wd[e].name_have = 0;
            s_wd[e].wmod_ballist_va = 0;
            s_wd[e].wmod_ballist_tried = 0;
        }
    }
}

/* MAG-AT-LOAD: the realistic magazine sizes (and a mods\weapons MagazineSize) go into the definition AS the loader fills it, so the
 * game's own value is already the new one when the player's gun is created (no reload, no 1 s wait). The loader writes the name
 * pointer (+0xE0) and the size word (+0x114) in file order: whichever comes second patches. */
static void wd_mag_at_load(uint32_t va)
{
    uint8_t *mem = (uint8_t *)(uintptr_t)g_xbox_mem_offset;
    uint32_t *p = (uint32_t *)(mem + va);
    char name[32];
    WMod *w;
    if (!s_wm_init)
        wmod_init();
    if (!wd_read_name(p[0x0E0 / 4], name, sizeof name))
        return;
    w = wmod_find(name);
    if (w && w->has_mag) {
        p[0x114 / 4] = (p[0x114 / 4] & 0xFFFF0000u) | (w->mag & 0xFFFFu);
        fprintf(stderr, "[MAGLOAD] %s magazine -> %u at load\n", name, (unsigned)(w->mag & 0xFFFFu));
    }
}

void game_wdef_mag_written(uint32_t va)
{
    int e;
    for (e = 0; e < s_wd_n; e++)
        if (s_wd[e].va == va) {
            s_wd[e].mag_wr = 1;
            if (s_wd[e].name_wr)
                wd_mag_at_load(va);
            return;
        }
}

void game_wdef_name_written(uint32_t va)
{
    int e;
    for (e = 0; e < s_wd_n; e++)
        if (s_wd[e].va == va) {
            s_wd[e].name_wr = 1;
            if (s_wd[e].mag_wr)
                wd_mag_at_load(va);
            return;
        }
}


/* ---- Blood spray (BLOOD-SPRAY) ------------------------------------------------------------------------------
 * The bullet-impact effects are particle type definitions (.xdd, "Pls_impactBodyBlood01" / "Pls_impactHeadBlood01",
 * embedded in every level_a.str). They are loaded by sub_000B97F0 (ProcParticleTypeHandler::ProcessField): called once
 * per data field, this+4 = the entries, this+0xC = the entry being filled, 0x184 bytes each; entry+0x100 = the game's
 * name hash (sub_00194DF0: CRC32 over the upper-cased text, table at 0x3248E8) of the definition's FileName.
 * Field names are CRC32 of PascalCase words (SizeMinWidth, EmitRate, AlphaStart ...); the setters give the layout:
 *   +0x70 EmitRate (int, >= 1)       +0xBC SizeEndScale (float)
 *   +0xC0 +0xC4 +0xC8 +0xCC          SizeMin/Max Width/Height (floats, metres)
 *   +0x2C +0x30 AlphaStart (ints 0..255)   +0x34 AlphaEnd
 * game_vfx_enter() (hook at the top of sub_000B97F0, recomp_0022.c) remembers every entry; once loading has settled
 * the blood entries are captured and scaled from the captured originals (level 0 = exactly as the game).
 * RECOMP_VFX_LOG=1 prints the whole captured entry.  RECOMP_BLOOD=<0..3>, RECOMP_BLOOD_COUNT / _SIZE / _ALPHA = custom
 * multipliers (override the level). */
#define VX_ENT 0x184
#define VX_WORDS (VX_ENT / 4)
#define VX_MAX 1024                     /* blood + rain + every explosion definition of a level */
static struct { uint32_t va; uint32_t mgr; uint32_t tbl; int have; int blood; int weather; int expl; uint32_t hash; uint32_t orig[VX_WORDS]; } s_vx[VX_MAX];
/* The entry table may be reallocated while loading: an address is only used while the manager still points at the
 * table it was taken from. */
static int vx_alive(int e)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    return s_vx[e].mgr && *(const uint32_t *)(mem + s_vx[e].mgr + 4) == s_vx[e].tbl;
}
static int s_vx_n;
static uint64_t s_vx_last_ns;
static int s_blood_level = -1;
/* Recomp Settings "Blood duration": the particle life (+0x74) in seconds for every blood entry; 0 = the level's own. */
#define BLOOD_DUR_N 9
static const float k_blood_dur[BLOOD_DUR_N] = { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 8.0f, 10.0f };
static int s_bl_dur_idx = -1;
static void vx_dur_init(void);
/* One level = a set of multipliers. life = ParticleLife (+0x74, seconds; the pool size follows it), endsc = SizeEndScale,
 * fade = FadeOutStart (+0xF0, fraction of the life at which the fade begins: lower = slower fade), grav = acceleration
 * (+0xA0, along the particle space's Z axis; WorldAccel +0x170 is switched on so it pulls the drops down), 0 = leave. */
typedef struct { float cnt, size, alpha, endsc, life, fade, grav, vel; } BloodTune;
static BloodTune s_bl = { 1, 1, 1, 1, 1, 1, 0, 1 };
/* Recomp Settings "Blood style": 0 = Game (the amount levels above), 1 = Cloud (soft growing puff, see vx_apply) */
static int s_bl_style = -1;
static void vx_style_init(void)
{
    if (s_bl_style < 0) {
        const char *e = getenv("RECOMP_BLOOD_STYLE");
        s_bl_style = e ? (atoi(e) < 1 ? 0 : atoi(e) > 3 ? 3 : atoi(e) == 1 ? 0 : atoi(e)) : 2;
    }
}
static const struct { const char *name; float cnt, size, alpha, endsc, life, fade, grav, vel; } k_blood[4] = {
    { "Normal",  1.0f, 1.0f, 1.0f, 1.0f,  1.0f, 1.0f,   0.0f,  1.0f },
    { "More",    2.0f, 1.5f, 2.0f, 1.0f,  4.0f, 0.35f, -0.3f,  0.6f },
    { "Lots",    2.5f, 2.2f, 3.0f, 1.0f,  7.0f, 0.25f, -0.45f, 0.4f },
    { "Extreme", 3.0f, 3.0f, 4.5f, 1.0f, 10.0f, 0.15f, -0.6f,  0.3f },
};

static uint32_t vx_name_hash(const char *s)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    uint32_t h = 0xFFFFFFFFu;
    for (; *s; s++) {
        uint32_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z')
            c -= 0x20;
        h = (h >> 8) ^ *(const uint32_t *)(mem + 0x3248E8u + ((h ^ c) & 0xFFu) * 4u);
    }
    return ~h;
}

/* SCREEN-FX dirt: every particle emitter placement (emitter vtable +0xEC -> sub_001329A0 stores the 4x4 matrix at
 * emitter+0x70, translation at +0xA0) is checked against the particle definitions of explosions (explosion_defs.h,
 * generated from the level files). An explosion within RECOMP_SCREENFX_EXPLODE_DIST (default 14) of the camera
 * ([0x3E8D08]+0x90) throws dirt on the screen, the closer the stronger; one trigger per 1.5 s. */
#include "explosion_defs.h"
#include "vfx_names_all.h"
extern void recomp_screenfx_trigger(int kind, float strength);
static uint32_t s_ex_hash[2 * (sizeof k_explosion_defs / sizeof k_explosion_defs[0])];
static int s_ex_n = -1;

static int ex_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* the sorted name hashes of the explosion particle definitions (built once) */
static void ex_build(void)
{
    char path[200], *c;
    size_t i;
    if (s_ex_n >= 0)
        return;
    s_ex_n = 0;
    for (i = 0; i < sizeof k_explosion_defs / sizeof k_explosion_defs[0]; i++) {
        snprintf(path, sizeof path, "file:\\z:\\moh4\\data\\shared\\vfx\\%s", k_explosion_defs[i]);
        s_ex_hash[s_ex_n++] = vx_name_hash(path);
        for (c = path; *c; c++)
            if (*c == '\\')
                *c = '/';
        s_ex_hash[s_ex_n++] = vx_name_hash(path);
    }
    qsort(s_ex_hash, (size_t)s_ex_n, sizeof s_ex_hash[0], ex_cmp);
}

static int ex_is_explosion(uint32_t hash)
{
    ex_build();
    return bsearch(&hash, s_ex_hash, (size_t)s_ex_n, sizeof s_ex_hash[0], ex_cmp) != NULL;
}

static uint32_t g_fxpo = 0xA0u;   /* where the emitter keeps its world translation: +0xA0, or +0x60 for barrel blasts */
void game_fx_placed(uint32_t emitter)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    static float range = 14.0f;
    static DWORD last;
    static int logged, inited;
    uint32_t def, hash, cam;
    float dx, dy, dz, d;
    DWORD now;
    if (!inited) {
        const char *e = getenv("RECOMP_SCREENFX_EXPLODE_DIST");
        inited = 1;
        if (e && atof(e) > 0.0)
            range = (float)atof(e);
        ex_build();
        fprintf(stderr, "[SCREENFX] %d explosion definition hashes, range %.1f\n", s_ex_n, (double)range);
    }
    /* sub_001329A0 is a vtable slot shared by more than one class: only the particle emitter (vtable 0x310D20) has the
     * definition pointer at +0x1E0, and only guest addresses inside the 64 MB RAM windows may be dereferenced. */
#define FXP_OK(p) (((p) >= 0x10000u && (p) < 0x00800000u) || ((p) >= 0x80010000u && (p) < 0x83FF0000u))
    if (!FXP_OK(emitter) || *(const uint32_t *)(mem + emitter) != 0x310D20u)
        return;
    def = *(const uint32_t *)(mem + emitter + 0x1E0);
    if (!FXP_OK(def))
        return;
    hash = *(const uint32_t *)(mem + def + 0x100);
    {
        extern volatile int snow_map,snow_level;
        extern void winter_burst(float,float,float,int);
        static uint32_t snow_ids[10];
        if(snow_map && snow_level){
            if(!snow_ids[0]){
                static const char *names[]={"BOB2_Snow01","BOB_Snow01","RUS_Snow01","RUS_SnowMP01","RUS_SnowMP02"};
                for(int j=0;j<5;j++){
                    char path[180];
                    snprintf(path,sizeof path,"file:\\z:\\moh4\\data\\shared\\vfx\\definitions\\impacts\\%s.xdd",names[j]);
                    snow_ids[2*j]=vx_name_hash(path);
                    for(char *p=path;*p;p++) if(*p=='\\') *p='/';
                    snow_ids[2*j+1]=vx_name_hash(path);
                }
            }
            for(int j=0;j<10;j++) if(snow_ids[j]==hash){
                const float *v=(const float*)(mem+emitter+0xA0);
                winter_burst(v[0],v[1],v[2],1); break;
            }
        }
    }
    cam = lan_local_actor(*(const uint32_t *)(mem + 0x3E8D08u));
    if (!FXP_OK(cam))
        return;
    {   /* DISCOVERY LOG (RECOMP_XLIGHT_LOG=1): every particle definition placed within 45 m of the camera, once per definition, with its name from the
         * levels' own strings and whether the explosion list has it. A blast that gives no light shows up here as a definition marked "no". */
        static int on = -1;
        static uint32_t seen[600];
        static int nseen;
        if (on < 0) { const char *e = getenv("RECOMP_XLIGHT_LOG"); on = (e && atoi(e)) ? 1 : 0; }
        if (on > 0 && nseen < 600) {
            float ox = *(const float *)(mem + emitter + g_fxpo) - *(const float *)(mem + cam + 0x90);
            float oy = *(const float *)(mem + emitter + g_fxpo + 4) - *(const float *)(mem + cam + 0x94);
            float oz = *(const float *)(mem + emitter + g_fxpo + 8) - *(const float *)(mem + cam + 0x98);
            float od = sqrtf(ox * ox + oy * oy + oz * oz);
            if (od - od == 0.0f && od < 45.0f) {
                int i;
                for (i = 0; i < nseen; i++)
                    if (seen[i] == hash)
                        break;
                if (i == nseen) {
                    char nm[160];
                    size_t k;
                    nm[0] = 0;
                    seen[nseen++] = hash;
                    for (k = 0; k < sizeof k_vfx_names_all / sizeof k_vfx_names_all[0] && !nm[0]; k++) {
                        char path[260], *c;
                        int pass;
                        snprintf(path, sizeof path, "file:\\z:\\moh4\\data\\shared\\vfx\\%s", k_vfx_names_all[k]);
                        for (pass = 0; pass < 2 && !nm[0]; pass++) {
                            if (pass)
                                for (c = path; *c; c++)
                                    if (*c == '\\')
                                        *c = '/';
                            if (vx_name_hash(path) == hash)
                                snprintf(nm, sizeof nm, "%s", k_vfx_names_all[k]);
                        }
                    }
                    fprintf(stderr, "[XLIGHT] near emitter def %08X %s, %.1f m, in the explosion list: %s\n", hash, nm[0] ? nm : "(name unknown)", (double)od,
                            bsearch(&hash, s_ex_hash, (size_t)s_ex_n, sizeof s_ex_hash[0], ex_cmp) ? "yes" : "no");
                }
            }
        }
    }
    if (!bsearch(&hash, s_ex_hash, (size_t)s_ex_n, sizeof s_ex_hash[0], ex_cmp))
        return;
    {   /* EXPLOSION LIGHT: a warm light at the explosion, for the AO passes (nv2a_gpu.c psxl); the position goes as an offset from the camera. Its own dedupe is in the GPU side (one explosion = several emitters) */
        extern void nv2a_gpu_xl_add(const float *pos, float r, float g, float b, float radius, float life, float peak);
        float rel[3], ap[3], rl;
        static int xlog;
        ap[0] = *(const float *)(mem + emitter + g_fxpo);
        ap[1] = *(const float *)(mem + emitter + g_fxpo + 4);
        ap[2] = *(const float *)(mem + emitter + g_fxpo + 8);
        rel[0] = ap[0] - *(const float *)(mem + cam + 0x90);
        rel[1] = ap[1] - *(const float *)(mem + cam + 0x94);
        rel[2] = ap[2] - *(const float *)(mem + cam + 0x98);
        rl = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
        if (rl - rl == 0.0f && rl < 60.0f && !(fabsf(ap[0]) < 2.0f && fabsf(ap[1]) < 2.0f && fabsf(ap[2]) < 2.0f)) {   /* beyond that it cannot reach a visible surface and would only take a slot; the pool at the origin is no explosion */
            { extern volatile int snow_level,snow_map;
              extern void winter_burst(float,float,float,int);
              static DWORD lastBurst;
              DWORD tick=GetTickCount();
              if(snow_level && snow_map && rl<32 && tick-lastBurst>115){
                  lastBurst=tick; winter_burst(ap[0],ap[1],ap[2],3);
              }
            }
            nv2a_gpu_xl_add(ap, 1.0f, 0.52f, 0.20f, 15.0f, 1.4f, 3.5f);
            if (xlog < 300) {
                xlog++;
                fprintf(stderr, "[XLIGHT] t=%lu explosion light: def %08X, %.1f m from the camera (offset %.1f %.1f %.1f) at %.1f %.1f %.1f, cam+0x90 %.1f %.1f %.1f\n", (unsigned long)GetTickCount(), hash, (double)rl, (double)rel[0], (double)rel[1], (double)rel[2],
                        (double)ap[0], (double)ap[1], (double)ap[2], (double)*(const float *)(mem + cam + 0x90), (double)*(const float *)(mem + cam + 0x94), (double)*(const float *)(mem + cam + 0x98));
            }
        }
    }
    now = GetTickCount();
    if (now - last < 1500)
        return;
    dx = *(const float *)(mem + emitter + g_fxpo) - *(const float *)(mem + cam + 0x90);
    dy = *(const float *)(mem + emitter + g_fxpo + 4) - *(const float *)(mem + cam + 0x94);
    dz = *(const float *)(mem + emitter + g_fxpo + 8) - *(const float *)(mem + cam + 0x98);
    d = sqrtf(dx * dx + dy * dy + dz * dz);
    if (logged < 30) {
        logged++;
        fprintf(stderr, "[SCREENFX] explosion emitter (def %08X) distance %.1f (range %.1f)\n", hash, (double)d, (double)range);
    }
    if (!(d < range))
        return;
    last = now;
    recomp_screenfx_trigger(1, 1.0f - d / range);
}

/* EXPLOSION LIGHT, second source: sub_00088880 is the game's one "build an explosion" function (it reads Damage and BlastRadius from the
 * definition, then sub_00183050 makes the blast). Its argument is a pointer to a 4x4 matrix whose row 3 (+0x30) is the position. Grenades,
 * and whatever else goes through it (the log says which: "[XLIGHT] explode call"), get the same light as the emitters above; one explosion
 * that gives both is merged by the dedupe in nv2a_gpu_xl_add. */
void game_explode_enter(uint32_t self, uint32_t mtx)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    extern void nv2a_gpu_xl_add(const float *pos, float r, float g, float b, float radius, float life, float peak);
    static int logged;
    uint32_t cam;
    float rel[3], ap[3], rl;
    if (!FXP_OK(mtx)) {
        if (logged < 40) {
            logged++;
            fprintf(stderr, "[XLIGHT] explode call: self %08X, no matrix (arg %08X)\n", self, mtx);
        }
        return;
    }
    cam = *(const uint32_t *)(mem + 0x3E8D08u);
    if (!FXP_OK(cam))
        return;
    ap[0] = *(const float *)(mem + mtx + 0x30); ap[1] = *(const float *)(mem + mtx + 0x34); ap[2] = *(const float *)(mem + mtx + 0x38);
    rel[0] = ap[0] - *(const float *)(mem + cam + 0x90);
    rel[1] = ap[1] - *(const float *)(mem + cam + 0x94);
    rel[2] = ap[2] - *(const float *)(mem + cam + 0x98);
    rl = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
    if (logged < 40) {
        logged++;
        fprintf(stderr, "[XLIGHT] t=%lu explode call: self %08X, matrix %08X, %.1f m from the camera (offset %.1f %.1f %.1f)\n", (unsigned long)GetTickCount(), self, mtx, (double)rl, (double)rel[0], (double)rel[1], (double)rel[2]);
    }
    if (rl - rl == 0.0f && rl < 120.0f)
        nv2a_gpu_xl_add(ap, 1.0f, 0.52f, 0.20f, 15.0f, 1.4f, 3.5f);
}

/* SPAWN GUARD (recomp_0006.c, sub_00038B70 at 0x38C5E): a spawner's new soldier that has no vtable is dropped instead of called through. */
void game_spawn_guard_log(uint32_t ent, uint32_t team_arg)
{
    static int said;
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    extern void game_keep_pool_full(void);
    game_keep_pool_full();
    if (said++ < 20) {
        int i, hit = -1;
        fprintf(stderr, "[SPAWNGUARD] new entity %08X has no vtable (team arg %u): spawn dropped\n", (unsigned)ent, (unsigned)team_arg);
        if (!(((ent) >= 0x80010000u && (ent) < 0x83FF0000u)))
            return;
        for (i = 0; i < 0x100; i += 4)
            if (*(const uint32_t *)(mem + ent + (uint32_t)i) == 0x9060F113u && hit < 0)
                hit = i;
        fprintf(stderr, "[SPAWNGUARD]   0x9060F113 at entity offset %d; first 0x100 bytes:", hit);
        for (i = 0; i < 0x100; i += 4)
            fprintf(stderr, "%s%X", (i % 32) ? " " : "\n[SPAWNGUARD]   ", (unsigned)*(const uint32_t *)(mem + ent + (uint32_t)i));
        fprintf(stderr, "\n");
    }
}

/* EXPLOSION LIGHT, third source: sub_00183050 (thiscall, 6 call sites) is the blast-event creator every explosion type ends in (barrels,
 * shells, all grenades). The struct that sub_000905F0 fills keeps a vec3 at +0x10..+0x18; the log prints each distinct caller once so the
 * real layout can be checked against the explosions the player sets off. */
void game_blast_enter(uint32_t self, uint32_t ret)
{
    { extern void air_strike_blast(uint32_t self); air_strike_blast(self); }   /* airstrike.c: our bombs' blasts are wider */
    { extern void blast_gore(uint32_t self); blast_gore(self); }               /* blast_gore.c: who was in reach */
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    extern void nv2a_gpu_xl_add(const float *pos, float r, float g, float b, float radius, float life, float peak);
    static int logged;
    static uint32_t seen[16];
    static int nseen;
    uint32_t cam;
    float ap[3], rel[3], rl;
    int i, fresh = 1;
    if (!FXP_OK(self))
        return;
    cam = *(const uint32_t *)(mem + 0x3E8D08u);
    if (!FXP_OK(cam))
        return;
    ap[0] = *(const float *)(mem + self + 0x10); ap[1] = *(const float *)(mem + self + 0x14); ap[2] = *(const float *)(mem + self + 0x18);
    rel[0] = ap[0] - *(const float *)(mem + cam + 0x90);
    rel[1] = ap[1] - *(const float *)(mem + cam + 0x94);
    rel[2] = ap[2] - *(const float *)(mem + cam + 0x98);
    rl = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
    for (i = 0; i < nseen; i++)
        if (seen[i] == ret) fresh = 0;
    if (fresh && nseen < 16)
        seen[nseen++] = ret;
    if (logged < 500 && (rl < 90.0f || fresh)) {
        logged++;
        fprintf(stderr, "[XLIGHT] t=%lu blast call: ret %08X self %08X pos %.1f %.1f %.1f (%.1f m from the camera) f30 %.2f f34 %.2f\n", (unsigned long)GetTickCount(), ret, self, (double)ap[0], (double)ap[1], (double)ap[2], (double)rl,
                (double)*(const float *)(mem + self + 0x30), (double)*(const float *)(mem + self + 0x34));
    }
    if (rl - rl == 0.0f && rl < 60.0f && rl > 0.5f && *(const float *)(mem + self + 0x34) > 0.0f)
        nv2a_gpu_xl_add(ap, 1.0f, 0.52f, 0.20f, 15.0f, 1.4f, 3.5f);
}

/* SCREEN-FX rain: raindrops on the view while the player is out in the rain. The rain is a particle emitter built from a
 * weather prefab (weather_defs.h: St. Nazaire "STN_rain01" / "STN_weather01..04", generated from the level files; the
 * Battle of the Bulge ones are snow and the desert ones dust, both left out). Every emitter created (game_vfx_spawn, the
 * hook at the top of sub_000B8250) whose definition hash is in that set is remembered; game_rain_poll() (about every
 * 100 ms from draw_poll) re-validates them (address window, definition pointer, name hash still the weather one) and
 * keeps the raindrops going while at least one is alive. The WeatherExteriorTrigger volumes presumably create / remove
 * that emitter when the player goes in / out of a building: whatever the real switch is, the log line
 * "[SCREENFX] rain: ..." (every 5 s while a weather emitter is tracked) shows what we see.
 * RECOMP_SCREEN_RAIN_DIST=<m> adds a distance test (emitter to camera), RECOMP_SCREEN_RAIN_FORCE=1 = always raining,
 * RECOMP_SCREEN_RAIN=0..3 the amount. First 200 distinct emitter definition hashes are logged as "[SCREENFX] emitter def". */
#include "weather_defs.h"
extern void recomp_screenfx_rain(float strength);
extern int recomp_screenfx_rain_on(void);
extern int recomp_screenfx_get(int kind);
static uint32_t s_wx_hash[2 * (sizeof k_weather_defs / sizeof k_weather_defs[0])];
static uint32_t s_wx_rain_hash[2];          /* STN_rain01 only (both path spellings): the one definition that is real rain. The weather01..03 / 04 sheets are mist; level 1_2 creates one and has no rain */
static int s_wx_n = -1;
#define WX_MAX 24
static struct { uint32_t em, hash; } s_wx[WX_MAX];
static int s_wx_cnt;
static DWORD s_wx_last_log;
static float s_wx_dist = -1.0f;

static void wx_init(void)
{
    char path[200], *c;
    const char *e;
    size_t i;
    s_wx_n = 0;
    for (i = 0; i < sizeof k_weather_defs / sizeof k_weather_defs[0]; i++) {
        snprintf(path, sizeof path, "file:\\z:\\moh4\\data\\shared\\vfx\\%s", k_weather_defs[i]);
        s_wx_hash[s_wx_n++] = vx_name_hash(path);
        if (i == 0)
            s_wx_rain_hash[0] = s_wx_hash[s_wx_n - 1];
        for (c = path; *c; c++)
            if (*c == '\\')
                *c = '/';
        s_wx_hash[s_wx_n++] = vx_name_hash(path);
        if (i == 0)
            s_wx_rain_hash[1] = s_wx_hash[s_wx_n - 1];
    }
    qsort(s_wx_hash, (size_t)s_wx_n, sizeof s_wx_hash[0], ex_cmp);
    e = getenv("RECOMP_SCREEN_RAIN_DIST");
    if (e && atof(e) > 0.0)
        s_wx_dist = (float)atof(e);
    fprintf(stderr, "[SCREENFX] %d weather definition hashes, rain distance test %s\n", s_wx_n, s_wx_dist > 0.0f ? "on" : "off");
}

static unsigned s_wx_spawns;                /* weather emitters created since the log started (summary line) */
/* The game's own rain (Recomp Settings: Rain amount / size / speed, 0..3 each). The definitions are rewritten at
 * capture time (vx_apply_weather), before the weather emitters are created, so their pools are sized from the amount in
 * force then; s_wr_cap = that amount once emitters exist: a live change may lower the amount, never raise it above the cap
 * (the pool would overflow). A raise takes effect from the next level load. */
static int s_wr_lv[3] = { -1, -1, -1 };
static float s_wr_applied = 1.0f;
static float s_wr_cap;

static void wx_reset(void)
{
    memset(s_wx, 0, sizeof s_wx);
    s_wx_cnt = 0;
    s_wr_cap = 0.0f;
}

static int wx_is_weather(uint32_t hash)
{
    if (s_wx_n < 0)
        wx_init();
    return bsearch(&hash, s_wx_hash, (size_t)s_wx_n, sizeof s_wx_hash[0], ex_cmp) != NULL;
}

/* called for every particle emitter that is created (emitter = this of sub_000B8250, hash = its definition's name hash) */
static struct { uint32_t em, hash; } snow_fire[256];
volatile float snow_heat;
static void snow_fire_track(uint32_t em,uint32_t hash)
{
    static uint32_t ids[256];
    static int count, cursor;
    if(!count) {
        for(size_t i=0;i<sizeof k_vfx_names_all/sizeof *k_vfx_names_all && count<254;i++){
            char path[256];
            const char *s=k_vfx_names_all[i];
            if(!(strstr(s,"Fire") || strstr(s,"fire") || strstr(s,"Flame"))) continue;
            if(strstr(s,"Smoke") || strstr(s,"smoke") || strstr(s,"Ball") || strstr(s,"ball") || strstr(s,"TEST")) continue;
            snprintf(path,sizeof path,"file:\\z:\\moh4\\data\\shared\\vfx\\%s",s);
            ids[count++]=vx_name_hash(path);
            for(char *p=path;*p;p++) if(*p=='\\') *p='/';
            ids[count++]=vx_name_hash(path);
        }
    }
    for(int j=0;j<count;j++) if(hash==ids[j]){
        int slot=cursor++ & 255;
        snow_fire[slot].em=em; snow_fire[slot].hash=hash;
        break;
    }
}
static void snow_fire_poll(const uint8_t *mem) {
    extern volatile int snow_map,snow_level;
    float heat=0;
    uint32_t cam=*(const uint32_t*)(mem+0x3E8D08u);
    if(snow_map && snow_level && FXP_OK(cam)) for(int i=0;i<256;i++){
        uint32_t em=snow_fire[i].em;
        if(!FXP_OK(em)) continue;
        uint32_t def=*(const uint32_t*)(mem+em+0x1E0);
        if(!FXP_OK(def) || *(const uint32_t*)(mem+def+0x100)!=snow_fire[i].hash ||
            !(mem[em+0x20C]&1)) continue;
        /* Static flames can have an unpopulated weather anchor. */
        for(int off=0x60;off<=0xA0;off+=0x40){
            float d=0, norm=0;
            for(int j=0;j<3;j++){
                float x=*(const float*)(mem+em+off+j*4);
                float a=x-*(const float*)(mem+cam+0x90+j*4);
                d+=a*a; norm+=x*x;
            }
            if(norm>.001f && d<49) heat=fmaxf(heat,fminf(1,(7-sqrtf(d))*.22f));
        }
    }
    snow_heat=heat;
}
static void wx_spawned(uint32_t emitter, uint32_t hash)
{
    static uint32_t seen[200];
    static int nseen;
    int i, free_slot = -1;
    if (s_wx_n < 0)
        wx_init();
    if (nseen < 200) {
        for (i = 0; i < nseen; i++)
            if (seen[i] == hash)
                break;
        if (i == nseen) {
            seen[nseen++] = hash;
            fprintf(stderr, "[SCREENFX] emitter def %08X%s\n", hash, bsearch(&hash, s_wx_hash, (size_t)s_wx_n, sizeof s_wx_hash[0], ex_cmp) ? " (WEATHER)" : "");
        }
    }
    if (!bsearch(&hash, s_wx_hash, (size_t)s_wx_n, sizeof s_wx_hash[0], ex_cmp))
        return;
    s_wx_spawns++;
    if (s_wr_cap <= 0.0f)                   /* the first weather emitter of this level (rain or mist): the pools are sized now */
        s_wr_cap = s_wr_applied;
    if (hash != s_wx_rain_hash[0] && hash != s_wx_rain_hash[1]) {   /* mist sheets are not rain: no drops on the screen, the weapon or the world */
        static unsigned mist;
        if (mist++ < 4)
            fprintf(stderr, "[SCREENFX] weather sheet %08X created at %08X: not rain, ignored\n", hash, emitter);
        return;
    }
    for (i = 0; i < WX_MAX; i++) {
        if (s_wx[i].em == emitter) {
            s_wx[i].hash = hash;
            return;
        }
        if (!s_wx[i].em && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        free_slot = s_wx_cnt++ % WX_MAX;
    s_wx[free_slot].em = emitter;
    s_wx[free_slot].hash = hash;
    if (s_wx_spawns <= 30)                 /* the rest only counts (the 5 s summary line): short-lived rain emitters would flood the log */
        fprintf(stderr, "[SCREENFX] weather emitter created: %08X def %08X (slot %d)\n", emitter, hash, free_slot);
}

/* 1 while a menu / the pause screen is up (the byte mkb.ini calls menu_flag, 0x378964 == 1); read by the screen-effects
 * thread, which then draws nothing */
static int wx_menu_up(void)
{
    const volatile uint8_t *mem = (const volatile uint8_t *)(uintptr_t)g_xbox_mem_offset;
    return mem[0x378964u] == 1;
}

int recomp_menu_up(void)
{
    return wx_menu_up();
}

/* End (or Pause) = dump the weather emitters' structs: press it once outdoors and once indoors and compare the lines
 * (which byte flips tells the game's own indoor / outdoor switch). */
static void wx_dump(void)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    static unsigned n;
    int i, o;
    n++;
    fprintf(stderr, "[WXDUMP] #%u t=%u menu=%d\n", n, (unsigned)(GetTickCount64() / 1000), wx_menu_up());
    for (i = 0; i < WX_MAX; i++) {
        uint32_t em = s_wx[i].em;
        if (!em || !FXP_OK(em))
            continue;
        for (o = 0; o < 0x220; o += 16)
            fprintf(stderr, "[WXDUMP] #%u slot %d em %08X +%03X: %08X %08X %08X %08X\n", n, i, em, o,
                    *(const uint32_t *)(mem + em + o), *(const uint32_t *)(mem + em + o + 4),
                    *(const uint32_t *)(mem + em + o + 8), *(const uint32_t *)(mem + em + o + 12));
    }
}

int game_rain_on_get(void);
/* Every frame while there is water on the lens: the player's motion for the drops (lens_water.c): speed forward / sideways, how fast the view turns
 * right and looks up. The camera is the main view's matrix (columns = camera right, up, forward in world axes; world Z is up). */
static void lens_motion_poll(void)
{
    extern int lens_water_active(void);
    extern void lens_water_motion(float fwd, float strafe, float turn_right, float look_up);
    static double t0;
    static float px, py, fx, fy, fz, vf, vs, turn, look;
    static int have;
    uint32_t p, pc;
    double now;
    float dt, m[16], f[3], vx, vy, fl;
    int i;
    if (!lens_water_active() || !s_fc_main) {
        have = 0;
        return;
    }
    p = GUEST32(s_fc_main + 0xE4);
    pc = game_pc_get();
    if (!p || pc < 0x80000000u || guest_f(p + 0xC0) < 0.3f) {
        have = 0;
        lens_water_motion(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }
    now = fov_now_ms();
    dt = (float)((now - t0) * 0.001);
    t0 = now;
    for (i = 0; i < 16; i++)
        m[i] = guest_f(p + 0xD0u + 4u * (uint32_t)i);
    /* the player's own yaw (pc + 0x110, as the auto lean uses it): right = (cos, sin), forward = (-sin, cos); a left turn raises it */
    f[2] = m[10];
    fl = guest_f(pc + 0x110u);
    if (have && dt > 0.001f && dt < 0.1f) {
        float x = guest_f(pc + 0x90u), y = guest_f(pc + 0x94u), k = 1.0f - expf(-dt / 0.06f), dyaw = fl - fx, c = cosf(fl), s = sinf(fl);
        vx = (x - px) / dt;
        vy = (y - py) / dt;
        if (sqrtf(vx * vx + vy * vy) > 15.0f)
            vx = vy = 0.0f;                                 /* a teleport */
        vf += (-vx * s + vy * c - vf) * k;
        vs += (vx * c + vy * s - vs) * k;
        while (dyaw > 3.14159265f) dyaw -= 6.2831853f;
        while (dyaw < -3.14159265f) dyaw += 6.2831853f;
        turn += (-dyaw / dt - turn) * k;
        look += ((f[2] - fz) / dt - look) * k;              /* the camera's forward z rises as it looks up */
        if (fabsf(turn) > 40.0f) turn = 0.0f;
        if (fabsf(look) > 40.0f) look = 0.0f;
        lens_water_motion(vf, vs, turn, look);
    } else {
        vf = vs = turn = look = 0.0f;
    }
    px = guest_f(pc + 0x90u);
    py = guest_f(pc + 0x94u);
    fx = fl; fz = f[2];
    have = 1;
    (void)fy;
}

void game_rain_poll(void)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    static DWORD last;
    static int was = -1, force = -1, registered, keydown;
    static uint8_t pf[WX_MAX][2];
    static float page[WX_MAX];
    static unsigned nchg;
    DWORD now = GetTickCount();
    int i, tracked = 0, alive = 0, active = 0, on;
    float nearest = 1e30f;
    uint32_t cam;
    {
        int k = game_dev_keys() && ((GetAsyncKeyState(VK_END) | GetAsyncKeyState(VK_PAUSE)) & 0x8000) != 0;
        if (k && !keydown)
            wx_dump();
        keydown = k;
    }
    lens_motion_poll();
    if (!registered) {
        extern void recomp_screenfx_set_menu_cb(int (*cb)(void));
        recomp_screenfx_set_menu_cb(wx_menu_up);
        registered = 1;
    }
    if (now - last < 100)
        return;
    last = now;
    snow_fire_poll(mem);
    if (force < 0) {
        const char *e = getenv("RECOMP_SCREEN_RAIN_FORCE");
        force = e && *e == '1';
    }
    if (force) {                           /* drops are made by screen_fx itself, nothing to track */
        recomp_screenfx_rain(1.0f);
        return;
    }
    if (s_wx_n < 0)
        wx_init();
    if ((recomp_screenfx_get(2) <= 0 && game_weapondirt_get(2) <= 0) || !game_rain_on_get()) {   /* the weapon (and the soldiers and the world) get wet even with Screen rain off */
        if (was != 0)
            recomp_screenfx_rain(0.0f);
        was = 0;
        return;
    }
    cam = lan_local_actor(*(const uint32_t *)(mem + 0x3E8D08u));
    for (i = 0; i < WX_MAX; i++) {
        uint32_t em = s_wx[i].em, def;
        if (!em)
            continue;
        tracked++;
        if (!FXP_OK(em))
            continue;
        def = *(const uint32_t *)(mem + em + 0x1E0);
        if (!FXP_OK(def) || *(const uint32_t *)(mem + def + 0x100) != s_wx[i].hash) {
            s_wx[i].em = 0;                /* gone (freed / reused for something else) */
            continue;
        }
        alive++;
        {   /* +0x20C bit 0 = the emitter is running (sub_000B7D30 skips its whole update while it is clear) */
            uint8_t b0 = mem[em + 0x20C], b1 = mem[em + 0x20D];
            if (b0 != pf[i][0] || b1 != pf[i][1]) {
                if (nchg++ < 80)
                    fprintf(stderr, "[SCREENFX] weather emitter %08X flags 20C %02X->%02X 20D %02X->%02X t=%u\n", em, pf[i][0], b0,
                            pf[i][1], b1, (unsigned)(GetTickCount64() / 1000));
                pf[i][0] = b0;
                pf[i][1] = b1;
            }
            if (b0 & 1)
                active++;
        }
        if (FXP_OK(cam)) {
            float dx = *(const float *)(mem + em + 0xA0) - *(const float *)(mem + cam + 0x90);
            float dy = *(const float *)(mem + em + 0xA4) - *(const float *)(mem + cam + 0x94);
            float dz = *(const float *)(mem + em + 0xA8) - *(const float *)(mem + cam + 0x98);
            float d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (d == d && d < nearest)
                nearest = d;
        }
    }
    on = active > 0 && (s_wx_dist <= 0.0f || nearest < s_wx_dist);
    recomp_screenfx_rain(on ? 1.0f : 0.0f);
    if (on != was || (tracked && now - s_wx_last_log > 5000)) {
        char age[WX_MAX * 14];
        int len = 0;
        age[0] = 0;
        for (i = 0; i < WX_MAX && len < (int)sizeof age - 16; i++) {      /* does the emitter's clock (+0x1F0) still run? */
            uint32_t em = s_wx[i].em;
            float a;
            if (!em || !FXP_OK(em))
                continue;
            memcpy(&a, mem + em + 0x1F0, 4);
            len += snprintf(age + len, sizeof age - (size_t)len, " %.2f(+%.2f)", (double)a, (double)(a - page[i]));
            page[i] = a;
        }
        s_wx_last_log = now;
        fprintf(stderr, "[SCREENFX] rain: %s (tracked %d, alive %d, running %d, nearest %.1f m, created so far %u, clocks%s)\n",
                on ? "ON" : "off", tracked, alive, active, nearest < 1e29f ? (double)nearest : -1.0, s_wx_spawns, age);
    }
    was = on;
}

/* ---- the game's own rain: Rain amount / Rain size / Rain speed ----
 * Fields of the weather particle definitions (same entry layout as blood): +0x70 EmitRate, +0x2C/+0x30 AlphaStart,
 * +0xC0..+0xCC sizes, +0xA4..+0xB8 velocity min/max, +0x98..+0xA0 acceleration. Life (+0x74) is never touched. */
static void vx_apply(void);
static float vx_f(uint32_t w);
static uint32_t vx_w(float f);
static const float k_wr_amount[4] = { 0.4f, 1.0f, 2.0f, 3.0f };
static const float k_wr_alpha[4]  = { 0.75f, 1.0f, 1.3f, 1.6f };
static const float k_wr_size[4]   = { 0.6f, 1.0f, 1.5f, 2.2f };
static const float k_wr_speed[4]  = { 0.6f, 1.0f, 1.5f, 2.2f };
static const char *const k_wr_name[3][4] = {
    { "Light", "Normal", "Heavy", "Storm" }, { "Small", "Normal", "Large", "Huge" }, { "Slow", "Normal", "Fast", "Very fast" } };

static void wr_init(void)
{
    static const char *const k_env[3] = { "RECOMP_RAIN_AMOUNT", "RECOMP_RAIN_SIZE", "RECOMP_RAIN_SPEED" };
    int i;
    for (i = 0; i < 3; i++)
        if (s_wr_lv[i] < 0) {
            const char *e = getenv(k_env[i]);
            s_wr_lv[i] = e && *e ? (atoi(e) < 0 ? 0 : atoi(e) > 3 ? 3 : atoi(e)) : 1;
        }
}

int game_rain_cfg_get(int which)
{
    wr_init();
    return s_wr_lv[which < 0 ? 0 : which > 2 ? 2 : which];
}

void game_rain_cfg_set(int which, int lv)
{
    wr_init();
    s_wr_lv[which < 0 ? 0 : which > 2 ? 2 : which] = lv < 0 ? 0 : lv > 3 ? 3 : lv;
    vx_apply();
}

const char *game_rain_cfg_name(int which, int lv)
{
    return k_wr_name[which < 0 ? 0 : which > 2 ? 2 : which][lv < 0 ? 0 : lv > 3 ? 3 : lv];
}

/* 1 while the amount asked for is above what this level's rain pools can take (it applies at the next level load) */
int game_rain_cfg_pending(void)
{
    wr_init();
    return s_wr_cap > 0.0f && k_wr_amount[s_wr_lv[0]] > s_wr_cap + 0.001f;
}

/* Recomp Settings "Rain" (default Off). Off makes the game's own rain invisible: the alpha of the weather
 * definitions goes to 0, while the emitters and their pools stay as they are, so turning it on is live. The
 * screen raindrops stop too (game_rain_poll). RECOMP_RAIN=1 turns it on at start-up (the settings file sets it). */
static int s_rain_on = -1;
static void rain_master_init(void)
{
    if (s_rain_on < 0) {
        const char *e = getenv("RECOMP_RAIN");
        s_rain_on = e && *e == '1';
    }
}
int game_rain_on_get(void)
{
    rain_master_init();
    return s_rain_on;
}
void game_rain_on_set(int on)
{
    rain_master_init();
    s_rain_on = on ? 1 : 0;
    vx_apply();
}

static void vx_apply_weather(int e)
{
    uint8_t *mem = (uint8_t *)(uintptr_t)g_xbox_mem_offset;
    uint32_t *p = (uint32_t *)(mem + s_vx[e].va);
    const uint32_t *o = s_vx[e].orig;
    static const uint32_t k_size[4] = { 0xC0, 0xC4, 0xC8, 0xCC };
    float am, al, sz, sp;
    int k, c, orate;
    wr_init();
    am = k_wr_amount[s_wr_lv[0]];
    if (s_wr_cap > 0.0f && am > s_wr_cap)
        am = s_wr_cap;
    al = k_wr_alpha[s_wr_lv[0]];
    if (!game_rain_on_get())
        al = 0.0f;                      /* Rain is Off: the drops are made but not drawn */
    sz = k_wr_size[s_wr_lv[1]];
    sp = k_wr_speed[s_wr_lv[2]];
    s_wr_applied = am;
    orate = (int)o[0x70 / 4];
    c = (int)((float)orate * am + 0.5f);
    p[0x70 / 4] = (uint32_t)(c < 1 ? 1 : c > 400 ? 400 : c);
    for (k = 0; k < 4; k++)
        p[k_size[k] / 4] = vx_w(vx_f(o[k_size[k] / 4]) * sz);
    for (k = 0x2C; k <= 0x30; k += 4) {
        int a = (int)o[k / 4];
        if (a > 0 && a <= 255) {
            a = (int)((float)a * al + 0.5f);
            p[k / 4] = (uint32_t)(a > 255 ? 255 : a);
        }
    }
    for (k = 0xA4; k <= 0xB8; k += 4)
        p[k / 4] = vx_w(vx_f(o[k / 4]) * sp);
    for (k = 0x98; k <= 0xA0; k += 4)
        p[k / 4] = vx_w(vx_f(o[k / 4]) * sp);
}

/* Recomp Settings "Explosion size": the particle definitions of every explosion (grenades, rockets and tank shells, barrels,
 * fuel tanks, demolition charges, AA guns: explosion_defs.h) are rewritten from the captured originals, like the blood and
 * the rain: the four size floats (+0xC0..+0xCC) and the six velocity floats (+0xA4..+0xB8) times the level's factor, so the
 * fireball, the smoke and the flying debris all grow together. The emit count and the life stay as the game made them (the
 * particle pool is sized from them). A change reaches the next explosion; nothing runs per frame. Level 0 = the game's own.
 * The damage and the blast radius of the game are NOT touched. RECOMP_EXPLOSION_SIZE=0..4 */
static const float k_ex_size[5] = { 1.0f, 1.5f, 2.0f, 3.0f, 4.0f };
static const char *const k_ex_name[5] = { "Normal", "x1.5", "x2", "x3", "x4" };
static int s_ex_lv = -1;
extern volatile unsigned g_as_boom_until;   /* airstrike.c: GetTickCount() until which the air strike's bursts are 8x */

static void ex_level_init(void)
{
    const char *e;
    if (s_ex_lv >= 0)
        return;
    e = getenv("RECOMP_EXPLOSION_SIZE");
    s_ex_lv = e && e[0] ? atoi(e) : 0;
    s_ex_lv = s_ex_lv < 0 ? 0 : s_ex_lv > 4 ? 4 : s_ex_lv;
}

/* Finding the late smoke of an air strike (a test aid, only with env vars set). A "long" definition = any particle definition that is not blood or
 * rain and lives 1 s or more (explosions included). RECOMP_AS_KILL=DD4A462D,5F1AD1FC (hex hashes) and RECOMP_AS_KILLQ=1..4 (the n-th quarter
 * of the long list, RECOMP_AS_KILLQ=0 or 5 = all of it) make those definitions draw nothing while the 8x window is open. */
static int as_long_def(int e)
{
    float life;
    if (!s_vx[e].have || s_vx[e].blood || s_vx[e].weather)
        return 0;
    memcpy(&life, &s_vx[e].orig[0x74 / 4], 4);
    return life >= 1.0f;
}

static int as_killed(int e)
{
    static uint32_t kill[16];
    static int kn = -1, kq = -1;
    int i;
    if (kn < 0) {
        const char *s = getenv("RECOMP_AS_KILL"), *q = getenv("RECOMP_AS_KILLQ");
        kn = 0;
        kq = q && *q ? atoi(q) : -1;
        while (s && *s && kn < 16) {
            char *end;
            unsigned long v = strtoul(s, &end, 16);
            if (end == s) { s++; continue; }
            kill[kn++] = (uint32_t)v;
            s = end;
        }
    }
    if ((int)(g_as_boom_until - GetTickCount()) <= 0)
        return 0;
    for (i = 0; i < kn; i++)
        if (kill[i] == s_vx[e].hash)
            return 1;
    {
        static int ra = -2, rb;
        if (ra == -2) {                                 /* RECOMP_AS_KILLR=a-b: the long definitions numbered a..b (from 0, in list order) */
            const char *r = getenv("RECOMP_AS_KILLR");
            ra = -1; rb = -1;
            if (r && sscanf(r, "%d-%d", &ra, &rb) != 2) { ra = -1; rb = -1; }
        }
        if (ra >= 0 && as_long_def(e)) {
            int ord = 0, j;
            for (j = 0; j < e; j++)
                if (as_long_def(j))
                    ord++;
            if (ord >= ra && ord <= rb)
                return 1;
        }
    }
    if (kq >= 0 && as_long_def(e)) {
        int n = 0, tot = 0, ord = 0, j;
        for (j = 0; j < s_vx_n; j++)
            if (as_long_def(j)) {
                if (j < e) ord++;
                tot++;
            }
        (void)n;
        if (kq == 0 || kq > 4)
            return 1;
        return ord * 4 / (tot ? tot : 1) == kq - 1;
    }
    return 0;
}

static void vx_apply_explosion(int e)
{
    uint8_t *mem = (uint8_t *)(uintptr_t)g_xbox_mem_offset;
    uint32_t *p = (uint32_t *)(mem + s_vx[e].va);
    const uint32_t *o = s_vx[e].orig;
    float k;
    int i;
    ex_level_init();
    k = k_ex_size[s_ex_lv];
    if ((int)(g_as_boom_until - GetTickCount()) > 0) { /* an air strike is dropping: its bursts are 8x, whatever the row says */
        extern float game_asblast_factor(void);
        k = game_asblast_factor();
        if (as_killed(e))
            k = 0.0f;
    }
    for (i = 0xC0; i <= 0xCC; i += 4)
        p[i / 4] = vx_w(vx_f(o[i / 4]) * k);
    for (i = 0xA4; i <= 0xB8; i += 4)
        p[i / 4] = vx_w(vx_f(o[i / 4]) * k);
}

/* Recomp Settings "Blood colour": 0 = the game's own, 1 = crimson (default), 2 = dark red, 3 = custom (hue / saturation / brightness). */
#define BLOOD_COL_N 4
static int s_blood_col = 1;
static int s_blood_hue = 350, s_blood_sat = 95, s_blood_bright = 55;      /* own colour: degrees, %, % */
static int vx_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}
static int vx_wrap360(int h)
{
    return ((h % 360) + 360) % 360;
}
/* hue in degrees, saturation and brightness in percent -> RGB 0..255 */
static void vx_hsv_rgb(int h, int s, int v, int rgb[3])
{
    float sat = (float)vx_clamp(s, 0, 100) / 100.0f, val = (float)vx_clamp(v, 0, 100) * 2.55f;
    float hf = (float)vx_wrap360(h) / 60.0f, f = hf - (float)(int)hf;
    float p = val * (1.0f - sat), q = val * (1.0f - sat * f), t = val * (1.0f - sat * (1.0f - f));
    float c[3];
    int k;

    switch ((int)hf) {
    case 0:  c[0] = val; c[1] = t;   c[2] = p;   break;
    case 1:  c[0] = q;   c[1] = val; c[2] = p;   break;
    case 2:  c[0] = p;   c[1] = val; c[2] = t;   break;
    case 3:  c[0] = p;   c[1] = q;   c[2] = val; break;
    case 4:  c[0] = t;   c[1] = p;   c[2] = val; break;
    default: c[0] = val; c[1] = p;   c[2] = q;   break;
    }
    for (k = 0; k < 3; k++)
        rgb[k] = vx_clamp((int)(c[k] + 0.5f), 0, 255);
}
static void vx_color_env(void)
{
    const char *c = getenv("RECOMP_BLOOD_COLOR"), *h = getenv("RECOMP_BLOOD_HUE");
    const char *s = getenv("RECOMP_BLOOD_SAT"), *b = getenv("RECOMP_BLOOD_BRIGHT");

    if (c && *c) {
        int v = atoi(c);
        s_blood_col = v < 0 ? 0 : v >= BLOOD_COL_N ? BLOOD_COL_N - 1 : v;
    }
    if (h && *h)
        s_blood_hue = vx_wrap360(atoi(h));
    if (s && *s)
        s_blood_sat = vx_clamp(atoi(s), 0, 100);
    if (b && *b)
        s_blood_bright = vx_clamp(atoi(b), 10, 100);
}
static void vx_colors(int out[4][3])
{
    static const int k_crimson[4][3] = { { 125, 8, 30 }, { 155, 16, 44 }, { 85, 4, 20 }, { 110, 8, 30 } };
    static const int k_dark[4][3] = { { 85, 4, 4 }, { 115, 8, 8 }, { 55, 2, 2 }, { 75, 4, 4 } };
    int k, rgb[3];

    if ((s_blood_col == 1 || s_blood_col == 2) && s_bl_style < 2) {   /* style 3D: the hue / saturation / brightness rows decide the colour */
        memcpy(out, s_blood_col == 1 ? k_crimson : k_dark, sizeof k_crimson);
        return;
    }
    vx_hsv_rgb(s_blood_hue, s_blood_sat, s_blood_bright, rgb);
    for (k = 0; k < 3; k++) {
        int c = rgb[k];
        out[0][k] = c * 4 / 5;
        out[1][k] = c;
        out[2][k] = c / 2;
        out[3][k] = c * 7 / 10;
    }
}

static void game_blood_main_rgb(float rgb[3])
{
    int c[4][3], k;
    vx_colors(c);
    for (k = 0; k < 3; k++)
        rgb[k] = (float)c[1][k] / 255.0f;
}

static void vx_set_level(int l)
{
    s_blood_level = l < 0 ? 0 : l > 3 ? 3 : l;
    s_bl.cnt = k_blood[s_blood_level].cnt;
    s_bl.size = k_blood[s_blood_level].size;
    s_bl.alpha = k_blood[s_blood_level].alpha;
    s_bl.endsc = k_blood[s_blood_level].endsc;
    s_bl.life = k_blood[s_blood_level].life;
    s_bl.fade = k_blood[s_blood_level].fade;
    s_bl.grav = k_blood[s_blood_level].grav;
    s_bl.vel = k_blood[s_blood_level].vel;
}

static void vx_levels(void)
{
    if (s_blood_level < 0) {
        const char *e = getenv("RECOMP_BLOOD");
        static const struct { const char *name; float *dst; } k_env[] = {
            { "RECOMP_BLOOD_COUNT", &s_bl.cnt }, { "RECOMP_BLOOD_SIZE", &s_bl.size }, { "RECOMP_BLOOD_ALPHA", &s_bl.alpha },
            { "RECOMP_BLOOD_END", &s_bl.endsc }, { "RECOMP_BLOOD_LIFE", &s_bl.life }, { "RECOMP_BLOOD_FADE", &s_bl.fade },
            { "RECOMP_BLOOD_GRAVITY", &s_bl.grav }, { "RECOMP_BLOOD_VEL", &s_bl.vel },
        };
        int i;
        vx_set_level(e ? atoi(e) : 0);
        for (i = 0; i < (int)(sizeof k_env / sizeof k_env[0]); i++) {
            const char *v = getenv(k_env[i].name);
            if (v && *v)
                *k_env[i].dst = (float)atof(v);
        }
        vx_color_env();
    }
}

static float vx_f(uint32_t w)
{
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static uint32_t vx_w(float f)
{
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

static void vx_apply(void)
{
    uint8_t *mem = (uint8_t *)(uintptr_t)g_xbox_mem_offset;
    static const uint32_t k_size[4] = { 0xC0, 0xC4, 0xC8, 0xCC };
    int e, k, t, col[4][3];
    BloodTune bl;
    vx_levels();
    bl = s_bl;
    vx_style_init();
    if (s_bl_style == 1) { /* Blood style "Cloud": a soft puff that grows, drifts and thins out (replaces the amount level) */
        bl.cnt = 2.0f; bl.size = 2.2f; bl.alpha = 2.2f; bl.endsc = 1.35f; bl.life = 5.0f;
        bl.fade = 0.3f; bl.grav = -0.06f; bl.vel = 0.35f;
    } else if (s_bl_style >= 2) {   /* "3D" / "3D smoke": the game's own blood sprites are invisible, blood_puff.c draws the blood instead */
        bl.alpha = 0.0f;
    }
    if (s_blood_col)
        vx_colors(col);
    for (e = 0; e < s_vx_n; e++) {
        uint32_t *p;
        const uint32_t *o = s_vx[e].orig;
        if (s_vx[e].have && s_vx[e].weather) {        /* the game's rain: its own settings, not blood's */
            if (!vx_alive(e)) {
                s_vx[e].weather = 0;
            } else if (*(const uint32_t *)(mem + s_vx[e].va + 0x100) != s_vx[e].hash) {
                s_vx[e].have = 0;
            } else {
                vx_apply_weather(e);
            }
            continue;
        }
        if (s_vx[e].have && s_vx[e].expl) {            /* an explosion: Explosion size */
            if (!vx_alive(e))
                s_vx[e].expl = 0;
            else if (*(const uint32_t *)(mem + s_vx[e].va + 0x100) != s_vx[e].hash)
                s_vx[e].have = 0;
            else
                vx_apply_explosion(e);
            continue;
        }
        if (s_vx[e].have && !s_vx[e].blood && !s_vx[e].weather && !s_vx[e].expl) {   /* any other definition: only the air strike test aid touches it */
            static unsigned char was[VX_MAX];
            int on = as_killed(e);
            if ((on || was[e]) && vx_alive(e) && *(const uint32_t *)(mem + s_vx[e].va + 0x100) == s_vx[e].hash) {
                p = (uint32_t *)(mem + s_vx[e].va);
                for (k = 0xC0; k <= 0xCC; k += 4)
                    p[k / 4] = on ? 0u : o[k / 4];
                was[e] = (unsigned char)on;
            }
            continue;
        }
        if (!s_vx[e].have || !s_vx[e].blood)
            continue;
        if (!vx_alive(e)) {
            s_vx[e].have = 1;
            s_vx[e].blood = 0;
            continue;
        }
        p = (uint32_t *)(mem + s_vx[e].va);
        if (p[0x100 / 4] != s_vx[e].hash) {          /* not the definition we captured any more */
            s_vx[e].have = 0;
            continue;
        }
        {
            int c = (int)((float)(int)o[0x70 / 4] * bl.cnt + 0.5f);
            p[0x70 / 4] = (uint32_t)(c < 1 ? 1 : c > 64 ? 64 : c);
        }
        for (k = 0; k < 4; k++)
            p[k_size[k] / 4] = vx_w(vx_f(o[k_size[k] / 4]) * bl.size);
        p[0xBC / 4] = vx_w(vx_f(o[0xBC / 4]) * bl.endsc);
        p[0x74 / 4] = (vx_dur_init(), s_bl_dur_idx) > 0 ?vx_w(k_blood_dur[s_bl_dur_idx]) : vx_w(vx_f(o[0x74 / 4]) * bl.life);
        for (k = 0xA4; k <= 0xB8; k += 4)                  /* the velocity min / max floats: slower = the spray stays near */
            p[k / 4] = vx_w(vx_f(o[k / 4]) * bl.vel);
        for (k = 0x2C; k <= 0x30; k += 4) {
            int a = (int)o[k / 4];
            if (a > 0 && a <= 255) {
                a = (int)((float)a * bl.alpha + 0.5f);
                p[k / 4] = (uint32_t)(a > 255 ? 255 : a);
            }
        }
        /* R,G,B int triplets at +0x38..+0x64: start min / max, end min / max */
        for (t = 0; t < 4; t++)
            for (k = 0; k < 3; k++)
                p[(0x38 + t * 0xC + k * 4) / 4] = s_blood_col ? (uint32_t)col[t][k] : o[(0x38 + t * 0xC + k * 4) / 4];
        /* a gradual fade: the end alpha goes to 0 (the head blood stayed at 128 and vanished at once) and the fade starts
         * early; both only when the level changes something */
        p[0x34 / 4] = o[0x34 / 4];
        p[0xF0 / 4] = o[0xF0 / 4];
        if (bl.fade != 1.0f) {
            p[0x34 / 4] = 0;
            if (vx_f(o[0xF0 / 4]) > bl.fade)
                p[0xF0 / 4] = vx_w(bl.fade);
        }
        if (s_bl_style >= 2)                               /* the head blood's end alpha is 128: it would fade in a flat sprite */
            p[0x34 / 4] = 0;
        p[0xA0 / 4] = o[0xA0 / 4];
        p[0x170 / 4] = o[0x170 / 4];
        if (bl.grav != 0.0f) {
            p[0xA0 / 4] = vx_w(bl.grav);
            p[0x170 / 4] = (o[0x170 / 4] & ~0xFFu) | 1u;
        }
    }
}

int game_blood_get(void)
{
    vx_levels();
    return s_blood_level;
}

void game_blood_set(int l)
{
    vx_levels();
    vx_set_level(l);
    vx_apply();
    fprintf(stderr, "[BLOOD] %s (count x%g, size x%g, alpha x%g, end x%g, life x%g, fade %g, gravity %g, speed x%g)\n",
            k_blood[s_blood_level].name, (double)s_bl.cnt, (double)s_bl.size, (double)s_bl.alpha, (double)s_bl.endsc,
            (double)s_bl.life, (double)s_bl.fade, (double)s_bl.grav, (double)s_bl.vel);
}

static const char *const k_blood_col_name[BLOOD_COL_N] = { "Original", "Crimson", "Dark red", "Custom" };

int game_blood_color_get(void)
{
    vx_levels();
    return s_blood_col;
}

void game_blood_color_set(int i)
{
    vx_levels();
    s_blood_col = i < 0 ? 0 : i >= BLOOD_COL_N ? BLOOD_COL_N - 1 : i;
    vx_apply();
    fprintf(stderr, "[BLOOD] colour %s\n", k_blood_col_name[s_blood_col]);
}

const char *game_blood_color_name(int i)
{
    return k_blood_col_name[i < 0 ? 0 : i >= BLOOD_COL_N ? BLOOD_COL_N - 1 : i];
}

/* the custom colour: hue, saturation and brightness rows; the spray is re-tinted at once */
static void vx_custom_changed(void)
{
    int rgb[3];
    vx_hsv_rgb(s_blood_hue, s_blood_sat, s_blood_bright, rgb);
    vx_apply();
    fprintf(stderr, "[BLOOD] custom hue %d sat %d bright %d = rgb %d,%d,%d\n", s_blood_hue, s_blood_sat, s_blood_bright,
            rgb[0], rgb[1], rgb[2]);
}

int game_blood_hue_get(void)
{
    vx_levels();
    return s_blood_hue;
}

void game_blood_hue_set(int h)
{
    vx_levels();
    s_blood_hue = vx_wrap360(h);
    vx_custom_changed();
}

int game_blood_sat_get(void)
{
    vx_levels();
    return s_blood_sat;
}

void game_blood_sat_set(int s)
{
    vx_levels();
    s_blood_sat = vx_clamp(s, 0, 100);
    vx_custom_changed();
}

int game_blood_bright_get(void)
{
    vx_levels();
    return s_blood_bright;
}

void game_blood_bright_set(int v)
{
    vx_levels();
    s_blood_bright = vx_clamp(v, 10, 100);
    vx_custom_changed();
}

/* the RGB the custom settings give, for the swatch in Recomp Settings */
void game_blood_custom_rgb(int rgb[3])
{
    vx_levels();
    vx_hsv_rgb(s_blood_hue, s_blood_sat, s_blood_bright, rgb);
}

/* the colour of the blood stains on walls and floor (BLOOD-STAIN): the spray's main colour, 0..255 */
void game_blood_stain_rgb(int rgb[3])
{
    float f[3];
    int k;
    vx_levels();
    game_blood_main_rgb(f);
    for (k = 0; k < 3; k++)
        rgb[k] = vx_clamp((int)(f[k] * 255.0f + 0.5f), 0, 255);
}

/* The colour of the blood on the screen (screen_fx.c hurt layers): 1 = the player chose a colour (Crimson / Dark red / Custom, or Blood style 3D which
 * follows the hue / saturation / brightness rows) and rgb is the main colour; 0 = Original, the layers keep their own red. */
int game_screenblood_tint(int rgb[3])
{
    if (game_blood_color_get() == 0 && game_blood_style_get() < 2)
        return 0;
    game_blood_stain_rgb(rgb);
    return 1;
}

static void vx_dur_init(void)
{
    if (s_bl_dur_idx < 0) {
        const char *e = getenv("RECOMP_BLOOD_TIME");
        s_bl_dur_idx = e ? atoi(e) : 0;
        if (s_bl_dur_idx < 0 || s_bl_dur_idx >= BLOOD_DUR_N)
            s_bl_dur_idx = 0;
    }
}

/* EXPLOSION LIGHT, deferred route: barrels, rockets and the grenades that soldiers throw make their emitters at the blast but never reach
 * game_fx_placed with a real position. Every emitter created is remembered here; a few frames later (game_xl_poll, once per game frame) its
 * translation is read, and when it has left the origin the emitter goes through game_fx_placed (discovery log + explosion check + light). */
extern volatile int g_gpu_xl;
static int g_gpu_xl_on(void) { return g_gpu_xl > 0; }
static struct { uint32_t em, hash, f; } s_xlp[64];
static void xl_pend_add(uint32_t em, uint32_t hash)
{
    static unsigned rr;
    unsigned i = rr++ & 63u;
    {   /* DIAGNOSTIC (RECOMP_XLIGHT_LOG=1): the first creation of every particle definition, with its name and the time, wherever it is placed. The
         * barrel explosion's own definitions show up here even if they never reach game_fx_placed. */
        static int on = -1;
        static uint32_t seen[700];
        static int nseen;
        if (on < 0) { const char *e = getenv("RECOMP_XLIGHT_LOG"); on = (e && atoi(e)) ? 1 : 0; }
        if (on > 0 && nseen < 700) {
            int k;
            for (k = 0; k < nseen; k++)
                if (seen[k] == hash)
                    break;
            if (k == nseen) {
                char nm[160];
                size_t q;
                nm[0] = 0;
                seen[nseen++] = hash;
                for (q = 0; q < sizeof k_vfx_names_all / sizeof k_vfx_names_all[0] && !nm[0]; q++) {
                    char path[260], *c;
                    int pass;
                    snprintf(path, sizeof path, "file:\\z:\\moh4\\data\\shared\\vfx\\%s", k_vfx_names_all[q]);
                    for (pass = 0; pass < 2 && !nm[0]; pass++) {
                        if (pass)
                            for (c = path; *c; c++)
                                if (*c == '\\')
                                    *c = '/';
                        if (vx_name_hash(path) == hash)
                            snprintf(nm, sizeof nm, "%s", k_vfx_names_all[q]);
                    }
                }
                {
                    char st[400];
                    int len = 0, k;
                    const uint8_t *m2 = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
                    st[0] = 0;
                    if (strstr(nm, "barrel"))   /* who creates the barrel blast: guest return addresses on the stack */
                        for (k = 0; k < 64 && len < (int)sizeof st - 12; k++) {
                            uint32_t v = *(const uint32_t *)(m2 + (uint32_t)g_esp + 4u * (uint32_t)k);
                            if (v >= 0x11000u && v < 0x2D8000u)
                                len += snprintf(st + len, sizeof st - (size_t)len, " %X", (unsigned)v);
                        }
                    fprintf(stderr, "[XLIGHT] t=%lu emitter created, new def %08X %s%s%s\n", (unsigned long)GetTickCount(), hash, nm[0] ? nm : "(name unknown)", st[0] ? " stack:" : "", st);
                }
            }
        }
    }
    s_xlp[i].em = em; s_xlp[i].hash = hash; s_xlp[i].f = g_game_frames;
}
void game_xl_poll(void)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    int i;
#ifdef RECOMP_DEV_BUILD
    {   /* F10 = a marker line with the time: press it right after an explosion you want the log to explain (dev launchers only) */
        static int down;
        int k = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (k && !down)
            fprintf(stderr, "[XLIGHT] t=%lu MARK (F10 pressed)\n", (unsigned long)GetTickCount());
        down = k;
    }
#endif
    if (g_gpu_xl <= 0)
        return;
    for (i = 0; i < 64; i++) {
        uint32_t em = s_xlp[i].em, def;
        float x, y, z;
        if (!em)
            continue;
        int is_ex = bsearch(&s_xlp[i].hash, s_ex_hash, (size_t)s_ex_n, sizeof s_ex_hash[0], ex_cmp) != NULL;
        if (g_game_frames - s_xlp[i].f > 90u || !FXP_OK(em)) { s_xlp[i].em = 0; continue; }
        if (*(const uint32_t *)(mem + em) != 0x310D20u) {
            static int vl;
            if (is_ex && vl++ < 8)
                fprintf(stderr, "[XLIGHT] explosion emitter %08X def %08X has another vtable %08X: not a plain emitter\n", em, s_xlp[i].hash, *(const uint32_t *)(mem + em));
            s_xlp[i].em = 0;
            continue;
        }
        if (g_game_frames - s_xlp[i].f < 2u)
            continue;
        def = *(const uint32_t *)(mem + em + 0x1E0);
        if (!FXP_OK(def) || *(const uint32_t *)(mem + def + 0x100) != s_xlp[i].hash) { s_xlp[i].em = 0; continue; }
        x = *(const float *)(mem + em + 0xA0); y = *(const float *)(mem + em + 0xA4); z = *(const float *)(mem + em + 0xA8);
        if (is_ex && (fabsf(x) < 2.0f && fabsf(y) < 2.0f && fabsf(z) < 2.0f)) {   /* barrel blasts: +0xA0 stays at the origin, the placement is at +0x60 */
            float bx = *(const float *)(mem + em + 0x60), by = *(const float *)(mem + em + 0x64), bz = *(const float *)(mem + em + 0x68);
            if (bx - bx == 0.0f && by - by == 0.0f && bz - bz == 0.0f && !(fabsf(bx) < 2.0f && fabsf(by) < 2.0f && fabsf(bz) < 2.0f)) {
                s_xlp[i].em = 0;
                g_fxpo = 0x60u;
                game_fx_placed(em);
                g_fxpo = 0xA0u;
                continue;
            }
        }
        if (!(x - x == 0.0f && y - y == 0.0f && z - z == 0.0f) || (fabsf(x) < 2.0f && fabsf(y) < 2.0f && fabsf(z) < 2.0f)) {
            /* not placed yet, or attached to an object (barrels): look for the object it hangs on, a pointer in the emitter to an object whose
             * position word (+0x50) is a point near the camera, and put the light there. The finds are logged. */
            if (is_ex && g_game_frames - s_xlp[i].f == 3u) {   /* DIAGNOSTIC: every non-zero word of an unplaced explosion emitter */
                static int du;
                if (du++ < 3) {
                    uint32_t q;
                    fprintf(stderr, "[XLIGHT] dump emitter %08X def %08X:", em, s_xlp[i].hash);
                    for (q = 0; q < 0x240; q += 4) {
                        uint32_t w = *(const uint32_t *)(mem + em + q);
                        if (w)
                            fprintf(stderr, " +%X=%08X", q, w);
                    }
                    fprintf(stderr, "\n");
                }
            }
            if (is_ex && g_game_frames - s_xlp[i].f >= 3u) {
                uint32_t cam = *(const uint32_t *)(mem + 0x3E8D08u), o;
                static int dl;
                if (FXP_OK(cam)) {
                    float cx = *(const float *)(mem + cam + 0x90), cy = *(const float *)(mem + cam + 0x94), cz = *(const float *)(mem + cam + 0x98);
                    float best[3] = { 0, 0, 0 };
                    uint32_t bo = 0, bptr = 0;
                    for (o = 0; o < 0x1F0; o += 4) {
                        uint32_t p = *(const uint32_t *)(mem + em + o);
                        float px, py, pz, dd;
                        if (p < 0x80010000u || p >= 0x83FF0000u || (p & 3u))
                            continue;
                        px = *(const float *)(mem + p + 0x50); py = *(const float *)(mem + p + 0x54); pz = *(const float *)(mem + p + 0x58);
                        if (!(px - px == 0.0f && py - py == 0.0f && pz - pz == 0.0f) || (fabsf(px) < 2.0f && fabsf(py) < 2.0f && fabsf(pz) < 2.0f))
                            continue;
                        dd = sqrtf((px - cx) * (px - cx) + (py - cy) * (py - cy) + (pz - cz) * (pz - cz));
                        if (dd > 80.0f)
                            continue;
                        if (dl < 12)
                            fprintf(stderr, "[XLIGHT]   emitter %08X def %08X: +0x%X -> object %08X vt %08X pos50 %.1f %.1f %.1f (%.1f m from the camera)\n", em, s_xlp[i].hash, o, p,
                                    (unsigned)*(const uint32_t *)(mem + p), (double)px, (double)py, (double)pz, (double)dd);
                        if (!bo) { bo = o; bptr = p; best[0] = px; best[1] = py; best[2] = pz; }
                    }
                    dl++;
                    if (bo) {   /* LOG ONLY: the first pointer found may be the shooter or a neighbour, a light there would be wrong; the lines show the real layout */
                        if (dl < 12)
                            fprintf(stderr, "[XLIGHT] t=%lu emitter %08X def %08X: first candidate object %08X (+0x%X) at %.1f %.1f %.1f (no light from it)\n", (unsigned long)GetTickCount(), em, s_xlp[i].hash, bptr, bo,
                                    (double)best[0], (double)best[1], (double)best[2]);
                        s_xlp[i].em = 0;
                    } else if (g_game_frames - s_xlp[i].f >= 20u) {
                        if (dl < 12)
                            fprintf(stderr, "[XLIGHT]   emitter %08X def %08X: no placement and no object near the camera; pos A0 %.2f %.2f %.2f\n", em, s_xlp[i].hash, (double)x, (double)y, (double)z);
                        s_xlp[i].em = 0;
                    }
                }
            }
            continue;
        }
        s_xlp[i].em = 0;
        game_fx_placed(em);
    }
}

/* RECOMP_VFX_SPAWN=1 (diagnostic): every particle emitter created (sub_000B8250, this = the emitter, this+0x1E0 = its
 * type definition whose +0x100 is the name hash) prints "[SPAWN] t=<ms> <definition name>". Answers which effect the
 * game picked for each hit (blood / dust / nothing). */
void game_vfx_spawn(void)
{
    static int on = -1, n;
    static struct { uint32_t h; const char *name; } tab[40];
    static int ntab;
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    uint32_t emitter = g_ecx, def, hash;
    int i;
    game_autolean_fx_note(emitter);        /* AUTO LEAN: flash / smoke made while firing with the lean on move on to the leaned gun */
    if (on < 0) {
        static const char *k_imp[] = { "Brick01", "Concrete01", "Dirt01", "Dirt02", "Dust02", "Glass04", "Pls_impactBodyBlood01",
                                       "Pls_impactBodyDust01", "Pls_impactBodyDust02", "Pls_impactBodyDust03",
                                       "Pls_impactHeadBlood01", "STNAZ_WoodMP01", "Sand01", "Spark02", "Wood01" };
        const char *e = getenv("RECOMP_VFX_SPAWN");
        on = e && *e == '1';
        if (on) {
            char path[200];
            for (i = 0; i < (int)(sizeof k_imp / sizeof k_imp[0]); i++) {
                snprintf(path, sizeof path, "file:\\z:\\moh4\\data\\shared\\vfx\\definitions\\impacts\\%s.xdd", k_imp[i]);
                tab[ntab].h = vx_name_hash(path);
                tab[ntab++].name = k_imp[i];
            }
            tab[ntab].h = vx_name_hash("file:\\z:\\moh4\\data\\shared\\vfx\\definitions\\MOH3\\Pls_impactConcrete01.xdd");
            tab[ntab++].name = "Pls_impactConcrete01";
        }
    }
    if (FXP_OK(emitter)) {                 /* SCREEN-FX rain: remember the weather emitters (cheap: two reads + a search) */
        uint32_t wdef = *(const uint32_t *)(mem + emitter + 0x1E0);
        if (FXP_OK(wdef)) {
            snow_fire_track(emitter, *(const uint32_t *)(mem + wdef + 0x100));
            wx_spawned(emitter, *(const uint32_t *)(mem + wdef + 0x100));
            if (g_gpu_xl_on())                 /* EXPLOSION LIGHT: remember it; game_xl_poll looks at it again once it has been placed */
                xl_pend_add(emitter, *(const uint32_t *)(mem + wdef + 0x100));
        }
    }
    if (!on || n > 4000 || emitter < 0x10000u || emitter >= 0xFD000000u)
        return;
    def = *(const uint32_t *)(mem + emitter + 0x1E0);
    if (def < 0x10000u || def >= 0xFD000000u)
        return;
    hash = *(const uint32_t *)(mem + def + 0x100);
    for (i = 0; i < ntab; i++)
        if (tab[i].h == hash)
            break;
    if (i < ntab) { n++; /* "other" emitters (level load, tracers) are not logged: they used up the 4000-line cap */
        extern uint32_t g_dbg_last_mat;
        char st[400];
        int len = 0, k;
        st[0] = 0;
        if (!strncmp(tab[i].name, "Pls_impact", 10)) /* who spawns body/head hit effects: guest stack code addresses */
            for (k = 0; k < 48 && len < (int)sizeof st - 12; k++) {
                uint32_t v = *(const uint32_t *)(mem + (uint32_t)g_esp + 4u * (uint32_t)k);
                if (v >= 0x11000u && v < 0x2D8000u)
                    len += snprintf(st + len, sizeof st - (size_t)len, " %X", (unsigned)v);
            }
        fprintf(stderr, "[SPAWN] t=%lu %s (%08X) lastmat=%u%s%s\n", (unsigned long)GetTickCount(), tab[i].name, hash,
                g_dbg_last_mat, st[0] ? " stack:" : "", st);
    }
}

int game_blood_time_get(void)
{
    vx_dur_init();
    return s_bl_dur_idx;
}

void game_blood_time_set(int i)
{
    vx_dur_init();
    s_bl_dur_idx = i < 0 ? 0 : i >= BLOOD_DUR_N ? BLOOD_DUR_N - 1 : i;
    vx_apply();
    fprintf(stderr, "[BLOOD] duration %g s (0 = by level)\n", (double)k_blood_dur[s_bl_dur_idx]);
}

int game_blood_style_get(void)
{
    vx_style_init();
    return s_bl_style;
}

void game_blood_style_set(int s)
{
    vx_style_init();
    s_bl_style = s < 1 ? 0 : s > 3 ? 3 : s == 1 ? 0 : s;   /* the old "Cloud" (1) is gone: an old ini value 1 means Game */
    vx_apply();
    fprintf(stderr, "[BLOOD] style %s\n", s_bl_style == 3 ? "Blood mist" : s_bl_style == 2 ? "3D" : "Game");
}

float game_blood_time_seconds(void)
{
    vx_dur_init();
    return k_blood_dur[s_bl_dur_idx];
}

const char *game_blood_name(int l)
{
    return k_blood[l < 0 ? 0 : l > 3 ? 3 : l].name;
}

void game_vfx_refresh(void)      /* airstrike.c: the 8x window opened or closed, rewrite the explosion definitions now */
{
    static int dumped;
    if (!dumped && (int)(g_as_boom_until - GetTickCount()) > 0) {   /* once: every explosion definition's emit count, life and size, to find the late smoke */
        uint8_t *mem = (uint8_t *)(uintptr_t)g_xbox_mem_offset;
        int e;
        dumped = 1;
        for (e = 0; e < s_vx_n; e++) {
            const uint32_t *p;
            if (!as_long_def(e))
                continue;
            p = (const uint32_t *)(mem + s_vx[e].va);
            fprintf(stderr, "[AS-LONG] %08X hash %08X %s emit %d life %g size %g %g %g %g tex %08X %08X\n", s_vx[e].va, s_vx[e].hash,
                    s_vx[e].expl ? "expl" : "other", (int)p[0x70 / 4], (double)vx_f(p[0x74 / 4]), (double)vx_f(p[0xC0 / 4]),
                    (double)vx_f(p[0xC4 / 4]), (double)vx_f(p[0xC8 / 4]), (double)vx_f(p[0xCC / 4]), p[0x2C / 4], p[0x30 / 4]);
        }
    }
    vx_apply();
}

int game_expsize_get(void)
{
    ex_level_init();
    return s_ex_lv;
}

/* Recomp Settings "Air strike blast size": the factor the strike's bursts get while the 8x window is open (default x8, index 4). RECOMP_AS_BLAST=0..6 */
static const float k_asb[7] = { 1.0f, 2.0f, 4.0f, 6.0f, 8.0f, 10.0f, 12.0f };
static const char *const k_asb_name[7] = { "x1", "x2", "x4", "x6", "x8", "x10", "x12" };
static int s_asb_lv = -1;
static void asb_init(void)
{
    const char *e;
    if (s_asb_lv >= 0)
        return;
    e = getenv("RECOMP_AS_BLAST");
    s_asb_lv = e && e[0] ? atoi(e) : 4;
    s_asb_lv = s_asb_lv < 0 ? 0 : s_asb_lv > 6 ? 6 : s_asb_lv;
}
int game_asblast_get(void)
{
    asb_init();
    return s_asb_lv;
}
float game_asblast_factor(void)
{
    asb_init();
    return k_asb[s_asb_lv];
}
void game_asblast_set(int l)
{
    asb_init();
    s_asb_lv = l < 0 ? 0 : l > 6 ? 6 : l;
    vx_apply();
}
const char *game_asblast_name(int l)
{
    return k_asb_name[l < 0 ? 0 : l > 6 ? 6 : l];
}

void game_expsize_set(int l)
{
    ex_level_init();
    s_ex_lv = l < 0 ? 0 : l > 4 ? 4 : l;
    vx_apply();
}

const char *game_expsize_name(int l)
{
    return k_ex_name[l < 0 ? 0 : l > 4 ? 4 : l];
}

void game_vfx_enter(void)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    uint32_t this_ = g_ecx, tbl, idx, va;
    int e;
    uint64_t now;

    tbl = *(const uint32_t *)(mem + this_ + 4);
    idx = *(const uint32_t *)(mem + this_ + 0xC);
    if (tbl < 0x10000u || tbl >= 0xFD000000u || idx > 4096u)
        return;
    va = tbl + idx * VX_ENT;
    now = xbox_HostNowNs();
    if (s_vx_last_ns && now - s_vx_last_ns > 5000000000ull) {  /* a new load: forget the old entries */
        s_vx_n = 0;
        wx_reset();                                            /* SCREEN-FX rain: weather emitters of the old level are gone */
    }
    s_vx_last_ns = now;
    for (e = 0; e < s_vx_n; e++)
        if (s_vx[e].va == va)
            break;
    if (e == s_vx_n && s_vx_n < VX_MAX) {
        s_vx[e].va = va;
        s_vx_n++;
    } else if (e == s_vx_n) {
        static int warned;
        if (!warned++)
            fprintf(stderr, "[BLOOD] entry list full (%d)\n", VX_MAX);
    }
    if (e < s_vx_n) {
        s_vx[e].mgr = this_;
        s_vx[e].tbl = tbl;
        s_vx[e].have = 0;
    }                                       /* being filled: capture later */
}

void game_vfx_poll(void)
{
    const uint8_t *mem = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
    static uint32_t hb, hh;
    int e, got = 0;
    if (!s_vx_n || !s_vx_last_ns || xbox_HostNowNs() - s_vx_last_ns < 2000000000ull)
        return;                                                 /* loading is not finished */
    if (!hb) {
        hb = vx_name_hash("file:\\z:\\moh4\\data\\shared\\vfx\\definitions\\impacts\\Pls_impactBodyBlood01.xdd");
        hh = vx_name_hash("file:\\z:\\moh4\\data\\shared\\vfx\\definitions\\impacts\\Pls_impactHeadBlood01.xdd");
        fprintf(stderr, "[BLOOD] name hashes body %08X head %08X\n", hb, hh);
    }
    for (e = 0; e < s_vx_n; e++) {
        const uint32_t *p;
        if (s_vx[e].have)
            continue;
        if (!vx_alive(e)) {
            s_vx[e].have = 1;
            s_vx[e].blood = 0;
            s_vx[e].weather = 0;
            s_vx[e].expl = 0;
            continue;
        }
        p = (const uint32_t *)(mem + s_vx[e].va);
        memcpy(s_vx[e].orig, p, sizeof s_vx[e].orig);
        s_vx[e].hash = p[0x100 / 4];
        s_vx[e].blood = s_vx[e].hash == hb || s_vx[e].hash == hh;
        s_vx[e].weather = wx_is_weather(s_vx[e].hash);
        s_vx[e].expl = !s_vx[e].blood && !s_vx[e].weather && ex_is_explosion(s_vx[e].hash);
        if (s_vx[e].expl && getenv("RECOMP_VFX_LOG")) {
            float sz[4];
            memcpy(sz, &p[0xC0 / 4], 16);
            fprintf(stderr, "[EXPLOSION] def %08X at %08X: emit %d life %g size %g %g %g %g\n", s_vx[e].hash, s_vx[e].va,
                    (int)p[0x70 / 4], (double)vx_f(p[0x74 / 4]), (double)sz[0], (double)sz[1], (double)sz[2], (double)sz[3]);
        }
        s_vx[e].have = 1;
        got++;
        if (s_vx[e].weather) {                                  /* the game's rain: print what we are about to scale */
            float sz[4], vel[6], acc[3];
            memcpy(sz, &p[0xC0 / 4], 16);
            memcpy(vel, &p[0xA4 / 4], 24);
            memcpy(acc, &p[0x98 / 4], 12);
            fprintf(stderr, "[RAIN] weather def %08X at %08X: emit %d life %g size %g %g %g %g vel %g %g %g %g %g %g accel %g %g %g"
                    " alpha %d %d -> %d\n", s_vx[e].hash, s_vx[e].va, (int)p[0x70 / 4], (double)vx_f(p[0x74 / 4]), (double)sz[0],
                    (double)sz[1], (double)sz[2], (double)sz[3], (double)vel[0], (double)vel[1], (double)vel[2], (double)vel[3],
                    (double)vel[4], (double)vel[5], (double)acc[0], (double)acc[1], (double)acc[2], (int)p[0x2C / 4],
                    (int)p[0x30 / 4], (int)p[0x34 / 4]);
        }
        if (getenv("RECOMP_VFX_LOG")) {
            float sz0, sz1;
            memcpy(&sz0, &p[0xC8 / 4], 4);
            memcpy(&sz1, &p[0xCC / 4], 4);
            fprintf(stderr, "[VFX] entry %08X hash %08X emit %d size %g %g%s\n", s_vx[e].va, s_vx[e].hash, (int)p[0x70 / 4],
                    (double)sz0, (double)sz1, s_vx[e].blood ? "  <- blood" : "");
        }
        if (s_vx[e].blood) {
            int i;
            float sz[4], es;
            memcpy(sz, &p[0xC0 / 4], 16);
            memcpy(&es, &p[0xBC / 4], 4);
            fprintf(stderr, "[BLOOD] %s at %08X: emit %d, size %g %g %g %g, end scale %g, alpha %d %d -> %d\n",
                    s_vx[e].hash == hb ? "body" : "head", s_vx[e].va, (int)p[0x70 / 4], (double)sz[0], (double)sz[1],
                    (double)sz[2], (double)sz[3], (double)es, (int)p[0x2C / 4], (int)p[0x30 / 4], (int)p[0x34 / 4]);
            if (getenv("RECOMP_VFX_LOG")) {
                for (i = 0; i < VX_WORDS; i++)
                    if (p[i]) {
                        float f;
                        memcpy(&f, &p[i], 4);
                        fprintf(stderr, "[VFX] %s +%03X = %08X (%g)\n", s_vx[e].hash == hb ? "body" : "head", i * 4, p[i], (double)f);
                    }
            }
        }
    }
    if (got) {
        fprintf(stderr, "[BLOOD] %d particle entries ready\n", s_vx_n);
        vx_apply();
    }
}

/* The game's DirectSound voice start: sub_002F0FEA is the only place that writes the APU's VOICE_ON; it returns at
 * once when (voice+0x12) & 2 is already set. sub_002F128A, sub_002F13CB and sub_002F1A09 are its three callers
 * (the Play paths). Counted per 5 s and printed as "[DSV] ..." so a dead-sound session shows from the log alone
 * whether the game stopped calling Play, or Play was called and the start was skipped. RECOMP_DSV_LOG=0 turns it off. */
static struct { uint32_t c[3], n, tot; } rel_who[48];
static struct { uint32_t c[3]; DWORD tick; } s_last_stop[8];
static unsigned s_last_stop_i;

/* Ring keeper (2026-10-30). [0x5239B8] is EA's software mix bus: a looping 6-channel 48 kHz DirectSound buffer played by three
 * APU voices (handles at mcpx+0x0C/+0x0E/+0x10) that carries music, dialogue and ambience; its position also drives the sound
 * service (pump sub_001965CB -> sub_002F15FF). Seen live: a one-shot format landed on one of its voices, the voice ran off its
 * end, the buffer lost its started bit (state 0x0103 -> 0x0101), the service tick froze and those sounds were gone for good.
 * While it plays, the APU guards its voices (apu_ring_watch); if they end inside the APU anyway, they are restarted here
 * (apu_ring_rearm) and the buffer gets its started bit back. A stop the game made itself is left alone.
 * RECOMP_RING_CLOCK=0 turns the keeper off (RECOMP_RING_GUARD=0 the APU side). */
extern void apu_ring_watch(uint16_t v0, uint16_t v1, uint16_t v2);
extern int apu_ring_rearm(uint16_t v0, uint16_t v1, uint16_t v2);

static uint32_t s_ring_seen_active;
void game_ring_released(void) { s_ring_seen_active = 0; }   /* game_patch_00196467: its memory may become the next ring */

void game_ring_pos_enter(void)
{
    static int on = -1;
    static uint32_t dead_mcpx;
    uint32_t m = g_ecx, ring;
    unsigned i;

    if (on < 0) {
        const char *e = getenv("RECOMP_RING_CLOCK");
        on = !(e && *e == '0');
    }
    if (!on || !m)
        return;
    ring = GUEST32(0x5239B8);
    if (!ring || GUEST32(ring - 0x1C + 0x20) != m)
        return;
    if ((GUEST16(m + 0x12) & 3) == 3) {
        s_ring_seen_active = m;
        dead_mcpx = 0;
        apu_ring_watch(GUEST16(m + 0x0C), GUEST16(m + 0x0E), GUEST16(m + 0x10));
        return;
    }
    if (s_ring_seen_active != m)
        return;                                    /* not started yet */
    if (s_flush_mcpx == m && GetTickCount() - s_flush_tick < 5000u)
        return;                                    /* level-change teardown owns it */
    /* The ring's voices are the software mix bus: faking its clock keeps the service ticking but nothing is heard. If the
     * APU ended them (not a game stop), restart them and give the buffer its started bit and looping format back. */
    if (apu_ring_rearm(GUEST16(m + 0x0C), GUEST16(m + 0x0E), GUEST16(m + 0x10))) {
        GUEST32(m + 0x14) |= 0x02000000u;          /* the buffer's copy of the voice format: looping */
        GUEST16(m + 0x12) |= 3;
        fprintf(stderr, "[RING] t=%u ring buffer 0x%08X restarted (state now 0x%04X)\n",
                (unsigned)(GetTickCount() / 1000), m, GUEST16(m + 0x12));
        return;
    }
    /* The game stopped it itself: leave it, only say so once with who stopped voices just before. */
    if (dead_mcpx != m) {
        DWORD tk = GetTickCount();
        dead_mcpx = m;
        fprintf(stderr, "[RING] t=%u ring stream 0x%08X lost its started bit (state 0x%04X, tick 0x%X) by a game stop, left alone."
                " Recent voice stops:\n", (unsigned)(tk / 1000), m, GUEST16(m + 0x12), GUEST32(0x523B90));
        for (i = 0; i < 8; i++)
            if (s_last_stop[i].tick && tk - s_last_stop[i].tick < 3000u)
                fprintf(stderr, "[RING]   %u ms ago from %08X <- %08X <- %08X\n", (unsigned)(tk - s_last_stop[i].tick),
                        s_last_stop[i].c[0], s_last_stop[i].c[1], s_last_stop[i].c[2]);
    }
}

/* DSOUND voice-list guard (sub_002EEA7F). Two players crashed (2026-12-05) in sub_002EFF93 walking a voice whose list node had
 * next != self but prev == 0. Skip that call instead of reading 0xFFFFFFBE; say what the voice looked like so the cause can be
 * found. Cost: one compare in a rare path. */
void game_dsv_nullprev(uint32_t voice, uint32_t idx)
{
    static unsigned n;
    n++;
    if (n <= 20 || (n & (n - 1)) == 0)
        fprintf(stderr, "[DSV-NULLPREV] #%u voice=%08X idx=%u +4C=%08X +50=%08X +64=%02X\n", n, voice, idx,
                GUEST32(voice + 0x4C), GUEST32(voice + 0x50), (unsigned)GUEST8(voice + 0x64));
}

void game_dsv_enter(int id)
{
    static unsigned cnt[8], skip, tot[8], totskip;
    static uint64_t t0;
    static int on = -1;
    uint64_t now;

    if (on < 0) {
        const char *e = getenv("RECOMP_DSV_LOG");
        on = !(e && *e == '0');
    }
    if (!on)
        return;
    cnt[id]++;
    tot[id]++;
    if (id == 0) {   /* DECAP diagnostic (RECOMP_DECAP_LOG=1): who starts a voice -> the guest call chain, to find the game's own hit voice */
        static int lg = -1;
        static unsigned nl;
        if (lg < 0)
            lg = getenv("RECOMP_DECAP_LOG") != NULL;
        if (lg) {   /* a ring of the last voice starts with a deep call chain (up to 20 call sites); on the first start 450 ms after a hit on a dead body the ring is
                     * printed for the 250 ms before the hit (the base layer of the pain can start before the hit is noted) up to 450 ms after: [VSTARTC] */
            extern volatile unsigned long g_corpse_hit_tick;
            static struct { unsigned long t; uint32_t n, c[20]; } ring[512];
            static unsigned rn, dumps;
            static unsigned long seen;
            unsigned long now = (unsigned long)GetTickCount(), ct = g_corpse_hit_tick;
            uint32_t w, n = 0, slot = rn % 512u;
            ring[slot].t = now;
            for (w = 0; w < 500 && n < 20; w++) {
                uint32_t v = *(const uint32_t *)((uintptr_t)((uint32_t)g_esp + w * 4) + g_xbox_mem_offset);
                const uint8_t *cb = (const uint8_t *)((uintptr_t)v + g_xbox_mem_offset);
                if (v >= 0x11000u && v < 0x330000u && (cb[-5] == 0xE8 || cb[-2] == 0xFF || cb[-3] == 0xFF || cb[-6] == 0xFF))
                    ring[slot].c[n++] = v;
            }
            ring[slot].n = n;
            rn++;
            if (ct && (long)(ct - seen) > 300L && now - ct > 450ul && dumps < 150u) {
                unsigned i, first = rn > 512u ? rn - 512u : 0u, shown = 0;
                seen = ct;
                dumps++;
                fprintf(stderr, "[VSTARTC] #%u hit on a dead body at t=%lu: voice starts from 250 ms before to 450 ms after (call sites, nearest first):\n", dumps, ct);
                for (i = first; i < rn; i++) {
                    long dt = (long)(ring[i % 512u].t - ct);
                    if (dt >= -250L && dt <= 450L && shown++ < 60u) {
                        uint32_t k;
                        fprintf(stderr, "[VSTARTC]   dt %+ld:", dt);
                        for (k = 0; k < ring[i % 512u].n; k++)
                            fprintf(stderr, " %08X", ring[i % 512u].c[k]);
                        fprintf(stderr, "\n");
                    }
                }
            }
        }
        if (lg && nl < 6000) {
            uint32_t w, n = 0;
            nl++;
            fprintf(stderr, "[VSTART] t=%lu chain:", (unsigned long)GetTickCount());
            for (w = 0; w < 200 && n < 10; w++) {
                uint32_t v = *(const uint32_t *)((uintptr_t)((uint32_t)g_esp + w * 4) + g_xbox_mem_offset);
                const uint8_t *cb = (const uint8_t *)((uintptr_t)v + g_xbox_mem_offset);
                if (v >= 0x11000u && v < 0x330000u && (cb[-5] == 0xE8 || cb[-2] == 0xFF || cb[-3] == 0xFF || cb[-6] == 0xFF)) {
                    fprintf(stderr, " %08X", v);
                    n++;
                }
            }
            fprintf(stderr, "\n");
        }
    }
    if (id == 4) {   /* who stops voices: first three guest call sites found on the stack (return address preceded by an E8 call) */
        uint32_t chain[3] = {0, 0, 0}, w, k, n = 0;
        for (w = 0; w < 160 && n < 3; w++) {
            uint32_t v = *(const uint32_t *)((uintptr_t)((uint32_t)g_esp + w * 4) + g_xbox_mem_offset);
            if (v >= 0x11000u && v < 0x330000u && *(const uint8_t *)((uintptr_t)(v - 5) + g_xbox_mem_offset) == 0xE8)
                chain[n++] = v;
        }
        {   /* the last few stops, kept so game_ring_pos_enter can say who killed the ring */
            s_last_stop[s_last_stop_i & 7].c[0] = chain[0]; s_last_stop[s_last_stop_i & 7].c[1] = chain[1];
            s_last_stop[s_last_stop_i & 7].c[2] = chain[2]; s_last_stop[s_last_stop_i & 7].tick = GetTickCount();
            s_last_stop_i++;
        }
        for (k = 0; k < 48; k++)
            if (rel_who[k].n && rel_who[k].c[0] == chain[0] && rel_who[k].c[1] == chain[1] && rel_who[k].c[2] == chain[2])
                break;
        if (k == 48)
            for (k = 0; k < 48 && rel_who[k].n; k++)
                ;
        if (k < 48) {
            rel_who[k].c[0] = chain[0]; rel_who[k].c[1] = chain[1]; rel_who[k].c[2] = chain[2];
            rel_who[k].n++;
            rel_who[k].tot = rel_who[k].n;
        }
    }
    if (id == 0 && (*(const uint8_t *)((uintptr_t)(g_ecx + 0x12u) + g_xbox_mem_offset) & 2)) {
        skip++;
        totskip++;
    }
    now = xbox_HostNowNs();
    if (!t0)
        t0 = now;
    else if (now - t0 >= 5000000000ull) {
        fprintf(stderr, "[DSV] t=%u 5 s: voice start %u (skipped, already on: %u), Play paths 128A %u 13CB %u 1A09 %u,"
                " guest on-bit cleared (0CEC %u, 1C9B %u) |"
                " total start %u skipped %u 128A %u 13CB %u 1A09 %u cleared 0CEC %u 1C9B %u\n",
                (unsigned)(GetTickCount64() / 1000), cnt[0], skip, cnt[1], cnt[2], cnt[3], cnt[4], cnt[5],
                tot[0], totskip, tot[1], tot[2], tot[3], tot[4], tot[5]);
        {   /* top voice stoppers of this 5 s window (and their running totals) */
            int shown = 0, pass;
            for (pass = 0; pass < 6; pass++) {
                int best = -1, k;
                for (k = 0; k < 48; k++)
                    if (rel_who[k].n && (best < 0 || rel_who[k].n > rel_who[best].n))
                        best = k;
                if (best < 0)
                    break;
                fprintf(stderr, "[DSV-STOP] x%u (total %u) from %08X <- %08X <- %08X\n", rel_who[best].n, rel_who[best].tot,
                        rel_who[best].c[0], rel_who[best].c[1], rel_who[best].c[2]);
                rel_who[best].n = 0;
                shown++;
            }
            for (pass = 0; pass < 48; pass++)
                rel_who[pass].n = 0;
            (void)shown;
        }
        memset(cnt, 0, sizeof cnt);
        skip = 0;
        t0 = now;
    }
}

/* The game's per-emitter update (sub_001ADA50, EMUPD lines in recomp_0048.c) decides every emitter's fate with three tests:
 * backend object says busy (vtable +0x10), says pending (+0x14), or neither and the byte at +8 is set -> finished (+0x44 = 1).
 * Counted per 5 s as "[EMUPD] t= calls .. busy .. pending .. kept(+8==0) .. finished .. no-backend .." and the last outcome of
 * each emitter is kept in a small table (game_emupd_last) so the [EMHIST] groups can say which test holds an emitter. */
#define EMUPD_SLOTS 4096u
static struct { uint32_t em; uint8_t last; } s_emupd[EMUPD_SLOTS];

int game_emupd_last(uint32_t em)
{
    uint32_t h = (em >> 4) % EMUPD_SLOTS, i;

    for (i = 0; i < 8; i++) {
        uint32_t s = (h + i) % EMUPD_SLOTS;
        if (s_emupd[s].em == em)
            return s_emupd[s].last;
        if (!s_emupd[s].em)
            break;
    }
    return -1;
}

void game_emupd(int outcome, uint32_t em)
{
    static unsigned cnt[6], tot[6];
    static uint64_t t0;
    uint64_t now;
    uint32_t h = (em >> 4) % EMUPD_SLOTS, i;

    cnt[outcome]++;
    tot[outcome]++;
    for (i = 0; i < 8; i++) {
        uint32_t s = (h + i) % EMUPD_SLOTS;
        if (s_emupd[s].em == em || !s_emupd[s].em) {
            s_emupd[s].em = em;
            if (outcome)                        /* 0 only says "asked"; the answer follows */
                s_emupd[s].last = (uint8_t)outcome;
            break;
        }
    }
    now = GetTickCount64();
    if (!t0)
        t0 = now;
    else if (now - t0 >= 5000) {
        fprintf(stderr, "[EMUPD] t=%u 5 s: asked %u busy %u pending %u kept(+8==0) %u finished %u no-backend %u | total busy %u pending %u kept %u finished %u\n",
                (unsigned)(now / 1000), cnt[0], cnt[1], cnt[2], cnt[3], cnt[4], cnt[5], tot[1], tot[2], tot[3], tot[4]);
        memset(cnt, 0, sizeof cnt);
        t0 = now;
    }
}

/* ---- Cutscenes: the movies play again, a button can end them -------------------
 *
 * The game's movie player (sub_00136DA0) calls a per-frame callback it was given;
 * a zero result ends the movie. The two callbacks (sub_00179100 for the logo and
 * menu movies, sub_0007F260 for the mission movies) start with
 * game_movie_skip_pressed() installed by tools/lan_view.py.
 *
 * Modes (Recomp Settings > Cutscenes, recomp_settings.ini cutscenes=):
 *   0 play, a button skips (default)   1 play, no skipping   2 never show
 * Mode 2 makes NtCreateFile report the .vp6 files as absent (kernel_bridge.c,
 * g_skip_movies), the way every run did before this option existed.
 */
extern volatile int g_skip_movies;
static volatile int s_cut_mode;

int game_cutscene_mode_get(void)
{
    return s_cut_mode;
}

void game_cutscene_mode_set(int m)
{
    s_cut_mode = (m < 0 || m > 2) ? 0 : m;
    g_skip_movies = (s_cut_mode == 2);
}

typedef struct { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } CutXiState;

/* Enter, Space, Esc, the left mouse button, or A/B/X/Y/Start/Back on a pad, while the game window is in front. */
static int cut_buttons_down(void)
{
    static HMODULE xi;
    static DWORD (WINAPI *get)(DWORD, CutXiState *);
    static int tried;
    DWORD pid = 0;
    CutXiState st;
    DWORD i;

    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid != GetCurrentProcessId())
        return 0;
    if ((GetAsyncKeyState(VK_RETURN) | GetAsyncKeyState(VK_SPACE) | GetAsyncKeyState(VK_ESCAPE) |
         GetAsyncKeyState(VK_LBUTTON)) & 0x8000)
        return 1;
    if (!tried) {
        tried = 1;
        xi = LoadLibraryExA("xinput1_4.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!xi) xi = LoadLibraryExA("xinput1_3.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!xi) xi = LoadLibraryExA("xinput9_1_0.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (xi)
            get = (DWORD (WINAPI *)(DWORD, CutXiState *))GetProcAddress(xi, "XInputGetState");
    }
    for (i = 0; get && i < 4; i++)
        if (get(i, &st) == ERROR_SUCCESS && (st.buttons & 0xF030))
            return 1;
    return 0;
}

/* Poll independently of VP6 decoding. Only the guest thread takes the
 * original skip branch, including its controller and movie cleanup. */
static HANDLE cut_stop, cut_thread;
static volatile LONG cut_pending;
static int cut_armed;

static void cut_poll(void)
{
    if (!cut_buttons_down()) cut_armed = 1;
    else if (cut_armed) {
        cut_armed = 0;
        InterlockedExchange(&cut_pending, 1);
    }
}

static DWORD WINAPI cut_watch(void *unused)
{
    (void)unused;
    while (WaitForSingleObject(cut_stop, 10) == WAIT_TIMEOUT)
        cut_poll();
    return 0;
}

void game_movie_begin(void)
{
    InterlockedExchange(&cut_pending, 0);
    if (s_cut_mode != 0) return;
    cut_armed = !cut_buttons_down();
    cut_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (cut_stop)
        cut_thread = CreateThread(NULL, 0, cut_watch, NULL, 0, NULL);
}

void game_movie_end(void)
{
    if (cut_thread) {
        SetEvent(cut_stop);
        WaitForSingleObject(cut_thread, INFINITE);
        CloseHandle(cut_thread);
        cut_thread = NULL;
    }
    if (cut_stop) {
        CloseHandle(cut_stop);
        cut_stop = NULL;
    }
}

extern volatile uint32_t g_movie_last_tick;
int game_movie_skip_pressed(void)
{
    g_movie_last_tick = GetTickCount() | 1u;
    if (s_cut_mode != 0) return 0;
    if (!cut_thread) cut_poll();
    if (!InterlockedExchange(&cut_pending, 0)) return 0;
    fprintf(stderr, "[CUTSCENE] ended with a button\n");
    return 1;
}

/* ── PAN TRACE (RECOMP_PAN_TRACE=1) ─────────────────────────────
 * Left-side sound fade research (2026-11-19). Three hooks inserted at the top of the generated functions:
 *   sub_001AEFA0  emitter SetPan(angle int, 65536 = 360 deg): who sets the pan angle (caller), to what
 *   sub_00196C66  per-voice pan: angle16 at voice+0x1C and the five speaker gains the game's table gives
 *   sub_002B02FE  SetVolume(handle, channel, float)
 * Every line carries the player's camera yaw (character +0x110, radians, larger = further left), so a turn can be
 * read against what the sound did. Off unless the env var is 1: one flag test per call. */
extern uint32_t game_pan_player(void);

static float pan_cam_deg(void);
extern float (*g_apu_cam_cb)(void);     /* apu_vp.c: lets its [RMS] line carry the camera yaw */

static int pan_trace_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_PAN_TRACE");
        on = e && *e == '1';
        if (on) g_apu_cam_cb = pan_cam_deg;
    }
    return on;
}

static int pan_rate(unsigned per_sec)
{
    static DWORD win;
    static unsigned n;
    DWORD now = GetTickCount();
    if (now - win >= 1000u) { win = now; n = 0; }
    return n++ < per_sec;
}

static float pan_cam_deg(void)
{
    uint32_t p = game_pan_player();
    return p ? guest_f(p + 0x110) * 57.29578f : 9999.0f;
}

void sub_001AEFA0_enter(void)
{
    static int32_t last[512];
    static uint32_t who[512];
    uint32_t em, h;
    int32_t arg, d;
    if (!pan_trace_on())
        return;
    em = (uint32_t)g_ecx;
    arg = (int32_t)GUEST32(g_esp + 4);
    h = (em >> 4) & 511u;
    d = (arg - last[h]) & 0xFFFF;
    if (d > 0x8000) d -= 0x10000;
    if (who[h] == em && d > -0x0400 && d < 0x0400)
        return;
    who[h] = em;
    last[h] = arg;
    if (pan_rate(150))
        fprintf(stderr, "[PANSET] t=%u cam=%.1f em=%08X ret=%08X arg=%d (%.1f deg) handle=%08X cls=%08X\n",
                (unsigned)GetTickCount(), (double)pan_cam_deg(), em, GUEST32(g_esp), arg,
                (double)(arg & 0xFFFF) * 360.0 / 65536.0, GUEST32(em + 0xC4), GUEST32(em + 0x48) ? GUEST32(GUEST32(em + 0x48)) : 0u);
}

void sub_00196C66_enter(void)
{
    static uint16_t last[512];
    static DWORD lastt[512];
    uint32_t idx = GUEST32(g_esp + 4), vs, nch, ch;
    uint16_t ang;
    int d;
    DWORD now;
    char g[64];
    if (!pan_trace_on() || idx >= 512u)
        return;
    vs = GUEST32(0x523BF4) + idx * 0x90u;
    ang = GUEST16(vs + 0x1C);
    now = GetTickCount();
    d = (int)(uint16_t)(ang - last[idx]);
    if (d > 0x8000) d -= 0x10000;
    if (lastt[idx] && d > -0x0500 && d < 0x0500 && now - lastt[idx] < 3000u)
        return;
    last[idx] = ang;
    lastt[idx] = now;
    if (!pan_rate(150))
        return;
    nch = GUEST8(0x523A5F);
    if (nch > 6) nch = 6;
    g[0] = 0;
    for (ch = 0; ch < nch; ch++) {
        uint32_t tab = GUEST32(0x523C84 + 4u * ch);
        char b[16];
        snprintf(b, sizeof b, " %3u", tab ? (unsigned)GUEST8(tab + (ang >> 8)) : 0u);
        strcat(g, b);
    }
    fprintf(stderr, "[PANVOICE] t=%u cam=%.1f v=%u ang=%04X (%.1f deg) gains(FC FR RR RL FL)=%s f4e=%u f25=%02X vol38=%.3f vol48=%.3f\n",
            (unsigned)now, (double)pan_cam_deg(), idx, ang, (double)ang * 360.0 / 65536.0, g,
            (unsigned)GUEST8(vs + 0x4E), (unsigned)GUEST8(vs + 0x25), (double)guest_f(vs + 0x38), (double)guest_f(vs + 0x48));
}

void sub_002B02FE_enter(void)
{
    static float last[512];
    static uint32_t who[512];
    uint32_t handle = GUEST32(g_esp + 4), h = (handle >> 2) & 511u;
    int32_t ch = (int32_t)GUEST32(g_esp + 8);
    float v = guest_f(g_esp + 12);
    if (!pan_trace_on())
        return;
    if (who[h] == handle && fabsf(v - last[h]) < 0.04f)
        return;
    who[h] = handle;
    last[h] = v;
    if (pan_rate(150))
        fprintf(stderr, "[PANVOL] t=%u cam=%.1f handle=%08X ch=%d vol=%.3f ret=%08X\n", (unsigned)GetTickCount(),
                (double)pan_cam_deg(), handle, ch, (double)v, GUEST32(g_esp));
}

/* PAN TRACE, part 2: sub_002ECC67 = SetMixBinVolumes(handle, {count, pairs*}); each pair is (bin, volume in 1/100 dB). This is
 * exactly what the game gives the voice. Per handle it logs the pairs and the level each ear gets from them with the stereo
 * downmix (centre and rears at 0.7071, LFE 0.5), in dB re full scale, whenever that level moves by 1 dB or every 2 s, so the
 * game's own gain for one voice can be followed through a turn without guessing the content level. */
void sub_002ECC67_enter(void)
{
    static uint32_t hnd[256];
    static float lastL[256], lastR[256];
    static DWORD lastt[256];
    uint32_t handle = GUEST32(g_esp + 4), st = GUEST32(g_esp + 8), cnt, arr, i, h = (handle >> 2) & 255u;
    double a[8] = { 0 }, L, R, dl, dr;
    char b[160];
    DWORD now;
    if (!pan_trace_on() || !st)
        return;
    cnt = GUEST32(st);
    arr = GUEST32(st + 4);
    if (cnt == 0 || cnt > 8u || !arr)
        return;
    b[0] = 0;
    for (i = 0; i < cnt; i++) {
        uint32_t bin = GUEST32(arr + 8u * i);
        int32_t mb = (int32_t)GUEST32(arr + 8u * i + 4);
        char t[24];
        if (bin < 8u)
            a[bin] += mb <= -10000 ? 0.0 : pow(10.0, mb / 2000.0);
        snprintf(t, sizeof t, " %u:%d", (unsigned)bin, (int)mb);
        if (strlen(b) < 130) strcat(b, t);
    }
    L = a[0] + 0.7071 * a[2] + 0.5 * a[3] + 0.7071 * a[4];
    R = a[1] + 0.7071 * a[2] + 0.5 * a[3] + 0.7071 * a[5];
    dl = L > 1e-6 ? 20.0 * log10(L) : -120.0;
    dr = R > 1e-6 ? 20.0 * log10(R) : -120.0;
    now = GetTickCount();
    if (hnd[h] == handle && lastt[h] && now - lastt[h] < 2000u && fabs(dl - lastL[h]) < 1.0 && fabs(dr - lastR[h]) < 1.0)
        return;
    hnd[h] = handle; lastL[h] = (float)dl; lastR[h] = (float)dr; lastt[h] = now;
    if (pan_rate(400))
        fprintf(stderr, "[PANPAIR] t=%u cam=%.1f handle=%08X ret=%08X pairs(bin:mB)%s earL=%.1f earR=%.1f dB\n", (unsigned)now,
                (double)pan_cam_deg(), handle, GUEST32(g_esp), b, dl, dr);
}
