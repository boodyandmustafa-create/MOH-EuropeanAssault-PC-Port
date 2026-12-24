/* WHERE THE GRAPHICS CARD'S TIME GOES (development only: runs while the file perf_record.on exists in the game's folder, or RECOMP_GPUT=1).
 * Included by nv2a_gpu.c after s_dev / s_ctx / s_frame.
 *
 * One frame in GP_EVERY is measured: every change of the kind of work (gp_set) puts one timestamp into the command stream, read back a few
 * frames later and never waited for. Nothing that is drawn changes. A pass marks itself with  int g = gp_push(GP_X); ... gp_set(g);
 * Every 5 s one [GPUT] line: ms per frame for each kind, and the card's true busy time from its driver (gpu_busy.c). Time in which the card
 * waits for the processor falls on the kind that was being sent then (mostly the world draws): compare the sum with "busy". */

enum {
    GP_OTHER, GP_WORLD, GP_WORLD_PLX, GP_WORLD_GLOSS, GP_WORLD_BOTH, GP_WORLD_PBR, GP_TREE, GP_BODY, GP_BODY_WET, GP_BLEND, GP_GUN_LIT, GP_GUN,
    GP_HUD, GP_SMALL, GP_AO, GP_AO_OVER, GP_SHINE, GP_XLIGHT, GP_SKY, GP_PLANES, GP_MBLUR, GP_DEPTHCOPY, GP_POOL, GP_WALLBLOOD, GP_GIBS, GP_CRATE,
    GP_PRINTS, GP_PUFF, GP_LENSFX, GP_LENSWATER, GP_FILTER, GP_GUNENV, GP_FXAA, GP_HUD2, GP_PRESENT, GP_AFTER, GP_N
};
static const char *const k_gp_name[GP_N] = {
    "other", "world", "world+parallax", "world+gloss", "world+parallax+gloss", "world+normalmap", "trees", "soldiers", "soldiers-wet", "blended",
    "gun-lit", "gun-pass", "hud", "small-targets", "ao+contact", "ao-over", "shine", "explosion-light", "sky", "planes", "motion-blur", "depth-copy",
    "pools", "wall-blood", "gibs", "crate", "prints", "puffs", "lens-flare", "lens-water", "filter", "gun-mirror", "fxaa-blit", "hud-late",
    "reshade+present", "after-present"
};

#define GP_MAX 1200
#define GP_EVERY 20u
typedef struct {
    ID3D11Query *q[GP_MAX], *ps;
    uint8_t cat[GP_MAX];
    int n, on, over;
} GpSlot;
static GpSlot *s_gp;                    /* one per TQ_RING slot, made on first use */
static int s_gp_state = -1;             /* -1 not decided, 0 off, 1 on */
static int s_gp_cur = -1;               /* the slot being written now, -1: this frame is not measured */
static int s_gp_cat;                    /* the kind of work now */
static double s_gp_ms[GP_N], s_gp_frame_ms;
static uint32_t s_gp_cnt[GP_N], s_gp_frames, s_gp_lost;
static double s_gp_stat[4];             /* vertices shaded, triangles, pixels shaded; per measured frame */

extern void gpu_busy_poll(void);                                /* gpu_busy.c */
extern int gpu_busy_take(double *percent, double *mhz);

static int gp_enabled(void)
{
    if (s_gp_state < 0) {
        const char *e = getenv("RECOMP_GPUT");
        s_gp_state = e ? atoi(e) > 0 : GetFileAttributesA("perf_record.on") != INVALID_FILE_ATTRIBUTES;
        if (s_gp_state && !(s_gp = (GpSlot *)calloc(4, sizeof *s_gp)))
            s_gp_state = 0;
        if (s_gp_state)
            fprintf(stderr, "[GPUT] measuring one frame in %u\n", GP_EVERY);
    }
    return s_gp_state;
}

static void gp_set(int cat)
{
    GpSlot *g;
    s_gp_cat = cat;
    if (s_gp_cur < 0)
        return;
    g = &s_gp[s_gp_cur];
    if (g->n && g->cat[g->n - 1] == (uint8_t)cat)
        return;
    if (g->n >= GP_MAX) {
        g->over = 1;
        return;
    }
    if (!g->q[g->n]) {
        D3D11_QUERY_DESC qt = { D3D11_QUERY_TIMESTAMP, 0 };
        if (FAILED(ID3D11Device_CreateQuery(s_dev, &qt, &g->q[g->n]))) {
            g->q[g->n] = NULL;
            g->over = 1;
            return;
        }
    }
    ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)g->q[g->n]);
    g->cat[g->n++] = (uint8_t)cat;
}

static int gp_push(int cat)
{
    int was = s_gp_cat;
    gp_set(cat);
    return was;
}

/* from gpu_time_frame, just after slot i was opened */
static void gp_open(int i)
{
    static uint32_t turn;
    GpSlot *g;
    s_gp_cur = -1;
    if (!gp_enabled())
        return;
    g = &s_gp[i];
    g->on = 0;
    if (++turn % GP_EVERY)
        return;
    g->n = 0;
    g->over = 0;
    g->on = 1;
    s_gp_cur = i;
    if (!g->ps) {
        D3D11_QUERY_DESC qp = { D3D11_QUERY_PIPELINE_STATISTICS, 0 };
        if (FAILED(ID3D11Device_CreateQuery(s_dev, &qp, &g->ps)))
            g->ps = NULL;
    }
    if (g->ps)
        ID3D11DeviceContext_Begin(s_ctx, (ID3D11Asynchronous *)g->ps);
    gp_set(GP_OTHER);
}

/* just before the slot's last timestamp */
static void gp_close(void)
{
    if (s_gp_cur >= 0 && s_gp[s_gp_cur].ps)
        ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)s_gp[s_gp_cur].ps);
    s_gp_cur = -1;
}

/* slot i has arrived: a = its first timestamp, b = its last */
static void gp_collect(int i, UINT64 a, UINT64 b, UINT64 freq)
{
    static UINT64 t[GP_MAX + 1];
    static uint8_t seen[GP_N];
    GpSlot *g;
    int k;
    if (s_gp_state <= 0 || !s_gp[i].on)
        return;
    g = &s_gp[i];
    g->on = 0;
    if (g->over || !g->n) {
        s_gp_lost++;
        return;
    }
    for (k = 0; k < g->n; k++)
        if (ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)g->q[k], &t[k], sizeof t[k], D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
            s_gp_lost++;
            return;
        }
    t[g->n] = b;
    for (k = 0; k < g->n; k++)
        if (t[k + 1] < t[k]) {
            s_gp_lost++;
            return;
        }
    memset(seen, 0, sizeof seen);
    for (k = 0; k < g->n; k++) {
        s_gp_ms[g->cat[k]] += (double)(t[k + 1] - t[k]) * 1000.0 / (double)freq;
        seen[g->cat[k]] = 1;
    }
    for (k = 0; k < GP_N; k++)
        s_gp_cnt[k] += seen[k];
    s_gp_frame_ms += (double)(b - a) * 1000.0 / (double)freq;
    s_gp_frames++;
    if (g->ps) {
        D3D11_QUERY_DATA_PIPELINE_STATISTICS p;
        if (ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)g->ps, &p, sizeof p, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
            s_gp_stat[0] += (double)p.VSInvocations;
            s_gp_stat[1] += (double)p.CPrimitives;
            s_gp_stat[2] += (double)p.PSInvocations;
            s_gp_stat[3] += 1.0;
        }
    }
}

/* once a frame; one line every 5 s */
static void gp_report(void)
{
    static double t0;
    static uint32_t frames;
    double t, pct = 0.0, mhz = 0.0, n;
    char line[1600];
    int k, o = 0, have;
    if (s_gp_state <= 0)
        return;
    gpu_busy_poll();
    t = now_ms();
    if (!t0) {
        t0 = t;
        return;
    }
    frames++;
    if (t - t0 < 5000.0)
        return;
    have = gpu_busy_take(&pct, &mhz);
    if (s_gp_frames) {
        n = (double)s_gp_frames;
        for (k = 0; k < GP_N && o < (int)sizeof line - 60; k++)
            if (s_gp_cnt[k])
                o += snprintf(line + o, sizeof line - (size_t)o, "%s %.3f; ", k_gp_name[k], s_gp_ms[k] / n);
        fprintf(stderr, "[GPUT] %u frames of %.2f ms (%u measured, %.2f ms, %u lost) | card busy %.0f%% = %.2f ms at %.0f MHz%s | verts %.0f tris %.0f pixels %.0f | %s\n",
                frames, (t - t0) / frames, s_gp_frames, s_gp_frame_ms / n, s_gp_lost, pct, pct / 100.0 * (t - t0) / frames, mhz,
                have ? "" : " (not known)", s_gp_stat[3] > 0 ? s_gp_stat[0] / s_gp_stat[3] : 0.0, s_gp_stat[3] > 0 ? s_gp_stat[1] / s_gp_stat[3] : 0.0,
                s_gp_stat[3] > 0 ? s_gp_stat[2] / s_gp_stat[3] : 0.0, line);
    }
    memset(s_gp_ms, 0, sizeof s_gp_ms);
    memset(s_gp_cnt, 0, sizeof s_gp_cnt);
    memset(s_gp_stat, 0, sizeof s_gp_stat);
    s_gp_frame_ms = 0.0;
    s_gp_frames = s_gp_lost = 0;
    frames = 0;
    t0 = t;
}
