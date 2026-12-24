/* THIRD PERSON: the one-shot actions of the own body (2026-12-18), the multiplayer soldier's clips from mods\recomp\fpbody\actions.bin
 * (tools\mpbody\export_actions.py): fire, reload (stretched to the weapon's own time), melee, hit, throw, jump / landing, stance changes, turning steps.
 * The game side (recomp_manual.c) posts events with nv2a_tp_action(); stance changes and turns are seen here. Two players: the upper body
 * (bones 1..10 and the weapon socket, put under his own weapon hold by tph_apply) and pelvis + legs (mpa_update).
 * Every change of clip starts from the pose that was on screen: the gap is kept as an offset that dies away (no blend weights to manage).
 * Included by nv2a_pb_exec.c; tools\mpbody\test_actions.c builds it alone. */
enum { TPA_FIRE, TPA_RELOAD, TPA_MELEE, TPA_HIT, TPA_THROW, TPA_JUMP, TPA_S2C, TPA_C2S, TPA_C2P, TPA_P2C, TPA_S2P, TPA_P2S, TPA_TURNL, TPA_TURNR,
       TPA_STOP = 20, TPA_LOWER, TPA_RAISE };
#define TPA_MAXC 128
#define TPA_FR (20 * 12)
static struct { int kind, type, st, aim, n; float rate, *f; } tpa_c[TPA_MAXC];
static int tpa_n = -1;
/* Only the renderer selects a pose. Producers address their own event queue directly. */
static int tp_slot;
#ifndef TP_TYPE
#define TP_TYPE g_tp_wtype
#define TP_AIM g_tp_aimpose
#endif
typedef struct { int kind; float dur, p0, p1; double t; } TpaEvent;
typedef struct { int kind, clip; double t0; float dur, p0, p1; unsigned seq; } TpaSlot;
typedef struct {
    TpaEvent ev[16];
    volatile long w;
    long r;
    TpaSlot up, lg;
    int stance;
    float low, low_to;
    double low_t, tick_t;
    float upper_prev[132], upper_off[132], legs_prev[108], legs_off[108];
    unsigned upper_seq, legs_seq;
    double upper_last, legs_last;
    float turn_yaw, turn_rate;
    int turn_was;
} TpaPlayer;
static TpaPlayer tpa_players[2];
#define tpa_self (tpa_players[tp_slot])
#define tpa_up tpa_self.up
#define tpa_lg tpa_self.lg
#define tpa_low tpa_self.low
#define tpa_low_to tpa_self.low_to
#define tpa_low_t tpa_self.low_t
#define tpa_tick_t tpa_self.tick_t
#define tpa_stance tpa_self.stance
#define tpa_ev tpa_self.ev
#define tpa_ev_r tpa_self.r
#define tpa_ev_w tpa_self.w
static unsigned tpa_n_ev[24];

/* game thread */
void nv2a_tp_player_action(int slot, int kind, float dur, float p0, float p1)
{
    TpaPlayer *p = &tpa_players[slot == 1];
    long w = p->w;
    TpaEvent *e = &p->ev[w & 15];
    e->kind = kind; e->dur = dur; e->p0 = p0; e->p1 = p1; e->t = gh_now();
    InterlockedExchange(&p->w, w + 1);
}
void nv2a_tp_action(int kind, float dur, float p0, float p1)
{
    nv2a_tp_player_action(0, kind, dur, p0, p1);
}

static void tpa_load(void)
{
    const char *e = getenv("RECOMP_THIRD_ACTIONS");
    FILE *f;
    char magic[4];
    uint32_t n, i;
    tpa_n = 0;
    if (e && e[0] == '0')
        return;
    if (!(f = fopen("mods\\recomp\\fpbody\\actions.bin", "rb"))) {
        fprintf(stderr, "[TPACT] mods\\recomp\\fpbody\\actions.bin not found: no fire / reload / melee movements in third person\n");
        return;
    }
    if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "MPC1", 4) && fread(&n, 4, 1, f) == 1 && n <= TPA_MAXC)
        for (i = 0; i < n; i++) {
            uint32_t h[5];
            float rate;
            if (fread(h, 4, 5, f) != 5 || fread(&rate, 4, 1, f) != 1 || h[4] < 2 || h[4] > 1024 || !(tpa_c[i].f = (float *)malloc((size_t)h[4] * TPA_FR * 4)))
                break;
            if (fread(tpa_c[i].f, TPA_FR * 4, h[4], f) != h[4])
                break;
            tpa_c[i].kind = (int)h[0]; tpa_c[i].type = (int)h[1]; tpa_c[i].st = (int)h[2]; tpa_c[i].aim = (int)h[3]; tpa_c[i].n = (int)h[4]; tpa_c[i].rate = rate;
            tpa_n = (int)i + 1;
        }
    fclose(f);
    fprintf(stderr, "[TPACT] %d multiplayer action clips loaded\n", tpa_n);
}

static int tpa_pick(int kind, int type, int st, int aim)
{
    int i, best = -1, bs = 1000;
    for (i = 0; i < tpa_n; i++) {
        int s;
        if (tpa_c[i].kind != kind || ((kind < TPA_S2C || kind > TPA_P2S) && tpa_c[i].st != st))
            continue;
        s = (tpa_c[i].type != type && tpa_c[i].type != 4) * 10 + (tpa_c[i].type != 0) * 3 + (tpa_c[i].aim != aim);
        if (s < bs) { bs = s; best = i; }
    }
    return best;
}

static int tpa_start(TpaSlot *s, int kind, int st, float dur, float p0, float p1, double t)
{
    int c = tpa_pick(kind, TP_TYPE, st, TP_AIM != 0);
    if (c < 0)
        return 0;
    s->kind = kind; s->clip = c; s->t0 = t; s->p0 = p0; s->p1 = p1;
    s->dur = dur > 0.02f ? dur : (float)(tpa_c[c].n - 1) / tpa_c[c].rate;
    s->seq++;
    return 1;
}
static void tpa_end(TpaSlot *s)
{
    if (s->kind >= 0) { s->kind = -1; s->seq++; }
}

/* once a frame before the two players; v = speed, still = the feet are at rest */
static void tpa_tick(double now, int stance, float v)
{
    float dt = (float)(now - tpa_tick_t);
    if (tpa_n < 0)
        tpa_load();
    if (!tpa_n)
        return;
    if (!tpa_tick_t || dt > 0.5f) {                                     /* third person was off: nothing old plays */
        tpa_stance = stance;
        tpa_ev_r = tpa_ev_w;
        tpa_end(&tpa_up); tpa_end(&tpa_lg);
        tpa_low = tpa_low_to = 0.0f;
        dt = 0.0f;
    }
    tpa_tick_t = now;
    if (tpa_up.kind >= 0 && now - tpa_up.t0 >= tpa_up.dur)
        tpa_end(&tpa_up);
    if (tpa_lg.kind >= 0 && now - tpa_lg.t0 >= tpa_lg.dur)
        tpa_end(&tpa_lg);
    if (stance != tpa_stance) {
        static const signed char k[3][3] = { { -1, TPA_S2C, TPA_S2P }, { TPA_C2S, -1, TPA_C2P }, { TPA_P2S, TPA_P2C, -1 } };
        int a = tpa_stance, kind = a >= 0 ? k[a][stance] : -1, low = a == 2 || stance == 2;
        tpa_stance = stance;
        if (kind >= 0 && v < 2.5f) {
            float dur = low ? (kind == TPA_S2P || kind == TPA_P2S ? 1.0f : 0.8f) : 0.5f;
            if (v < 1.0f)
                tpa_start(&tpa_lg, kind, stance, dur, 0.0f, 1.0f, now);
            else
                tpa_end(&tpa_lg);
            if (tpa_up.kind != TPA_RELOAD && tpa_up.kind != TPA_THROW && (low || tpa_up.kind < 0 || tpa_up.kind >= TPA_JUMP))
                tpa_start(&tpa_up, kind, stance, dur, 0.0f, 1.0f, now);
            else if (low)
                tpa_end(&tpa_up);
        } else {
            tpa_end(&tpa_lg);
            if (low)
                tpa_end(&tpa_up);
        }
    }
    if (tpa_lg.kind >= TPA_TURNL && v >= 0.35f)          /* he walks off: the legs go to the walk */
        tpa_end(&tpa_lg);
    else if (tpa_lg.kind >= 0 && tpa_lg.kind != TPA_JUMP && v >= 1.0f && now - tpa_lg.t0 > 0.15)
        tpa_end(&tpa_lg);
    if (tpa_up.kind >= TPA_S2C && v >= 1.5f && now - tpa_up.t0 > 0.35)
        tpa_end(&tpa_up);
    if (tpa_ev_w - tpa_ev_r > 12)
        tpa_ev_r = tpa_ev_w - 12;
    while (tpa_ev_r != tpa_ev_w) {
        int i = (int)(tpa_ev_r++ & 15), kind = tpa_ev[i].kind, busy = tpa_up.kind;
        float dur = tpa_ev[i].dur, p0 = tpa_ev[i].p0, p1 = tpa_ev[i].p1;
        double t = tpa_ev[i].t;
        if (now - t > 0.5 || t > now + 0.5)
            continue;
        if (kind >= 0 && kind < 24)
            tpa_n_ev[kind]++;
        switch (kind) {
        case TPA_FIRE:
            if (busy < 0 || busy == TPA_FIRE || busy == TPA_HIT || busy == TPA_JUMP || busy == TPA_RELOAD)
                tpa_start(&tpa_up, kind, stance, dur, p0, p1, t);
            break;
        case TPA_RELOAD: case TPA_THROW:
            tpa_start(&tpa_up, kind, stance, dur, p0, p1, t);
            break;
        case TPA_MELEE:
            if (tpa_start(&tpa_up, kind, stance, dur, p0, p1, t) && v < 0.35f)
                tpa_start(&tpa_lg, kind, stance, dur, p0, p1, t);
            break;
        case TPA_HIT:
            if (busy < 0 || busy == TPA_FIRE)
                tpa_start(&tpa_up, kind, stance, dur, p0, p1, t);
            break;
        case TPA_JUMP:
            tpa_start(&tpa_lg, kind, stance, dur, p0, p1, t);
            if (busy < 0 || busy == TPA_JUMP)
                tpa_start(&tpa_up, kind, stance, dur, p0, p1, t);
            break;
        case TPA_STOP:
            if (busy == TPA_RELOAD)
                tpa_end(&tpa_up);
            break;
        case TPA_LOWER:
            tpa_low_to = 1.0f; tpa_low_t = t;
            if (busy == TPA_RELOAD)
                tpa_end(&tpa_up);
            break;
        case TPA_RAISE:
            if (tpa_low < 0.5f) tpa_low = 1.0f;
            tpa_low_to = 0.0f;
            break;
        }
    }
    if (tpa_low_to > 0.0f && now - tpa_low_t > 1.2)      /* a Raise that never came */
        tpa_low_to = 0.0f;
    tpa_low += (tpa_low_to - tpa_low) * (1.0f - expf(-dt / 0.09f));
    if (tpa_low < 1e-3f) tpa_low = 0.0f;
}

/* the 20 bones of a slot's clip now */
static void tpa_sample(const TpaSlot *s, double now, float *o)
{
    float u = s->dur > 0.0f ? (float)((now - s->t0) / s->dur) : 1.0f, x;
    const float *a, *b;
    int i, k, n = tpa_c[s->clip].n;
    u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
    x = (s->p0 + (s->p1 - s->p0) * u) * (float)(n - 1);
    i = (int)x;
    if (i > n - 2) i = n - 2;
    if (i < 0) i = 0;
    x -= (float)i;
    a = tpa_c[s->clip].f + (size_t)i * TPA_FR;
    b = a + TPA_FR;
    for (k = 0; k < TPA_FR; k++)
        o[k] = a[k] + (b[k] - a[k]) * x;
}

/* raw (n floats) -> the pose shown: off = what is left of the jump at the last change of clip */
static void tpa_smooth(float *raw, float *prev, float *off, int n, int changed, float dt, float tc)
{
    float k = expf(-dt / tc);
    int i;
    for (i = 0; i < n; i++) {
        if (changed)
            off[i] = prev[i] - raw[i];
        off[i] *= k;
        prev[i] = raw[i] += off[i];
    }
}

/* t = the eased hold, 12 x 12, translations from the pelvis joint, rows 1..10 and 11 = the socket: the running action over it */
static void tpa_upper(float *t, double now)
{
    float *prev = tpa_self.upper_prev, *off = tpa_self.upper_off;
    float dt = (float)(now - tpa_self.upper_last), tc;
    int changed = tpa_self.upper_seq != tpa_up.seq, i, a;
    if (tpa_n <= 0)
        return;
    if (dt > 0.5f) {                                     /* first frame: nothing to come from */
        memcpy(prev, t + 12, sizeof tpa_self.upper_prev);
        memset(off, 0, sizeof tpa_self.upper_off);
        changed = 0;
        dt = 0.0f;
    }
    tpa_self.upper_last = now;
    tpa_self.upper_seq = tpa_up.seq;
    if (tpa_up.kind >= 0) {
        float f[TPA_FR], pel[3];
        tpa_sample(&tpa_up, now, f);
        for (a = 0; a < 3; a++)
            pel[a] = f[a * 4 + 2] * 0.96f + f[a * 4 + 3];
        memcpy(t + 12, f + 12, 10 * 48);
        memcpy(t + 132, f + 19 * 12, 48);
        for (i = 1; i < 12; i++)
            for (a = 0; a < 3; a++)
                t[i * 12 + a * 4 + 3] -= pel[a];
    }
    tc = tpa_up.kind == TPA_FIRE ? 0.025f : tpa_up.kind == TPA_HIT || tpa_up.kind == TPA_MELEE ? 0.05f : 0.09f;
    tpa_smooth(t + 12, prev, off, 132, changed, dt, tc);
}

/* rows = 19 bones of the walk / idle loop: pelvis and legs of the running action over them */
static void tpa_legs(float *rows, double now)
{
    float *prev = tpa_self.legs_prev, *off = tpa_self.legs_off;
    float dt = (float)(now - tpa_self.legs_last), w[108];
    int changed = tpa_self.legs_seq != tpa_lg.seq;
    if (tpa_n <= 0)
        return;
    memcpy(w, rows, 48);
    memcpy(w + 12, rows + 11 * 12, 8 * 48);
    if (dt > 0.5f) {
        memcpy(prev, w, sizeof tpa_self.legs_prev);
        memset(off, 0, sizeof tpa_self.legs_off);
        changed = 0;
        dt = 0.0f;
    }
    tpa_self.legs_last = now;
    tpa_self.legs_seq = tpa_lg.seq;
    if (tpa_lg.kind >= 0) {
        float f[TPA_FR];
        tpa_sample(&tpa_lg, now, f);
        memcpy(w, f, 48);
        memcpy(w + 12, f + 11 * 12, 8 * 48);
    }
    tpa_smooth(w, prev, off, 108, changed, dt, 0.09f);
    memcpy(rows, w, 48);
    memcpy(rows + 11 * 12, w + 12, 8 * 48);
}

/* standing still and looking round: the feet stay where they are (the legs' turn runs against the body's), past ~30 deg a turning step brings them
 * under him again. yaw = the body's heading, *leg = the legs' turn (mpa_update's myaw) */
static void tpa_turn(float yaw, float *leg, int still, int stance, float dt)
{

    float d = yaw - tpa_self.turn_yaw, mx = 0.9f;
    tpa_self.turn_yaw = yaw;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    if (!tpa_self.turn_was || !still || dt <= 0.0f || fabsf(d) > 1.5f) {
        tpa_self.turn_was = still;
        tpa_self.turn_rate = 0.0f;
        return;
    }
    tpa_self.turn_rate += (d / dt - tpa_self.turn_rate) * (1.0f - expf(-dt / 0.1f));
    if (tpa_n <= 0)
        return;
    if (stance == 2) {                                   /* prone: he shuffles round while the view turns */
        *leg *= expf(-dt / 0.1f);
        if (tpa_lg.kind < 0 && fabsf(tpa_self.turn_rate) > 0.6f)
            tpa_start(&tpa_lg, tpa_self.turn_rate > 0.0f ? TPA_TURNL : TPA_TURNR, stance, 0.7f, 0.0f, 1.0f, tpa_tick_t);
        return;
    }
    *leg -= d;
    if (tpa_lg.kind < 0 && fabsf(*leg) > 0.52f) {
        float r = fabsf(tpa_self.turn_rate) / 2.0f;
        tpa_start(&tpa_lg, *leg < 0.0f ? TPA_TURNL : TPA_TURNR, stance, r > 1.8f ? 0.22f : r > 1.0f ? 0.4f / r : 0.4f, 0.0f, 1.0f, tpa_tick_t);
    }
    if (tpa_lg.kind >= 0)                                /* a step (or any other leg movement) takes the turn away */
        *leg *= expf(-dt / (tpa_lg.dur * 0.3f + 0.02f));
    *leg = *leg > mx ? mx : *leg < -mx ? -mx : *leg;
}
