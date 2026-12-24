/*
 * holt_voice.c -- the player (Holt) shouts when he orders the squad (compiled as part of game_patches.c, after game_sfx.c).
 *
 * The voice is not played dry. At the moment of the order the game's own physics rays are cast round the player's head and the clip is
 * rendered for THAT place: every wall that is hit returns an echo (delay = there and back at the speed of sound, weaker and duller the
 * farther it is, panned to the side the wall is on relative to the view), and an enclosed place (ceiling + close walls) adds a room tail.
 * Open ground keeps the voice nearly dry with a faint far return.
 *
 * Files: mods\recomp\holt_voice\send_*.wav (order forward), recall_*.wav (order back). Random, none repeats until all were heard.
 * Called from the generated code (sub_00124B50, the player's squad-order function, marked HOLT).
 * RECOMP_HOLT=0/1 (ini holt_voice)  RECOMP_HOLT_VOLUME=10..100 (ini holt_volume)
 */
#define HV_MAX   32
#define HV_RAYS  12
#define HV_TAIL  (SFX_RATE * 3 / 2)

typedef struct { SfxClip c[HV_MAX]; int n, left, bag[HV_MAX], last; } HvPool;
#define HV_POOLS 7
static HvPool   s_hv[HV_POOLS];   /* send, recall, air request, then HQ (3 + kind): coming, denied, too close, ready again */
static int      s_hv_on = -1, s_hv_vol = 80, s_hv_loaded;
static int16_t *s_hv_out[4];       /* a ring: a buffer is reused only long after XAudio2 is done with it */
static int      s_hv_outcap[4], s_hv_slot;
static int16_t *s_hv_buf;          /* the one being rendered */
static DWORD    s_hv_busy_until;
static float    s_hv_yaw;
static int      s_hv_hand = 1;

static void hv_cfg(void)
{
    const char *e = getenv("RECOMP_HOLT"), *v = getenv("RECOMP_HOLT_VOLUME");
    s_hv_on = !(e && e[0] == '0');
    if (v && *v) s_hv_vol = atoi(v);
    s_hv_vol = s_hv_vol < 10 ? 10 : s_hv_vol > 100 ? 100 : s_hv_vol;
}
int  game_holt_get(void)        { if (s_hv_on < 0) hv_cfg(); return s_hv_on; }
void game_holt_set(int on)      { if (s_hv_on < 0) hv_cfg(); s_hv_on = !!on; }
int  game_holtvol_get(void)     { if (s_hv_on < 0) hv_cfg(); return s_hv_vol; }
void game_holtvol_set(int v)    { if (s_hv_on < 0) hv_cfg(); s_hv_vol = v < 10 ? 10 : v > 100 ? 100 : v; }

/* camera yaw and handedness, once a frame from the view update (recomp_manual.c) */
void game_holt_view(float yaw, int hand) { s_hv_yaw = yaw; s_hv_hand = hand; }

static void hv_load(void)
{
    static const char *const nm[HV_POOLS] = { "send", "recall", "air_request", "hq_coming", "hq_denied", "hq_close", "hq_ready" };
    const char *d = getenv("RECOMP_MODS_DIR");
    int k, i;
    s_hv_loaded = 1;
    for (k = 0; k < HV_POOLS; k++) {
        for (i = 1; i <= HV_MAX; i++) {
            char path[MAX_PATH * 2];
            snprintf(path, sizeof path, "%s\\recomp\\holt_voice\\%s_%d.wav", d && d[0] ? d : "mods", nm[k], i);
            if (sfx_load_wav(path, &s_hv[k].c[s_hv[k].n]))
                s_hv[k].n++;
        }
        s_hv[k].last = -1;
    }
    fprintf(stderr, "[HOLT] files: %d send, %d recall, %d air request; HQ %d coming, %d denied, %d close, %d ready (mods\\recomp\\holt_voice)\n",
            s_hv[0].n, s_hv[1].n, s_hv[2].n, s_hv[3].n, s_hv[4].n, s_hv[5].n, s_hv[6].n);
}

static int hv_pick(HvPool *p)
{
    int i, j, k;
    if (!p->left) {                                     /* a new shuffled round */
        for (i = 0; i < p->n; i++) p->bag[i] = i;
        for (i = p->n - 1; i > 0; i--) {
            j = rand() % (i + 1); k = p->bag[i]; p->bag[i] = p->bag[j]; p->bag[j] = k;
        }
        if (p->n > 1 && p->bag[p->n - 1] == p->last) { k = p->bag[0]; p->bag[0] = p->bag[p->n - 1]; p->bag[p->n - 1] = k; }
        p->left = p->n;
    }
    return p->last = p->bag[--p->left];
}

/* what surrounds the player's head right now */
typedef struct { float dist[HV_RAYS]; float room, mean, yaw; int hand; } HvPlace;
static void hv_probe(HvPlace *pl)
{
    uint32_t pc = game_pc_get();
    float eye[3], to[3], hc = 0.0f, ce = 0.0f, mean = 0.0f;
    int i;
    for (i = 0; i < HV_RAYS; i++) pl->dist[i] = 0.0f;
    pl->room = 0.0f; pl->mean = 40.0f; pl->yaw = s_hv_yaw; pl->hand = s_hv_hand;
    if (!ed_ptr(pc) || !ed_ptr(MEM32(0x3DEA20u)))
        return;
    eye[0] = ed_f(pc + 0x90); eye[1] = ed_f(pc + 0x94); eye[2] = ed_f(pc + 0x98) + 1.5f;
    if (!(fabsf(eye[0]) + fabsf(eye[1]) > 0.001f) || !(fabsf(eye[0]) < 1e5f) || !(fabsf(eye[1]) < 1e5f))
        return;
    for (i = 0; i < HV_RAYS; i++) {
        float a = (float)i * (6.2831853f / HV_RAYS), f;
        uint32_t ob = 0;
        to[0] = eye[0] + cosf(a) * 60.0f; to[1] = eye[1] + sinf(a) * 60.0f; to[2] = eye[2];
        f = ed_cast(eye, to, 0x4006u, &ob);
        if (f < 0.0f || f >= 0.999f || (ed_ptr(ob) && MEM32(ob) == 0x317008u))
            f = 1.0f;                                   /* nothing there, or a soldier */
        else
            pl->dist[i] = f * 60.0f;
        mean += f * 60.0f;
        hc += 1.0f - (f * 60.0f > 40.0f ? 40.0f : f * 60.0f) / 40.0f;
    }
    for (i = 0; i < 5; i++) {                           /* ceiling: straight up and four slanted */
        float a = (float)(i - 1) * 1.5707963f, f;
        uint32_t ob = 0;
        to[0] = eye[0] + (i ? cosf(a) * 7.0f : 0.0f); to[1] = eye[1] + (i ? sinf(a) * 7.0f : 0.0f); to[2] = eye[2] + (i ? 9.0f : 12.0f);
        f = ed_cast(eye, to, 0x4006u, &ob);
        if (f >= 0.0f && f < 0.999f && !(ed_ptr(ob) && MEM32(ob) == 0x317008u))
            ce += (1.0f - f) * (i ? 1.0f : 2.0f);
    }
    ce /= 6.0f;
    hc /= (float)HV_RAYS;
    pl->mean = mean / (float)HV_RAYS;
    pl->room = 1.5f * (0.65f * ce + 0.35f * hc) - 0.12f;
    pl->room = pl->room < 0.0f ? 0.0f : pl->room > 1.0f ? 1.0f : pl->room;
}

static int16_t hv_clip(float v)
{
    return (int16_t)(v > 32767.0f ? 32767.0f : v < -32768.0f ? -32768.0f : v);
}

/* the dry clip -> the clip as heard where the player stands. Returns the frame count in s_hv_buf. */
static int hv_render(const SfxClip *c, const HvPlace *pl, float rate)
{
    int n_dry = (int)((float)c->frames / rate), n = n_dry + HV_TAIL, i, k;
    float *dry, *mix, lp = 0.0f, hp = 0.0f, prev = 0.0f;

    s_hv_slot = (s_hv_slot + 1) & 3;
    if (n > s_hv_outcap[s_hv_slot]) {
        int16_t *nb = (int16_t *)realloc(s_hv_out[s_hv_slot], (size_t)n * 4u);
        if (!nb) return 0;
        s_hv_out[s_hv_slot] = nb; s_hv_outcap[s_hv_slot] = n;
    }
    s_hv_buf = s_hv_out[s_hv_slot];
    dry = (float *)calloc((size_t)n_dry, sizeof *dry);
    mix = (float *)calloc((size_t)n * 2u, sizeof *mix);
    if (!dry || !mix) { free(dry); free(mix); return 0; }

    for (i = 0; i < n_dry; i++) {                           /* out of the studio: less boom, a softer top, a little shout grit */
        float at = (float)i * rate, x;
        int i0 = (int)at;
        if (i0 > c->frames - 2) i0 = c->frames - 2;
        x = ((float)c->pcm[i0 * 2] + ((float)c->pcm[i0 * 2 + 2] - (float)c->pcm[i0 * 2]) * (at - (float)i0)) / 32768.0f;
        hp = 0.985f * (hp + x - prev); prev = x;
        lp += 0.72f * (hp - lp);
        dry[i] = tanhf(lp * 1.25f) / tanhf(1.25f);
        mix[i * 2] = mix[i * 2 + 1] = dry[i] * 0.78f;       /* his own voice: in the middle */
    }

    for (k = 0; k < HV_RAYS; k++) {                         /* one echo per wall */
        float d = pl->dist[k], a, side, gain, g_l, g_r, alpha, z = 0.0f;
        int delay;
        if (d <= 0.0f) continue;
        a = (float)k * (6.2831853f / HV_RAYS);
        side = (float)pl->hand * (-sinf(pl->yaw) * cosf(a) + cosf(pl->yaw) * sinf(a));     /* -1 left .. +1 right */
        delay = (int)((2.0f * d / 343.0f + 0.004f) * SFX_RATE);
        if (delay >= HV_TAIL) continue;
        gain = 0.78f * 0.30f / (1.0f + d / 14.0f) * (0.6f + 0.4f * pl->room + (d > 15.0f ? 0.25f : 0.0f));
        g_l = gain * sqrtf(0.5f * (1.0f - 0.85f * side));
        g_r = gain * sqrtf(0.5f * (1.0f + 0.85f * side));
        alpha = 0.55f - d / 110.0f;                         /* farther = duller */
        alpha = alpha < 0.08f ? 0.08f : alpha;
        for (i = 0; i < n_dry + 2000 && i + delay < n; i++) {
            z += alpha * ((i < n_dry ? dry[i] : 0.0f) - z);
            mix[(i + delay) * 2] += z * g_l;
            mix[(i + delay) * 2 + 1] += z * g_r;
        }
    }

    {                                                       /* room tail: 4 damped combs a side, or a faint far wash outdoors */
        static const int len[2][4] = { { 1557, 1877, 2251, 2647 }, { 1617, 1949, 2311, 2719 } };
        float rt = pl->room > 0.15f ? 0.35f + 0.035f * pl->mean : 1.1f;
        float wet = pl->room > 0.15f ? 0.34f * pl->room : 0.035f;
        int pre = (int)((pl->room > 0.15f ? 0.012f : 0.16f) * SFX_RATE), side;
        float *line = (float *)malloc(4096 * 4 * sizeof *line);
        rt = rt > 1.8f ? 1.8f : rt;
        if (line) {
            for (side = 0; side < 2; side++) {
                float store[4] = { 0 }, fb[4];
                int pos[4] = { 0 };
                memset(line, 0, 4096 * 4 * sizeof *line);
                for (k = 0; k < 4; k++) fb[k] = powf(10.0f, -3.0f * (float)len[side][k] / (rt * SFX_RATE));
                for (i = 0; i + pre < n; i++) {
                    float in = i < n_dry ? dry[i] : 0.0f, out = 0.0f;
                    for (k = 0; k < 4; k++) {
                        float y = line[k * 4096 + pos[k]];
                        store[k] += 0.45f * (y - store[k]);
                        line[k * 4096 + pos[k]] = in + store[k] * fb[k];
                        if (++pos[k] >= len[side][k]) pos[k] = 0;
                        out += y;
                    }
                    mix[(i + pre) * 2 + side] += out * 0.25f * wet;
                }
            }
            free(line);
        }
    }

    for (i = 0; i < n * 2; i++)
        s_hv_buf[i] = hv_clip(mix[i] * 32767.0f);
    for (i = 0; i < 4800; i++) {                            /* no click where the tail is cut */
        s_hv_buf[(n - 1 - i) * 2] = (int16_t)(s_hv_buf[(n - 1 - i) * 2] * i / 4800);
        s_hv_buf[(n - 1 - i) * 2 + 1] = (int16_t)(s_hv_buf[(n - 1 - i) * 2 + 1] * i / 4800);
    }
    free(dry);
    free(mix);
    return n;
}

/* The rendering is some millions of float operations: done on its own thread so an order never costs a frame.
 * The game thread casts the rays and starts the job; game_holt_poll plays the result (XAudio2 voices are only touched by the game thread). */
static struct { const SfxClip *c; HvPlace pl; float rate, ms; int n, kind; } s_hv_job;
static volatile LONG s_hv_state;                            /* 0 idle, 1 rendering, 2 ready to play */

static DWORD WINAPI hv_worker(LPVOID arg)
{
    LARGE_INTEGER a, b, hz;
    (void)arg;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&a);
    s_hv_job.n = hv_render(s_hv_job.c, &s_hv_job.pl, s_hv_job.rate);
    QueryPerformanceCounter(&b);
    s_hv_job.ms = (float)((double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)hz.QuadPart);
    InterlockedExchange(&s_hv_state, 2);
    return 0;
}

extern int xa2_sfx_radio_play(int who, const int16_t *stereo48k, int frames, float vol);   /* apu_xaudio2.c */

/* a picked clip: probe the place and render it on the side thread */
static void hv_start(const SfxClip *c, int kind)
{
    HANDLE th;
    s_hv_job.c = c;
    s_hv_job.kind = kind;
    s_hv_job.rate = 0.97f + (float)(rand() % 61) / 1000.0f;    /* never twice exactly the same shout */
    hv_probe(&s_hv_job.pl);
    InterlockedExchange(&s_hv_state, 1);
    th = CreateThread(NULL, 0, hv_worker, NULL, 0, NULL);
    if (th) CloseHandle(th);
    else InterlockedExchange(&s_hv_state, 0);
}

static const SfxClip *s_hv_air;             /* the air request waiting for the renderer to be free */

/* once a frame (ai_tuning.c, next to game_pain_poll) */
void game_holt_poll(void)
{
    int n, ok;
    if (s_hv_air && s_hv_state != 1) {
        InterlockedExchange(&s_hv_state, 0);            /* a squad order not yet played gives way to the radio call */
        hv_start(s_hv_air, 2);
        s_hv_air = NULL;
        return;
    }
    if (InterlockedCompareExchange(&s_hv_state, 0, 2) != 2)
        return;
    n = s_hv_job.n;
    if (!n || recomp_menu_up()) {
        fprintf(stderr, "[HOLT] line dropped: %s\n", !n ? "render failed" : "a menu is up");
        return;
    }
    ok = xa2_sfx_radio_play(0, s_hv_buf, n, (float)s_hv_vol / 100.0f);
    if (!ok) fprintf(stderr, "[HOLT] the sound device refused the line\n");
    s_hv_busy_until = GetTickCount() + (DWORD)((n - HV_TAIL) / (SFX_RATE / 1000)) + 150u;
    fprintf(stderr, "[HOLT] %s: room %.2f, mean wall %.0f m, rendered in %.1f ms (side thread)\n", s_hv_job.kind == 0 ? "send" : s_hv_job.kind == 1 ? "recall" : "air request",
            (double)s_hv_job.pl.room, (double)s_hv_job.pl.mean, (double)s_hv_job.ms);
}

/* kind 0 = squad ordered to a place, 1 = squad called back */
void game_holt_order(int kind)
{
    HvPool *p = &s_hv[kind];

    if (s_hv_on < 0) hv_cfg();
    if (!s_hv_on || recomp_menu_up()) return;
    if (!s_hv_loaded) hv_load();
    if (!p->n || s_hv_state || s_hv_air || (int)(s_hv_busy_until - GetTickCount()) > 0) return;    /* still shouting the last one */
    hv_start(&p->c[hv_pick(p)], kind);
}

/* the air strike call (airstrike.c): Holt's line, out where he stands. It goes out even over a squad order. Returns how long it takes. */
float game_holt_air_request(void)
{
    HvPool *p = &s_hv[2];
    float t;
    if (s_hv_on < 0) hv_cfg();
    if (!s_hv_on) { fprintf(stderr, "[HOLT] air request: Holt's voice is Off in the settings\n"); return 0.5f; }
    if (!s_hv_loaded) hv_load();
    if (!p->n) { fprintf(stderr, "[HOLT] air request: no air_request_*.wav files\n"); return 0.5f; }
    s_hv_air = &p->c[hv_pick(p)];
    t = (float)s_hv_air->frames / (float)SFX_RATE;
    s_hv_busy_until = GetTickCount() + (DWORD)(t * 1000.0f) + 150u;
    game_holt_poll();                                       /* starts it at once when the renderer is free */
    return t;
}

/* HQ on the radio: in his ear, so dry (the files carry the radio sound). kind 0 = coming, 1 = not ready, 2 = too close to you,
 * 3 = ready again. Returns how long it takes. */
float game_holt_hq(int kind)
{
    static const char *const what[4] = { "coming", "denied", "close", "ready" };
    HvPool *p = &s_hv[3 + (kind & 3)];
    const SfxClip *c;
    float t;
    int ok;
    if (s_hv_on < 0) hv_cfg();
    if (!s_hv_on) { fprintf(stderr, "[HOLT] HQ: the voices are Off in the settings\n"); return 1.0f; }
    if (!s_hv_loaded) hv_load();
    if (!p->n) { fprintf(stderr, "[HOLT] HQ: no hq_%s_*.wav files\n", what[kind & 3]); return 1.0f; }
    c = &p->c[hv_pick(p)];
    ok = xa2_sfx_radio_play(1, c->pcm, c->frames, (float)s_hv_vol / 100.0f);
    t = (float)c->frames / (float)SFX_RATE;
    s_hv_busy_until = GetTickCount() + (DWORD)(t * 1000.0f) + 150u;    /* no squad shout over the answer */
    fprintf(stderr, "[HOLT] HQ %s: %s, %.1f s\n", what[kind & 3], ok ? "playing" : "REFUSED by the sound device", (double)t);
    return t;
}
