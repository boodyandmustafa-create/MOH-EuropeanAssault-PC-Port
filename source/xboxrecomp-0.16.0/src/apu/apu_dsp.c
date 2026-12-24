/*
 * MCPX APU DSP (GP/EP) - Stub implementation
 *
 * The DSP Global Processor (GP) and Encode Processor (EP) handle effects
 * processing (reverb, chorus, etc.) and final output encoding. The full
 * DSP is ~3000 lines of DSP56300 emulation code.
 *
 * For initial audio, we bypass the DSP entirely:
 * - VP mixbins are passed directly to the EP output
 * - GP effects processing is skipped
 * - The EP just copies mixbin 0/1 (front L/R) to the monitor buffer
 *
 * This gives us basic voice playback without effects. The DSP can be
 * connected later for reverb, EQ, and other processing.
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#include "apu_state.h"
#include "fpconv.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ── DSP command doorbell acknowledgement ────────────────────────────────
 *
 * DirectSound does not stop at creating the device. It hands the audio DSP a
 * command block in guest RAM, writes a command word, and spins until the DSP
 * writes zero back. On real hardware the GP runs a DSP56300 program that does
 * that. Here the DSP is a passthrough stub, so the word never changes and the
 * title hangs inside DirectSound initialisation -- which on Wreckless gates the
 * entire engine, not just audio.
 *
 * RECOMP_APU_DSP_ACK=<addr>[,<addr>...] clears those guest dwords once per APU
 * frame, which is what "the command completed" looks like to the title.
 *
 * RECOMP_APU_DSP_ACK=auto, the default when the variable is unset, finds the
 * doorbell from what the title programs; "0" or "off" turns the ack off.
 * The XDK DSOUND GP program takes its commands through the first page of
 * the GP's scratch space: a 2 KB command FIFO, then a header whose dword at
 * +0x810 is the doorbell the host writes and the DSP program clears (the
 * DSOUND submit of every XDK title seen spins on <block>+0x810). The
 * scratch pages are what NV_PAPU_GPSADDR's scatter-gather table maps -- 8
 * bytes an entry, the physical page in the first dword, as xemu's apu.c
 * scratch_rw walks it -- so the doorbell is SGE[0] + 0x810 wherever the
 * contiguous allocator put the block. A fixed address moves with allocation
 * order (reserving physical page 0 moved one title's by a page); this does
 * not. Wreckless fits too: its doorbell 0x014F8810 is the first page of the
 * scratch its GPSADDR table (0x01504000) maps, not the table itself, which
 * is where the earlier note here looked.
 *
 * ponytail: this is a handshake acknowledgement, not a DSP. It says every
 * command succeeded instantly and computes nothing, so anything whose *result*
 * the title reads back will still be wrong. The real fix is DSP56300 emulation
 * in the GP/EP; this exists so audio init stops blocking everything behind it.
 */
#define APU_DSP_ACK_MAX 8
#define GP_DOORBELL_OFFSET 0x810u
static uint32_t s_dsp_ack[APU_DSP_ACK_MAX];
static int s_dsp_ack_count = -1;
static int s_dsp_ack_auto;                /* =auto: derive from GPSADDR */
static uint32_t s_dsp_ack_auto_page;      /* the page last reported */
static volatile int s_gp_in_reset;        /* last GPRST write held the GP */

static void dsp_ack_init(void)
{
    const char *spec = getenv("RECOMP_APU_DSP_ACK");
    char buf[256], *p, *end;

    s_dsp_ack_count = 0;
    if (!spec || !*spec)
        spec = "auto";                    /* default: derive it */
    if (!strcmp(spec, "0") || !strcmp(spec, "off"))
        return;
    if (!strcmp(spec, "auto")) {
        s_dsp_ack_auto = 1;
        fprintf(stderr, "[APU] DSP doorbell ack: auto (GP scratch page 0"
                        " + 0x%X, from GPSADDR)\n", GP_DOORBELL_OFFSET);
        return;
    }
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (p = buf; *p && s_dsp_ack_count < APU_DSP_ACK_MAX; ) {
        unsigned long v = strtoul(p, &end, 0);
        if (end == p)
            break;
        if (v)
            s_dsp_ack[s_dsp_ack_count++] = (uint32_t)v;
        p = (*end == ',') ? end + 1 : end;
    }
    if (s_dsp_ack_count)
        fprintf(stderr, "[APU] DSP doorbell ack: %d address(es), first 0x%08X\n",
                s_dsp_ack_count, s_dsp_ack[0]);
}

/* SUM EVERY MIXBIN THE GUEST ROUTED TO, NOT JUST THE FIRST TWO.
 *
 * Default ON. RECOMP_APU_MIXDOWN_ALL=0 restores the previous two-bin read,
 * because this changes audible output for every title and an escape hatch
 * costs one branch. */
static int mcpx_apu_mixdown_all(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_APU_MIXDOWN_ALL");
        on = (e && *e) ? (atoi(e) != 0) : 1;
    }
    return on;
}

/* RECOMP_APU_DOWNMIX=0 goes back to the old even-left/odd-right fold of bins
 * 0..5 (default 1: the 5.1 -> stereo matrix). */
static int mcpx_apu_surround_downmix(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_APU_DOWNMIX");
        on = (e && *e) ? (atoi(e) != 0) : 1;
    }
    return on;
}

/* GPRST (GP region + 0xFFFC): the GP runs only with both reset bits set, as
 * in xemu's gp_write. Nothing else models the GP, so this is kept for the
 * =auto ack alone. Before the first write the GP counts as running: a title
 * that never touches GPRST keeps its ack. */
void mcpx_apu_dsp_gprst_write(uint32_t val)
{
    const uint32_t run = NV_PAPU_GPRST_GPRST | NV_PAPU_GPRST_GPDSPRST;
    int held = (val & run) != run;

    if (held != s_gp_in_reset && s_dsp_ack_auto)
        fprintf(stderr, "[APU] GPRST 0x%X: GP %s; DSP doorbell ack %s\n",
                val, held ? "held in reset" : "running",
                held ? "paused" : "resumed");
    s_gp_in_reset = held;
}

/* The doorbell for =auto: SGE[0] of the GP scratch table + 0x810, re-read on
 * every poll, so the slot always lies in the page the table names now. NULL
 * while GPSADDR is unset, the table's first entry names no page, or the GP
 * is held in reset: a title that tears DirectSound down frees the scratch,
 * and a dword cleared there after that would land in whatever reuses the
 * page. */
static uint32_t *dsp_ack_auto_slot(MCPXAPUState *d)
{
    uint32_t sge = qatomic_read(&d->regs[NV_PAPU_GPSADDR]), page;

    if (!sge || s_gp_in_reset)
        return NULL;
    page = *(const uint32_t *)mcpx_apu_phys(sge);
    if (!page || (page & 0xFFF))
        return NULL;                       /* table not filled in yet */
    if (page != s_dsp_ack_auto_page) {
        s_dsp_ack_auto_page = page;
        fprintf(stderr, "[APU] DSP doorbell: GP scratch SGE table 0x%08X maps"
                        " page 0x%08X (%s); doorbell at physical 0x%08X\n",
                sge, page, mcpx_apu_phys_class(page),
                page + GP_DOORBELL_OFFSET);
    }
    return (uint32_t *)(mcpx_apu_phys(page) + GP_DOORBELL_OFFSET);
}

/* The EP's program memory, as DirectSound expects to find it.
 *
 * DirectSound boots the EP with its Dolby encoder image (the XBE's DOLBY
 * section: the EP's boot DMA copies it into P memory at 0xFE85A000) and then,
 * at the end of every work pass, checks that P:6 still holds the image's
 * signature, 0xCCCCCC. If it does not, it takes the EP for crashed and boots
 * it again: resets the GP and EP, rewrites their registers and stalls the
 * calling thread for 10 ms (MoH: European Assault, sub_002EEBD8 ->
 * sub_002EE998). The EP is not emulated, so P memory never held the image:
 * every pass rebooted it, a quarter of the game thread's time went into that
 * stall, and the audio was cut each time the DSP registers were rewritten.
 *
 * So once DirectSound has booted the EP the first time (it programs the EP's
 * output registers there, 0x402C/0x403C), the signature word reads what the
 * image put there. ponytail: the signature only, not the image -- nothing
 * runs it. */
#define EP_PMEM_SIGNATURE_VA 0xFE85A018u
#define EP_IMAGE_SIGNATURE   0x00CCCCCCu

extern ptrdiff_t xbox_GetMemoryOffset(void);

static void ep_image_signature(MCPXAPUState *d)
{
    volatile uint32_t *w;
    ptrdiff_t off = xbox_GetMemoryOffset();

    if (!off || !qatomic_read(&d->regs[0x403C]))
        return;                         /* the EP not booted yet */
    w = (volatile uint32_t *)((uintptr_t)EP_PMEM_SIGNATURE_VA + off);
    if (*w != EP_IMAGE_SIGNATURE) {
        static int shown;
        if (!shown++)
            fprintf(stderr, "[APU] EP booted: Dolby image signature set at"
                            " 0x%08X\n", EP_PMEM_SIGNATURE_VA);
        *w = EP_IMAGE_SIGNATURE;
    }
}

void mcpx_apu_dsp_ack_poll(MCPXAPUState *d)
{
    int i;

    if (s_dsp_ack_count < 0)
        dsp_ack_init();
    if (!d->ram_ptr)
        return;
    ep_image_signature(d);
    if (s_dsp_ack_auto) {
        uint32_t *slot = dsp_ack_auto_slot(d);
        if (slot && *slot) {
            static int shown;
            if (shown++ < 3)
                fprintf(stderr, "[APU] DSP doorbell (auto): command 0x%08X"
                                " acknowledged\n", *slot);
            *slot = 0;
        }
    }
    for (i = 0; i < s_dsp_ack_count; i++) {
        uint32_t *slot = (uint32_t *)(d->ram_ptr + s_dsp_ack[i]);
        if (*slot) {
            static int shown[APU_DSP_ACK_MAX];
            if (shown[i]++ < 3)
                fprintf(stderr, "[APU] DSP doorbell 0x%08X: command 0x%08X"
                                " acknowledged\n", s_dsp_ack[i], *slot);
            *slot = 0;
        }
    }
}

void mcpx_apu_dsp_init(MCPXAPUState *d)
{
    /* The doorbell ack's state is file-static, so it outlives an instance:
     * a GP the last instance held in reset would leave this one's ack
     * paused, and the RECOMP_APU_DSP_ACK setting would never be read again.
     * Start from what a fresh process has. */
    s_dsp_ack_count = -1;                  /* re-read on the first poll */
    s_dsp_ack_auto = 0;
    s_dsp_ack_auto_page = 0;
    s_gp_in_reset = 0;

    /* Allocate minimal DSP state for GP and EP.
     * We need these to exist so reset doesn't crash,
     * but they won't actually run DSP programs. */
    d->gp.dsp = (DSPState *)calloc(1, sizeof(DSPState));
    d->ep.dsp = (DSPState *)calloc(1, sizeof(DSPState));

    if (d->gp.dsp) d->gp.dsp->is_gp = true;
    if (d->ep.dsp) d->ep.dsp->is_gp = false;

    d->gp.realtime = false;
    d->ep.realtime = false;

    fprintf(stderr, "[APU] DSP GP/EP initialized (STUBBED - passthrough mode)\n");
}

/* Called after the frame thread is joined. Only mcpx_apu_reset_locked
 * (currently uncalled) reads this state, and it would run on that thread.
 * Safe to call twice. */
void mcpx_apu_dsp_finalize(MCPXAPUState *d)
{
    free(d->gp.dsp);
    free(d->ep.dsp);
    d->gp.dsp = NULL;
    d->ep.dsp = NULL;
}

void mcpx_apu_update_dsp_preference(MCPXAPUState *d)
{
    /* In the real xemu, this reads settings to decide whether
     * GP/EP should run in realtime or cached mode. We ignore it. */
    (void)d;
}

/* RECOMP_APU_3D: energy of the final stereo output (post downmix, post clamp), read and cleared by apu_vp.c's [RMS] line. */
static double s_out_sq[2];
void mcpx_apu_dsp_take_lr(double *l, double *r)
{
    *l = s_out_sq[0]; *r = s_out_sq[1];
    s_out_sq[0] = s_out_sq[1] = 0.0;
}

/* Stereo width in percent, 0 (mono) .. 100 (the game's own mix); default 30. RECOMP_AUDIO_WIDTH (ini audio_width) sets it at start, the
 * Recomp Settings row changes it live. */
static volatile float s_width = -1.0f;
int apu_stereo_width_get(void)
{
    if (s_width < 0.0f) {
        const char *e = getenv("RECOMP_AUDIO_WIDTH");
        int v = e && *e ? atoi(e) : 100;
        s_width = v <= 0 ? 0.0f : 1.0f;     /* two modes only: 0 = mono, anything else = the game's own mix */
    }
    return (int)(s_width * 100.0f + 0.5f);
}
void apu_stereo_width_set(int pct)
{
    s_width = pct <= 0 ? 0.0f : 1.0f;
}

/* ECHO (room sound). The game thread (echo.c) casts a few rays round the player and publishes how enclosed the place is (0 open air .. 1 closed
 * room), its size in metres and a reverb time. Two parts, both mixed over the final stereo:
 *  1. REVERB: a smooth 8-line feedback delay network (Householder matrix, slowly modulated delays, a damping filter in every loop so the highs die
 *     first, input diffusion, a 150 Hz .. 6 kHz band on the wet signal). This replaces the old Freeverb combs, which rang metallic and harsh.
 *  2. REPEATS: a real echo, a ping-pong delay (left, right, left ...) where each repeat is quieter and darker than the one before, so a spoken
 *     word comes back as a fading "bla, bla, bla". The delay follows the room size; the level follows the enclosure squared (closed rooms only).
 * Level: 0 Off, 1 Low, 2 Medium, 3 High (ini echo, RECOMP_ECHO). Nothing is processed at level 0. */
#define RV_N 8
#define RV_DL 4096
#define RV_PRE 4096
#define EC_DL 32768
static const int   k_rv_len[RV_N] = { 1031, 1327, 1523, 1801, 2111, 2437, 2749, 3079 };      /* primes: 21 .. 64 ms */
static const float k_rv_rate[RV_N] = { 0.31f, 0.43f, 0.37f, 0.53f, 0.29f, 0.47f, 0.41f, 0.59f };   /* delay wobble, Hz */
static const int   k_rv_apl[4] = { 142, 107, 379, 277 };
static const float k_rv_sl[RV_N] = { 1, 1, -1, -1, 1, 1, -1, -1 }, k_rv_sr[RV_N] = { 1, -1, 1, -1, -1, 1, -1, 1 };
static float s_rv_line[RV_N][RV_DL], s_rv_lp[RV_N], s_rv_ph[RV_N], s_rv_g[RV_N];
static float s_rv_ap[4][512], s_rv_pre[RV_PRE];
static int   s_rv_ai[4], s_rv_w, s_rv_pi, s_rv_clear = 1;
static float s_rv_in = 0.3f, s_rv_rt_cur = -1.0f, s_rv_wet, s_rv_pd = 200.0f, s_rv_lo[2], s_rv_hi[2];
static float s_ec_bl[EC_DL], s_ec_br[EC_DL], s_ec_lpl, s_ec_lpr, s_ec_amt, s_ec_dl = 9600.0f;
static int   s_ec_w;
/* The echo is fed from a SEND bus, not from the dry mix: apu_vp.c adds every voice to g_apu_echo_send[] scaled by its class, so each kind of
 * sound has its own echo level. Classes: 0 dialogue (the software-mix ring's centre bin), 1 music (the ring's other bins), 2 effects (every
 * hardware voice: shots, steps, grenades). Percent, ini echo_dialogue / echo_music / echo_fx, env RECOMP_ECHO_DIALOGUE / _MUSIC / _FX. */
float g_apu_echo_send[NUM_SAMPLES_PER_FRAME];
static volatile float s_echo_cls[3] = { -1.0f, -1.0f, -1.0f };
float apu_echo_cls(int c)
{
    if (s_echo_cls[c] < 0.0f) {
        static const char *k_env[3] = { "RECOMP_ECHO_DIALOGUE", "RECOMP_ECHO_MUSIC", "RECOMP_ECHO_FX" };
        static const int k_def[3] = { 150, 0, 60 };
        const char *e = getenv(k_env[c]);
        int v = e && *e ? atoi(e) : k_def[c];
        s_echo_cls[c] = (float)(v < 0 ? 0 : v > 300 ? 300 : v) / 100.0f;
    }
    return s_echo_cls[c];
}
int  apu_echo_cls_get(int c) { return (int)(apu_echo_cls(c) * 100.0f + 0.5f); }
void apu_echo_cls_set(int c, int pct) { s_echo_cls[c] = (float)(pct < 0 ? 0 : pct > 300 ? 300 : pct) / 100.0f; }
static volatile int   s_echo_level = -1;
static volatile float s_echo_room = 0.0f, s_echo_size = 6.0f, s_echo_rt = 0.5f;
int apu_echo_get(void)
{
    if (s_echo_level < 0) {
        const char *e = getenv("RECOMP_ECHO");
        int v = e && *e ? atoi(e) : 2;
        s_echo_level = v < 0 ? 0 : v > 3 ? 3 : v;
    }
    return s_echo_level;
}
void apu_echo_set(int lv) { s_echo_level = lv < 0 ? 0 : lv > 3 ? 3 : lv; }
/* room: 0..1 enclosure, size_m: mean distance to the walls, rt60: seconds */
void apu_echo_room(float room, float size_m, float rt60)
{
    s_echo_room = room < 0.0f ? 0.0f : room > 1.0f ? 1.0f : room;
    s_echo_size = size_m;
    s_echo_rt = rt60;
}

/* once per 32-sample frame: smooth the levels, refresh the loop gains when the reverb time moved. Returns 1 when the effect runs. */
static int rv_prepare(void)
{
    static const float k_lv[4] = { 0.0f, 0.5f, 1.0f, 1.6f };
    int lv = apu_echo_get();
    float room = s_echo_room, rt = s_echo_rt, pd, dl, tw, te;
    tw = k_lv[lv] * 0.50f * room;                           /* reverb level */
    te = k_lv[lv] * 0.55f * room * room;                    /* repeats: closed rooms only */
    s_rv_wet += (tw - s_rv_wet) * 0.02f;
    s_ec_amt += (te - s_ec_amt) * 0.02f;
    if (lv == 0 && s_rv_wet < 0.0005f && s_ec_amt < 0.0005f) {
        if (!s_rv_clear) {
            memset(s_rv_line, 0, sizeof s_rv_line); memset(s_rv_ap, 0, sizeof s_rv_ap); memset(s_rv_pre, 0, sizeof s_rv_pre);
            memset(s_rv_lp, 0, sizeof s_rv_lp); memset(s_ec_bl, 0, sizeof s_ec_bl); memset(s_ec_br, 0, sizeof s_ec_br);
            s_rv_lo[0] = s_rv_lo[1] = s_rv_hi[0] = s_rv_hi[1] = s_ec_lpl = s_ec_lpr = 0.0f;
            s_rv_clear = 1;
        }
        return 0;
    }
    s_rv_clear = 0;
    rt = rt < 0.2f ? 0.2f : rt > 2.5f ? 2.5f : rt;
    if (fabsf(rt - s_rv_rt_cur) > 0.005f) {
        float gm = 0.0f;
        int i;
        s_rv_rt_cur = rt;
        for (i = 0; i < RV_N; i++) {
            s_rv_g[i] = powf(10.0f, -3.0f * (float)k_rv_len[i] / (rt * 48000.0f));
            gm += s_rv_g[i];
        }
        gm /= (float)RV_N;
        s_rv_in = sqrtf(1.0f - gm * gm);                    /* wet RMS = dry RMS at wet 1 */
    }
    pd = 2.0f * s_echo_size / 343.0f * 48000.0f * 0.5f;     /* first wall bounce */
    pd = pd < 96.0f ? 96.0f : pd > 2000.0f ? 2000.0f : pd;
    s_rv_pd += (pd - s_rv_pd) * 0.01f;
    dl = (0.09f + 0.012f * s_echo_size) * 48000.0f;         /* time between repeats: 0.12 s in a closet, 0.33 s at 20 m */
    dl = dl < 5300.0f ? 5300.0f : dl > 21000.0f ? 21000.0f : dl;
    s_ec_dl += (dl - s_ec_dl) * 0.002f;                     /* slow, so a change of room does not bend the pitch */
    return 1;
}
static inline void rv_sample(float *left, float *right, float in)
{
    float x, o[RV_N], sum = 0.0f, wl = 0.0f, wr = 0.0f, a, el, er, fl, fr;
    int i, k, rp = (s_rv_pi - (int)s_rv_pd) & (RV_PRE - 1);

    /* --- reverb --- */
    s_rv_pre[s_rv_pi] = in;
    x = s_rv_pre[rp] + 1e-20f;
    s_rv_pi = (s_rv_pi + 1) & (RV_PRE - 1);
    for (k = 0; k < 4; k++) {                               /* input diffusion: smears the clicks of a shot into a cloud */
        int j = s_rv_ai[k];
        float b = s_rv_ap[k][j], y = b - 0.6f * x;
        s_rv_ap[k][j] = x + 0.6f * b;
        if (++s_rv_ai[k] >= k_rv_apl[k]) s_rv_ai[k] = 0;
        x = y;
    }
    for (i = 0; i < RV_N; i++) {
        float d = (float)k_rv_len[i] + 6.0f * sinf(s_rv_ph[i]), f, v;
        int di = (int)d, p0, p1;
        f = d - (float)di;
        p0 = (s_rv_w - di) & (RV_DL - 1);
        p1 = (p0 - 1) & (RV_DL - 1);
        v = s_rv_line[i][p0] * (1.0f - f) + s_rv_line[i][p1] * f;
        s_rv_ph[i] += 6.2831853f * k_rv_rate[i] / 48000.0f;
        if (s_rv_ph[i] > 6.2831853f) s_rv_ph[i] -= 6.2831853f;
        s_rv_lp[i] += 0.6f * (v - s_rv_lp[i]);              /* damping: each trip round the loop loses some highs */
        o[i] = s_rv_lp[i] * s_rv_g[i];
        sum += o[i];
    }
    sum *= 0.25f;                                           /* Householder: x - 2/N * sum(x), energy preserving */
    for (i = 0; i < RV_N; i++) {
        s_rv_line[i][s_rv_w] = o[i] - sum + x * s_rv_in * ((i & 1) ? -1.0f : 1.0f) * 0.7071f;
        wl += k_rv_sl[i] * o[i];
        wr += k_rv_sr[i] * o[i];
    }
    s_rv_w = (s_rv_w + 1) & (RV_DL - 1);
    wl *= 0.3536f; wr *= 0.3536f;
    s_rv_lo[0] += 0.02f * (wl - s_rv_lo[0]); wl -= s_rv_lo[0];     /* low cut ~150 Hz: no mud */
    s_rv_lo[1] += 0.02f * (wr - s_rv_lo[1]); wr -= s_rv_lo[1];
    s_rv_hi[0] += 0.55f * (wl - s_rv_hi[0]); wl = s_rv_hi[0];      /* high cut ~6 kHz: no hiss, no harshness */
    s_rv_hi[1] += 0.55f * (wr - s_rv_hi[1]); wr = s_rv_hi[1];

    /* --- repeats: ping-pong, every pass quieter (x0.5) and darker --- */
    a = s_ec_dl;
    {
        int di = (int)a, p0, p1;
        float f = a - (float)di;
        p0 = (s_ec_w - di) & (EC_DL - 1);
        p1 = (p0 - 1) & (EC_DL - 1);
        el = s_ec_bl[p0] * (1.0f - f) + s_ec_bl[p1] * f;
        er = s_ec_br[p0] * (1.0f - f) + s_ec_br[p1] * f;
    }
    s_ec_lpl += 0.45f * (el - s_ec_lpl);
    s_ec_lpr += 0.45f * (er - s_ec_lpr);
    fl = in * 0.7f + s_ec_lpr * 0.5f + 1e-20f;              /* the right repeat feeds the left one ... */
    fr = s_ec_lpl * 0.5f + 1e-20f;                          /* ... and the left feeds the right: left, right, left ... */
    s_ec_bl[s_ec_w] = fl;
    s_ec_br[s_ec_w] = fr;
    s_ec_w = (s_ec_w + 1) & (EC_DL - 1);

    *left  += s_rv_wet * wl + s_ec_amt * s_ec_lpl;
    *right += s_rv_wet * wr + s_ec_amt * s_ec_lpr;
}

/* HEADPHONE SURROUND. The game mixes every sound over six bins (FL FR FC LFE RL RR). The plain stereo fold sends a rear sound to one ear at -3 dB, so
 * front and back sound the same. Here each bin becomes a virtual speaker round the head (FL -30, FR +30, FC 0, RL -110, RR +110 degrees) and each speaker
 * is rendered to two ears with the cues the brain uses: the far ear hears it later (a fractional delay, the Woodworth head model), duller (a one-pole
 * low-pass, the head's shadow) and quieter; a speaker behind is also darkened a little and made quieter (the ear's own shadow), which is what tells
 * front from back. Level 0 off, 1 low .. 3 high = how much of the result replaces the plain fold. Five delay lines, a few multiply-adds per sample. */
static volatile int s_hp_level = -1;
int apu_surround_get(void)
{
    if (s_hp_level < 0) {
        const char *e = getenv("RECOMP_SURROUND");
        int v = e && *e ? atoi(e) : 0;
        s_hp_level = v < 0 ? 0 : v > 3 ? 3 : v;
    }
    return s_hp_level;
}
void apu_surround_set(int v) { s_hp_level = v < 0 ? 0 : v > 3 ? 3 : v; }

typedef struct {
    int   bin, rear, side;          /* side: -1 left speaker, +1 right speaker */
    float dly, af, gf, ar, gr;      /* far-ear delay (samples), far low-pass coef, far gain, rear low-pass coef, rear gain */
    float dl[64], zf, zr;
    int   w;
} HpSpk;
static HpSpk s_hp[4];
static int   s_hp_ready;
static void hp_setup(void)
{
    static const int   bins[4] = { 0, 1, 4, 5 };
    static const float azd[4]  = { -30.0f, 30.0f, -110.0f, 110.0f };
    int k;
    for (k = 0; k < 4; k++) {
        HpSpk *s = &s_hp[k];
        float a = azd[k] * 0.0174533f, sn = sinf(a), as = fabsf(sn), phi = asinf(as);
        memset(s, 0, sizeof *s);
        s->bin = bins[k]; s->rear = k >= 2; s->side = azd[k] < 0.0f ? -1 : 1;
        s->dly = 0.000255f * (as + phi) * 48000.0f;
        s->af  = expf(-6.2831853f * (12000.0f - 10000.0f * as) / 48000.0f);
        s->gf  = 1.0f - 0.4f * as;
        s->ar  = expf(-6.2831853f * 5500.0f / 48000.0f);
        s->gr  = s->rear ? 0.85f : 1.0f;
    }
    s_hp_ready = 1;
}
static void hp_render(float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME], int i, float *hl, float *hr)
{
    int k;
    float l = 0.7071f * mixbins[2][i] + 0.5f * mixbins[3][i], r = l;
    for (k = 0; k < 4; k++) {
        HpSpk *s = &s_hp[k];
        float x = mixbins[s->bin][i], fe, pos, fr;
        int i0, i1;
        if (s->rear) { s->zr += (1.0f - s->ar) * (x - s->zr); x = s->zr; }
        s->dl[s->w & 63] = x;
        pos = (float)s->w - s->dly;
        i0 = (int)floorf(pos); fr = pos - (float)i0; i1 = i0 + 1;
        fe = s->dl[i0 & 63] * (1.0f - fr) + s->dl[i1 & 63] * fr;
        s->zf += (1.0f - s->af) * (fe - s->zf);
        fe = s->zf * s->gf * s->gr;
        x *= s->gr;
        s->w++;
        if (s->side < 0) { l += x; r += fe; } else { r += x; l += fe; }
    }
    *hl = l; *hr = r;
}

void mcpx_apu_dsp_frame(MCPXAPUState *d,
                         float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    int rv_on = rv_prepare();
    if (s_width < 0.0f) (void)apu_stereo_width_get();
    /* Bypass DSP: take mixbin 0 (front-left) and mixbin 1 (front-right)
     * and write them directly to the monitor frame buffer as the final
     * EP output.
     *
     * The Xbox DirectSound typically routes:
     *   Mixbin 0 = Front Left
     *   Mixbin 1 = Front Right
     *   Mixbin 2 = Center (often unused in stereo)
     *   Mixbin 3 = LFE
     *   Mixbin 4-5 = Rear L/R
     *
     * For stereo output, bins 0 and 1 are what we want.
     */

    int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;

    if (d->monitor.point != MCPX_APU_DEBUG_MON_VP) {
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            /* Bins 2..31 used to be computed and then dropped on the floor.
             * On hardware the GP and EP mix the submixes down; here they are
             * stubs, so thirty of thirty-two bins were discarded every frame
             * with no counter anywhere to say so.
             *
             * Measured on Jet Set Radio Future, one 200 s gameplay run, with
             * a positive control moving beside it:
             *
             *     [APU-BIN] 2D heard=557466 lost=0
             *               3D heard=0      lost=377768
             *               lost by bin: 6,7,8,9,10
             *
             * 557,466 music voice-frames heard and none lost; 377,768 effect
             * voice-frames produced correctly and thrown away. The title's 3D
             * positional voices -- its sound effects -- are routed to bins 6
             * to 10 by the guest's own V0BIN..V3BIN, and music on 2D voices
             * lands in bins 0 and 1, which is why the music was always
             * audible and no effect ever was. Every instrument upstream of
             * this line read healthy.
             *
             * Gating the HRTF submix override was tried first and did not fix
             * it, so the defect is the width of this mixdown and nothing else.
             *
             * Even bins left, odd bins right, which preserves the stereo
             * pairing the guest set up -- bins 6/7 and 8/9 arrive with matched
             * counts. This is not what a real EP does; it is the cheapest
             * mixdown that stops discarding audio. */
            float left, right;
            if (mcpx_apu_mixdown_all()) {
                left = 0.0f;
                right = 0.0f;
                if (mcpx_apu_surround_downmix()) {
                    /* DirectSound's own 5.1 bins: 0 FL, 1 FR, 2 FC, 3 LFE,
                     * 4 RL, 5 RR. MoH pans every effect over all six, so
                     * "even left, odd right" sent the centre only to the
                     * left, the LFE only to the right and made anything
                     * behind the listener lopsided. Fold them like a
                     * stereo downmix: centre and rears at -3 dB to their
                     * side, LFE at -6 dB to both. */
                    const float k = 0.7071f, lfe = 0.5f;
                    left  = mixbins[0][i] + k * mixbins[2][i] + lfe * mixbins[3][i] + k * mixbins[4][i];
                    right = mixbins[1][i] + k * mixbins[2][i] + lfe * mixbins[3][i] + k * mixbins[5][i];
                    for (int b = 6; b < NUM_MIXBINS; ++b) {
                        if (b & 1) right += mixbins[b][i];
                        else       left  += mixbins[b][i];
                    }
                    if (apu_surround_get() > 0) {
                        static const float mixv[4] = { 0.0f, 0.5f, 0.8f, 1.0f };
                        float s = mixv[apu_surround_get() & 3], hl, hr, ex_l = 0.0f, ex_r = 0.0f;
                        int b;
                        if (!s_hp_ready) hp_setup();
                        hp_render(mixbins, i, &hl, &hr);
                        for (b = 6; b < NUM_MIXBINS; ++b) { if (b & 1) ex_r += mixbins[b][i]; else ex_l += mixbins[b][i]; }
                        left  += s * (hl + ex_l - left);
                        right += s * (hr + ex_r - right);
                    }
                } else {
                    for (int b = 0; b < NUM_MIXBINS; ++b) {
                        if (b & 1) right += mixbins[b][i];
                        else       left  += mixbins[b][i];
                    }
                }
            } else {
                left = mixbins[0][i];
                right = mixbins[1][i];
            }
            /* Stereo width (mid/side). The game pans a source past ~45 degrees from the nose entirely into one ear (the other ear
             * gets exactly nothing), and a sound turned to the side vanishes on headphones. M = (L+R)/2, S = (L-R)/2,
             * L' = M + w*S, R' = M - w*S: a centred sound is unchanged, nothing gets louder than the louder ear was, w = 1 is the
             * game's own mix and w = 0 is mono. Two multiply-adds per frame. */
            if (s_width < 1.0f) {
                const float m = 0.5f * (left + right), s = 0.5f * (left - right) * s_width;
                left = m + s;
                right = m - s;
            }
            if (rv_on) rv_sample(&left, &right, g_apu_echo_send[i]);

            /* Clamp to [-1, 1] range */
            if (left > 1.0f) left = 1.0f;
            if (left < -1.0f) left = -1.0f;
            if (right > 1.0f) right = 1.0f;
            if (right < -1.0f) right = -1.0f;

            /* RECOMP_AUDIO_SWAP=1: left and right trade places at the very end (an A/B for "sound fades on one side": does the
             * fade follow the output channel, or the content?). Off by default, one test of a cached flag. */
            {
                static int swap = -1;
                if (swap < 0) {
                    const char *e = getenv("RECOMP_AUDIO_SWAP");
                    swap = e && *e == '1';
                }
                if (swap) { float t = left; left = right; right = t; }
            }

            s_out_sq[0] += (double)left * left;
            s_out_sq[1] += (double)right * right;

            /* Convert to 16-bit and write (not accumulate) into frame buffer.
             * Each of the 8 sub-frames writes its own 32-sample slice. */
            d->monitor.frame_buf[off + i][0] = (int16_t)(left * 32767.0f);
            d->monitor.frame_buf[off + i][1] = (int16_t)(right * 32767.0f);
        }
    }

    memset(g_apu_echo_send, 0, sizeof g_apu_echo_send);     /* the echo send bus is rebuilt every frame */
    g_dbg.gp.cycles = 0;
    g_dbg.ep.cycles = 0;
}
